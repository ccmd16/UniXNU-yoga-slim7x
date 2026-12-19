#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile the pinned Ath12kWifi PCI glue unmodified with a memory-only board."""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / "package/yoga-wifi"
# Match both files; require a fresh review before accepting a changed interface.
PINS = {
    ("6ad818f4ef42428d8d2dd344bf7075864a9204ed4478b8e434e514900732e0dc",
     "db549a0909d25e102e9ccc8025504f61900271cd290e1db2f23a704447669c94"):
        ("61c3fac122ccfdc54c4adc70eae93c545918928c", 0x00),
    ("6ac86e8b19c119b28bc3e6ae56f18947f18bdb30b0956984404f0afecf695cd1",
     "a50f9148788fcf34f369813b89bcfe3ebb40e30193d274c26a14a259f2e9c5df"):
        ("a1f973758545c7d0adbe77067f2f0686d258fcef", 0x20),
    ("5b4e5642341c43328e744bebaebaf5485852d89bc1fc7bd5ffb92cb4917fb217",
     "a50f9148788fcf34f369813b89bcfe3ebb40e30193d274c26a14a259f2e9c5df"):
        ("b5c542ab11c9341020e7ce4a008fe51d8c6d308c", 0x20)
}


def run(path):
    inputs = {name: (path / name).read_bytes().replace(b"\r\n", b"\n")
              for name in ("include/nw_abi.h", "src/nw_pci.c")}
    hashes = tuple(hashlib.sha256(b).hexdigest() for b in inputs.values())
    if hashes not in PINS:
        raise SystemExit(f"unknown Ath12kWifi ABI/source pair: {hashes}")
    ref, high = PINS[hashes]
    print(f"Ath12kWifi PCI source pair matches {ref}", flush=True)
    cc = os.environ.get("CC", "clang")
    opts = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(BOARD)]
    with tempfile.TemporaryDirectory(prefix="yoga-wifi-") as folder:
        work = Path(folder)
        for name, contents in inputs.items():
            (work / Path(name).name).write_bytes(contents)
        # The fixture supplies only the kernel types this translation unit uses.
        for name in ("lx_pci.h", "lx_plat.h", "nw_board.h"):
            (work / name).write_text("")
        exe = work / ("test.exe" if os.name == "nt" else "test")
        sanitizers = [] if os.name == "nt" else [
            "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        subprocess.run([cc, *opts, *sanitizers, f"-DEXPECT_MRRS_BYTE={high}",
                        "-I", folder, str(BOARD / "YogaWifiPci.c"),
                        str(ROOT / "tests/yoga-wifi-pci.c"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit("usage: yoga-wifi-pci.py <Ath12kWifi source directory> [...]")
    for source in sys.argv[1:]:
        run(Path(source))
