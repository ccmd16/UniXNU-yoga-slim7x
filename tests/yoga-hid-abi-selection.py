#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
from pathlib import Path
import runpy

ROOT=Path(__file__).resolve().parents[1]
selector=runpy.run_path(str(ROOT/"tools/select-hid-event-abi.py"))["select"]
receipt=(ROOT/"tests/fixtures/yoga-eventservice-104-slots.json").read_bytes()
current="macos-27.3-26C5035r"
profile,slots=selector(current,"arm64e",receipt)
assert len(slots)==profile["authenticated_slots"]==326
for os_name,arch,raw,fragment in [
    ("macos-27.3-26C60","arm64e",receipt,"unsupported upstream ABI"),
    ("macos-27.4-26D111","arm64e",receipt,"unsupported upstream ABI"),
    (current,"x86_64",receipt,"architecture"),
    (current,"arm64e",receipt+b"\n","differs"),
    ("../macos-27.3-26C5035r","arm64e",receipt,"malformed"),
]:
    try:
        selector(os_name,arch,raw)
    except ValueError as e:
        assert fragment in str(e),e
    else: raise AssertionError("selected unknown ABI")
print("PASS exact ABI selected, unsupported upstream versions, wrong architecture, new bytes and invalid identifier refused")
