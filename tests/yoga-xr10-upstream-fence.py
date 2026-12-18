#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise Yoga's copy gate with the actual pinned GopFramebuffer methods."""
import ast
import os
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
upstream = Path(sys.argv[1])
revision = "2bb3503f0d6206a14011abe5104448e82700f19d"
upstream_script = "Test/check-fence-wait.py"
def pinned(path):
    # Read immutable Git objects, not whatever is currently in that checkout.
    return subprocess.check_output(
        ["git", "-C", str(upstream), "show", revision + ":" + path], text=True)
actual = pinned("NativeLegacyDisplay.cpp")
script = ast.parse(pinned(upstream_script))
harness, = (ast.literal_eval(node.value) for node in script.body
            if isinstance(node, ast.Assign) and isinstance(node.targets[0], ast.Name)
            and node.targets[0].id == "harness")
def exactly(text, old, new):
    assert text.count(old) == 1, old
    return text.replace(old, new)

# The upstream mock predates the fields that its pinned source now uses.
# Extend only the mock. Keep the tested real methods unchanged except override.
prefix = r'''
#include "YogaXr10Scanout.h"
struct DirectSlot { uint64_t physical, midPhysical, lastPhysical; };
struct NativeAdrenoSurfaceFenceInfo {
    uint32_t global_submitted, global_retired, ring_done[2], detail_state;
    uint32_t surf_target[2], recovery_epoch, flags;
};
[[maybe_unused]] static bool (*surfaceQuery)(uint64_t,uint64_t,uint64_t,NativeAdrenoSurfaceFenceInfo*) = nullptr;
[[maybe_unused]] static void (*armWatch)(uint32_t,uint32_t,uint32_t,bool) = nullptr;
#define native_adreno_surface_fence (*surfaceQuery)
#define native_adreno_arm_display_watch (*armWatch)
struct E1Snapshot {
    uint64_t startUs, surfReadyUs, globalReadyUs;
    uint32_t globalTarget, surfTarget[2], flags, fenceWaitUs;
    bool valid;
};
static uint64_t native_legacy_e1_stats[14], native_legacy_last_display_wait;
struct Phase1Write { Phase1Write(){} ~Phase1Write(){} };
struct Reset { void reset(){} void cancelPendingWork(){} };
'''
fields = r'''
    E1Snapshot pendingE1{};
    bool gopSurfaceFence{},gopFenceIrq{},fenceWatchArmed{};
    void *fenceWakeSource{};
    bool e1HaveSurf{},latchCoarseWake{},timedKickDeferred{};
    uint32_t e1SurfTarget[2]{}, e1SurfEpoch{}, lastFenceWaitUs{};
    uint16_t e1Flags{};
    uint64_t e1StartUs{},e1SurfReadyUs{},e1GlobalReadyUs{};
    const OriginalLegacySwapRequest *latchRequest{}, *takenSwaps[2]{};
    uint64_t vsyncPllAnchor{},measuredPeriod{},lastConfirmedLatchAbs{},pendingSwapTime{};
    uint64_t validatedAt[8]{},validatedAtMach[8]{},traceRequestIds[8]{};
    Timer *latchTimer{};
    bool phase1{};
    int pendingSlot{-1};
    Reset periodEst, scanReturn, snapshotPin;
    void obsInc(unsigned){}
    uint64_t nowUs(){return clockNow/1000;}
    void clearStaged(){}
    void disarmFenceWatch(){fenceWatchArmed=false;}
'''
harness = exactly(harness, "struct Display {", prefix + "\nstruct Display {")
harness = exactly(harness, '#include "methods.inc"', fields + '\n#include "methods.inc"')
harness = exactly(harness, '    std::puts("PASS:', r'''
    // Exercise Yoga's integrated gate with the pinned upstream retry body.
    using Vote=yoga::Xr10FenceDecision;
    queryDetail=detail;
    auto gate=[&]{return yoga::xr10GopFence(true,true,true,[&]{return d.gpuWrote(&a);});};
    query(false,0,0,1);assert(gate()==Vote::Waiting && d.timer.delay==200 && !d.fenceCaptured);
    query(true,190,189);assert(gate()==Vote::Waiting && d.fenceTarget==190);
    query(true,199,189);assert(gate()==Vote::Waiting && d.fenceTarget==190);
    query(true,200,190);assert(gate()==Vote::Ready && !d.timer.delay);
    query(false,0,0,1);assert(gate()==Vote::Waiting);
    d.cancelSwapsAfterTimeout();
    assert(!d.timer.delay && !d.fenceFor && !d.transferred);
    std::puts("PASS:''')
gpu_at = actual.index("    bool gpuWrote(")
cancel_at = actual.index("    bool cancelSwapsAfterTimeout()")
methods = (
    actual[gpu_at:actual.index("    static void fenceFired(",gpu_at)],
    actual[cancel_at:actual.index("\n    }\n#endif",cancel_at)] + "\n    }"
)
with tempfile.TemporaryDirectory(prefix="yoga-xr10-upstream-") as d:
    p = Path(d)
    (p/"methods.inc").write_text("\n".join(methods).replace(" override", ""))
    (p/"test.cpp").write_text(harness)
    subprocess.run([os.environ.get("CXX","clang++"), "-Wall", "-Wextra", "-Werror",
                    "-std=c++17", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-I", str(root/"package/yoga-usb"), str(p/"test.cpp"),
                    "-o", str(p/"test")], check=True)
    subprocess.run([str(p/"test")], check=True, timeout=20)
