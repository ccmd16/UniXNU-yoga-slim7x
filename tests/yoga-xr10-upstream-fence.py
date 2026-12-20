#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise Yoga's copy gate with the actual pinned GopFramebuffer methods."""
import ast
import runpy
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
materialize = runpy.run_path(str(root/"scripts/yoga_display_source.py"))["materialize"]
for retire in (False,True):
    adapted = materialize(actual, retire=retire, provider=False)
    assert "yoga_adreno_retirement" not in adapted
    assert "YogaXr10Transfer.inc" in adapted and "#define YOGA_IOSURFACE_PROVIDER" not in adapted
for bad, enabled in ((actual+"// unknown revision", False), (actual, True)):
    try:
        materialize(bad, retire=False, provider=enabled)
    except ValueError:
        continue
    raise AssertionError("accepted wrong source or profile")
actual = materialize(actual, retire=True, provider=True)
assert actual.startswith("#define YOGA_IOSURFACE_PROVIDER 1")
assert "slotBgra=yoga::producer::trackBgra(fenceFor==request,frameTicket || yoga::dpu::hamoa::cb4Active())" in actual
capture = actual.index('#include "../yoga-display/YogaCapture.inc"')
assert actual.index("IOMemoryMap *source=nullptr;", actual.index("const auto frameTicket=")) < capture
assert capture < actual.index("source=memory->map(kIOMapAnywhere|kIOMapReadOnly|kIOMapCopybackCache);", capture)
assert capture < actual.index("const uint64_t flushStart=", capture)
gate = actual[actual.index("        const bool xr10=nativeXr10(format,planes);"):]
gate = gate[:gate.index("        if(!xr10 && !slotBgra && yogaNeedFirmware(request))")]
harness, = (ast.literal_eval(node.value) for node in script.body
            if isinstance(node, ast.Assign) and isinstance(node.targets[0], ast.Name)
            and node.targets[0].id == "harness")
def exactly(text, old, new):
    assert text.count(old) == 1, old
    return text.replace(old, new)

# Compile the injected timer, wake and detach code directly from the
# native board profile rather than reproducing its transformation here.
start = actual[actual.index("        if(primary && bootMapping && !directOn"):]
start = start[:start.index("        return true;") + len("        return true;")]
detach = actual[actual.index('        if(fenceWakeSource && &native_adreno_register_display_wake)'):]
detach = detach[:detach.index('        if(fenceTimer)')]

