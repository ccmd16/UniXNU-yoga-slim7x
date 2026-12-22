#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the NGPUADD2 append path and compiled kernel importer with local inputs."""
import argparse
import ctypes as c
import hashlib
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile
import zlib

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1] / "package/yoga-wireless"
spec = importlib.util.spec_from_file_location("pack", ROOT / "pack-firmware.py")
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)


def check_kernel(tmp, pins, data, fixture):
    shim = tmp / "libkern/crypto/sha2.h"
    shim.parent.mkdir(parents=True)
    if sys.platform == "darwin":
        shim.write_text("#include <CommonCrypto/CommonDigest.h>\n#define SHA256_CTX CC_SHA256_CTX\n#define SHA256_Init CC_SHA256_Init\n#define SHA256_Update CC_SHA256_Update\n#define SHA256_Final CC_SHA256_Final\n")
        compiler = ["xcrun", "--sdk", "macosx", "clang++", "-dynamiclib"]
        libraries = []
    else:
        shim.write_text("#include <openssl/sha.h>\n")
        compiler = ["clang++", "-shared"]
        libraries = ["-lcrypto"]
    source = (ROOT / "YogaWirelessFirmware.cpp").read_text()
    for name, (size, digest) in pins.items():
        pin = f'{{"{name}", {size}, "{digest}"}}'
        assert source.count(pin) == 1
        if fixture:
            source = source.replace(pin, f'{{"{name}", {len(data[name])}, "{hashlib.sha256(data[name]).hexdigest()}"}}')
    adapter = tmp / "adapter.cpp"
    adapter.write_text(source)
    library = tmp / "adapter.so"
    subprocess.run([*compiler, "-std=c++17", "-O2", "-fPIC", "-Wall", "-Wextra",
                    "-Werror", "-Wno-deprecated-declarations", "-I", str(tmp), str(adapter),
                    "-o", str(library), *libraries], check=True)
    kernel = c.CDLL(str(library))
    take = kernel.yoga_wireless_import
    take.argtypes = [c.c_char_p, c.c_void_p, c.c_size_t]
    take.restype = c.c_bool
    get = kernel.yoga_wireless_blob
    get.argtypes = [c.c_char_p, c.POINTER(c.c_size_t)]
    get.restype = c.c_void_p
    mask = kernel.yoga_wireless_mask
    size = c.c_size_t(123)
    assert not mask() and not get(None, c.byref(size)) and size.value == 0
    assert not take(b"../amss.bin", None, 0) and not take(None, None, 0)
    held = []
    for index, (name, body) in enumerate(data.items()):
        key = name.encode()
        buf = c.create_string_buffer(body)
        held.append(buf)
        assert not take(key, buf, len(body) - 1)
        buf[0] = body[0] ^ 1
        assert not take(key, buf, len(body))
        assert not get(key, c.byref(size)) and size.value == 0
        buf[0] = body[0]
        assert take(key, buf, len(body)) and not take(key, buf, len(body))
        assert get(key, c.byref(size)) == c.addressof(buf) and size.value == len(body)
        assert mask() == (1 << (index+1)) - 1
    assert mask() == 31


def check_addon(tmp, fw, data):
    # Do not use the production serializer to construct the original record.
    path = b"addons/fixture\0"
    body = b"original GPU content" * 80000
    zipped = zlib.compress(body)
    first = (pack.ENTRY.pack(len(path), 0o755, len(body), len(zipped)) +
             path + b"\0" * (-len(path) % 8) + zipped + b"\0" * (-len(zipped) % 8))
    image = pack.HEADER.pack(b"NGPUADD2", 1, 0, 24 + len(first)) + first
    source, output = tmp / "base", tmp / "local"
    source.write_bytes(image)
    report = pack.pack(fw, source, output)
    merged = output.read_bytes()
    assert report["input"] == pack.describe(image) and source.read_bytes() == image
    assert report["output"] == pack.describe(merged) and merged[24:len(image)] == first
    assert pack.HEADER.unpack_from(merged) == (b"NGPUADD2", 6, 0, len(merged))
    at = len(image)
    for name, body in data.items():
        n, mode, size, length = pack.ENTRY.unpack_from(merged, at)
        at += 24
        assert mode == 0o400 and size == len(body)
        assert merged[at:at+n] == b"YogaFW/" + name.encode() + b"\0"
        at += (n + 7) & ~7
        assert zlib.decompress(merged[at:at+length]) == body
        at += (length + 7) & ~7
    assert at == len(merged)
    try:
        pack.pack(fw, source, output)
        raise AssertionError("overwrote an existing output")
    except FileExistsError:
        assert output.read_bytes() == merged
    for invalid in (merged, image[:-1], image.replace(b"addons/", b"../foo/"),
                    image.replace(zipped, b"\0" * len(zipped)), image+b"junk"):
        try:
            pack.validate(invalid)
            raise AssertionError("accepted invalid or duplicate addon")
        except (ValueError, zlib.error):
            pass


def run(real):
    with tempfile.TemporaryDirectory() as work:
        tmp = Path(work)
        pins = pack.FILES
        if real:
            fw = real
            data = {name: (real / name).read_bytes() for name in pins}
        else:
            fw = tmp / "fw"
            fw.mkdir()
            data = {name: bytes([i]) * (17+i) for i, name in enumerate(pins)}
            pack.FILES = {name: (len(body), hashlib.sha256(body).hexdigest()) for name, body in data.items()}
            for name, body in data.items():
                (fw / name).write_bytes(body)
        check_kernel(tmp, pins, data, not real)
        check_addon(tmp, fw, data)
        if not real:
            (fw / "amss.bin").write_bytes(b"!"*17)
            try:
                pack.pack(fw, tmp/"base", tmp/"bad")
                raise AssertionError("accepted a corrupted image")
            except ValueError:
                assert not (tmp/"bad").exists()
        pack.FILES = pins


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--firmware", type=Path, help="optional private directory for a second pass")
    args = parser.parse_args()
    run(None)
    print("Wireless firmware import and NGPUADD2 synthetic records PASS")
    if args.firmware:
        run(args.firmware)
        print("Private WCN7850 firmware PASS")
