#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Stage the two pinned WCN7850 inputs locally. No firmware belongs in Git or CI."""
import argparse
import hashlib
from pathlib import Path
from urllib.request import urlopen

COMMIT = "15fadb6da305801f74233d07602d174e58c4a611"
BASE = f"https://raw.githubusercontent.com/endlessm/linux-firmware/{COMMIT}/qca/"
FILES = {
    "hmtbtfw20.tlv": (270120, "f1c00f4640a5c4e5dc36a2574d3d1d0afcfd1ab58a84f217dce4b1bb73cba981"),
    "hmtnv20.b112": (9556, "f8d027c5f0ea54456d23b903c55e1a87b06df97ff26b83e3fd02ac6b265b5264"),
}


def fetch(out):
    out = out.resolve()
    if Path(__file__).resolve().parents[2] in (out, *out.parents):
        raise ValueError("choose a staging directory outside the device repository")
    out.mkdir(parents=True, exist_ok=True)
    for name, (size, digest) in FILES.items():
        path = out / name
        if path.is_symlink():
            raise ValueError(f"{name}: refuse symlink")
        existing = path.exists()
        if existing:
            data = path.read_bytes()
        else:
            with urlopen(BASE + name, timeout=60) as stream:
                data = stream.read(size + 1)
        if len(data) != size or hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"{name}: wrong length or SHA-256")
        if not existing:
            with path.open("xb") as stream:
                stream.write(data)
        print(name, size, digest)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    fetch(parser.parse_args().directory)
