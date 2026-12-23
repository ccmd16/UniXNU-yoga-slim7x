// SPDX-License-Identifier: MIT
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
using BOOL = bool;
constexpr bool YES = true, NO = false;
static bool nm_v2_query_vm_object_identity(uint64_t base,uint64_t extent,uint64_t *id,uint64_t *offset) {
    if (base!=0x1000 || extent!=8192) return false;
    *id=101;
    *offset=0;
    return true;
}
#include "flow.inc"

// Keep decision and timing code from the real frontend. Supply only the
// platform queries and the resource fields they read. Plane metadata is
// deliberately absent, as in imports with implicit plane pitch and bases.
namespace fixture {
using OSType = uint32_t;
enum { NM_LAYOUT_LINEAR, NM_LAYOUT_TILED_6_3, NM_LAYOUT_UBWC_4, NM_ADRENO_X185_CHIP_ID=0x43050c01 };
struct Surface { OSType format=0x62336138u; unsigned w=2944, h=1840, planes=2; bool used=false; };
struct NMV2DeviceState { struct { unsigned chip_id=NM_ADRENO_X185_CHIP_ID; } _devInfo; unsigned _acceleratorPort=5; };
struct NMV2Texture {
    Surface *_iosurface;
    NMV2DeviceState *_device;
    NMV2Texture *_parentTexture=nullptr;
    bool _iosurfaceShadowRoot=false, _iosurfaceRoot=true, _gpuReadOnly=false, _isImmutableGpuRo=false;
    unsigned _layout=NM_LAYOUT_LINEAR;
};
static NMV2DeviceState *nm_v2_state(NMV2DeviceState *device) { return device; }
static const char *proc="WindowServer";
static const char *getprogname() { return proc; }
static bool nm_v2_is_window_server_proc() {
    return !strcmp(proc,"WindowServer") || !strcmp(proc,"backboardd");
}
static bool nm_v2_is_replayd_proc() { return !strcmp(proc,"replayd"); }
static bool external;
static bool nm_v2_is_ws_in_external_update() { return external; }
static unsigned IOSurfaceGetPixelFormat(Surface *s) { return s->format; }
static unsigned IOSurfaceGetWidth(Surface *s) { return s->w; }
static unsigned IOSurfaceGetHeight(Surface *s) { return s->h; }
static unsigned IOSurfaceGetPlaneCount(Surface *s) { return s->planes; }
static bool IOSurfaceIsInUse(Surface *s) { return s->used; }
static unsigned last;
static void yoga_ws_once(unsigned port,unsigned code) { assert(port==5); last=code; }
static struct {
    std::atomic<bool> active{};
    std::atomic<unsigned> lastCapW{},lastCapH{},lastCapFourcc{},lastCapUseCount{},lastCapBtLen{};
    std::atomic<uintptr_t> lastCapBt[6]{};
} gNmCpuProf;
static int backtrace(void **,int) { assert(false); return 0; }
#define __unsafe_unretained
#include "baseline.inc"
#include "capture.inc"
#undef __unsafe_unretained
static bool sync(NMV2Texture *tex,BOOL isWrite,BOOL colorTarget=false) {
    last=0;
#include "sync.inc"
    return syncDirect;
}
static unsigned gib=32;
static bool nm_v2_is_large_uma_macos() { return gib>=12; }
static bool nm_v2_is_xlarge_uma_macos() { return gib>=20; }
static bool nm_v2_big_slab_arena_enabled() { return false; }
#include "pool.inc"
static bool pop(uint64_t alignedBytes) {
#define nil false
#include "pop.inc"
#undef nil
    return true;
}
static void verify() {
    unsetenv("NATIVE_METAL_DISABLE_CAPTURE_SYNC");
    Surface s;
    NMV2DeviceState st;
    NMV2Texture root{&s,&st}, view{nullptr,&st,&root};
    assert(baseline(&view));
    assert(!sync(&view,true,true) && last==46);
    assert(!sync(&root,true,true) && last==46);
    assert(!sync(&view,false,true) && !last);
    // Same-sized capture written by a blit and a second capture in the
    // same command buffer retain the upstream wait.
    assert(sync(&view,true) && last==62);
    assert(!nm_surface::async_tail(true,true,true,sync(&view,true),false,false,true,false,true));
    assert(nm_surface::async_tail(true,true,true,sync(&view,true,true),false,false,true,false,true));
    for (const char *name : {"WindowServer","backboardd","replayd","System Settings","Dock","Calendar"}) {
        proc=name;
        for (unsigned mask=0; mask<4096; ++mask) {
            s={mask&1 ? 0x62336138u : 0x42475241u, mask&2 ? 2944u : 1536u,
               mask&4 ? 1840u : 900u, mask&8 ? 2u : 1u, bool(mask&16)};
            st._devInfo.chip_id=mask&32 ? NM_ADRENO_X185_CHIP_ID : 740;
            root._layout=mask&64 ? NM_LAYOUT_LINEAR : NM_LAYOUT_TILED_6_3;
            view._gpuReadOnly=mask&128;
            view._isImmutableGpuRo=mask&256;
            external=mask&512;
            const bool write=mask&1024, color=mask&2048;
            const bool changed=write && baseline(&view) != sync(&view,write,color);
            assert(changed==(!strcmp(proc,"WindowServer") && mask==(1+2+4+8+32+64+1024+2048)));
        }
    }
    proc="WindowServer"; external=false; s=Surface{}; st=NMV2DeviceState{};
    root._layout=NM_LAYOUT_UBWC_4;
    assert(!sync(&root,true,true) && !last);
    root._layout=NM_LAYOUT_LINEAR; root._iosurfaceShadowRoot=true;
    assert(!sync(&root,true,true) && !last);
    root._iosurfaceShadowRoot=false; s.format=0x42475241u;
    assert(sync(&root,true,true) && last==63);
    for (unsigned format : {0x26424741u,0x26773461u}) {
        s.format=format;
        assert(!sync(&root,true,true) && !last);
    }
    constexpr unsigned mb=1024*1024;
    assert(nm_v2_transient_pool_max_bytes()==96*mb);
    assert(!pop(0) && pop(4*mb) && pop(16*mb) && !pop(16*mb+4096));
    proc="System Settings";
    assert(pop(4*mb) && !pop(4*mb+4096));
    proc="WindowServer"; gib=8;
    assert(!pop(4*mb+4096));
    puts("PASS real WS predicate: b3a8 no-present retirement, capture/alias controls, 96 MiB pool and 16 MiB reuse");
}
}

