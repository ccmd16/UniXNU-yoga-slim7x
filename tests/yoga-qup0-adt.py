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
        m.plan(d,native_irq=True)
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
legacy=m.parse(m.plan(original)).child(b"arm-io").child(b"yoga-kbd-qup0")
assert not any(k.startswith("yoga-keyboard-") for k in legacy.props)
isolated = m.plan(original,native_irq=True)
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
ptr_adt=m.plan(original,native_irq=True,relative_pointer=True)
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
assert private.props["yoga-keyboard-irq-domain"].data == pack("<4I",3,67,8,208)
assert not any("pdc" in k for k in private.props)
m.plan(fixture(spi=563),native_irq=True) # unrelated to the TLMM aggregator
for spi in (373,208):
    rejected(fixture(spi=spi))
m.plan(fixture(spi=83),native_irq=True)  # display off, no SPI reservation
for pointer in (False,True):
    joined = m.plan(original,native_irq=True, relative_pointer=pointer,mdss=True)
    rows = m.parse(joined).child(b"arm-io")
    display = rows.child(b"yoga-mdss")
    assert rows.children[-1] is display and armcpu_gic_geometry(joined)==armcpu_gic_geometry(original)
    assert "reg" not in display.props and "ranges" not in display.props
    assert display.props["yoga-mdss-mmio"].data==pack("<6Q",0xae01000,0x8f000,0xaea0000,0x200,0xaea0400,0xc00)
    assert display.props["mdss-stream"].data==pack("<2I",0x1c00,2)
    assert display.props["dpu-topology"].data==pack("<5I",1,3,5,0,1)
    assert display.props["mdss-clock-ro"].data==pack("<4Q",0xaf08000,0x2000,0x127000,0x1000)
    assert display.props["mdss-smmu-cb4"].data==pack("<2Q",0x15084000,4096)
    assert display.props["mdss-edp-aux"].data==pack("<4Q",0xaea0020,4,0xaea0230,0xc)
    assert display.props["mdss-vsync"].data==pack("<4I",115,23,0xae00000,0x1000)
    assert not {"interrupts", "interrupt-parent"}.intersection(display.props)
    assert display.props["mdss-smmu-ro"].data==pack("<6Q",0x15000000,4096,0x15001000,4096,0x15084000,4096)
    start=display.start
    if pointer:
        for spi in (83,355):
            try:
                m.plan(fixture(spi=spi),native_irq=True,relative_pointer=True,mdss=True)
            except ValueError as e:
                assert "reserved SPI" in str(e)
            else:
                raise AssertionError("duplicate SS0 or MDP IRQ")
        host=rows.child(b"y-ss0-mouse")
        start=host.start
        assert host.props["ss0-windows"].data==pack("<6Q",0xa600000,0x8000,0xa60c000,4096,0x139000,4096)
        assert host.props["ss0-sid"].data==pack("<I",0x1420)
        assert host.props["ss0-dma"].data==pack("<4I",0x15000000,0x1420,0x40000000,256*1024)
        assert not {"reg","interrupts","ranges"}.intersection(host.props)
    assert joined[:rows.start+4]+pack("<I",len(rows.children)-1-int(pointer))+joined[rows.start+8:start]+joined[display.end:]==(ptr_adt if pointer else isolated)
    rejected(joined)

def occupied(extra):
    data=original[:o.start+4]+pack("<I",len(o.children)+1)+original[o.start+8:o.end]+extra+original[o.end:]
    try:
        m.plan(data,mdss=True,native_irq=True)
    except ValueError:
        return
    raise AssertionError("accepted conflicting device")
occupied(node([("name", b"yoga-mdss\0")]))
occupied(node([("name", b"other\0"),("compatible",b"qcom,x1e80100-mdss\0")]))
occupied(node([("name", b"other\0"),("interrupts",pack("<3I",0,208,4))]))
occupied(node([("name", b"other\0"),("interrupts",pack("<3I",0,83,4))]))
occupied(node([("name", b"other\0"),("mdss-vsync",pack("<4I",115,23,0xae00000,0x1000))]))
occupied(node([("name", b"other\0"),("mdss-edp-aux",pack("<4Q",0xaea0020,4,0xaea0230,0xc))]))
for address in (0xaea0020,0xaea0238,0xae00ffc):
    occupied(node([("name", b"other\0"),("yoga-mdss-mmio",pack("<2Q",address,4))]))
occupied(node([("name", b"other\0"),("mdss-clock-ro",pack("<2Q",0xaf09000,0x100))]))
occupied(node([("name", b"other\0"),("yoga-keyboard-pdc-owner",pack("<3I",88,2,24))]))
occupied(node([("name", b"other\0"),("yoga-keyboard-pdc-ro",pack("<2Q",0xf143000,4096))]))
occupied(node([("name", b"other\0"),("yoga-keyboard-pdc-ap",pack("<2Q",0xb220000,8192))]))
occupied(node([("name", b"other\0"),("yoga-keyboard-irq-domain",pack("<4I",3,67,8,208))]))
occupied(node([("name", b"other\0"),("mdss-smmu-cb4",pack("<2Q",0x15084000,4096))]))
occupied(node([("name", b"other\0"),("compatible",b"qcom,x1e80100-tlmm\0")]))
print("PASS GPIO67/TLMM+DP3: exact windows, paired/unpaired, shadow/alias/duplicate provider refusal")
rejected(fixture(gic_reg=pack("<4Q",0,0x10000,0x1000000,0x300000)))
rejected(isolated)
rejected(original[:-1])
print("PASS singleton GIC ABI: old 72B rejected, repaired 24B and addresses unchanged; exact inverse and private resource/no conflicts")
