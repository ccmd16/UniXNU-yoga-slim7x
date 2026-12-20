#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the production Yoga CDC worker and DWC3 engine on a synthetic bus."""
import argparse
import os
from pathlib import Path
import platform
import subprocess
from tempfile import TemporaryDirectory


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", action="store_true", help="run the AArch64 test with qemu-aarch64")
    parser.add_argument("--sanitize", action="store_true", help="enable host ASan + UBSan")
    args = parser.parse_args()
    arm = platform.machine().lower() in ("arm64", "aarch64")
    if args.qemu and (not arm or args.sanitize):
        parser.error("--qemu requires an AArch64 build host without --sanitize")
    tests = Path(__file__).resolve().parent
    cdc = tests.parent / "package/yoga-cdc"
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        for name in ("IOKit/IOLib.h", "kern/thread.h", "pexpert/pexpert.h"):
            (work / name).parent.mkdir()
            (work / name).touch()
        # Replace direct MMIO and time access only. All endpoint scheduling,
        # polling, DTR and panic logic are taken from the shipped source.
        cpp = (cdc / "YogaUsbConsole.cpp").read_text()
        t = cpp.index("uint64_t ticks()")
        cpp = cpp[:t] + "uint64_t ticks() { return mockTicks; }" + cpp[cpp.index("\n}", t) + 2:]
        hooks = cpp.index('extern "C" uint32_t qdwc3_rd')
        (work / "console.cpp").write_text(cpp[:hooks] + cpp[cpp.index('extern "C" void yoga_cdc_start', hooks):])
        source = cdc / "qcom-dwc3.c"
        if not arm:
            portable = source.read_text().replace('"dmb oshld"', '""')
            source = work / source.name
            source.write_text(portable)
        flags = ["-Wall", "-Wextra", "-Werror", "-I", work, "-I", cdc]
        if args.sanitize:
            flags.extend(("-fsanitize=address,undefined", "-fno-sanitize-recover=all"))
        obj = work / "dwc3.o"
        exe = work / ("test.exe" if os.name == "nt" else "test")
        cc = os.environ.get("CC", "clang" if os.name == "nt" else "cc")
        cxx = os.environ.get("CXX", "clang++" if os.name == "nt" else "c++")
        subprocess.run([cc, "-std=c11", *flags, "-c", source, "-o", obj], check=True)
        subprocess.run([cxx, "-std=c++17", *flags, tests / "yoga-cdc-device.cpp", obj, "-o", exe], check=True)
        subprocess.run([*(["qemu-aarch64"] if args.qemu else []), exe], check=True, timeout=20)


if __name__ == "__main__":
    main()
