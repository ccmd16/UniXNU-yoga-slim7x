#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the singleton range ABI on a synthetic Yoga ADT; pack verifies the exact target ADT too."""
import importlib.util
import sys
from pathlib import Path
from struct import pack, unpack_from

tool = Path(__file__).resolve().parents[1] / "tools/prepare-yoga-qup0-resource-adt.py"
spec = importlib.util.spec_from_file_location("yoga_adt_overlay", tool)
m = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = m
spec.loader.exec_module(m)

def node(props, children=()):
    encoded = m.plist(props)
    return encoded[:4] + pack("<I", len(children)) + encoded[8:] + b"".join(children)

def fixture(ranges=pack("<3Q", *m.ORIGINAL_SOC_MAP), spi=57, gic_reg=None):
    cells = pack("<I", 2)
    legacy = node([("name", b"existing-test-nub\0"), ("reg", pack("<QQ", 0x200000, 0x1000)),
                   ("interrupt-parent", pack("<I", 1)), ("interrupts", pack("<3I",0,spi,4))])
    gic = node([("name", b"intc\0"), ("compatible", b"arm,gic-v3\0"),
                ("AAPL,phandle", pack("<I",1)), ("#interrupt-cells", pack("<I",3)),
                ("interrupt-controller", b""),
                ("reg", gic_reg if gic_reg is not None else pack("<4Q",0,0x10000,0x80000,0x300000))])
    cpu = node([("name", b"cpu0\0"), ("reg", pack("<I", 0)), ("device_type", b"cpu\0")])
    cpu_bus = node([("name", b"cpus\0")], [cpu])
    bus = node([("name", b"arm-io\0"), ("#address-cells", cells), ("#size-cells", cells),
                ("ranges", ranges)], (gic,legacy))
    return node([("name", b"device-tree\0"), ("#address-cells", cells),
                 ("compatible", b"lenovo,yoga-slim7x\0qcom,x1e80100\0")], [cpu_bus,bus])

def rejected(d):
    try:
        m.plan(d)
    except ValueError:
        return
    raise AssertionError("invalid resource overlay accepted")

def armcpu_gic_geometry(d):
    arm = m.parse(d).child(b"arm-io")
    ranges, reg = arm.props["ranges"].data, arm.child(b"intc").props["reg"].data
    # Mirrors the exact pinned ArmCpu's sizeof(bus)/sizeof(regions) front gate.
    if len(ranges) != 24 or len(reg) != 32:
        return None
    c, p, length = unpack_from("<3Q", ranges)
    arms = []
    for off, size in (unpack_from("<2Q", reg, 0), unpack_from("<2Q", reg, 16)):
        if off < c or off-c > length or size > length-(off-c):
            return None
        arms.append((p+off-c, size))
    return arms

original = fixture()
# Reproduce the prior generator's "preserve first tuple and append two"
# failure mode without including any device image in this repository.
expanded = fixture(pack("<9Q", *m.ORIGINAL_SOC_MAP, 0x1000000, *m.GENI,
                        0x1004000, *m.ATTN_GPIO67))
assert armcpu_gic_geometry(expanded) is None
assert armcpu_gic_geometry(original) == [(0x17000000,0x10000),(0x17080000,0x300000)]
rejected(expanded)
isolated = m.plan(original)
assert armcpu_gic_geometry(isolated) == armcpu_gic_geometry(original)
o, f = m.parse(original).child(b"arm-io"), m.parse(isolated).child(b"arm-io")
private = f.child(b"yoga-kbd-qup0")
assert isolated[f.start+8:private.start] == original[o.start+8:o.end]
assert f.props["ranges"].data == o.props["ranges"].data
assert len(f.props["ranges"].data) == 24
assert private.props["yoga-kbd-mmio"].data == pack("<4Q", *m.GENI, *m.ATTN_GPIO67)
assert private.props["ownership-policy-version"].data == pack("<I", 2)
assert "reg" not in private.props and "ranges" not in private.props
assert isolated[:f.start+4] + pack("<I",len(o.children)) + isolated[f.start+8:private.start] + isolated[private.end:] == original
assert "yoga-legacy-pointer-hid" not in private.props
ptr_adt=m.plan(original,relative_pointer=True)
ptr_owner=m.parse(ptr_adt).child(b"arm-io").child(b"yoga-kbd-qup0")
assert armcpu_gic_geometry(ptr_adt)==armcpu_gic_geometry(original)
assert ptr_owner.props["yoga-legacy-pointer-hid"].data==pack("<3I",0x2c,0x20,3)
assert ptr_owner.props["yoga-legacy-pointer-gpio-ro"].data==pack("<2Q",*m.ATTN_GPIO3)
assert ptr_owner.props["interrupts"].data==private.props["interrupts"].data
assert "reg" not in ptr_owner.props and "ranges" not in ptr_owner.props
before=len(ptr_owner.props)-2
assert list(ptr_owner.props)[before:]==["yoga-legacy-pointer-hid","yoga-legacy-pointer-gpio-ro"]
pointer_only_suffix=ptr_owner.props["yoga-legacy-pointer-hid"].start
# Remove exactly those two appended private fields; output reverts byte for
# byte to the original keyboard-generated overlay for unmodified profiles.
assert ptr_adt[:ptr_owner.start]+pack("<I",before)+ptr_adt[ptr_owner.start+4:pointer_only_suffix]+ptr_adt[ptr_owner.end:]==isolated
rejected(fixture(spi=373))
rejected(fixture(gic_reg=pack("<4Q",0,0x10000,0x1000000,0x300000)))
rejected(isolated)
rejected(original[:-1])
print("PASS singleton GIC ABI: old 72B rejected, repaired 24B and addresses unchanged; exact inverse and private resource/no conflicts")
