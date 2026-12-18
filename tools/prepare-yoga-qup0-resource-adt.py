#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Isolated opt-in Yoga QUP0 keyboard provider ADT transformation.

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

def plan(data, *, relative_pointer=False):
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
    gic = unique(n for n in arm.children
                 if n.props.get("compatible") and b"arm,gic-v3" in n.props["compatible"].data.split(b"\0")
                 and "interrupt-controller" in n.props)
    handle = gic.props["AAPL,phandle"].data
    need(len(handle)==4 and unpack_from("<I",handle)[0] != 0
         and gic.props["#interrupt-cells"].data == pack("<I",3), "GIC interrupt provider mismatch")
    for existing_nub in entries(root):
        p=existing_nub.props
        # Reuse of the SPI by any declared platform client is a hard conflict.
        if "interrupts" in p and p.get("interrupt-parent") is not None and p["interrupt-parent"].data == handle:
            raw=p["interrupts"].data
            need(len(raw)%12 == 0, "unknown GIC interrupt format on baseline")
            need(all(unpack_from("<2I",raw,i)!=(0,SPI) for i in range(0,len(raw),12)),
                 "existing client claims the keyboard SPI")
        need("interrupts-extended" not in p, "baseline needs an extended-IRQ conflict audit")
    # Verify both original GIC windows still resolve under the unmodified
    # singleton range; the source ArmCpu boot implementation rejects any
    # shape other than two uint64_t pairs and a single bus tuple.
    raw_gic = gic.props["reg"].data
    need(len(raw_gic)==32, "unexpected ArmCpu GIC register shape")
    for address,length in (unpack_from("<QQ",raw_gic,0),unpack_from("<QQ",raw_gic,16)):
        resolve(existing,address,length)
    apertures = (GENI, ATTN_GPIO67) + ((ATTN_GPIO3,) if relative_pointer else ())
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
    if relative_pointer:
        # Append only private metadata to the SAME owner: Linux Yoga I2C0,
        # QTEC touchpad 0x2c/0x20, GPIO3. No secondary IRQ claim or reg range.
        properties.extend((("yoga-legacy-pointer-hid",pack("<3I",BOARD["PTR_ADDRESS"],BOARD["PTR_HID_DESC"],BOARD["PTR_GPIO"])),
                           ("yoga-legacy-pointer-gpio-ro",pack("<2Q",*ATTN_GPIO3))))
    blob = plist(properties)
    out = (data[:arm.start+4] + pack("<I",len(arm.children)+1) +
           data[arm.start+8:arm.end] + blob + data[arm.end:])
    transformed = parse(out)
    mod = transformed.child(b"arm-io")
    need(transformed.end == len(out), "trailing data in new ADT")
    need(mod.props["ranges"].data == old.data and len(old.data)==24,
         "shared ArmCpu singleton range ABI changed")
    need(len(mod.children) == len(arm.children)+1, "unplanned provider count")
    new_nub = mod.children[-1]
    need("reg" not in new_nub.props and "ranges" not in new_nub.props and
         new_nub.props["yoga-kbd-mmio"].data == pack("<4Q",*GENI,*ATTN_GPIO67),
         "private resource became ordinary bus space or changed physical geometry")
    # Exact byte reversibility is stronger than subtree property comparison:
    # only the arm-io child count and one private leaf may have changed.
    original = (out[:mod.start+4]+pack("<I",len(arm.children))+
                out[mod.start+8:new_nub.start]+out[new_nub.end:])
    need(original == data, "transformation touched pre-existing ADT bytes")
    return out

def main():
    p = ArgumentParser(description=__doc__)
    p.add_argument("source", type=Path)
    p.add_argument("--base-sha256", required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--relative-pointer",action="store_true",help="append private GPIO3/endpoint metadata; never deploy")
    a = p.parse_args()
    data = a.source.read_bytes()
    need(a.source.resolve() != a.out.resolve() and not a.out.exists(), "source and output must be distinct")
    need(sha256(data).hexdigest() == a.base_sha256.lower(), "ADT does not match the selected build")
    result = plan(data,relative_pointer=a.relative_pointer)
    with a.out.open("xb") as output:
        output.write(result)
    print("Verified opt-in ADT resource only:", sha256(result).hexdigest())
if __name__ == "__main__":
    try:
        main()
    except (KeyError,ValueError,OSError) as e:
        raise SystemExit(f"Not a qualified Yoga resource overlay: {e}")
