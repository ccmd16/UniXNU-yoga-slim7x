#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Join sanitized reports from the real XNU, paired input and NativeMetal links."""
import argparse
from copy import deepcopy
import json
import os
from pathlib import Path
import re
from runpy import run_path

REF = "refs/heads/feat/yoga83ed-tlmm-dpu-smmu"
PROFILE = "macos-27.3-26C5035r"
ORIGINAL = "d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9"
METAL_PIN = "7b8620cbd28a257d87d67d1ce3298dd4ad7f8911"
IRQ = {"_armcpu_yoga_gpio67_" + name for name in ("claim", "owned", "rearm", "quiesce", "release")}
PRODUCERS = {"_yoga_adreno_capture", "_yoga_adreno_retirement", "_yoga_gpu_live_is_active"}
ENTRIES = IRQ | {
    "_yoga_halting","_yoga_halt_event","_yoga_backlight_properties",
    "_yoga_battery_start","_yoga_battery_status","_yoga_ss0_start","_yoga_ss0_sample",
    "_yoga_battery_raw","_yoga_ss0_detail",
                          "_yoga_ui_event","_yoga_wifi_ui","_yoga_wifi_path","_yoga_wifi_link","_yoga_wifi_access","_yoga_wifi_errors","_yoga_wifi_country","_yoga_wifi_requests","_yoga_wifi_iouc","_yoga_wifi_menu","_yoga_wifi_notify",
                          "_yoga_bt_launch","_yoga_bt_xpc","_yoga_gpu_ws","_yoga_gpu_ab","_yoga_diag_status","_yoga_gpu_flow","_yoga_bt_host","_yoga_wifi_detail","_yoga_bt_detail","_yoga_cpu_snapshot","_yoga_wifi_start","_yoga_wifi_sample","_yoga_bluetooth_start","_yoga_bluetooth_sample",
                          "_yoga_wireless_import","_yoga_wireless_blob","_yoga_backlight_gated","_yoga_backlight_swap","_yoga_backlight_service",
    "_yoga_mouse_open","_yoga_mouse_emit","_yoga_mouse_close",
    "_yoga_cdc_start", "_yoga_live_status", "_qdwc3_poll", "_qdwc3_write",
    "_yoga_mdss_reserved_slots", "_yoga_mdss_status", "_native_legacy_display_late_probe",
    "_yoga_safe_mmio_rd32", "_yoga_safe_mmio_wr32", "_yoga_qup0_bootstrap",
    "_yoga_key_irq_snapshot", "_yoga_key_tlmm_snapshot", "_yoga_key_latency_snapshot", "_yoga_key_detail", "_yoga_kbd_snapshot", "_yoga_key_recheck_snapshot", "_yoga_key_arm_snapshot",
}
REQUIRED = {"com.apple.filesystems.apfs", "com.apple.iokit.IOStorageFamily", "com.apple.iokit.IOSurface",
            "com.apple.iokit.IOMobileGraphicsFamily", "com.apple.iokit.IOHIDFamily"}
CONTRACT = dict(stage="owned-provider-linked", supported_profile=PROFILE, paired_dispatch_verified=True,
                event_slots=326, virtual_slots=334, event_keyboard_callbacks=3, paired_callbacks=6,
                event_fixed_scroll_slot=316, event_led_slot=285, event_branches=57, plane_getters=6,
                event_parent_setter_verified=True, event_gesture_callback="_yoga_event_gesture",
                gpio67_imports=sorted(IRQ), native_driver_entries=sorted(ENTRIES), original_sha256=ORIGINAL,
                producer_entries=sorted(PRODUCERS),
                boot_package=False, runtime_qualified=False, hardware_active=False, automatic_initializer=False)


def require(ok, why):
    if not ok:
        raise ValueError(why)


def digest(value):
    require(isinstance(value, str) and re.fullmatch("[a-f0-9]{64}", value), "invalid SHA-256")
    return value


def check_contract(actual, expected):
    for key, value in expected.items():
        require(type(actual.get(key)) is type(value) and actual[key] == value, "invalid " + key)


