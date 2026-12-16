#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify only named link metadata in the exact #93 IOHIDFamily Mach-O member."""
from argparse import ArgumentParser
from hashlib import sha256
from pathlib import Path
from struct import iter_unpack, unpack_from

SEALED_KERNEL = "0f1b551818235c62a92c2c2bd3071dc6a5c98d6b72cf4cbd1c90f8858ea78a0d"
KEYBOARD = frozenset("""
__ZN12IOHIKeyboard10gMetaClassE
__ZN12IOHIKeyboard21dispatchKeyboardEventEjby
__ZN12IOHIKeyboard4initEP12OSDictionary
__ZN12IOHIKeyboard5startEP9IOService
__ZN12IOHIKeyboardC2EPK11OSMetaClass
__ZTV12IOHIKeyboard
__ZN11IOHIDSystem19registerEventSourceEP9IOService
""".split())
POINTING = frozenset("""
__ZN12IOHIPointing10gMetaClassE
__ZN12IOHIPointing28dispatchRelativePointerEventEiijy
__ZN12IOHIPointing5startEP9IOService
__ZN12IOHIPointingC2EPK11OSMetaClass
__ZTV12IOHIPointing
""".split())


def commands(image, off):
    if not 0 <= off <= len(image)-32:
        raise ValueError("Mach-O header outside archive")
    magic, _, _, _, count, total, _, _ = unpack_from("<8I", image, off)
    p, end = off+32, off+32+total
    if magic != 0xfeedfacf or end > len(image):
        raise ValueError("invalid Mach-O header")
    for _ in range(count):
        if p+8 > end:
            raise ValueError("truncated command list")
        c, n = unpack_from("<II", image, p)
        if not 8 <= n <= end-p:
            raise ValueError("invalid load command length")
        yield c, image[p:p+n]
        p += n
    if p != end:
        raise ValueError("trailing load-command bytes")


def select(image, name):
    found = []
    for cmd, raw in commands(image, 0):
        if cmd != 0x80000035:
            continue
        _, off, idx, _ = unpack_from("<2Q2I", raw, 8)
        if not 32 <= idx < len(raw) or b"\0" not in raw[idx:]:
            raise ValueError("invalid fileset member")
        if raw[idx:].split(b"\0", 1)[0] == name:
            found.append(off)
    if len(found) != 1:
        raise ValueError("missing/duplicate standard IOHIDFamily member")
    return found[0]


def definitions(image, off):
    tables = []
    for cmd, raw in commands(image, off):
        if cmd == 2:
            tables.append(unpack_from("<4I",raw,8))
    if len(tables) != 1:
        raise ValueError("expected one named symbol table")
    so,n,st,ss=tables[0]
    if so+16*n > len(image) or st+ss > len(image):
        raise ValueError("Mach-O symbol table outside image")
    chars=image[st:st+ss]
    defs=set()
    for sid, kind, section, _, _ in iter_unpack("<IBBHQ", image[so:so+16*n]):
        if not 0<sid<len(chars) or section==0 or not (kind&1) or kind&0xee!=0xe:
            continue
        name=chars[sid:chars.index(0,sid)]
        defs.add(name.decode("ascii", errors="replace"))
    return defs


def check(image):
    if sha256(image).hexdigest() != SEALED_KERNEL:
        raise ValueError("only the hash-pinned #93 kernel is in scope")
    defs=definitions(image, select(image,b"com.apple.iokit.IOHIDFamily"))
    missing=sorted((KEYBOARD | POINTING) - defs)
    if missing:
        raise ValueError("missing global section definitions: "+", ".join(missing))


if __name__ == "__main__":
    p=ArgumentParser(description=__doc__)
    p.add_argument("kernel",type=Path)
    args=p.parse_args()
    try:
        check(args.kernel.read_bytes())
    except (ValueError,OSError) as e:
        p.exit(1,f"{e}\n")
    print("PASS #93 IOHIDFamily: seven keyboard/system and five pointing link names.")
    print("Named definitions only: not vtable layout, PAC semantics, kext linkage or runtime input.")
