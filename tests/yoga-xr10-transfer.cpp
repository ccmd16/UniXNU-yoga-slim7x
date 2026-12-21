// SPDX-License-Identifier: MIT
// Execute the same transfer body as NativeLegacyDisplay::kickOnce. The fence
// has completed. The CB4 entry runs before any CPU mapping.
#include "../yoga-display/YogaXr10Frame.h"
#if !defined(YOGA_TEST_UNPAIRED)
#define YOGA_IOSURFACE_PROVIDER 1
#endif
#include "../yoga-display/YogaProducerEpoch.h"
#if __has_include("NativeLegacyRequest.h")
#include "NativeLegacyRequest.h"
#endif
#include <cassert>
#include <cstdio>
#include <cstdlib>
#if defined(_WIN32)
#include <malloc.h>
#endif
#include <cstring>

static unsigned queries,changeAt,unknownAt,resetAt;
static void (*afterCapture)();
extern "C" bool yoga_adreno_capture(const uint64_t *key,uint32_t *s,uint64_t *gen) {
    assert(key && key[0]==0x300000 && (key[3]==16384 || key[3]==yoga::xr10::planeBytes));
    assert(key[1]==key[0]+((key[3]/2)&~4095ull) && key[2]==key[0]+key[3]-4096);
    ++queries;
    if(queries==2 && afterCapture) afterCapture();
    if(queries==unknownAt) return false;
    s[0]=s[1]=42; s[2]=(queries==resetAt)?5:4; s[3]=2;
    *gen=(queries==changeAt)?0x100000003ull:0x100000002ull;
    return true;
}

#if defined(YOGA_IOSURFACE_PROVIDER)
#include "../yoga-dpu/YogaHamoaMdss.h"
namespace yoga::dpu::hamoa {
static Direct outcome;
static unsigned submissions=0,restores=0;
static bool cb4Active() {return true;}
static bool cb4Firmware() {++restores;return true;}
static Direct cb4Present(void *mem,void *surface,uint64_t skip,bool wide,
                         void *ctx,bool (*current)(void *),uint64_t &serial) {
    assert(mem && surface && !skip && wide);
    ++submissions;
    serial=42;
    return current(ctx)?outcome:Direct::Retry;
}
}
#endif

namespace {
using namespace yoga::xr10;
using vm_size_t = size_t;
constexpr int kIOReturnSuccess=0, kIOReturnNotReady=-1, kIOReturnBadArgument=-2, kIOReturnNoMemory=-3;
constexpr int noReport=1, timerError=-17;
alignas(4096) uint32_t plane[pixels+2*height], panel[pixels+4*height];
bool tear, repaintTop;
using IOByteCount=uint64_t;
constexpr auto kIOMemoryMapperNone=2;
struct PanelQueue {static unsigned ticket(){return 0;}};
struct Backing {
    unsigned pins=0, calls=0;
    int failed=0;
    uint64_t base=0x300000, size=16384;
    uint64_t getLength()const{return size;}
    int prepare(){++calls;if(failed==1)return 1;assert(!pins);++pins;return 0;}
    int complete(){assert(pins==1);--pins;return failed==3;}
    uint64_t getPhysicalSegment(uint64_t off,uint64_t *len,int opts) {
        assert(pins==1 && off<size && opts==kIOMemoryMapperNone);
        *len=failed==2?128:4096;
        return base+off;
    }
};
bool yoga_copy_stripes(uintptr_t p,uint64_t n,void (*fn)(void *,unsigned),void *ctx) {
    assert(p==uintptr_t(plane) && n==planeBytes);
    for(unsigned i=stripes;i;--i) fn(ctx,i-1);
    if(tear) plane[120*width+368]^=4; // mutate a checkpoint after capture
    if(repaintTop) plane[3]^=4; // outside the sparse grid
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
    unsigned last=0;
    int setTimeoutUS(unsigned delay) {assert(delay==16000 || delay==1000);last=delay;++calls;return status;}
};

struct Display {
    unsigned width=yoga::xr10::width, height=yoga::xr10::height;
    struct { unsigned v_rowBytes=pitch; } video;
    uint64_t sourceStride=pitch, mappedBytes=planeBytes;
    unsigned diffEnabled=1, publishes=0;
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
    bool yogaPaused=false, yogaStopping=false, yogaInvalid=false;
    const int *yogaRequest=nullptr;
    unsigned resets=0;
    unsigned captures[11]{};
    void yoga_xr10_fence(unsigned n){
        if(n==5) ++resets;
        else {assert(n>=6 && n<=16);++captures[n-6];}
    }
    Backing backing;