int main() {
    fixture::verify();
    using namespace nm_surface;
    // 1x b3a8 without any MTLSharedEvent or CPU shadow qualifies. Fail
    // closed on every independent reason to retain the fallback.
    assert(compositor("WindowServer") && !compositor("backboardd"));
    for (const char *n : {"System Settings","Dock","Calendar","WindowServerHelper"})
        assert(!async_tail(compositor(n),true,true,false,false,false,true,true,true));
    for (int bits=0; bits<512; ++bits)
        assert(async_tail(bits&1,bits&2,bits&4,bits&8,bits&16,bits&32,
                          bits&64,bits&128,bits&256)==((bits&319)==263 && (bits&192)!=0));
    for (int bits=0; bits<512; ++bits)
        assert(submit_only(bits&1,bits&2,bits&4,bits&8,bits&16,bits&32,
                           bits&64,bits&128,bits&256)==(bits==3));
    Stats samples;
    uint32_t snapshots=0, latest[LaneCount]={};
    auto emit=[&](unsigned lane,uint32_t value) {
        if(!lane)++snapshots;
        latest[lane]=value;
    };
    if(samples.due()) samples.read(emit);
    assert(snapshots==1 && latest[Candidates]==0);
    for(int k=1;k<128;k++){
        samples.count(Candidates);
        if(k%2) samples.count(AsyncDirect);
        if(k%4==1) samples.count(Notifications);
        if(k<=2) samples.wait_us(k*250);
        if(samples.due()) samples.read(emit);
    }
    assert(snapshots==3 && latest[Candidates]==127 && latest[AsyncDirect]==64);
    assert(latest[Notifications]==32 && latest[Waits]==2 && latest[WaitUs]==750 && latest[PeakUs]==500);
    // A whole-surface dependency includes the alpha plane and CPU aliases.
    NMV2PhysRange r{10,1,0,0x2000,4096,4096,101,4096};
    Pending p;
    p.add(r,8192);
    assert(p.intersects(r));
    r.relOffset=0;
    assert(p.intersects(r));
    r.iosurfaceId=11;
    assert(!p.intersects(r));
    r={0,1,0,0x1000000,0,4096,101,4096};
    assert(p.intersects(r));
    r.vmObjectId=102;
    assert(!p.intersects(r));
    r.vmObjectId=0;
    assert(p.intersects(r));
    r={11,0,0,0x40000,4096,4096,0,0};
    p.add(r,4096);
    assert(p.opaque);

    // A second MTL queue may use the alpha plane of the same allocation,
    // a different mapping of it, or a completely independent surface.
    const NMV2PhysRange color{10,1,0,0x1000,0,4096,101,0};
    const NMV2PhysRange alpha{10,1,0,0x2000,4096,4096,101,4096};
    const NMV2PhysRange alias{0,1,0,0x40000,0,4096,101,0};
    const NMV2PhysRange other{11,1,0,0x9000,0,4096,201,0};
    auto access = [](NMV2PhysRange range, bool cpu=false) {
        Pending item;
        if(cpu) item.add(range,8192);
        else item.direct.push_back(range);
        return item;
    };
    Registry::Ticket write, read1, read2;
    bool overlap=false;
    assert(idle.enter(access(alpha,true),false,1000000,write,overlap) && !overlap);
    assert(idle.enter(access(other),false,1000000,read1,overlap) && !overlap);
    assert(idle.enter(access(other),false,1000000,read2,overlap) && !overlap);
    idle.leave(read2);
    for (auto mode : {0,1,2,3}) {
        Registry::Ticket blocked;
        overlap=false;
        assert(!idle.enter(access(mode==0?color:mode==1?alias:other,mode==2),
                           mode==3,100000,blocked,overlap));
        assert(overlap && !blocked);
    }
    // A CPU producer publishes its pixels before waking the consumer. The
    // wait must release the registry lock and a timeout must not unregister
    // the writer. Seeing the sentinel instead of an empty image is required.
    std::atomic<bool> entered{false};
    uint32_t pixel=0;
    std::thread reader([&] {
        Registry::Ticket t;
        bool blocked=false;
        entered.store(true);
        assert(idle.enter(access(alias),false,1000000000,t,blocked));
        assert(pixel==0x00ff00ffu);
        idle.leave(t);
    });
    while (!entered.load()) std::this_thread::yield();
    pixel=0x00ff00ffu;
    idle.leave(write);
    reader.join();
    idle.leave(read1);
    assert(idle.active.empty());

    // Either worker may observe retirement first. A failed observation or
    // mismatched fence cannot give another worker permission to publish.
    for (int first : {-1,0}) {
        Observation op(42);
        unsigned n=0;
        assert(op.observe(42,100000,[&](auto){++n;return first;})==first);
        const int result=op.observe(42,100000,[&](auto){++n;return -2;});
        assert(result==(first ? -2 : 0) && n==(first ? 2u : 1u));
        assert(op.observe(43,100000,[](auto){return -4;})==-4);
        assert(op.observe(42,0,[](auto){return -5;})==-5);
    }
    for (int rc : {-1,0}) {
        Observation op(43);
        std::atomic<bool> entered{},release{};
        std::thread owner([&] {
            assert(op.observe(43,10000000,[&](uint64_t){
                entered.store(true);
                while (!release.load()) std::this_thread::yield();
                return rc;
            })==rc);
        });
        while(!entered.load()) std::this_thread::yield();
        assert(op.observe(43,1000000,[](uint64_t remaining) {
            assert(remaining && remaining<=1000000);
            return -7;
        })==-7);
        release.store(true);
        owner.join();
        assert(op.observe(43,1000000,[](auto){return -9;})==(rc ? -9 : 0));
    }
    std::puts("PASS concurrent private notification waits, timeout and fault, b3a8/host aliases and disjoint ranges");
}
