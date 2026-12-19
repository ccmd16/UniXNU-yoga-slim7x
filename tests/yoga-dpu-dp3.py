#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline only. Pass the pinned sqlsec native-display directory."""
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).parent.resolve()
if len(sys.argv) != 2:
    raise SystemExit("tests/yoga-dpu-dp3.py SQLSEC_NATIVE_DISPLAY")
board = HERE.parent
donor = Path(sys.argv[1]).resolve()
pinned = "16720f68ae025b7060e7c782ac59be77ac1858c1ef3568990c7810a94a466a7a"
if hashlib.sha256((donor / "X1EDpuTiming.h").read_bytes().replace(b"\r\n", b"\n")).hexdigest() != pinned:
    raise SystemExit("Unexpected donor timing source")
src = HERE / "yoga-dpu-dp3.cpp"
base = ["clang++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", src,
        "-I", board / "package/yoga-dpu"]
test = [*base, "-DPORT_TEST", "-I", donor]
nm = shutil.which("llvm-nm") or shutil.which("llvm-nm-18")
if not nm:
    raise SystemExit("llvm-nm required")


def run(*args):
    subprocess.run(args, check=True)


with tempfile.TemporaryDirectory(prefix="yoga-dp3-") as temp:
    build = Path(temp)
    app = build / "fixture"
    run(*test, "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-o", app)
    run(app)
    run(*test, "--target=aarch64-linux-gnu", "-static", "-o", app)
    run("qemu-aarch64", app)
    obj = build / "read-port.o"
    run(*base, "-target", "arm64e-apple-ios26.0", "-ffreestanding", "-fno-exceptions",
        "-fno-rtti", "-nostdinc++", "-c", "-o", obj)
    imports = subprocess.check_output([nm, "-u", obj], text=True).strip()
    if imports:
        raise SystemExit("Unexpected imports: " + imports)
    print("PASS standalone arm64e object, zero extern imports")
    print("PASS checked production YogaPanelClock.h",
          hashlib.sha256((board / "package/yoga-dpu/YogaPanelClock.h").read_bytes()).hexdigest())