    ~Display() {
        if(shadow) IOFreeAligned(shadow,shadowBytes);
        assert(allocations==frees);
    }
    void *IOMallocAligned(size_t n,size_t align) {
        if(failAllocation) return nullptr;
#if defined(_WIN32)
        void *p=_aligned_malloc(n,align);
        assert(p);
#else
        void *p=nullptr;
        assert(!posix_memalign(&p,align,n));
#endif
        ++allocations;
        return p;
    }
    void IOFreeAligned(void *p,size_t n) {
        assert(p==shadow && n==shadowBytes);
        ++frees;
#if defined(_WIN32)
        _aligned_free(p);
#else
        std::free(p);
#endif
    }
    void OSSafeReleaseNULL(uint32_t *&source) {
        assert(source==plane);
        source=nullptr;
        ++releases;
    }
    void PE_parse_boot_argn(const char *name,unsigned *out,size_t n) {
        assert(!std::strcmp(name,"fb-xr10-diff") && n==sizeof(*out));
        *out=diffEnabled;
    }
    bool native_legacy_copy_pixels(volatile void *dst,uint64_t bytes,uint64_t stride,
                                   const void *src,uint64_t size,uint64_t row,unsigned w,unsigned h) {
        assert(dst==panel && src==shadow && src!=plane && row==pitch && size==shadowBytes);
        assert(w==width && h==height && bytes==map.bytes && stride==video.v_rowBytes);
        ++publishes;
#if __has_include("NativeLegacyRequest.h")
        return ::native_legacy_copy_pixels(dst,bytes,stride,src,size,row,w,h);
#else
        // Standalone host suite has no GopFramebuffer checkout. The paired
        // suite with its headers uses the pinned function directly.
        if((stride&3) || stride<row || bytes<stride*h || size<row*h) return false;
        for(unsigned y=0;y<h;++y)
            for(unsigned x=0;x<w;++x)
                panel[y*(stride/4)+x]=static_cast<const uint32_t *>(src)[y*w+x];
        return true;
#endif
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
        constexpr uint64_t length=planeBytes, skip=0;
        const uint64_t flushBytes=mappedBytes;
        constexpr uint64_t mapStart=0, mapEnd=2, flushStart=2, flushEnd=5;
        constexpr bool xr10=true;
#if defined(YOGA_IOSURFACE_PROVIDER)
        constexpr bool slotBgra=false;
        constexpr unsigned frameTicket=0, fenceTarget=42;
        auto *memory=&backing;
        yoga::producer::Snapshot yogaCaptured{42,39,4,2,0x100000002ull};
        yoga::producer::Surface yogaSurfaceKey{{0x300000,0x302000,0x303000,16384}};
#endif
        queries=0;
#include "../yoga-display/YogaCapture.inc"
#if !defined(__aarch64__)
        // Only non-Arm hosts omit the instruction. AArch64 and QEMU execute it.
#define __asm__ if constexpr(false) __asm__
#endif
#include "../yoga-display/YogaXr10Transfer.inc"
#if !defined(__aarch64__)
#undef __asm__
#endif
    }
    void run(int expected,bool retained=false) {
        fenceCaptured=true;
        const auto priorRetired=retired, alarms=timer.calls;
        ++attempts;
        result=noReport;
        written=UINT64_MAX;
        transfer();
        assert(releases==attempts && result==expected && !backing.pins);
        assert(retired==priorRetired+(expected==0));
        const bool waiting=expected==noReport;
        assert(transferred==waiting && fenceFor==(waiting ? request : nullptr));
        if(waiting && yogaInvalid) assert(timer.calls==alarms && resets==1);
        else if(waiting) assert(timer.calls==alarms+1 && !fenceCaptured && !fenceSlow && !fenceSince);
        if(expected!=0) assert(shadowValid==retained);
    }
    void wake() {
        assert(transferred && fenceFor==request);
        transferred=false; // fenceTick, followed by successful gpuWrote
        fenceFor=nullptr;
    }
    void retry(uint64_t expectedBytes=planeBytes) {
        wake();
        run(0);
        assert(written==expectedBytes && shadowValid);
    }
};

#if defined(YOGA_IOSURFACE_PROVIDER)
// Compile the paired display entry itself. The mock supplies the CTL
// result only. The platform suite drives both VIGs against simulated MMIO.
struct DirectDisplay:Display {
    unsigned waits=0,taken=0,gop=0;
    bool yogaCbRecheck=false;
    bool yogaReserveDrain() {return true;}
    void yogaWaitCB(const int *r,bool keep,uint64_t serial=0,bool wide=false) {
        assert(r==request && keep && serial==42 && wide);++waits;
    }
    void noteScanTaken(const int *r,Backing *mem) {assert(r==request && mem==&backing);++taken;}
    void OSSafeReleaseNULL(uint32_t *&p) {assert(!p);}
    void submit() {
        queries=0;
        result=noReport;
        uint32_t *source=nullptr;
        constexpr bool xr10=true,slotBgra=false;
        constexpr unsigned frameTicket=0,fenceTarget=42;
        constexpr uint64_t allocation=planeBytes,skip=0;
        const unsigned generation=epoch;
        auto *memory=&backing;
        auto *surface=&first;
        yoga::ColourPlane colour{0,0,pitch,width,height,4};
        yoga::producer::Snapshot yogaCaptured{42,42,4,2,0x100000002ull};
        yoga::producer::Surface yogaSurfaceKey{{0x300000,0x300000+((planeBytes/2)&~4095ull),
                                                0x300000+planeBytes-4096,planeBytes}};
#define YOGA_DISPLAY_LINK 1
#include "../yoga-display/YogaCapture.inc"
#undef YOGA_DISPLAY_LINK
        ++gop;
    }
};
#endif
}

