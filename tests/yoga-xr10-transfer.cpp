// SPDX-License-Identifier: MIT
// Execute the same transfer body as NativeLegacyDisplay::kickOnce. The fence
// and mapping have already succeeded when the upstream caller gets here.
#include "../yoga-display/YogaXr10Frame.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
using namespace yoga::xr10;
using vm_size_t = size_t;
constexpr int kIOReturnSuccess=0, kIOReturnNotReady=-1, kIOReturnBadArgument=-2;
constexpr int noReport=1, timerError=-17;
alignas(4096) uint32_t plane[pixels], panel[pixels];
bool tear;
bool yoga_copy_stripes(uintptr_t p,uint64_t n,void (*fn)(void *,unsigned),void *ctx) {
    assert(p==uintptr_t(plane) && n==planeBytes);
    for(unsigned i=stripes;i;--i) fn(ctx,i-1);
    if(tear) plane[40*width+368]^=4; // mutate a checkpoint after capture
    return true;
}
struct Mapping {
    uint64_t bytes=planeBytes;
    uintptr_t getVirtualAddress() const { return uintptr_t(panel); }
    uint64_t getLength() const { return bytes; }
};
struct Timer {
    int status=0;
    unsigned calls=0;
    int setTimeoutUS(unsigned delay) { assert(delay==16000); ++calls; return status; }
};

struct Display {
    unsigned width=yoga::xr10::width, height=yoga::xr10::height;
    struct { unsigned v_rowBytes=pitch; } video;
    Mapping map, *bootMapping=&map;
    Timer timer, *fenceTimer=&timer;
    int first=1, next=2;
    const int *request=&first, *head=request, *fenceFor=nullptr;
    bool primary=true, logicalPM=true, validated=true, directOn=false, gpuBypass=false;
    bool transferred=false, fenceCaptured=true, fenceSlow=true, traceGpuComplete=true;
    unsigned fenceSince=1, lastFenceWaitUs=7, epoch=1, shadowGeneration=0;
    yoga::Xr10ShadowLayout xr10ShadowLayout{};
    bool shadowValid=false, xr10RawEnabled=true, failAllocation=false;
    void *shadow=nullptr;
    uint64_t shadowBytes=0, written=0;
    unsigned attempts=0, releases=0, unstable=0, retired=0, allocations=0, frees=0;
    bool rawCopy=false, switchPower=false, replaceHead=false;
    int result=noReport;

    ~Display() {
        if(shadow) IOFreeAligned(shadow,shadowBytes);
        assert(allocations==frees);
    }
    void *IOMallocAligned(size_t n,size_t align) {
        if(failAllocation) return nullptr;
        void *p=nullptr;
        assert(!posix_memalign(&p,align,n));
        ++allocations;
        return p;
    }
    void IOFreeAligned(void *p,size_t n) {
        assert(p==shadow && n==shadowBytes);
        ++frees;
        std::free(p);
    }
    void OSSafeReleaseNULL(uint32_t *&source) {
        assert(source==plane);
        source=nullptr;
        ++releases;
    }
    void PE_parse_boot_argn(const char *name,unsigned *out,size_t n) {
        assert(!std::strcmp(name,"fb-xr10-diff") && n==sizeof(*out));
        *out=1;
    }
    bool native_legacy_prepare_scanout() const { return false; }
    unsigned yoga_scanout_generation() {
        // Make a PM transition visible at the first generation check after
        // stores. No concurrent non-atomic access to the simulated aperture.
        if(switchPower && panel[0]) { ++epoch; switchPower=false; }
        return epoch;
    }
    const int *pendingSwapRequest() const { return head; }
    bool isValidated(const int *r) const { return validated && r==request; }
    void yoga_xr10_unstable() { ++unstable; }
    uint64_t yogaXrTicks() const { return 8; }
    uint64_t mach_absolute_time() const { return 77; }
    unsigned sinceValidated(const int *r) const { assert(r==request); return 41; }
    void yoga_xr10_copy_observed(uint64_t,uint64_t bytes,uint64_t m,uint64_t f,uint64_t spare,bool raw) {
        assert(m==2 && f==3 && !spare);
        written=bytes;
        rawCopy=raw;
    }
    void yoga_xr10_presented(unsigned wait,uint64_t elapsed,int,const uint32_t *) {
        assert(wait==7 && elapsed==41 && releases+1==attempts);
        if(replaceHead) head=&next; // after the barrier, before retirement
    }
    void countFormat(unsigned f) const { assert(f==9); }
    void obsPath(unsigned p) const { assert(p==5); }
    void native_legacy_transfer_observed(int status,const int *r,uint64_t bytes) {
        assert(r==request && result==noReport && bytes==(status ? 0 : planeBytes));
        assert(releases==attempts);
        result=status;
    }
    void finishTransfer(const int *r,bool force,uint64_t when) {
        assert(r==head && validated && transferred && !force && when==77 && result==0);
        ++retired;
        transferred=false;
    }
    void transfer() {
        auto *source=plane;
        const auto baseVA=uintptr_t(plane);
        const unsigned generation=epoch;
        constexpr uint64_t length=planeBytes, mappedBytes=length, flushBytes=length, skip=0;
        constexpr uint64_t sourceStride=pitch, mapStart=0, mapEnd=2, flushStart=2, flushEnd=5;
#if !defined(__aarch64__)
        // Only non-Arm hosts omit the instruction. AArch64 and QEMU execute it.
#define __asm__ if constexpr(false) __asm__
#endif
#include "../yoga-display/YogaXr10Transfer.inc"
#if !defined(__aarch64__)
#undef __asm__
#endif
    }
    void run(int expected) {
        const auto priorRetired=retired, alarms=timer.calls;
        ++attempts;
        result=noReport;
        written=UINT64_MAX;
        transfer();
        assert(releases==attempts && result==expected);
        assert(retired==priorRetired+(expected==0));
        const bool waiting=expected==noReport;
        assert(transferred==waiting && fenceFor==(waiting ? request : nullptr));
        if(waiting) assert(timer.calls==alarms+1 && !fenceCaptured && !fenceSlow && !fenceSince);
        if(expected!=0) assert(!shadowValid);
    }
    void retry() {
        assert(transferred && fenceFor==request);
        transferred=false; // fenceTick, followed by successful gpuWrote
        fenceFor=nullptr;
        run(0);
        assert(written==planeBytes && shadowValid);
    }
};
}