# The upstream mock predates the fields that its pinned source now uses.
# Extend only the mock. Keep the tested real methods unchanged except override.
prefix = r'''
#include "YogaXr10Scanout.h"
#define YOGA_IOSURFACE_PROVIDER 1
#include "../yoga-display/YogaProducerEpoch.h"
static bool serviceLive;
extern "C" bool yoga_gpu_live_is_active(){return serviceLive;}
using IOByteCount=uint64_t;
constexpr int kIOMemoryMapperNone=1;
struct SourceKey {
    unsigned pins=0;
    uint64_t getLength()const{return 64*4096;}
    int prepare(){++pins;return 0;}
    int complete(){assert(pins);--pins;return 0;}
    uint64_t getPhysicalSegment(uint64_t off,uint64_t *bytes,int mode){
        assert(pins && mode==kIOMemoryMapperNone);
        *bytes=4096;return 0x400000+off;
    }
};
struct DirectSlot { uint64_t physical, midPhysical, lastPhysical; };
struct NativeAdrenoSurfaceFenceInfo {
    uint32_t global_submitted, global_retired, ring_done[2], detail_state;
    uint32_t surf_target[2], recovery_epoch, flags;
};
[[maybe_unused]] static bool (*surfaceQuery)(uint64_t,uint64_t,uint64_t,NativeAdrenoSurfaceFenceInfo*) = nullptr;
static bool lag, busy;
static uint32_t visible, epoch=3, fault=0;
static bool yoga_adreno_retirement(uint32_t *issued,uint32_t *retired,uint32_t *e,uint32_t *f) {
    if(!queryKnown || busy) return false;
    *issued=querySubmitted;
    *retired=lag?visible:queryRetired;
    *e=epoch; *f=fault;
    return true;
}
extern "C" bool yoga_adreno_capture(const uint64_t *key,uint32_t *s,uint64_t *gen){
    assert(key && key[0]==0x400000 && key[1]==0x420000 && key[2]==0x43f000 && key[3]==0x40000);
    if(!yoga_adreno_retirement(s,s+1,s+2,s+3)) return false;
    *gen=0x100000001ull;
    return true;
}
static unsigned armed, disarmed, target, wake[4];
static void (*callback)(void *);
static void *context;
static auto armWatch = +[](uint32_t r0,uint32_t r1,uint32_t global,bool surface) {
    assert(!surface && !r0 && !r1);
    ++armed; target=global;
};
static auto disarmWatch = +[]() { ++disarmed; };
static auto registerWatch = +[](void (*cb)(void *),void *ctx) { callback=cb; context=ctx; };
static void yoga_gop_wake(unsigned index) { assert(index<4); ++wake[index]; }
#define native_adreno_surface_fence (*surfaceQuery)
#define native_adreno_arm_display_watch (*armWatch)
#define native_adreno_disarm_display_watch (*disarmWatch)
#define native_adreno_register_display_wake (*registerWatch)
#define OSSafeReleaseNULL(s) do { delete s; s=nullptr; } while(false)
using NativeLegacyDisplay=struct Display;
using OSObject=Display;
using IOTimerEventSource=Timer;
static bool allowWake=true;
static void PE_parse_boot_argn(const char*,unsigned *out,unsigned) { *out=allowWake; }
struct IOInterruptEventSource {
    Display *owner;
    using Action=void (*)(Display *,IOInterruptEventSource *,int);
    Action action;
    bool enabled=false, pending=false;
    static IOInterruptEventSource *interruptEventSource(Display *owner,Action action){
        return new IOInterruptEventSource{owner,action};
    }
    void interruptOccurred(void*,void*,int) { assert(enabled); pending=true; }
    void run() { assert(pending && enabled); pending=false; action(owner,this,1); }
    void enable() { enabled=true; }
    void disable() { assert(!callback); enabled=false; }
};
struct IOWorkLoop {
    int status=0;
    int addEventSource(IOInterruptEventSource*) { return status; }
    void removeEventSource(IOInterruptEventSource*) {}
};
struct E1Snapshot {
    uint64_t startUs, surfReadyUs, globalReadyUs;
    uint32_t globalTarget, surfTarget[2], flags, fenceWaitUs;
    bool valid;
};
static uint64_t native_legacy_e1_stats[14], native_legacy_last_display_wait;
struct Phase1Write { Phase1Write(){} ~Phase1Write(){} };
struct Reset { void reset(){} void cancelPendingWork(){} bool hasDeferredRetire(){return false;} };
'''
fields = r'''
    E1Snapshot pendingE1{};
    bool gopSurfaceFence{},gopFenceIrq{},fenceWatchArmed{};
    IOInterruptEventSource *fenceWakeSource{};
    IOWorkLoop loop;
    IOWorkLoop *getWorkLoop(){return &loop;}
    enum { kIOReturnSuccess=0 };
    bool directOn{}, stagedReady{}, primary=true, bootMapping=true;
    const OriginalLegacySwapRequest *stagedRequest{};
    unsigned kicks{};
    void advanceStagedFence(){assert(false);}
    void kickSwapQueue(){assert(!transferred && fenceFor); ++kicks; offerXr10(fenceFor);}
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
    void yogaCancelFlip(){} // No native display grant in this GOP fence fixture.
    unsigned yoga_scanout_generation() { return 5; }
    bool shadowValid{};
    yoga::Xr10ShadowLayout xr10ShadowLayout{};
    unsigned copied{}, unready{}, gpuVote[6]{};
    void yoga_xr10_fence(unsigned mode){ assert(mode<6); ++gpuVote[mode]; }
    enum { kIOReturnNotReady=123 };
    void native_legacy_transfer_observed(int code,const OriginalLegacySwapRequest *,unsigned bytes){
        assert(code==kIOReturnNotReady && !bytes); ++unready;
    }
    bool slotBgra=false;
    SourceKey sourceKey;
    void offerXr10(const OriginalLegacySwapRequest *request){
        auto *memory=&sourceKey;
        const bool xr10=!slotBgra;
#include "yoga-gate.inc"
        assert(generation==5 && !sourceKey.pins);
        ++copied;  // Stands in for mapping and writing the real GOP surface.
    }
'''
harness = exactly(harness, "struct Display {", prefix + "\nstruct Display {")
harness = exactly(harness, "void setTimeoutUS(unsigned us) {delay=us;++polls;}",
                  "bool refused=false; int setTimeoutUS(unsigned us){"
                  "if(refused) return -1;delay=us;++polls;return 0;}")
