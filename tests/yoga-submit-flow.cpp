// SPDX-License-Identifier: MIT
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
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

int main() {
    using namespace nm_surface;
    // 1x b3a8 without any MTLSharedEvent or CPU shadow qualifies. Fail
    // closed on every independent reason to retain the fallback.
    for (int bits=0; bits<1024; ++bits)
        assert(direct_tail(bits&1,bits&2,bits&4,bits&8,bits&16,bits&32,bits&64,
                           bits&128,bits&256,bits&512)==(bits==7));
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
    assert(!p.drain_notification(true,false,false));
    assert(!p.drain_notification(false,true,true));
    assert(p.drain_notification(false,true,false));
    p.add(r,8192);
    assert(p.drain_notification(false,true,true));
    assert(p.drain_notification(true,false,false));
    assert(!p.drain_notification(false,false,true));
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
    assert(p.unknown);
    p.reset();
    for (unsigned i=0;i<257;++i) p.add(r,8192);
    assert(p.unknown);
    p.reset();
    assert(p.ranges.empty() && !p.unknown);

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