int main() {
    Display d;
    d.run(0);
    assert(d.rawCopy && d.written==planeBytes && panel[pixels-1]==0xff000000u);
    d.run(0);
    assert(!d.written);
    plane[0]=4;
    tear=true;
    d.run(noReport);
    assert(panel[0]==0xff000000u && d.unstable==1 && d.written==UINT64_MAX);
    tear=false;
    d.retry();
    assert(panel[0]==0xff000001u);

    panel[0]=0;
    plane[0]=8;
    d.switchPower=true;
    d.run(noReport);
    assert(!d.switchPower && panel[0]==0xff000002u && d.written==UINT64_MAX);
    panel[pixels-1]=0; // firmware redrew the panel during the transition
    d.retry();
    assert(panel[pixels-1]==0xff000000u);
    d.replaceHead=true;
    d.run(kIOReturnNotReady);
    assert(d.head!=d.request && d.timer.calls==2 && d.written==0);
    d.replaceHead=false;
    d.head=d.request;
    d.validated=false;
    d.run(kIOReturnNotReady);
    assert(d.written==UINT64_MAX && d.timer.calls==2);
    d.validated=true;
    tear=true;
    d.timer.status=timerError;
    d.run(timerError);
    d.fenceTimer=nullptr;
    d.run(kIOReturnNotReady);
    assert(d.timer.calls==3);
    tear=false;
    --d.map.bytes;
    d.run(kIOReturnBadArgument);
    ++d.map.bytes;
    d.run(0);
    assert(d.written==planeBytes);

    Display fallback;
    fallback.gpuBypass=true;
    fallback.run(kIOReturnNotReady);
    assert(!fallback.allocations && !fallback.timer.calls);
    fallback.gpuBypass=false;
    fallback.failAllocation=true;
    fallback.run(0);
    assert(!fallback.rawCopy && !fallback.shadow && fallback.written==planeBytes);
    fallback.failAllocation=false;
    fallback.xr10RawEnabled=false;
    fallback.run(0);
    assert(!fallback.rawCopy && fallback.shadowBytes==planeBytes);
    panel[0]=0;
    plane[0]=12;
    fallback.switchPower=true;
    fallback.run(noReport);
    assert(!fallback.switchPower && panel[0]==0xff000003u);
    fallback.retry();
    fallback.xr10RawEnabled=true;
    fallback.run(0);
    assert(fallback.rawCopy && fallback.frees==1 && fallback.shadowBytes==workspace &&
           fallback.written==planeBytes);
    std::puts("PASS XR10 transfer, source release, PM, cancellation, head change, timer failure and full redraw");
}
