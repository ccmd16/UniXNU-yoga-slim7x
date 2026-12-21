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
pinned = {
    "X1EDpuTiming.h": "16720f68ae025b7060e7c782ac59be77ac1858c1ef3568990c7810a94a466a7a",
    "X1EDpu10Bit.h": "29173d4cfe307163e89bd0bbac26b2871197b6295bb8b59f6c22e9c5fb998607",
}
for name, wanted in pinned.items():
    if hashlib.sha256((donor / name).read_bytes().replace(b"\r\n", b"\n")).hexdigest() != wanted:
        raise SystemExit("Unexpected donor header " + name)
src = HERE / "yoga-dpu-dp3.cpp"
hamoa = HERE / "yoga-dpu-hamoa.cpp"
platform = HERE / "yoga-dpu-platform.cpp"
usb = board / "package/yoga-usb"
base = ["clang++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
        "-I", board / "package/yoga-dpu", "-I", usb]
test = [*base, "-DPORT_TEST", "-pthread", "-I", donor]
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
    for path in (src, hamoa, platform):
        run(*test, path, consumer, "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-o", app)
        scenarios = [(), ("--route-loss",), ("--mode-loss",), ("--stream-loss",)] if path == platform else [()]
        for args in scenarios:
            run(app, *args)
        run(*test, path, consumer, "--target=aarch64-linux-gnu", "-static", "-o", app)
        for args in scenarios:
            run("qemu-aarch64", app, *args)
    # Both halves use the same channel. Exercise template instantiation,
    # PAC and linker coalescing independently of the fake IOService workloop.
    attach = build / "attach.cpp"
    queue = build / "queue.cpp"
    interface = """#include "../yoga-display/YogaPanelSession.h"
using namespace yoga::scanout;
using Device = yoga::dpu::hamoa::Provider;
using Queue = Channel<Device>;
"""
    attach.write_text(interface + """
bool attach(Device &d, const Backing &b) { return Queue::attach(d,b); }
bool disconnect(PanelSession &s, uint64_t generation) { return s.disconnect(generation); }
""")
    queue.write_text(interface + """
Step submit(uint64_t console, const uint32_t *s, uint64_t n, yoga::xr10::Dispatch dispatch,
            bool (*current)()) { return Queue::queue(console,s,n,dispatch,current); }
Step progress() { return Queue::poll(); }
Step reset() { return Queue::restore(); }
""")
    objects = []
    for path in (src, hamoa, consumer, attach, queue):
        obj = build / (path.stem + ".o")
        run(*base, path, "-target", "arm64e-apple-ios27.0", "-ffreestanding", "-fno-exceptions",
            "-fno-rtti", "-nostdinc++", "-mgeneral-regs-only", "-c", "-o", obj)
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
        for name in ("ring", "busy", "registered"):
            if symbols.count("yoga::scanout::Channel<yoga::dpu::hamoa::Provider>::" + name) != 1:
                raise SystemExit("Expected one shared scanout channel member " + name)
        print("PASS standalone arm64e link with one shared DP3 registration and slot channel")
    # -fapple-kext internalizes C++ inline data. Repeat with the production
    # definitions and assert the presenter still reads the external ticket.
    owner = build / "board-owner.cpp"
    owner.write_text(interface + '#include "../yoga-display/YogaDisplayState.inc"\n')
    presenter = build / "presenter.cpp"
    presenter.write_text(interface + """
uint64_t requestTicket() { return Queue::ticket(); }
unsigned requestCounter() { return yoga::scanout::read(Confirmed); }
void countCost(uint64_t begin,uint64_t end) { timing.record(Input::Xr10,begin,end,end); }
unsigned timingBound() { return yoga::dpu::panel::choice; }
void sample(unsigned (*generation)()) { yoga::dpu::dp3::observe(generation); }
""")
    all_objects = []
    for path in (owner, presenter, attach, queue, hamoa):
        obj = build / (path.stem + "-kext.o")
        run(*base, path, "-target", "arm64e-apple-ios27.0", "-ffreestanding", "-fno-exceptions",
            "-fapple-kext", "-DYOGA_DISPLAY_LINK=1", "-fno-rtti", "-nostdinc++",
            "-mgeneral-regs-only", "-c", "-o", obj)
        all_objects.append(obj)
    defined = subprocess.check_output([nm, "-C", "--defined-only", "--extern-only", all_objects[0]], text=True)
    used = subprocess.check_output([nm, "-C", "-u", all_objects[1]], text=True)
    for field in ("yoga::scanout::Channel<yoga::dpu::hamoa::Provider>::registered",
                  "yoga::scanout::counters", "yoga::scanout::timing", "yoga::dpu::panel::choice",
                  "yoga::dpu::dp3::monitor::state"):
        if field not in used or field not in defined:
            raise SystemExit("Lost external reference to " + field + "\n" + used + defined)
    if ld:
        kext_image = build / "kext-link.dylib"
        run(ld, "-arch", "arm64e", "-platform_version", "ios", "27.0", "27.0",
            "-dylib", "-o", kext_image, *all_objects)
        symbols = subprocess.check_output([nm, "-C", kext_image], text=True)
        for name in ("ring", "busy", "registered", "serial", "awaiting"):
            if symbols.count("yoga::scanout::Channel<yoga::dpu::hamoa::Provider>::" + name) != 1:
                raise SystemExit("Kext link did not share " + name)
        print("PASS -fapple-kext external ticket, counters, timing and linked single board owner")
