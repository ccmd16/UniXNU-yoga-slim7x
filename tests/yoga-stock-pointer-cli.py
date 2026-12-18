#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the real stock-only CLI with the pinned core's reader imports, no IPSW or real mount."""
import argparse
from contextlib import ExitStack, chdir
import hashlib
import json
import os
from pathlib import Path
import plistlib
import runpy
import subprocess
import sys
import tempfile
import tomllib
from unittest.mock import patch

HERE = Path(__file__).resolve().parents[1]
CLI = HERE / "tools/prepare-usb-root-ci.py"
INSPECT = runpy.run_path(str(HERE / "tools/inspect-yoga-stock-hid.py"))
PROFILE = Path("profiles/os/macos-27.3-26C5035r/profile.toml")
PIN = "40d8282eb8650da9b4d7437a981764c48d47ee4bdc5b8b362248f25ecbce0e70"
BRANCH = "refs/heads/lab/yoga-shared-legacy-pointer"
BUNDLE = INSPECT["BUNDLES"][2]
DATA = b"synthetic OS image for a mocked read-only mount\n"
HASH = hashlib.sha256(DATA).hexdigest()


def exercise(reader, scripts, mode):
    # Only an ordinary positive test supplies a matching mouse personality.
    with tempfile.TemporaryDirectory() as td, ExitStack() as ctx:
        scratch = Path(td).resolve()
        core = scratch / "core"
        profile = core / PROFILE
        profile.parent.mkdir(parents=True)
        (core / "scripts").symlink_to(scripts, target_is_directory=True)
        profile.write_text('[root]\nos_image_sha256 = "' + HASH + '"\n')
        raw = scratch / "synthetic.dmg"
        raw.write_bytes(b"wrong" if mode == "digest" else DATA)
        enc = scratch / "synthetic.aea"
        enc.write_bytes(b"not a real AEA")
        work = scratch / "receipt"
        events = []

        def decrypt(path):
            assert mode == "encrypted" and path == enc
            events.append("decrypt")
            return raw

        def check_output(cmd, **kwargs):
            if cmd == ["./unixnu", "ipsw", "fetch", "OS"]:
                assert kwargs == {"text": True} and not events
                events.append("fetch:OS")
                return str(enc if mode == "encrypted" else raw) + "\n"
            assert cmd[:6] == ["/usr/bin/hdiutil", "attach", "-readonly", "-nobrowse",
                              "-noverify", "-mountpoint"] and not kwargs
            assert cmd[7:] == ["-plist", str(raw)] and events[-1] in {"fetch:OS", "decrypt"}
            point = Path(cmd[6])
            # No mount outside the test-controlled temporary root.
            assert point.resolve().is_relative_to(scratch)
            assert point.is_dir() and not list(point.iterdir())
            if mode == "redirected-root":
                redirected = scratch / "lookalike"
                redirected.mkdir()
                point.rmdir()
                point.symlink_to(redirected, target_is_directory=True)
            launchd = point / "sbin/launchd"
            launchd.parent.mkdir()
            if mode == "escaped":
                launchd.symlink_to(raw)
            else:
                launchd.touch()
            info = point / BUNDLE / "Contents/Info.plist"
            info.parent.mkdir(parents=True)
            info.write_bytes(plistlib.dumps({
                "CFBundleIdentifier": "com.apple.iokit.IOHIDEventDriver", "OSBundleRequired": "Console",
                "IOKitPersonalities": {"Fixture mouse": {"IOClass": "IOHIDEventDriver",
                    "IOProviderClass": "IOHIDInterface", "PrimaryUsagePage": 1, "PrimaryUsage": 2}}}))
            entities = [{"dev-entry": "/dev/disk77"},
                        {"dev-entry": "/dev/disk77s1", "mount-point": str(point)}]
            if mode == "extra":
                entities.append({"dev-entry": "/dev/disk77s2", "mount-point": str(scratch / "unexpected")})
            events.append(("attach:readonly", point, info, launchd))
            return plistlib.dumps({"system-entities": entities})

        def detach(cmd, *, check):
            assert cmd == ["/usr/bin/hdiutil", "detach", "/dev/disk77"] and check
            _, point, info, launchd = events[-1]
            info.unlink()
            launchd.unlink()
            for leaf in [info.parent, launchd.parent]:
                while leaf != point:
                    leaf.rmdir()
                    leaf = leaf.parent
            if mode == "redirected-root":
                assert point.is_symlink()
                point.unlink()
                redirected = scratch / "lookalike"
                redirected.rmdir()
                point.mkdir()
            events.append("detach:own-whole-device")

        ctx.enter_context(chdir(core))
        ctx.enter_context(patch.object(tempfile, "tempdir", str(scratch)))
        ctx.enter_context(patch.dict(os.environ, {"GITHUB_ACTIONS": "true", "GITHUB_REF": BRANCH,
            "YOGA_VERIFY_STOCK_HID": "1", "YOGA_VERIFY_STOCK_LEGACY_POINTER": "1"}, clear=True))
        ctx.enter_context(patch.object(sys, "path", list(sys.path)))
        ctx.enter_context(patch.object(sys, "argv", [str(CLI), "--stock-pointer-only", str(work)]))
        ctx.enter_context(patch.object(reader, "decrypt_aea", decrypt))
        ctx.enter_context(patch.object(subprocess, "check_output", check_output))
        ctx.enter_context(patch.object(subprocess, "run", detach))
        # Regression: a previous version imported a Data seeder which in turn
        # needs packed_ramdisk in DarwinBoot, absent in a clean stock-only job.
        original_run = runpy.run_path

        def checked_run(path, *args, **kwargs):
            assert Path(path).name in {CLI.name, "inspect-yoga-stock-hid.py"}, path
            return original_run(path, *args, **kwargs)
        ctx.enter_context(patch.object(runpy, "run_path", checked_run))
        if mode in {"digest", "extra", "escaped", "redirected-root"}:
            try:
                runpy.run_path(str(CLI), run_name="__main__")
            except ValueError as exc:
                assert ("image digest" if mode == "digest" else "requested mount") in str(exc), exc
            else:
                raise AssertionError(f"unexpectedly accepted {mode}")
            assert not list(work.glob("*.json"))
        else:
            runpy.run_path(str(CLI), run_name="__main__")
            assert sorted(x.name for x in work.iterdir()) == ["yoga-stock-hid.json", "yoga-stock-legacy-pointer.json"]
            pointer = json.loads((work / "yoga-stock-legacy-pointer.json").read_text())
            keyboard = json.loads((work / "yoga-stock-hid.json").read_text())
            assert pointer["runtime_matching"] is False and pointer["os_image_sha256"] == HASH
            assert keyboard["runtime_matching"] is False and keyboard["os_image_sha256"] == HASH
            assert "pointer_audit_schema" not in keyboard
            assert INSPECT["verified_legacy_pointer_candidates"](pointer, HASH) == [
                {"bundle": "com.apple.iokit.IOHIDEventDriver", "personality": "Fixture mouse"}]
        assert events[0] == "fetch:OS"
        if mode == "digest":
            assert events == ["fetch:OS"] and not work.exists()
        else:
            assert [e[0] if isinstance(e, tuple) else e for e in events] == [
                "fetch:OS", *(["decrypt"] if mode == "encrypted" else []),
                "attach:readonly", "detach:own-whole-device"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("unixnu_root", type=Path)
    root = parser.parse_args().unixnu_root.resolve()
    assert tomllib.loads((root / PROFILE).read_text())["root"]["os_image_sha256"] == PIN
    scripts = root / "scripts"
    sys.path.insert(0, str(scripts))
    from unixnu import ipsw
    assert Path(ipsw.__file__).resolve() == (scripts / "unixnu/ipsw.py").resolve()
    assert callable(ipsw.decrypt_aea)
    for mode in ("plain", "encrypted", "digest", "extra", "escaped", "redirected-root"):
        exercise(ipsw, scripts, mode)
    print("PASS: clean core imports + stock-only CLI: plain/AEA fetch, hash before mount, "
          "both receipts, reject extra mount/escaping launchd/redirected root and detach own device (mock).")


if __name__ == "__main__":
    main()
