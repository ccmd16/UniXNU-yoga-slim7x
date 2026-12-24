#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the live route probe on real PM4 batches with a private mode file."""
import os
from pathlib import Path
import runpy
import shlex
import shutil
import subprocess
import sys
import tempfile

repo = Path(__file__).resolve().parents[1]
builder = runpy.run_path(str(repo / "tools/build-yoga-gpu-addon-ci.py"))
probe = runpy.run_path(str(repo / "scripts/yoga_route_probe.py"))
source = Path(sys.argv[1]).resolve()
objc = Path("objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm")
pm = Path("cpp/pm4-a740")

with tempfile.TemporaryDirectory() as tmp:
    d = Path(tmp)
    for path in (pm, "schema/include", "cpp/air-to-nir/include"):
        shutil.copytree(source / path, d / path)
    for path in (objc, "cpp/air-to-nir/src/air_to_nir_cabi.cpp", "schema/resource_contract.schema",
                 "schema/rust/src/resource.rs", "rust/native-metal-v2-ffi/src/lib.rs"):
        (d / path).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source / path, d / path)
    builder["patch_x185_chip"](d)
    probe["patch"](d)
    emitter = d / pm / "src/emitter.cpp"
    before = emitter.read_text(), (d / objc).read_text()
    builder["patch_x185_chip"](d)
    probe["patch"](d)
    assert before == (emitter.read_text(), (d / objc).read_text())
    cpp, mm = before
    assert "if (_yogaRouteTimer)" in mm and "dispatch_source_cancel(_yogaRouteTimer)" in mm
    assert "yoga_plugin_progress, yoga_poll_ws_route);" in mm and mm.count(probe["TIMER"]) == 1
    assert mm.index("_ioSurfaceMaintQueue = dispatch_queue_create") < mm.index(probe["TIMER"])
    prefs = d / "YogaGlass.h"
    hdr = prefs.read_text()
    assert hdr.count('"/Library/Preferences/org.unixnu.yoga.ws-route"') == 1
    assert hdr.count("O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC") == 1
    assert cpp.index("st = writer.finish(out);") < cpp.index("yoga_route::emitted.fetch_or")
    # Keep the installed path and any real GPU out of this host test.
    hdr = hdr.replace('"/Library/Preferences/org.unixnu.yoga.ws-route"', '"mode"')
    hdr = hdr.replace("info.st_uid != 0", "info.st_uid != probeOwner")
    prefs.write_text(hdr.replace("std::time(nullptr)", "probeClock"))
    cpp = cpp.replace("std::time(nullptr)", "probeClock")
    emitter.write_text("extern unsigned probeOwner;\nextern long probeClock;\n" + cpp)

    # Compile the timer as arm64e ObjC++/ARC without needing an Apple SDK.
    (d / "probe.mm").write_text(r'''
#define TARGET_OS_OSX 1
#define NM_ADRENO_X185_CHIP_ID 0x43050c01u
#define DISPATCH_SOURCE_TYPE_TIMER 0
#define DISPATCH_TIME_NOW 0
#define NSEC_PER_SEC 1000000000ULL
extern const char *getprogname();
extern int strcmp(const char *, const char *);
extern void *dispatch_source_create(unsigned,unsigned,unsigned,void *);
extern void dispatch_source_set_timer(void *, unsigned long long, unsigned long long, unsigned long long);
extern void dispatch_source_set_event_handler(void *, void (^)(void));
extern void dispatch_resume(void *);
extern void yoga_ws_once(unsigned,unsigned);
extern void yoga_plugin_progress(unsigned,unsigned);
namespace yoga_glass { unsigned pollWindow(unsigned, void(*)(unsigned,unsigned), unsigned(*)()); }
extern "C" unsigned yoga_poll_ws_route(void);
__attribute__((objc_root_class))
@interface NMV2DeviceState {
    struct { unsigned chip_id; } _devInfo;
    void *_ioSurfaceMaintQueue, *_yogaRouteTimer;
    unsigned _acceleratorPort;
}
@end
@implementation NMV2DeviceState
- (void)start {
''' + probe["TIMER"] + "}\n@end\n")
    subprocess.run(["clang++", "-std=c++20", "-target", "arm64e-apple-macos27.0", "-fobjc-arc",
                    "-fblocks", "-ffreestanding", "-Wall", "-Wextra", "-Werror", "-fsyntax-only",
                    "probe.mm"], cwd=d, check=True)
    test = (d / pm / "tests/pm4_a740_test.cpp").read_text()
    start = test.index("NmResourceDescriptor make_res(")
    (d / "batch.inc").write_text(test[start:test.index("void test_standalone_scanout()", start)])
    cxx = [*shlex.split(os.environ.get("CXX", "clang++")), "-std=c++20", "-O1", "-Wall",
           "-Wextra", "-Werror", "-Wno-missing-field-initializers", "-Ischema/include",
           "-Icpp/pm4-a740/include", "-Icpp/pm4-a740/third_party/mesa-registers/generated"]
    if os.environ.get("SANITIZE"):
        cxx.extend(["-fsanitize=address,undefined", "-fno-sanitize-recover=all"])
    subprocess.run([*cxx, "-DNDEBUG", "-c", *[pm / f for f in builder["PM4_SOURCES"]]], cwd=d, check=True)
    subprocess.run([*cxx, "-I.", *d.glob("*.o"), Path(__file__).with_suffix(".cpp").resolve(),
                    "-pthread", "-o", "probe"], cwd=d, check=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("NATIVE_METAL_", "NM_"))}
    subprocess.run([*shlex.split(os.environ.get("YOGA_QEMU", "")), "./probe"],
                   env=env, cwd=d, check=True, timeout=40)

    # Link to the same staged PM4 objects. Exercise startup and timer code in
    # distinct translation units, as in the real bundle, without a device.
    (d / "armed.cpp").write_text(r"""
#include <cassert>
#include <cstdio>
#include <thread>
#include <vector>
#include <unistd.h>
unsigned probeOwner = getuid();
long probeClock = 1000;
#include "YogaGlass.h"
extern "C" unsigned yoga_poll_ws_route(void);
static std::vector<unsigned> events;
static void record(unsigned port, unsigned step) {
    assert(port == 42);
    events.push_back(step);
}
static void expect(std::initializer_list<unsigned> steps) {
    assert(events == std::vector<unsigned>(steps));
    events.clear();
}
static void install(const char *code, long nanos = 1) {
    auto *f = fopen("next", "w");
    assert(f && fputs(code, f) >= 0 && fclose(f) == 0);
    const timespec times[] = {{1000,nanos},{1000,nanos}};
    assert(!utimensat(AT_FDCWD, "next", times, 0));
    assert(!rename("next", "mode"));
}
static unsigned tick() {
    return yoga_glass::pollWindow(42, record, yoga_poll_ws_route);
}
int main(int argc, char **) {
    using namespace yoga_glass;
    // Each invocation represents a new WS. Only the fresh one consumes it.
    if (argc > 1) install("wbcm");
    probeClock = argc == 2 ? 1299 : 1300;
    start("WindowServer", 42, record);
    const unsigned profileAtStart = argc == 2 ? Window | Launch : 0u;
    assert(app() == profileAtStart);
    if (argc == 2) expect({0x68,0x56,0x58,0x59,0x5a});
    else expect({0x68});
    assert(!tick() && !tick());
    expect({});
    if (argc == 2) {
        install("wbcm"); // same mode and timestamp, different inode
        assert(!tick() && !tick());
        expect({0x67});
        start("WindowServer", 42, record);
        assert(!tick());
        expect({});
        ++probeClock;
        assert(!tick() && !tick());
        expect({0x60});
    }
    probeClock = 1000;
    unsigned code = 0x61;
    for (const char *mode : {"wb","we","wf","wc","wbc","wm","wbcm"}) {
        install(mode, code);
        std::thread a([] { assert(!tick()); });
        std::thread b([] { assert(!tick()); });
        a.join(); b.join();
        expect({code++});
        assert(!tick() && !active(Live) && app() == profileAtStart);
        expect({});
    }
    assert(!unlink("mode") && !tick() && !tick());
    expect({0x60});
    install("wb");
    assert(!tick());
    install("b");
    assert(!tick());
    expect({0x61,0x60});
    install("wf");
    assert(!tick());
    install("sysmem");
    assert(tick() == Sysmem);
    expect({0x63,0x60});
    probeClock += 30;
    assert(!tick() && app() == profileAtStart);
    expect({});
}
""")
    subprocess.run([*cxx, "-I.", *d.glob("*.o"), "armed.cpp", "-pthread", "-o", "armed"],
                   cwd=d, check=True)
    for i in range(3):
        work = d / f"startup-{i}"
        work.mkdir()
        subprocess.run([*shlex.split(os.environ.get("YOGA_QEMU", "")), d/"armed", *(["arg"]*i)],
                       env=env, cwd=work, check=True, timeout=20)
    print("PASS WS pending 1..7, fresh/stale/missing startup, one reset, atomic rewrite, 300s expiry and clear")
