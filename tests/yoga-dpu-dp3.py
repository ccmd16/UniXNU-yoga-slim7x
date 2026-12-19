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
usb = board / "package/yoga-usb"
base = ["clang++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
        "-I", board / "package/yoga-dpu", "-I", usb]
test = [*base, src, "-DPORT_TEST", "-pthread", "-I", donor]
nm = shutil.which("llvm-nm") or shutil.which("llvm-nm-18")
if not nm:
    raise SystemExit("llvm-nm required")


def run(*args):
    subprocess.run(args, check=True, timeout=90)


def consumer_source():
    # Compile the real presenter call and DisplaySample field assignments in a
    # second translation unit. The host only supplies the generation getter.
    driver = (usb / "YogaDisplay.cpp").read_text()
    if '#include "../yoga-dpu/YogaDp3Monitor.h"' not in driver:
        raise SystemExit("Missing DP3 monitor in production display")
    start = driver.index("void yoga_xr10_presented(")
    end = driver.index("\n}", start)
    call = driver[driver.index("yoga::dpu::dp3::observe(", start, end):end].split(";")[0] + ";"
    start = driver.index("void yoga_display_sample(")
    end = driver.index("\n}", start)
    fields = driver[driver.index("const auto dp3=", start, end):
                    driver.index("out->dp3[4]=dp3.gaps;", start, end) + len("out->dp3[4]=dp3.gaps;")]
    return '''#include "YogaDp3Monitor.h"
#include "YogaXr10Scanout.h"
using namespace yoga::dpu::dp3;
Snapshot present(unsigned (*yoga_scanout_generation)()) {
    ''' + call + '''
    yoga::DisplaySample sample;
    auto *out = &sample;
    out->generations = yoga_scanout_generation();
    ''' + fields + '''
    return {out->dp3[0], out->dp3[1], out->dp3[2], out->dp3[3], out->dp3[4]};
}
'''


with tempfile.TemporaryDirectory(prefix="yoga-dp3-") as temp:
    build = Path(temp)
    app = build / "fixture"
    consumer = build / "display.cpp"
    consumer.write_text(consumer_source())
    run(*test, consumer, "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-o", app)
    run(app)
    run(*test, consumer, "--target=aarch64-linux-gnu", "-static", "-o", app)
    run("qemu-aarch64", app)
    objects = []
    for path in (src, consumer):
        obj = build / (path.stem + ".o")
        run(*base, path, "-target", "arm64e-apple-ios27.0", "-ffreestanding", "-fno-exceptions",
            "-fno-rtti", "-nostdinc++", "-c", "-o", obj)
        imports = subprocess.check_output([nm, "-u", obj], text=True).strip()
        if imports:
            raise SystemExit("Unexpected imports: " + imports)
        symbols = subprocess.check_output([nm, obj], text=True)
        if "__GLOBAL__sub_I" in symbols:
            raise SystemExit("Unexpected dynamic initialization")
        objects.append(obj)
    print("PASS freestanding arm64e owner and production consumer, zero imports or dynamic initialization")
    ld = shutil.which("ld64.lld") or shutil.which("ld64.lld-18")
    if ld:
        image = build / "timing.dylib"
        run(ld, "-arch", "arm64e", "-platform_version", "ios", "27.0", "27.0",
            "-dylib", "-o", image, *objects)
        symbols = subprocess.check_output([nm, "-C", image], text=True)
        for name in ("state", "service", "displayId", "history"):
            if symbols.count("yoga::dpu::dp3::monitor::" + name) != 1:
                raise SystemExit("Expected shared " + name + " in arm64e link\n" + symbols)
        print("PASS standalone arm64e link with a single shared DP3 registration")