def report(metadata, link, metal, revision):
    require(re.fullmatch("[a-f0-9]{40}", revision), "invalid CI revision")
    check_contract(link, CONTRACT)
    check_contract(metadata, dict(format="MH_FILESET", mapping_complete=True, missing={}, stubbed={},
                                  runtime_qualified=False))
    require(isinstance(metadata["closure"], list) and REQUIRED.issubset(metadata["closure"]),
            "incomplete retained family closure")
    require(metadata["inputs"]["kernelcache_sha256"] == ORIGINAL and
            metadata["candidate_sha256"] == digest(link["fileset_sha256"]) and
            digest(link["baseline_sha256"]) != link["fileset_sha256"] and
            type(metadata["candidate_bytes"]) is int and metadata["candidate_bytes"] > 0,
            "prelink metadata and independent link receipt disagree")
    check_contract(metal, dict(revision=revision, source=METAL_PIN, arch="arm64e", packaged=False,
                               components=["air", "metal", "pm4", "rust"]))
    require(type(metal["bytes"]) is int and metal["bytes"] > 0, "empty Metal link")
    return dict(revision=revision, profile=PROFILE, kernel_bytes=metadata["candidate_bytes"],
                fileset_sha256=link["fileset_sha256"], source_kernelcache_sha256=ORIGINAL,
                baseline_sha256=link["baseline_sha256"], owner_sha256=digest(link["owner_sha256"]),
                publisher_sha256=digest(link["publisher_sha256"]), driver_entries=sorted(ENTRIES),
                producer_entries=sorted(PRODUCERS),
                paired_callbacks=link["paired_callbacks"], retained_families=len(metadata["closure"]),
                mapping_complete=True, missing=0, stubbed=0, keyboard_slots=link["virtual_slots"],
                event_slots=link["event_slots"], native_metal_pin=METAL_PIN, plugin_bytes=metal["bytes"],
                plugin_sha256=digest(metal["sha256"]), plugin_map_sha256=digest(metal["map_sha256"]),
                packaged=False, runtime_qualified=False, hardware="NOT RUN")


def check_scope():
    # Exercise only the two pure permission predicates with a local fixture.
    gates = run_path(str(Path(__file__).resolve().parents[1] / "tools/prepare-usb-root-ci.py"))
    scope = gates["driver_link_scope"]
    scan = gates["stock_hid_scan_scope"]
    env = dict(GITHUB_ACTIONS="true", GITHUB_EVENT_NAME="workflow_dispatch", GITHUB_REF=REF,
               GITHUB_SHA="4"*40, YOGA_NATIVE_LINK_ONLY="true", YOGA_KEYBOARD_OWNED_LINK="true",
               YOGA_KEYBOARD_SOURCE_AUDIT="true", YOGA_VERIFY_STOCK_HID="1")
    require(scope(env) and scan(env) == (True, False), "paired link refused")
    for event in ("push","workflow_dispatch"):
        full = dict(env, GITHUB_EVENT_NAME=event, YOGA_NATIVE_LINK_ONLY="false")
        require(not scope(full) and scan(full) == (True, False), "paired ESP refused")
    for key in env.keys() - {"YOGA_NATIVE_LINK_ONLY"}:
        try:
            scope(dict(env, **{key: ""}))
        except ValueError:
            continue
        raise AssertionError(key)
    for change in ({"GITHUB_EVENT_NAME":"push"}, {"GITHUB_REF":"refs/heads/main"},
                   {"GITHUB_SHA":"0"*40}, {"GITHUB_SHA":"g"*40}):
        try:
            scope(env | change)
        except ValueError:
            continue
        raise AssertionError(change)


