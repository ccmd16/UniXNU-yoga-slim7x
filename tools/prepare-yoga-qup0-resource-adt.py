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
from struct import pack, unpack_from

COMPAT = b"lenovo,yoga-slim7x-qup0-se0\0"
NAME = b"yoga-kbd-qup0\0"
GENI = 0x00b80000, 0x4000
ATTN_GPIO67 = 0x0f143000, 0x1000
SPI = 373
ENDIAN32 = b"\x02\0\0\0"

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

def align(n,power):
    return (n + power - 1) & ~(power-1)

def entries(root):
    yield root
    for child in root.children:
        yield from entries(child)

def plan(data):
    root = parse(data)
    need(root.end == len(data) and root.props["name"].data == b"device-tree\0", "not a complete ADT")
    need(b"lenovo,yoga-slim7x" in root.props["compatible"].data.split(b"\0")
         and b"qcom,x1e80100" in root.props["compatible"].data.split(b"\0"), "not X1E Yoga")
    arm = root.child(b"arm-io")
    need(root.props["#address-cells"].data == ENDIAN32 and arm.props["#address-cells"].data == ENDIAN32
         and arm.props["#size-cells"].data == ENDIAN32, "unsupported cell layout")
    old = arm.props["ranges"]
    existing = ranges(old.data)
    need(existing[0][0] == 0 and existing[0][1] != 0, "would alter PE SoC base")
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
    regs = []
    extra = []
    cursor = align(max(base+size for base,_,size in existing),0x4000)
    for target, length in (GENI,ATTN_GPIO67):
        need(all(not overlaps(target,length,old_phys,old_size) for _,old_phys,old_size in existing+extra),
             "target range already appears in arm-io; do not create an alias")
        need(all(not overlaps(cursor,length,old_io,old_size) for old_io,_,old_size in existing+extra),
             "new bus offset would overlap")
        extra.append((cursor,target,length))
        regs.append((cursor,length))
        cursor = align(cursor+length,0x1000)

    encoded_ranges = old.data + b"".join(pack("<QQQ",*one) for one in extra)
    blob = plist([
        ("name", NAME), ("compatible", COMPAT), ("device_type", b"yoga-reserved-i2c\0"),
        ("reg", b"".join(pack("<QQ",*one) for one in regs)),
        ("interrupt-parent", handle), ("interrupts", pack("<3I",0,SPI,4)),
        ("qup-protocol", pack("<I",3)), ("hid-keyboard-address", pack("<I",0x3a)),
        ("hid-descriptor-register", pack("<I",1)), ("hid-attention-gpio", pack("<I",67)),
        ("ownership-policy-version", pack("<I",1)),
    ])
    out = (data[:arm.start+4] + pack("<I",len(arm.children)+1) +
           data[arm.start+8:old.start+32] + pack("<I",len(encoded_ranges)) + encoded_ranges +
           data[old.end:arm.end]+blob+data[arm.end:])
    mod = parse(out).child(b"arm-io")
    actual = ranges(mod.props["ranges"].data)
    need(actual[:len(existing)] == existing, "existing arm-io ranges moved")
    need(len(mod.children) == len(arm.children)+1, "unplanned provider count")
    for before,after in zip(arm.children,mod.children[:-1]):
        need(data[before.start:before.end] == out[after.start:after.end], "existing native provider changed")
    for (address,length),(target,_) in zip(regs,(GENI,ATTN_GPIO67)):
        need(resolve(actual,address,length) == target, "inaccurate hardware translation")
    # Enforce that the change can be exactly undone, including byte alignment.
    modified = mod.props["ranges"]
    original = (out[:mod.start+4]+pack("<I",len(arm.children))+out[mod.start+8:modified.start]+
                data[old.start:old.end]+out[modified.end:mod.children[-1].start]+out[mod.end:])
    need(original == data, "transformation touched more than the isolated nub")
    return out

def main():
    p = ArgumentParser(description=__doc__)
    p.add_argument("source", type=Path)
    p.add_argument("--base-sha256", required=True)
    p.add_argument("--out", type=Path, required=True)
    a = p.parse_args()
    data = a.source.read_bytes()
    need(a.source.resolve() != a.out.resolve() and not a.out.exists(), "source and output must be distinct")
    need(sha256(data).hexdigest() == a.base_sha256.lower(), "ADT does not match the selected build")
    result = plan(data)
    with a.out.open("xb") as output:
        output.write(result)
    print("Verified opt-in ADT resource only:", sha256(result).hexdigest())
if __name__ == "__main__":
    try:
        main()
    except (KeyError,ValueError,OSError) as e:
        raise SystemExit(f"Not a qualified Yoga resource overlay: {e}")