harness = exactly(harness, '#include "methods.inc"', fields + '\n#include "methods.inc"')
harness = exactly(harness, '    std::puts("PASS:', r'''
    // Exercise Yoga's integrated gate with the pinned upstream retry body.
    Display yoga;
    queryDetail=detail;
    query(false,0,0,1);yoga.offerXr10(&a);
    assert(!yoga.copied && yoga.transferred && yoga.gpuVote[1]==1 && yoga.timer.delay==200 && !yoga.fenceCaptured);
    query(true,190,189);yoga.offerXr10(&a);
    assert(!yoga.copied && yoga.fenceTarget==190 && yoga.gpuVote[1]==1);
    query(true,199,189);yoga.offerXr10(&a);
    assert(!yoga.copied && yoga.fenceTarget==190);
    query(true,200,190);yoga.offerXr10(&a);
    assert(yoga.copied==1 && yoga.gpuVote[2]==1 && !yoga.timer.delay);
    query(false,0,0,1);yoga.offerXr10(&b);
    assert(yoga.copied==1 && yoga.transferred);
    yoga.cancelSwapsAfterTimeout();
    assert(!yoga.timer.delay && !yoga.fenceFor && !yoga.transferred && yoga.copied==1);
    yoga.fenceTimer=nullptr; yoga.offerXr10(&a);
    assert(yoga.unready==1 && yoga.gpuVote[0]==1 && yoga.copied==1);
    queryDetail=nullptr; yoga.offerXr10(&a);
    assert(yoga.unready==2 && yoga.copied==1); // Paired reader requires both interfaces.
    queryDetail=detail;
    Display irq;
    assert(irq.attach() && callback && context==&irq && wake[0]==1);
    query(true,201,200); irq.offerXr10(&a);
    assert(armed==1 && target==201 && irq.timer.delay==1000 && irq.fenceWatchArmed);
    // Recovery wakes and lock contention are not completion.
    callback(context); assert(!irq.kicks);
    query(false,0,0,1); irq.fenceWakeSource->run();
    assert(!irq.copied && irq.timer.delay==200 && !irq.fenceWatchArmed && irq.fenceTarget==201);
    query(true,203,200); irq.fenceTick(false);
    assert(!irq.copied && target==201 && irq.timer.delay==1000);
    // Missed notification, retry from the timer without moving the target.
    irq.fenceTick(false);
    assert(disarmed==1 && armed==3 && target==201 && irq.fenceWatchArmed && !irq.copied);
    query(true,204,201); callback(context); irq.fenceWakeSource->run();
    assert(irq.copied==1 && !irq.timer.delay && !irq.fenceFor && !irq.fenceWatchArmed);
    assert(wake[1]==3 && wake[2]==2 && wake[3]==1);
    // An already queued callback can arrive after cancellation.
    query(true,205,201); irq.offerXr10(&b); callback(context);
    irq.cancelSwapsAfterTimeout();
    const unsigned kicks=irq.kicks;
    irq.fenceWakeSource->run();
    assert(!irq.fenceFor && !irq.timer.delay && irq.kicks==kicks && disarmed==2);
    // A second instance must neither register nor revoke the primary's watch.
    Display other;
    other.primary=false;
    assert(other.attach() && !other.fenceWakeSource);
    other.detach(); assert(callback && context==&irq);
    irq.detach(); assert(!callback && !context && !irq.fenceWakeSource);
    for (int mode=0;mode<2;++mode) {
        Display fallback;
        allowWake=(mode==1);
        fallback.loop.status=mode;
        assert(fallback.attach() && !callback && !fallback.fenceWakeSource);
        fallback.offerXr10(&b);
        assert(fallback.timer.delay==200 && !fallback.copied);
        fallback.detach();
    }
    allowWake=true;
    Display wait;
    // BGRA can be the first rendered swap after a blank or registration.
    assert(!yoga::producer::trackBgra(false,9));
    assert(yoga::producer::trackBgra(true,0));
    serviceLive=true;
    assert(!yoga::producer::trackBgra(false,0));
    wait.slotBgra=yoga::producer::trackBgra(false,9);
    assert(wait.slotBgra && !wait.copied);
    assert(wait.attach() && wait.fenceWakeSource);
    const unsigned before=armed;
    lag=true; busy=true; visible=204;
    query(true,205,205); wait.offerXr10(&a);
    assert(wait.gpuVote[3]==1 && !wait.copied && !wait.fenceCaptured);
    busy=false; wait.fenceTick();
    assert(wait.gpuVote[4]==1 && wait.fenceTarget==205 && !wait.copied);
    assert(wait.timer.delay==200 && armed==before);
    // Newer hardware completions must not move the original target.
    query(true,212,211); wait.fenceTick();
    assert(wait.fenceTarget==205 && !wait.copied && armed==before);
    visible=205; wait.fenceTick();
    assert(wait.copied==1 && !wait.fenceFor);
    for(unsigned i=0;i<2;++i) {
        wait.offerXr10(&b);
        assert(wait.fenceTarget==212 && !wait.yogaInvalid);
        i ? ++epoch : ++fault;
        query(true,212,212); visible=212; wait.fenceTick();
        assert(wait.copied==1 && wait.yogaInvalid && wait.gpuVote[5]==i+1 && !wait.timer.delay);
        wait.cancelSwapsAfterTimeout();
        visible=205;
    }
    query(true,0,0); visible=UINT32_MAX;
    wait.offerXr10(&a);
    assert(wait.copied==1 && wait.fenceCaptured && !wait.fenceTarget);
    visible=0; wait.fenceTick();
    assert(wait.copied==2 && !wait.fenceFor);
    wait.timer.refused=true;
    lag=false;
    query(true,3,1);
    wait.offerXr10(&a);
    assert(!wait.fenceWatchArmed && !wait.timer.delay && !wait.fenceFor && !wait.transferred);
    assert(wait.copied==2 && wait.gpuVote[0]==1);
    callback(context); wait.fenceWakeSource->run();
    assert(!wait.fenceFor && wait.copied==2);
    busy=true;wait.offerXr10(&b);
    assert(wait.gpuVote[0]==2 && !wait.fenceFor && !wait.transferred && wait.copied==2);
    busy=false;wait.timer.refused=false;
    query(true,3,3);
    wait.offerXr10(&a);
    assert(wait.copied==3);
    wait.detach();
    std::puts("PASS: CPU read waits for hardware and software, no IRQ spin, fixed target, reset/fault and rollover");
    std::puts("PASS: GOP watcher, global target, lock contention, timer retry, cancellation and detach");
    std::puts("PASS:''')
