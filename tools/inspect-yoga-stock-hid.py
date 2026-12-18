#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Identify ordinary physical HID keyboard or legacy mouse event personalities in exact stock OS."""
import argparse
from contextlib import contextmanager
import hashlib
import json
from pathlib import Path
import plistlib
import re
import subprocess
import tempfile
import tomllib

BASE = Path("System/Library")
BUNDLES = (
    BASE / "DriverExtensions/com.apple.AppleUserHIDDrivers.dext",
    BASE / "Extensions/IOHIDFamily.kext",
    BASE / "Extensions/IOHIDFamily.kext/Contents/PlugIns/IOHIDEventDriver.kext",
    BASE / "Extensions/IOHIDFamily.kext/Contents/PlugIns/IOHIDEventDriverSafeBoot.kext",
)
POINTER_AUDIT_SCHEMA = 1
POINTER_CLASSES = {
    "com.apple.iokit.IOHIDEventDriver": {"IOHIDEventDriver"},
    "com.apple.AppleUserHIDDrivers": {"AppleUserHIDEventService","IOUserHIDEventService"},
}
# Fail closed on any unexamined personality selector, not just familiar
# exact-match keys. Values in this list are ordinary descriptive plumbing.
POINTER_REVIEWED_KEYS = {
    "CFBundleIdentifier", "CFBundleIdentifierKernel", "IOProviderClass", "IOClass",
    "IOUserClass", "IOUserServerName", "DeviceUsagePairs", "PrimaryUsagePage",
    "PrimaryUsage", "Transport", "IOMatchDefer", "IOProbeScore",
}
BASE_KEYS = {
    "CFBundleIdentifier", "IOProviderClass", "IOClass", "IOUserClass", "IOUserServerName",
    "DeviceUsagePairs", "PrimaryUsagePage", "PrimaryUsage", "IOMatchDefer",
    "IOPropertyMatch", "IOPropertyExists", "IOProbeScore", "ProductID", "VendorID",
    "Transport", "HIDCompatibilityInterface", "IONameMatch", "IOResourceMatch",
}
if hasattr(hashlib, "file_digest"):
    def digest(path):
        with path.open("rb") as fp:
            return hashlib.file_digest(fp, "sha256").hexdigest()
else:
    raise SystemExit("Python 3.11 or newer is required")

def classify(value, legacy_pointer=False):
    usages = (2,) if legacy_pointer else (6, 7) # Generic Desktop Mouse vs Keyboard/Keypad
    if value.get("IOProviderClass") != "IOHIDInterface":
        return "other-provider"
    if any(k in value for k in ("VendorID", "ProductID", "IONameMatch")):
        return "device-specific"
    transport = value.get("Transport")
    if transport is not None and transport != "I2C" and not (isinstance(transport, list) and "I2C" in transport):
        return "different-transport"
    pairs = value.get("DeviceUsagePairs")
    if legacy_pointer and pairs is not None and not isinstance(pairs,list):
        return "unreviewed-usage-pairs"
    if pairs is not None and not any(isinstance(pair, dict) and pair.get("DeviceUsagePage") == 1 and
                                     pair.get("DeviceUsage") in (None, *usages) for pair in pairs):
        return "different-usage"
    pg, use = value.get("PrimaryUsagePage"), value.get("PrimaryUsage")
    if pg not in (None, 1) or use not in (None, *usages):
        return "different-primary-usage"
    if any(k in value for k in ("IOPropertyMatch", "IOPropertyExists", "IOResourceMatch",
                                "HIDCompatibilityInterface")):
        return "additional-match-requirements"
    if not legacy_pointer:
        return "generic-keyboard-candidate"
    if set(value) - POINTER_REVIEWED_KEYS:
        return "unreviewed-selector"
    if pairs is not None and (not isinstance(pairs,list) or not all(
            isinstance(p,dict) and set(p) <= {"DeviceUsagePage","DeviceUsage"} for p in pairs)):
        return "unreviewed-usage-pairs"
    exact = pg==1 and use==2 or bool(pairs and any(
        p=={"DeviceUsagePage":1,"DeviceUsage":2} for p in pairs))
    return "generic-pointer-candidate" if exact else "no-explicit-mouse-usage"

def inspect(bundle, legacy_pointer=False):
    classifications = []
    for name, p in bundle.get("IOKitPersonalities", {}).items():
        if not isinstance(p, dict) or p.get("IOProviderClass") != "IOHIDInterface":
            continue
        state = classify(p, legacy_pointer)
        if state == "different-usage":
            continue
        entry = {"name": name, "kind": state,
                 "selectors": {k: p[k] for k in sorted(p.keys() & BASE_KEYS)}}
        if legacy_pointer:
            entry["all_selector_keys"] = sorted(p.keys())
        classifications.append(entry)
    return {"id": bundle.get("CFBundleIdentifier"), "version": bundle.get("CFBundleVersion"),
            "OSBundleRequired": bundle.get("OSBundleRequired"),
            "codeless": not bool(bundle.get("CFBundleExecutable")), "personalities": classifications}

def verified_plist(root, relation):
    parent = root / relation
    for relative in (Path("Contents/Info.plist"), Path("Info.plist")):
        p = (parent / relative).resolve()
        if not p.is_relative_to(root):
            raise ValueError(f"image symlink escaped the verified mount: {relation}")
        if p.is_file():
            if p.stat().st_size > 512 * 1024:
                raise ValueError(f"unexpected plist size: {relation}")
            return plistlib.loads(p.read_bytes())
    return None

