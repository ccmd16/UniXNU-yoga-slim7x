#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile the pinned generated en0 paths and exercise them with no radio or network."""
import argparse
import json
from pathlib import Path
import runpy
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument("--sql", type=Path, required=True)
parser.add_argument("--fixture", type=Path, required=True)
args = parser.parse_args()
adapter = runpy.run_path(str(root / "package/yoga-wifi/ethernet.py"))
abi = json.loads(args.fixture.read_text())
adapter["verify_fixture"](abi)
# The override reuses slot 272 of IONetworkingFamily-188.
assert abi["interface_slots"][272] == [
    abi["bindings"]["__ZNK18IONetworkInterface18isPrimaryInterfaceEv"], "0x8f39"]
assert abi["interface_slots"][289] == [
    abi["bindings"]["__ZNK18IONetworkInterface13getUnitNumberEv"], "0xf2e7"]
for key, bad in (("slots", []), ("interface_slots", []), ("interface_instance_size", "0x140")):
    try:
        adapter["verify_fixture"]({**abi, key: bad})
    except ValueError:
        continue
    raise AssertionError(f"accepted invalid {key}")

with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    target = folder / "YogaWifiEthernet.inc"
    _, ops = adapter["generate"](args.sql, target)
    source = (root / "package/yoga-usb/YogaEthernet.cpp").read_text()
    assert source.index("preModLoad(") < source.index("yoga_ethernet_static_init();") < source.index("postModLoad(")
    assert "yoga_ethernet_probe(void)" in source and 'PE_parse_boot_argn("ethernet"' in source
    start = source.index('#include "YogaWifiEthernet.inc"')
    (folder / "adapter.inc").write_text(source[start:source.index("\n#else", start)])
    for path in ("sys/kpi_mbuf.h", "net/kpi_interface.h"):
        (folder / path).parent.mkdir()
        (folder / path).touch()
    subprocess.run(["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O2",
                    "-I", folder, "-I", ops.parent, Path(__file__).with_suffix(".cpp"),
                    "-o", folder / "test"], check=True)
    subprocess.run([folder / "test"], check=True)