gpu_at = actual.index("    uint32_t yogaRecovery=")
cancel_at = actual.index("    bool cancelSwapsAfterTimeout()")
methods = (
    '    bool attach(){\n' + start + '\n    }\n    void detach(){\n' + detach + '\n    }',
    actual[actual.index('    void disarmFenceWatch()'):actual.index('    IOTimerEventSource *fenceTimer=')],
    actual[actual.index('    static void fenceWakeCallback('):actual.index('    bool presentNotDue(')],
    actual[gpu_at:actual.index('#include "../yoga-display/YogaNativeFlip.inc"',gpu_at)],
    actual[actual.index('    void fenceTick('):actual.index('    void flipStagedNow(')],
    actual[cancel_at:actual.index("\n    }\n#endif",cancel_at)] + "\n    }"
)
with tempfile.TemporaryDirectory(prefix="yoga-xr10-upstream-") as d:
    p = Path(d)
    (p/"methods.inc").write_text("\n".join(methods).replace(" override", ""))
    (p/"yoga-gate.inc").write_text(gate.removeprefix("        const bool xr10=nativeXr10(format,planes);\n"))
    (p/"test.cpp").write_text(harness)
    subprocess.run([os.environ.get("CXX","clang++"), "-Wall", "-Wextra", "-Werror",
                    "-std=c++17", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-I", str(root/"package/yoga-usb"), str(p/"test.cpp"),
                    "-o", str(p/"test")], check=True)
    subprocess.run([str(p/"test")], check=True, timeout=20)
