// SPDX-License-Identifier: MIT
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstring>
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

int main() {
    using namespace nm_surface;
    // 1x b3a8 without any MTLSharedEvent or CPU shadow qualifies. Fail
    // closed on every independent reason to retain the fallback.
    assert(compositor("WindowServer") && !compositor("backboardd"));
    for (const char *n : {"System Settings","Dock","Calendar","WindowServerHelper"})
        assert(!async_tail(compositor(n),true,true,false,false,false,true,true,true));
    for (int bits=0; bits<512; ++bits)
        assert(async_tail(bits&1,bits&2,bits&4,bits&8,bits&16,bits&32,
                          bits&64,bits&128,bits&256)==((bits&319)==263 && (bits&192)!=0));
    for (int bits=0; bits<128; ++bits)
        assert(drawable(bits&1,bits&2,bits&4?0x62336138u:0x42475241u,
                        bits&8?2944:1024,bits&16?1840:1024,bits&32?2:1,bits&64)==(bits==127));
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
