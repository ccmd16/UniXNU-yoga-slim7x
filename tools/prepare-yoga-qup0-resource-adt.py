#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Opt-in Yoga QUP0, TLMM and MDSS board resources for the native profile.

Building this blob does not install, boot or access hardware. A proper provider
must additionally claim its native nub and GIC domain and verify live rail,
firmware and clock state. Keep the normal ADT generation path unchanged.
"""
from argparse import ArgumentParser
from dataclasses import dataclass
from hashlib import sha256
from pathlib import Path
import re
from struct import pack, unpack_from

COMPAT = b"lenovo,yoga-slim7x-qup0-se0\0"
NAME = b"yoga-kbd-qup0\0"
BOARD_DEFS=Path(__file__).resolve().parents[1]/"configs/yoga_qup0_hid_board.def"
entries=re.findall(r"^YOGA_QUP_FIELD\(([A-Z0-9_]+), (0x[0-9a-fA-F]+|\d+)\)$",BOARD_DEFS.read_text(),re.M)
BOARD={key:int(value,0) for key,value in entries}
if len(BOARD)!=len(entries):
    raise ValueError("ambiguous Yoga QUP0 board definition")
GENI=BOARD["QUP_MMIO"],BOARD["QUP_BYTES"]
ATTN_GPIO67=BOARD["TLMM_MMIO"]+BOARD["KBD_GPIO"]*BOARD["PIN_PAGE_BYTES"],BOARD["PIN_PAGE_BYTES"]
ATTN_GPIO3=BOARD["TLMM_MMIO"]+BOARD["PTR_GPIO"]*BOARD["PIN_PAGE_BYTES"],BOARD["PIN_PAGE_BYTES"]
SPI=BOARD["QUP_SPI"]
ENDIAN32 = b"\x02\0\0\0"
ORIGINAL_SOC_MAP = (0, 0x17000000, 0x1000000)
LAYOUT_CONTRACT = BOARD["RESOURCE_VERSION"]

# One TLMM aggregator fans out registered children. No per-device GIC routing.
KEYBOARD_DOMAIN = (3, BOARD["KBD_GPIO"], 8, 208)

MDSS_NAME = b"yoga-mdss\0"
MDSS_COMPAT = b"lenovo,yoga-slim7x-mdss\0"
MDSS_VIEWS = ((0x0ae01000, 0x8f000), (0x0aea0000, 0x200), (0x0aea0400, 0xc00))
CLOCK_RO = ((0x0af08000, 0x2000), (0x00127000, 0x1000))
# Read only GR0, GR1 and the firmware display context. The bank is accepted
# only after the live stream selectors match. Only CB4 has a separate write grant.
SMMU_RO = ((0x15000000, 0x1000), (0x15001000, 0x1000), (0x15084000, 0x1000))
MDSS_TOPOLOGY = (1, 3, 5, 0, 1)
MDSS_STREAM = (0x1c00, 2)
EDP_AUX = ((0x0aea0020, 4), (0x0aea0230, 0xc))
MDSS_VSYNC = (115, 23, 0x0ae00000, 0x1000)  # GIC SPI, INTF5 bit, MDSS summary window
SS0_NAME = b"y-ss0-mouse\0"
SS0_VIEWS = ((0x0a600000, 0x8000), (0x0a60c000, 0x1000), (0x139000, 0x1000))


def mouse_properties():
    return [("name",SS0_NAME), ("compatible",b"lenovo,83ed-ss0-mouse\0"),
            ("device_type",SS0_NAME), ("ss0-windows",pairs(SS0_VIEWS)),
            ("ss0-sid",pack("<I",0x1420)),
            ("ss0-dma",pack("<4I",0x15000000,0x1420,0x40000000,256*1024))]

def pairs(windows):
    return b"".join(pack("<2Q", *w) for w in windows)

def display_properties():
    return [
        ("name", MDSS_NAME), ("compatible", MDSS_COMPAT), ("device_type", b"yoga-mdss\0"),
        ("yoga-mdss-mmio", pairs(MDSS_VIEWS)), ("mdss-clock-ro", pairs(CLOCK_RO)),
        ("mdss-smmu-cb4", pairs(SMMU_RO[2:])),
        ("mdss-smmu-ro", pairs(SMMU_RO)), ("mdss-stream", pack("<2I", *MDSS_STREAM)),
        ("dpu-topology", pack("<5I", *MDSS_TOPOLOGY)),
        ("mdss-edp-aux", pairs(EDP_AUX)), ("mdss-vsync", pack("<4I", *MDSS_VSYNC)),
    ]

def need(ok, msg):
    if not ok:
        raise ValueError(msg)

@dataclass
class Property:
    start: int
    data: bytes
    end: int

@dataclass
class Node:
    start: int
    props: dict
    children: list
    end: int

    def child(self, name):
        return unique(n for n in self.children if n.props["name"].data == name + b"\0")

def unique(seq):
    results = list(seq)
    need(len(results) == 1, "expected one exact ADT node")
    return results[0]

def parse(data, at=0, depth=0):
    need(depth < 64 and len(data) <= 4*1024*1024 and at+8 <= len(data), "unexpected ADT limits")
    start = at
    nprops, nchildren = unpack_from("<2I", data, at)
    need(0 < nprops <= 512 and nchildren <= 512, "invalid ADT node counts")
    at += 8
    props = {}
    for _ in range(nprops):
        need(at+36 <= len(data), "short ADT property")
        name, length = unpack_from("<32sI", data, at)
        end = at+36+((length+3)//4)*4
        need(b"\0" in name and end <= len(data), "malformed ADT property")
        key = name.split(b"\0",1)[0].decode("ascii")
        need(key and key not in props, "duplicate or unnamed ADT property")
        props[key] = Property(at, data[at+36:at+36+length], end)
        at = end
    need("name" in props and props["name"].data.endswith(b"\0"), "unnamed ADT node")
    children = []
    for _ in range(nchildren):
        child = parse(data, at, depth+1)
        children.append(child)
        at = child.end
    return Node(start, props, children, at)

def plist(proplist):
    return pack("<2I",len(proplist),0) + b"".join(
        pack("<32sI",key.encode(),len(value)) + value + b"\0"*((-len(value))%4) for key, value in proplist)

def ranges(raw):
    need(bool(raw) and len(raw) % 24 == 0, "invalid arm-io ranges record")
    return [unpack_from("<QQQ",raw,i) for i in range(0,len(raw),24)]

def overlaps(x, span, y, length):
    need(0 <= x < x+span < 2**64 and 0 <= y < y+length < 2**64, "range outside u64")
    return x < y+length and y < x+span

def resolve(records, address, size):
    need(0 < size < 2**64 and 0 <= address < address+size < 2**64, "reg outside u64")
    return unique(phys + address - child for child,phys,length in records
                  if child <= address and address+size <= child+length)

def entries(root):
    yield root
    for child in root.children:
        yield from entries(child)

def plan(data, *, relative_pointer=False, mdss=False, native_irq=False):
    root = parse(data)
    need(root.end == len(data) and root.props["name"].data == b"device-tree\0", "not a complete ADT")
    need(b"lenovo,yoga-slim7x" in root.props["compatible"].data.split(b"\0")
         and b"qcom,x1e80100" in root.props["compatible"].data.split(b"\0"), "not X1E Yoga")
    arm = root.child(b"arm-io")
    need(root.props["#address-cells"].data == ENDIAN32 and arm.props["#address-cells"].data == ENDIAN32
         and arm.props["#size-cells"].data == ENDIAN32, "unsupported cell layout")
    old = arm.props["ranges"]
    existing = ranges(old.data)
    # ArmCpu::mapGic requires exactly one uint64_t[3] tuple. Even
    # preserving the first tuple byte-for-byte is not sufficient.
    need(existing == [ORIGINAL_SOC_MAP], "unexpected original ArmCpu /arm-io/ranges ABI")
    need(all(n.props["name"].data != NAME and
             (n.props.get("compatible") is None or COMPAT.rstrip(b"\0") not in n.props["compatible"].data.split(b"\0"))
             for n in arm.children), "provider already present")
    if mdss:
        need(all(n.props["name"].data != MDSS_NAME and
                 ("compatible" not in n.props or not set(n.props["compatible"].data.split(b"\0")).intersection(
                     {MDSS_COMPAT[:-1], b"qcom,x1e80100-mdss", b"qcom,x1e80100-dpu"}))
                 for n in entries(root)), "existing display provider")
    gic = unique(n for n in arm.children
                 if n.props.get("compatible") and b"arm,gic-v3" in n.props["compatible"].data.split(b"\0")
                 and "interrupt-controller" in n.props)
    handle = gic.props["AAPL,phandle"].data
    need(len(handle)==4 and unpack_from("<I",handle)[0] != 0
         and gic.props["#interrupt-cells"].data == pack("<I",3), "GIC interrupt provider mismatch")
    reserved_spis = (SPI, KEYBOARD_DOMAIN[3]) if native_irq else (SPI,)
    mouse = mdss and relative_pointer and native_irq
    if mdss:
        # GIC DT specifiers use SPI numbers, while ArmCpu uses INTIDs.
        reserved_spis += (MDSS_VSYNC[0]-32,)
    if mouse:
        reserved_spis += (355,)
    for existing_nub in entries(root):
        p=existing_nub.props
        if mouse:
            need("ss0-windows" not in p and "ss0-sid" not in p and "ss0-dma" not in p and
                 p["name"].data != SS0_NAME, "duplicate SS0 provider")
            if "reg" in p and len(p["reg"].data)%16==0:
                for i in range(0,len(p["reg"].data),16):
                    addr,size=unpack_from("<QQ",p["reg"].data,i)
                    need(not any(overlaps(addr,size,a,z) for a,z in SS0_VIEWS[:2]),
                         "SS0 already mapped")
        if mdss:
            need(not {"mdss-edp-aux", "mdss-vsync"}.intersection(p), "duplicate display grant")
        need(not {"yoga-keyboard-pdc-owner", "yoga-keyboard-pdc-ap", "yoga-keyboard-pdc-ro",
                  "yoga-keyboard-irq-domain"}.intersection(p),
             "legacy grant or duplicate keyboard interrupt domain")
        if "compatible" in p:
            need(not set(p["compatible"].data.split(b"\0")).intersection(
                {b"qcom,x1e80100-tlmm"}),
                "AP interrupt controller already has a platform owner")
        # Reuse of the SPI by any declared platform client is a hard conflict.
        if "interrupts" in p and ("interrupt-parent" not in p or p["interrupt-parent"].data == handle):
            raw=p["interrupts"].data
            need(len(raw)%12 == 0, "unknown GIC interrupt format on baseline")
            for i in range(0,len(raw),12):
                kind, number, _ = unpack_from("<3I",raw,i)
                need(kind in (0,1) and not (kind == 0 and number in reserved_spis),
                     "unknown IRQ or existing client claims a reserved SPI")
        need("interrupts-extended" not in p, "baseline needs an extended-IRQ conflict audit")
    # Verify both original GIC windows still resolve under the unmodified
    # singleton range; the source ArmCpu boot implementation rejects any
    # shape other than two uint64_t pairs and a single bus tuple.
    raw_gic = gic.props["reg"].data
    need(len(raw_gic)==32, "unexpected ArmCpu GIC register shape")
    for address,length in (unpack_from("<QQ",raw_gic,0),unpack_from("<QQ",raw_gic,16)):
        resolve(existing,address,length)
    apertures = (GENI, ATTN_GPIO67) + ((ATTN_GPIO3,) if relative_pointer else ())
    if mouse:
        apertures += SS0_VIEWS
    if mdss:
        # AUX control is already in the first eDP view. The data registers
        # sit in the gap. Keep the rest of the gap outside the grant.
        control, size = EDP_AUX[0]
        base, span = MDSS_VIEWS[1]
        need(base <= control and control+size <= base+span, "AUX control outside eDP")
        apertures += MDSS_VIEWS + CLOCK_RO + SMMU_RO + EDP_AUX[1:] + (MDSS_VSYNC[2:],)
    # A second board-private mapping must not alias these resources.
    for n in arm.children:
        for key in ("yoga-kbd-mmio", "yoga-keyboard-pdc-ap", "yoga-keyboard-pdc-ro", "yoga-legacy-pointer-gpio-ro",
                    "yoga-mdss-mmio", "mdss-clock-ro", "mdss-smmu-ro", "mdss-smmu-cb4"):
            if key not in n.props:
                continue
            raw = n.props[key].data
            need(raw and len(raw)%16 == 0, "invalid private aperture list")
            for i in range(0,len(raw),16):
                address,size = unpack_from("<QQ",raw,i)
                need(all(not overlaps(address,size,a,z) for a,z in apertures), "occupied private aperture")
    for i,(target,length) in enumerate(apertures):
        need(all(not overlaps(target,length,p,n) for p,n in apertures[:i]),
             "private apertures overlap")
        need(all(not overlaps(target,length,old_phys,old_size) for _,old_phys,old_size in existing),
             "private physical aperture would alias the original arm-io bus")

    properties = [
        ("name", NAME), ("compatible", COMPAT), ("device_type", b"yoga-reserved-i2c\0"),
        # Private contract, not ordinary reg/ranges; no automatic bus mapping
        # and no mutable address supplied to IOService.
        ("yoga-kbd-mmio", pack("<4Q",*GENI,*ATTN_GPIO67)),
        ("interrupt-parent", handle), ("interrupts", pack("<3I",0,SPI,4)),
        ("qup-protocol", pack("<I",3)), ("hid-keyboard-address", pack("<I",BOARD["KBD_ADDRESS"])),
        ("hid-descriptor-register", pack("<I",BOARD["KBD_HID_DESC"])), ("hid-attention-gpio", pack("<I",BOARD["KBD_GPIO"])),
        ("ownership-policy-version", pack("<I",LAYOUT_CONTRACT)),
    ]
    if native_irq:
        properties.extend((
            ("yoga-keyboard-irq-domain", pack("<4I", *KEYBOARD_DOMAIN)),
        ))
    if relative_pointer:
        # Append only private metadata to the SAME owner: Linux Yoga I2C0,
        # QTEC touchpad 0x2c/0x20, GPIO3. No secondary IRQ claim or reg range.
        properties.extend((("yoga-legacy-pointer-hid",pack("<3I",BOARD["PTR_ADDRESS"],BOARD["PTR_HID_DESC"],BOARD["PTR_GPIO"])),
                           ("yoga-legacy-pointer-gpio-ro",pack("<2Q",*ATTN_GPIO3))))
    blob = plist(properties) + (plist(mouse_properties()) if mouse else b"") + (plist(display_properties()) if mdss else b"")
    count = len(arm.children)+1+int(mdss)+int(mouse)
    out = (data[:arm.start+4] + pack("<I",count) +
           data[arm.start+8:arm.end] + blob + data[arm.end:])
    transformed = parse(out)
    mod = transformed.child(b"arm-io")
    need(transformed.end == len(out), "trailing data in new ADT")
    need(mod.props["ranges"].data == old.data and len(old.data)==24,
         "shared ArmCpu singleton range ABI changed")
    need(len(mod.children) == count, "unplanned provider count")
    if mouse:
        host=mod.child(SS0_NAME[:-1])
        need(out[host.start:host.end]==plist(mouse_properties()),"SS0 shape drift")
    if mdss:
        display = mod.child(MDSS_NAME[:-1])
        need(out[display.start:display.end] == plist(display_properties()), "MDSS shape drift")
    new_nub = mod.child(NAME[:-1])
    need("reg" not in new_nub.props and "ranges" not in new_nub.props and
         new_nub.props["yoga-kbd-mmio"].data == pack("<4Q",*GENI,*ATTN_GPIO67),
         "private resource became ordinary bus space or changed physical geometry")
    # Exact byte reversibility is stronger than subtree property comparison:
    # only the arm-io child count and appended private leaves may change.
    original = (out[:mod.start+4]+pack("<I",len(arm.children))+
                out[mod.start+8:new_nub.start]+out[mod.end:])
    need(original == data, "transformation touched pre-existing ADT bytes")
    return out

def main():
    p = ArgumentParser(description=__doc__)
    p.add_argument("source", type=Path)
    p.add_argument("--base-sha256", required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--relative-pointer",action="store_true",help="append private GPIO3/endpoint metadata; never deploy")
    p.add_argument("--mdss",action="store_true",help="include the DP3 board resources")
    a = p.parse_args()
    data = a.source.read_bytes()
    need(a.source.resolve() != a.out.resolve() and not a.out.exists(), "source and output must be distinct")
    need(sha256(data).hexdigest() == a.base_sha256.lower(), "ADT does not match the selected build")
    result = plan(data,relative_pointer=a.relative_pointer,mdss=a.mdss)
    with a.out.open("xb") as output:
        output.write(result)
    print("Verified opt-in ADT resource only:", sha256(result).hexdigest())
if __name__ == "__main__":
    try:
        main()
    except (KeyError,ValueError,OSError) as e:
        raise SystemExit(f"Not a qualified Yoga resource overlay: {e}")
