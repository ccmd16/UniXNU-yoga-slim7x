#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Identify ordinary physical HID keyboard or legacy mouse event personalities in exact stock OS."""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
from runpy import run_path
import tomllib

BASE = Path("System/Library")
BUNDLES = (
    BASE / "DriverExtensions/com.apple.AppleUserHIDDrivers.dext",
    BASE / "Extensions/IOHIDFamily.kext",
    BASE / "Extensions/IOHIDFamily.kext/Contents/PlugIns/IOHIDEventDriver.kext",
    BASE / "Extensions/IOHIDFamily.kext/Contents/PlugIns/IOHIDEventDriverSafeBoot.kext",
)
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
    if pairs is not None and not any(isinstance(pair, dict) and pair.get("DeviceUsagePage") == 1 and
                                     pair.get("DeviceUsage") in (None, *usages) for pair in pairs):
        return "different-usage"
    pg, use = value.get("PrimaryUsagePage"), value.get("PrimaryUsage")
    if pg not in (None, 1) or use not in (None, *usages):
        return "different-primary-usage"
    if any(k in value for k in ("IOPropertyMatch", "IOPropertyExists", "IOResourceMatch",
                                "HIDCompatibilityInterface")):
        return "additional-match-requirements"
    return "generic-pointer-candidate" if legacy_pointer else "generic-keyboard-candidate"

def inspect(bundle, legacy_pointer=False):
    classifications = []
    for name, p in bundle.get("IOKitPersonalities", {}).items():
        if not isinstance(p, dict) or p.get("IOProviderClass") != "IOHIDInterface":
            continue
        state = classify(p, legacy_pointer)
        if state == "different-usage":
            continue
        classifications.append({"name": name, "kind": state,
                                "selectors": {k: p[k] for k in sorted(p.keys() & BASE_KEYS)}})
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
    receipt = {}
    for relative in BUNDLES:
        metadata = verified_plist(root, relative)
        receipt[str(relative)] = inspect(metadata, legacy_pointer) if metadata is not None else None
    result = {"profile": "macos-27.3-26C5035r", "os_image_sha256": verified_pin,
              "runtime_matching": False, "bundles": receipt}
    if legacy_pointer:
        result["endpoint"] = "generic-legacy-pointer"
    return result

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
    os_mount = run_path(str(a.core / "scripts/make-macos-data-seed.py"))["os_mount"]
    with os_mount(a.os_image) as path:
        receipt = receipt_for_root(path.resolve(), pin, a.legacy_pointer)
    print(json.dumps(receipt, indent=2, default=lambda _: "<data>"))

if __name__ == "__main__":
    main()
