#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Append verified external WCN7850 inputs to a private copy of an NGPUADD2 addon."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import zlib

# endlessm/linux-firmware 15fadb6da305801f74233d07602d174e58c4a611
# ath12k/WCN7850/hw2.0 and qca. SHA-256 also enforced in YogaWirelessFirmware.cpp.
FILES = {
    "amss.bin": (6090816, "43aadfd3df887f27de74020273aee484bac6a31dd53068f91baf2a9b094d6a68"),
    "board-2.bin": (2253964, "1abee7132dbccb523cca44a8de4e8968aa7bf5a5fcc032c338f687f94ea5bf4e"),
    "m3.bin": (299660, "0e72f44df7defc269fe92dcea25d4d409046c04b77d41c510c52879b3dfc1055"),
    "hmtbtfw20.tlv": (270120, "f1c00f4640a5c4e5dc36a2574d3d1d0afcfd1ab58a84f217dce4b1bb73cba981"),
    "hmtnv20.b112": (9556, "f8d027c5f0ea54456d23b903c55e1a87b06df97ff26b83e3fd02ac6b265b5264"),
}
HEADER = struct.Struct("<8sIIQ")
ENTRY = struct.Struct("<IIQQ")
PREFIX = "YogaFW/"
LIMIT = 0x7fffffff


def padded(size):
    return (size + 7) & ~7


def validate(data):
    if len(data) < HEADER.size:
        raise ValueError("short NGPUADD2 header")
    magic, count, reserved, total = HEADER.unpack_from(data)
    if magic != b"NGPUADD2" or reserved or not 0 < count <= 4096 - len(FILES) or total != len(data):
        raise ValueError("invalid NGPUADD2 header or record count")
    pos = HEADER.size
    for _ in range(count):
        if pos + ENTRY.size > total:
            raise ValueError("short record header")
        n, mode, size, packed = ENTRY.unpack_from(data, pos)
        pos += ENTRY.size
        if (not 2 <= n <= 160 or mode & ~0o777 or size > LIMIT or not 0 < packed <= LIMIT
                or pos + padded(n) + padded(packed) > total):
            raise ValueError("invalid record bounds")
        raw_name = data[pos:pos+n]
        name = raw_name[:-1].decode("utf-8")
        if (raw_name[-1] or "\0" in name or name.startswith("/") or ".." in name or
                "\\" in name or name.split("/", 1)[0].casefold() == "yogafw"):
            raise ValueError("unsafe or already populated addon record")
        pos += padded(n)
        # Bound decompression even on a corrupted size field.
        stream = zlib.decompressobj()
        pending = memoryview(data)[pos:pos+packed]
        expanded = 0
        while pending:
            expanded += len(stream.decompress(pending, min(1 << 20, size + 1 - expanded)))
            if expanded > size or stream.unused_data:
                raise ValueError("excess compressed or expanded data")
            pending = stream.unconsumed_tail
        if expanded != size or not stream.eof:
            raise ValueError("invalid zlib stream")
        pos += padded(packed)
    if pos != total:
        raise ValueError("trailing addon data")
    return count


def record(name, body):
    path = (PREFIX + name).encode("ascii") + b"\0"
    packed = zlib.compress(body, 9)
    return (ENTRY.pack(len(path), 0o400, len(body), len(packed)) +
            path.ljust(padded(len(path)), b"\0") + packed.ljust(padded(len(packed)), b"\0"))


def describe(data):
    return {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}


def pack(firmware, source, output):
    if Path(__file__).resolve().parents[2] in output.resolve().parents:
        raise ValueError("private addon must be outside the device repository")
    original = source.read_bytes()
    count = validate(original)
    merged = bytearray(original)
    for name, (size, digest) in FILES.items():
        path = firmware / name
        if path.is_symlink() or not path.is_file() or path.stat().st_size != size:
            raise ValueError(f"missing or wrong length: {name}")
        body = path.read_bytes()
        if len(body) != size or hashlib.sha256(body).hexdigest() != digest:
            raise ValueError(f"SHA-256 mismatch: {name}")
        merged += record(name, body)
    HEADER.pack_into(merged, 0, b"NGPUADD2", count + len(FILES), 0, len(merged))
    with output.open("xb") as stream:
        if stream.write(merged) != len(merged):
            raise OSError("short addon write")
    if output.read_bytes() != merged:
        raise OSError("addon readback mismatch")
    return {"input": describe(original), "output": describe(merged), "added": list(FILES)}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("firmware", "input", "output"):
        parser.add_argument("--" + key, type=Path, required=True)
    args = parser.parse_args()
    print(json.dumps(pack(args.firmware, args.input, args.output), sort_keys=True))