def receipt_for_root(root, verified_pin, legacy_pointer=False):
    # Canonicalize the caller's trusted root, not a path from the image. On
    # macOS TMPDIR may use /var while a resolved plist starts /private/var.
    # verified_plist still resolves and bounds every individual candidate.
    root = root.resolve(strict=True)
    if not root.is_dir():
        raise ValueError("the verified mount root must be a directory")
    receipt = {}
    for relative in BUNDLES:
        metadata = verified_plist(root, relative)
        receipt[str(relative)] = inspect(metadata, legacy_pointer) if metadata is not None else None
    result = {"profile": "macos-27.3-26C5035r", "os_image_sha256": verified_pin,
              "runtime_matching": False, "bundles": receipt}
    if legacy_pointer:
        result.update(endpoint="generic-legacy-pointer",pointer_audit_schema=POINTER_AUDIT_SCHEMA)
    return result

class NoLegacyPointerMatch(ValueError):
    pass


def verified_legacy_pointer_candidates(receipt, exact_pin):
    """This validates a pointer-specific scan from a separately trusted run.
    A filtered keyboard receipt cannot prove presence or absence of a mouse."""
    if (receipt.get("endpoint") != "generic-legacy-pointer" or
        receipt.get("profile") != "macos-27.3-26C5035r" or
        receipt.get("pointer_audit_schema") != POINTER_AUDIT_SCHEMA or
        receipt.get("runtime_matching") is not False or
        receipt.get("os_image_sha256") != exact_pin or
        set(receipt.get("bundles", {})) != {str(path) for path in BUNDLES}):
        raise ValueError("need a pointer-specific complete scan of the pinned stock OS image")
    candidates=[]
    for bundle in receipt["bundles"].values():
        if not bundle or bundle["id"] not in POINTER_CLASSES or bundle["OSBundleRequired"]=="Safe Boot":
            continue
        for row in bundle["personalities"]:
            if row["kind"]!="generic-pointer-candidate":
                continue
            selectors=row["selectors"]
            keys=row.get("all_selector_keys",[])
            if keys!=sorted(set(keys)) or set(keys)-POINTER_REVIEWED_KEYS or set(keys)&BASE_KEYS!=set(selectors):
                raise ValueError("missing or unreviewed stock pointer matching selector")
            if (classify(selectors,True)=="generic-pointer-candidate" and
                selectors.get("IOClass") in POINTER_CLASSES[bundle["id"]]):
                candidates.append({"bundle":bundle["id"],"personality":row["name"]})
    if not candidates:
        raise NoLegacyPointerMatch("no ordinary stock Generic Desktop Mouse personality qualified")
    return sorted(candidates,key=lambda c:(c["bundle"],c["personality"]))

@contextmanager
def read_only_os_mount(image):
    """Attach one already hash-checked IPSW image, never import Data seeding."""
    # Anchor the true parent before the image is attached. Never infer the
    # trusted root from an image entity or a post-attach symlink.
    tmp=Path(tempfile.mkdtemp(prefix="yoga-stock-os-")).resolve(strict=True)
    point=tmp/"os"
    point.mkdir()
    dev=None
    attached=False
    detached=False
    try:
        result=subprocess.check_output(["/usr/bin/hdiutil","attach","-readonly","-nobrowse",
                                        "-noverify","-mountpoint",str(point),"-plist",str(image.resolve())])
        attached=True
        entries=plistlib.loads(result)["system-entities"]
        if not entries or not re.fullmatch(r"/dev/disk[0-9]+",entries[0].get("dev-entry","")):
            raise ValueError("cannot identify the newly attached whole image device")
        dev=entries[0]["dev-entry"]
        paths=[Path(item["mount-point"]).resolve() for item in entries if item.get("mount-point")]
        launchd=(point/"sbin/launchd").resolve()
        if (point.resolve(strict=True) != point or paths != [point]
                or not launchd.is_relative_to(point) or not launchd.is_file()):
            raise ValueError("the requested mount is not a macOS System volume")
        yield point
    finally:
        if dev:
            subprocess.run(["/usr/bin/hdiutil","detach",dev],check=True)
            detached=True
        # Never recurse into a mounted image, including on a non-detachable failure.
        if not attached or detached:
            if point.exists():
                point.rmdir()
            tmp.rmdir()


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("--core", type=Path, required=True)
    args.add_argument("--os-image", type=Path, required=True)
    args.add_argument("--legacy-pointer", action="store_true",
                      help="qualify Generic Desktop Mouse selectors only; not Precision Touchpad")
    a = args.parse_args()
    profile = a.core / "profiles/os/macos-27.3-26C5035r/profile.toml"
    pin = tomllib.loads(profile.read_text())["root"]["os_image_sha256"]
    if digest(a.os_image) != pin:
        raise SystemExit("Not the exact profile OS volume")
    with read_only_os_mount(a.os_image) as path:
        receipt = receipt_for_root(path.resolve(), pin, a.legacy_pointer)
    print(json.dumps(receipt, indent=2, default=lambda _: "<data>"))

if __name__ == "__main__":
    main()
