#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Separate exact stock DriverKit candidate metadata from direct ABI evidence."""
import argparse
from hashlib import sha1, sha256
import json
from pathlib import Path

POINTER_SHA = "37ef631c443c5593752c33f2125e61cb05f1c09e31ecd5e240a7158467bef983"
DEVICE_BLOB = "11dbf0ab7b766e772ee32fc2e6c10043ac822b31"
PUBLIC_HEADER_BLOB = "2b139fb48e8e6a8012db1e4c93abf3c16ce64be4"
PUBLIC_XNU_BLOB = "395e5ecf719bdb49edbcecfb6fcc9bfc994b0bf7"
KC = "d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9"
OS = "40d8282eb8650da9b4d7437a981764c48d47ee4bdc5b8b362248f25ecbce0e70"
DEXT = "System/Library/DriverExtensions/com.apple.AppleUserHIDDrivers.dext"


def blob(data):
    return sha1(f"blob {len(data)}\0".encode() + data).hexdigest()


def require(value, reason):
    if not value:
        raise ValueError(reason)


def classify(stock_bytes, device_bytes, xnu_bytes):
    require(sha256(stock_bytes).hexdigest() == POINTER_SHA, "wrong exact #107 stock receipt")
    require(blob(device_bytes) == DEVICE_BLOB, "wrong exact 26C5035r IOHIDDevice fixture")
    require(blob(xnu_bytes) == PUBLIC_XNU_BLOB, "wrong public XNU reference")
    public_source = xnu_bytes.decode()
    require("reuse = service->propertyExists(gIOUserServerOneProcessKey)" in public_source and
            "serverTag, reuse, &token, serverDUI" in public_source, "DriverKit server reuse evidence missing")
    stock = json.loads(stock_bytes)
    require(stock["os_image_sha256"] == OS and stock["runtime_matching"] is False and
            stock["endpoint"] == "generic-legacy-pointer", "stock receipt scope mismatch")
    ext = stock["bundles"][DEXT]
    candidates = [p for p in ext["personalities"] if p["name"] == "AppleUserHIDEventDriver"]
    require(len(candidates) == 1, "expected one stock AppleUserHIDEventDriver personality")
    p, = candidates
    selector = p["selectors"]
    required = {"CFBundleIdentifierKernel", "DeviceUsagePairs", "IOClass", "IOProbeScore",
                "IOProviderClass", "IOUserClass", "IOUserServerName", "IOUserServerOneProcess"}
    require(set(p["all_selector_keys"]) == required and ext["OSBundleRequired"] != "Safe Boot" and
            ext["id"] == "com.apple.AppleUserHIDDrivers" and
            selector["IOClass"] == "AppleUserHIDEventService" and selector["IOProviderClass"] == "IOHIDInterface" and
            selector["IOUserClass"] == "AppleUserHIDEventDriver" and
            selector["IOUserServerName"] == "com.apple.driverkit.AppleUserHIDDrivers" and
            {"DeviceUsagePage": 1, "DeviceUsage": 2} in selector["DeviceUsagePairs"],
            "wrong stock DriverKit candidate")
    device = json.loads(device_bytes)
    require(device["kernelcache_sha256"] == KC and len(device["slots"]) == 334 and
            set(device["bindings"]) == {"__ZN11IOHIDDeviceC2EPK11OSMetaClass", "__ZN11IOHIDDeviceD2Ev",
                                        "__ZN11IOHIDDevice10gMetaClassE", "__ZTV11IOHIDDevice"},
            "unsupported original HID class ABI")
    return {
        "stock_driverkit": {"interface_mouse_metadata": True, "requires_userspace": True,
                            "normal_runtime_matching_proved": False, "early_input_proved": False},
        "direct_iohideventservice": {"sdk_signature_candidate": True,
                                     "existing_exact_fixture_only": "IOHIDDevice",
                                     "exact_event_service_layout_or_slots_proved": False,
                                     "exact_event_service_link_proved": False},
        "precise_multitouch_proved": False, "runtime_qualified": False,
        "stock_gate_override": False, "hardware_active": False,
    }


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("stock_receipt",type=Path)
    p.add_argument("original_iohiddevice_fixture",type=Path)
    p.add_argument("public_xnu_ioservice",type=Path)
    a=p.parse_args()
    try:
        print(json.dumps(classify(a.stock_receipt.read_bytes(),a.original_iohiddevice_fixture.read_bytes(),
                                  a.public_xnu_ioservice.read_bytes()),indent=2))
    except (OSError,ValueError,KeyError) as exc:
        p.exit(1,f"{exc}\n")


if __name__ == "__main__":
    main()