def self_test():
    check_scope()
    select = run_path(str(Path(__file__).resolve().parents[1] / "tools/pack-stage1-esp.py"))["native_driver_receipt"]
    require(select(CONTRACT) and not select({"paired_dispatch_verified": True}), "wrong board overlay")
    for key in ("gpio67_imports", "native_driver_entries"):
        for value in (None, CONTRACT[key][:-1], [CONTRACT[key][0]] * len(CONTRACT[key])):
            try:
                select({**CONTRACT, key: value})
            except ValueError:
                continue
            raise AssertionError(key)
    rev = "4" * 40
    # Deliberately synthetic, in memory only. These cannot be uploaded as build evidence.
    link = dict(CONTRACT, owner_sha256="b"*64, baseline_sha256="c"*64,
                publisher_sha256="e"*64, fileset_sha256="a"*64)
    meta = dict(format="MH_FILESET", mapping_complete=True, missing={}, stubbed={},
                runtime_qualified=False, candidate_sha256="a"*64, candidate_bytes=1,
                inputs=dict(kernelcache_sha256=ORIGINAL), closure=sorted(REQUIRED))
    plugin = dict(revision=rev, source=METAL_PIN, arch="arm64e", components=["air","metal","pm4","rust"],
                  packaged=False, bytes=1, sha256="3"*64, map_sha256="2"*64)
    assert report(meta, link, plugin, rev)["hardware"] == "NOT RUN"
    cases = [(0,"missing",{"bad":1}), (0,"stubbed",{"bad":1}), (0,"closure",[]),
             (0,"mapping_complete",1), (0,"candidate_sha256","5"*64), (0,"runtime_qualified",True),
             (1,"gpio67_imports",sorted(IRQ)[:-1]), (1,"native_driver_entries",sorted(ENTRIES)[:-1]),
             (1,"native_driver_entries",sorted(ENTRIES-{"_yoga_key_recheck_snapshot"})),
             (1,"native_driver_entries",sorted(ENTRIES-{"_yoga_key_tlmm_snapshot"})),
             (1,"native_driver_entries",sorted(ENTRIES-{"_yoga_key_arm_snapshot"})),
             (1,"native_driver_entries",sorted(ENTRIES-{"_yoga_live_status"})),
             (1,"native_driver_entries",sorted(ENTRIES-{"_yoga_mouse_emit"})),
             (1,"native_driver_entries",sorted(ENTRIES-{"_yoga_ss0_start"})),
             (1,"native_driver_entries",sorted(ENTRIES-{"_yoga_battery_status"})),
             (1,"native_driver_entries",sorted(ENTRIES-{"_yoga_battery_raw"})),
             (1,"native_driver_entries",sorted(ENTRIES-{"_yoga_ss0_detail"})),
             (1,"native_driver_entries",sorted(ENTRIES-{"_yoga_backlight_properties"})),
             (1,"native_driver_entries",sorted(ENTRIES-{"_qdwc3_poll"})),
             (1,"producer_entries",sorted(PRODUCERS)[:-1]), (1,"producer_entries",sorted(PRODUCERS)[1:]),
             (1,"producer_entries",sorted(PRODUCERS - {"_yoga_adreno_retirement"})),
             (1,"producer_entries",["_yoga_adreno_capture"]*len(PRODUCERS)),
             (1,"virtual_slots",333), (1,"event_slots",325), (1,"paired_dispatch_verified",False),
             (1,"baseline_sha256","a"*64), (1,"owner_sha256",""), (1,"hardware_active",True),
             (2,"revision","0"*40), (2,"arch","arm64"), (2,"bytes",0), (2,"packaged",True),
             (2,"components",["metal"]), (2,"map_sha256","")]
    for index, key, wrong in cases:
        rows = deepcopy([meta, link, plugin])
        rows[index][key] = wrong
        try:
            report(*rows, rev)
        except ValueError:
            continue
        raise AssertionError(key)
    print(f"PASS native link receipt validator, {len(cases)} negative cases (no build evidence produced)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--audit", type=Path)
    parser.add_argument("--metadata", type=Path)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test and not (args.audit or args.metadata):
        return self_test()
    if args.self_test or not (args.audit and args.metadata):
        parser.error("pass --audit and --metadata, or only --self-test")
    require(os.environ.get("GITHUB_ACTIONS") == "true" and os.environ.get("GITHUB_REF") == REF and
            os.environ.get("YOGA_NATIVE_LINK_ONLY") == "true", "driver-only CI required")
    receipt = report(json.loads(args.metadata.read_text()),
                     json.loads((args.audit / "link-report.json").read_text()),
                     json.loads((args.audit / "metal.json").read_text()), os.environ["GITHUB_SHA"])
    result = json.dumps(receipt, indent=2, sort_keys=True) + "\n"
    with (args.audit / "driver-link.json").open("x") as stream:
        stream.write(result)
    print("PASS complete driver and plugin links. No packaging, deployment or hardware trial.")
    print(result)


if __name__ == "__main__":
    main()