int main() {
#if defined(YOGA_IOSURFACE_PROVIDER)
    {
        using namespace yoga::dpu::hamoa;
        DirectDisplay d;
        d.backing.size=planeBytes;
        d.fenceSince=0;
        outcome=Direct::Pending;
        d.submit();
        assert(d.waits==1 && !d.retired && !d.gop && !restores && !d.unstable);
        outcome=Direct::Visible;
        d.yogaCbRecheck=true;
        d.submit();
        d.submit();
        assert(submissions==3 && d.retired==2 && d.taken==2 && !d.gop && !restores);
        outcome=Direct::Blocked;
        d.submit();
        assert(d.result==kIOReturnNotReady && !d.gop && !restores && d.retired==2);
        outcome=Direct::Gop;
        d.submit();
        assert(d.gop==1 && restores==1 && d.retired==2);
        // A recycled allocation during a latch wait must recapture the writer.
        d.backing.base+=4096;
        d.yogaCbRecheck=true;
        d.submit();
        assert(d.unstable==1 && !d.yogaCbRecheck && !d.fenceCaptured && d.timer.calls==1);
        assert(d.gop==1 && restores==1 && d.retired==2);
        std::puts("PASS paired capture: pending and repeated visible heads never trigger GOP or early retirement");
    }
#endif
    {
        using namespace yoga::producer;
        auto loses=[](uint64_t start,uint64_t finish,Movement cause) {
            Snapshot later{43,43,8,1,finish};
            Guard guard{{42,42,8,1,start},&later,[](void *ctx,Snapshot &s) {
                s=*static_cast<const Snapshot *>(ctx);
                return true;
            }};
            assert(!guard.validate() && guard.changed && guard.movement==cause);
        };
        loses(0x100000002ull,0x100000003ull,Movement::Writer);
        loses(0x100000002ull,0x200000003ull,Movement::GlobalEpoch);
        loses(0x100000000ull,0x100000000ull,Movement::UnidentifiedPrefix);
    }
    {
        Backing m;
        yoga::producer::Surface surface{};
        for(int i=0;i<=3;++i) {
            m.failed=i;
            surface.identify<IOByteCount>(&m,kIOMemoryMapperNone);
            assert((surface.words[3]!=0)==(i==0) && m.pins==0 && m.calls==unsigned(i+1));
        }
        m.failed=0; m.size=1024;
        surface.identify<IOByteCount>(&m,kIOMemoryMapperNone);
        assert(!surface.words[3] && m.calls==4);
        m.size=16384; ++m.base;
        surface.identify<IOByteCount>(&m,kIOMemoryMapperNone);
        assert(!surface.words[3] && !m.pins);
    }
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
#if defined(YOGA_IOSURFACE_PROVIDER)
    panel[0]=0x42424242;
    fallback.run(kIOReturnNoMemory);
    assert(!fallback.publishes && !fallback.shadow && panel[0]==0x42424242 && !fallback.timer.calls);
#else
    fallback.run(0);
    assert(!fallback.rawCopy && !fallback.shadow && fallback.written==planeBytes);
#endif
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
    fallback.failAllocation=true; // raw workspace too large, BGRA shadow still available
    fallback.run(0);
    assert(!fallback.rawCopy && fallback.shadowBytes==planeBytes && fallback.allocations==1);
    fallback.failAllocation=false;
    fallback.run(0);
    assert(fallback.rawCopy && fallback.frees==1 && fallback.shadowBytes==workspace &&
           fallback.written==planeBytes);
#if defined(YOGA_IOSURFACE_PROVIDER)
    {
        // Unequal surface, private shadow and scanout row pitches. The
        // producer callback runs after conversion, before publication.
        Display scalar;
        scalar.sourceStride=pitch+8;
        scalar.mappedBytes=sizeof(plane);
        scalar.video.v_rowBytes=pitch+16;
        scalar.map.bytes=sizeof(panel);
        for(auto &pixel:plane) pixel=44;
        std::memset(panel,0x5a,sizeof(panel));
        static Display *watched=&scalar;
        afterCapture=[] {
            const auto *staged=static_cast<const uint32_t *>(watched->shadow);
            assert(staged && staged[0]==0xff00000bu && staged[pixels-1]==0xff00000bu);
            assert(!watched->publishes && panel[0]==0x5a5a5a5a);
            plane[0]=48; // publication must not reread even the first word
        };
        changeAt=2;
        scalar.run(noReport);
        assert(scalar.timer.last==1000 && scalar.captures[2]==1 && !scalar.publishes);
        for(auto pixel:panel) assert(pixel==0x5a5a5a5a);
        changeAt=0;
        plane[0]=44;
        scalar.retry();
        assert(!scalar.rawCopy && scalar.publishes==1 && scalar.allocations==1);
        for(unsigned y=0;y<height;++y)
            for(unsigned x=0;x<width+4;++x)
                assert(panel[y*(width+4)+x]==(x<width?0xff00000bu:0x5a5a5a5au));
        afterCapture=[] {watched->head=&watched->next;};
        scalar.run(kIOReturnNotReady);
        assert(scalar.publishes==1 && panel[0]==0xff00000bu && scalar.timer.calls==1);
        afterCapture=nullptr;
        watched=nullptr;
        scalar.head=scalar.request;
        unknownAt=2;
        scalar.run(noReport);
        assert(scalar.publishes==1 && scalar.captures[3]==1 && panel[0]==0xff00000bu);
        unknownAt=0;
        scalar.retry();
        assert(scalar.publishes==2 && panel[0]==0xff00000cu);
        scalar.mappedBytes-=9;
        scalar.run(kIOReturnBadArgument);
        assert(scalar.publishes==2 && panel[0]==0xff00000cu);
        scalar.mappedBytes+=9;
        resetAt=2;
        scalar.run(noReport);
        assert(scalar.yogaInvalid && scalar.resets==1 && scalar.publishes==2 && scalar.timer.calls==2);
        resetAt=0;
    }
    {
        Display noDiff;
        noDiff.diffEnabled=0;
        noDiff.failAllocation=true;
        noDiff.run(kIOReturnNoMemory);
        assert(!noDiff.publishes && !noDiff.shadow && !noDiff.timer.calls);
        noDiff.failAllocation=false;
        noDiff.run(0);
        assert(noDiff.publishes==1 && !noDiff.shadowValid && noDiff.written==planeBytes);
    }
    {
        Display guarded;
        guarded.run(0);
        plane[0]=16;
        const auto old=panel[0];
        changeAt=2; // after private capture, immediately before visible stores
        guarded.run(noReport,true);
        assert(guarded.timer.last==1000 && panel[0]==old);
        changeAt=0;
        guarded.retry(block*4);
        assert(panel[0]!=old);
        unknownAt=1;
        guarded.run(noReport,true);
        unknownAt=0;
        guarded.retry(0);
        guarded.fenceSince=1;
        guarded.backing.base+=4096;
        guarded.run(noReport,true);
        assert(!queries); // backed by different pages across the workloop wait
        guarded.backing.base-=4096;
        guarded.retry(0);
        assert(guarded.captures[5]==2 && guarded.captures[6]==1);
        assert(guarded.captures[8]==1 && !guarded.captures[9] && !guarded.captures[10]);
        resetAt=2;
        guarded.run(noReport);
        resetAt=0;
        assert(guarded.yogaInvalid && guarded.resets==1 && !guarded.shadowValid);
        assert(guarded.captures[0]==8 && !guarded.captures[1] && guarded.captures[2]==1 &&
               guarded.captures[3]==1 && guarded.captures[4]==1);
    }
    {
        Display repair;
        repair.run(0);
        const auto left=panel[0], end=panel[pixels-1], bar=panel[3];
        const auto original=plane[0];
        plane[0]^=8;
        changeAt=2;
        repair.run(noReport,true);
        repair.wake();
        plane[pixels-1]^=16;
        repair.run(noReport,true);
        repair.wake();
        unknownAt=1; changeAt=0;
        repair.run(noReport,true);
        repair.wake();
        unknownAt=0;
        plane[0]=original;
        repaintTop=true;
        repair.run(noReport,true);
        assert(panel[0]==left && panel[3]==bar && panel[pixels-1]==end && repair.retired==1);
        repaintTop=false;
        repair.retry(2*block*4);
        assert(panel[0]==left && panel[3]==(bar^1u) && panel[pixels-1]==(end^4u));
        assert(repair.captures[5]==1 && repair.captures[6]==3 && repair.captures[7]==1);
        repair.run(0);
        assert(!repair.written);
        // A failed timer must not leave a pending map eligible for reuse.
        repair.timer.status=timerError;
        plane[pixels-1]^=16;
        changeAt=2;
        repair.run(timerError);
        changeAt=0;
        repair.run(0);
        assert(repair.written==planeBytes && panel[pixels-1]==end);
    }
    std::puts("PASS XR10 raw and staged BGRA, padded rows, producer retry, reset, OOM, PM, cancellation, redraw");
#else
    assert(!queries && !fallback.publishes);
    std::puts("PASS unpaired XR10 direct scalar fallback and raw transfer");
#endif
}
