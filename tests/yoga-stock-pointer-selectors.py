#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
from pathlib import Path
from runpy import run_path

root = Path(__file__).resolve().parents[1]
model = run_path(str(root / "tools/inspect-yoga-stock-hid.py"))
classify = model["classify"]
simple = {"IOProviderClass": "IOHIDInterface"}
mouse = {**simple, "Transport": "I2C", "PrimaryUsagePage": 1, "PrimaryUsage": 2}
pair = {**simple, "DeviceUsagePairs": [{"DeviceUsagePage": 1, "DeviceUsage": 2}]}
assert classify(mouse, True) == classify(pair, True) == "generic-pointer-candidate"
assert classify(mouse) == "different-primary-usage"
assert classify(pair) == "different-usage"
keyboard = {**simple, "PrimaryUsagePage": 1, "PrimaryUsage": 6}
assert classify(keyboard) == "generic-keyboard-candidate"
assert classify(keyboard, True) == "different-primary-usage"
assert classify({**mouse, "IOProviderClass": "IOUSBHostInterface"}, True) == "other-provider"
assert classify({**mouse, "Transport": "USB"}, True) == "different-transport"
assert classify({**mouse, "ProductID": 1}, True) == "device-specific"
assert classify({**mouse, "IOPropertyMatch": {"ExampleCondition": True}}, True) == "additional-match-requirements"
assert classify({**mouse, "PrimaryUsagePage": 0x0d, "PrimaryUsage": 5}, True) == "different-primary-usage"
assert classify({**simple, "DeviceUsagePairs": [{"DeviceUsagePage": 0x0d, "DeviceUsage": 5}]}, True) == "different-usage"
print("PASS: exact-OS receipt checker separates generic I2C mouse from keyboard, specific/USB and precision touchpad matches")
