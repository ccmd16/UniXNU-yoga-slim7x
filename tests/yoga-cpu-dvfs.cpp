// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include "YogaCpuDvfs.h"
#include "YogaTelemetry.h"
using namespace yoga::cpu;

struct Model {
    uint32_t page[128]={0,1};
    unsigned version=3,commands=0,sets=0,waits=0;
    uint32_t actual[3]{},upper=8;
    bool halted=false;
    enum Fault { None, Lost, BadHeader, Truncated, Denied, NoSet,
                 BadPage, Repeated, BadReadback, Ignored, Overrun, FaultIo, BadRate } fault=None;
    bool halting() {return halted;}
    void wait() {++waits;}
    void acquire() {}
    void settle() {}
    bool read(unsigned off,uint32_t &v) {
        assert(off<512 && !(off&3));
        v=page[off/4]; return fault!=FaultIo;
    }
    bool write(unsigned off,uint32_t v) {
        assert(off==4 || off==16 || off==20 || off==24 || off==28 || off==32);
        page[off/4]=v; return true;
    }
    uint32_t level(unsigned c,unsigned i) const {
        // Domain-specific, non-contiguous values. v4 is indexed.
        return 100*c+(version==4?2*i+1:3*i);
    }
    bool ring() {
        ++commands;
        assert(!halted && !page[1] && !page[4] && ((page[6]>>10)&255)==0x13);
        const unsigned cmd=page[6]&255,c=page[7],arg=page[8];
        assert(cmd!=5 && (cmd<=1 || c<3));
        assert(page[5]==(cmd<=1?4u:(cmd==4 || cmd==7)?12u:8u));
        if(fault==Lost) return true;
        page[1]=1;page[7]=0;
        auto *out=&page[8];
        unsigned count=0;
        switch(cmd) {
        case 0:out[0]=version<<16;count=1;break;
        case 1:out[0]=3;count=4;break;
        case 3:
            out[0]=(fault==NoSet?0:0xc0000000u)|(version==4?1u<<25:0u);
            out[1]=fault==BadRate?100001:10;
            count=8;break;
        case 4:{
            assert(arg<9);
            const unsigned stride=version==4?5:3;
            const unsigned n=arg==8?1:4;
            out[0]=fault==BadPage?0:n|((9-arg-n)<<16);
            for(unsigned i=0;i<n;++i) {
                auto *entry=&out[1+i*stride];
                entry[0]=fault==Repeated?1:version==4?arg+i+10:level(c,arg+i);
                entry[1]=0;entry[2]=1;
                if(version==4) {entry[3]=1000000+i;entry[4]=level(c,arg+i);}
            }
            count=1+n*stride;break;
        }
        case 6:out[0]=level(c,upper);out[1]=level(c,0);count=2;break;
        case 7:
            assert(arg>=level(c,0) && arg<=level(c,upper));
            ++sets;
            if(fault==Denied) page[7]=uint32_t(-3);
            else if(fault!=Ignored) actual[c]=arg;
            break;
        case 8:out[0]=fault==BadReadback?999:actual[c];count=1;break;
        default:assert(false);
        }
        page[5]=fault==Truncated?7:fault==Overrun?516:8+count*4;
        if(fault==BadHeader) page[6]^=1u<<18;
        return true;
    }
    void initialize() {for(unsigned c=0;c<3;++c) actual[c]=level(c,4);}
};

// Compile and run the real kernel adapter against a synthetic mailbox.
#define YOGA_CPU_DVFS_MODEL 1
using IOPhysicalAddress=uint64_t;
using IOByteCount=uint64_t;
using wait_result_t=int;
using thread_t=void *;
static constexpr unsigned kIOMapAnywhere=1,kIOMapInhibitCache=2,kIOMapCacheMask=6,
    kIOMapReadOnly=8,kIOMemoryMapperNone=0,KERN_SUCCESS=0;
static void *kernel_task=nullptr;
static Model live;
static unsigned rounds,exits,releases;
struct IOMemoryMap {
    uint64_t pa=0;
    alignas(4096) uint32_t storage[1024]{};
    uintptr_t getVirtualAddress() {return uintptr_t(storage);}
    unsigned getLength() {return 4096;}
    uint64_t getPhysicalSegment(int,IOByteCount *span,int) {*span=4096;return pa;}
    void *getAddressTask() {return kernel_task;}
    unsigned getMapOptions() {return kIOMapInhibitCache;}
    void release() {++releases;}
};
static IOMemoryMap tx,shm,tm[3],*sensors[]={&tm[0],&tm[1],&tm[2]};
static YogaCoreSample samples[3][4];
static uint64_t xhci_now_us() {return 100000+rounds*50000;}
struct IODeviceMemory {
    static IODeviceMemory *withRange(uint64_t pa,unsigned bytes) {
        assert(bytes==4096 && (pa==0x18830000 || pa==0x18b4e000));
        auto *m=pa==0x18830000?&tx:&shm;
        m->pa=pa;return new IODeviceMemory{m};
    }
    IOMemoryMap *m;
    IOMemoryMap *map(unsigned flags) {assert(flags==3);return m;}
    void release() {delete this;}
};
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *ptr,uint32_t *v,uint64_t *) {
    auto addr=uintptr_t(ptr)-shm.getVirtualAddress();
    if(addr<4096) return live.read(unsigned(addr),*v);
    for(auto &s:tm) {
        auto off=uintptr_t(ptr)-s.getVirtualAddress();
        if(off>=0xa4 && off<=0xc8) {*v=(1u<<21)|450u;return true;}
    }
    assert(false);return false;
}
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *ptr,uint32_t v,uint64_t *) {
    if(ptr==tx.storage+0x104/4) {assert(!v);return live.ring();}
    return live.write(unsigned(uintptr_t(ptr)-shm.getVirtualAddress()),v);
}
extern "C" bool yoga_halting() {return rounds>=5;}
static void IODelay(unsigned us) {assert(us==10);}
static void IOSleep(unsigned ms) {assert(ms==1 || ms==50);if(ms==50) ++rounds;}
static int kernel_thread_start(void(*fn)(void *,int),void *arg,thread_t *out) {
    *out=&live;fn(arg,0);return 0;
}
static thread_t current_thread() {return &live;}
static void thread_deallocate(thread_t t) {assert(t==&live);}
static void thread_terminate(thread_t t) {assert(t==&live);++exits;}
#include "YogaInteraction.h"
extern "C" unsigned yoga_ui_event(unsigned kind) {assert(kind==yoga::ui::Cpu);return 0;}
#include "YogaCpuDvfs.inc"

int main() {
    Sample s[3]={{2600,95,450,true},{1800,49,550,true},{1300,5,510,true}};
    for(unsigned version:{2u,3u,4u}) {
        Model m;m.version=version;m.initialize();
        Governor g;
        assert(g.probe(m) && !m.sets && g.state==Probed);
        for(unsigned i=0;i<6;++i) assert(g.tick(m,s));
        assert(m.actual[0]==m.level(0,8) && m.actual[1]==m.level(1,4) && m.actual[2]==m.level(2,2));
        s[0].duty=1;
        for(unsigned i=0;i<10;++i) assert(g.tick(m,s));
        assert(m.actual[0]==m.level(0,2));
        s[0].duty=95;
        assert(g.tick(m,s) && m.actual[0]==m.level(0,8));
        s[2].peak=755;
        assert(g.tick(m,s) && g.state==Thermal && m.actual[0]==m.level(0,4));
        s[2].peak=855;
        assert(g.tick(m,s) && m.actual[0]==m.level(0,0));
        s[2].peak=510;
        assert(g.tick(m,s) && m.actual[0]==m.level(0,8));
        s[1].valid=false;
        assert(g.tick(m,s) && g.state==Waiting && m.actual[0]==m.level(0,0));
        s[1].valid=true;
        m.halted=true;
        auto n=m.commands;
        assert(!g.tick(m,s) && g.state==Halted && m.commands==n);
    }
    for(auto fault:{Model::Lost,Model::BadHeader,Model::Truncated,Model::NoSet,Model::BadPage,
                    Model::Repeated,Model::BadReadback,Model::Overrun,Model::FaultIo,Model::BadRate}) {
        Model m;m.initialize();m.fault=fault;
        Governor g;assert(!g.probe(m) && g.failed() && !m.sets);
        const auto n=m.commands;
        assert(!g.tick(m,s) && m.commands==n && m.waits<=500);
    }
    for(auto fault:{Model::Denied,Model::Ignored}) {
        Model m;m.initialize();Governor g;assert(g.probe(m));
        m.fault=fault;
        assert(!g.tick(m,s) && g.failed() && m.sets==1);
        assert(g.state==(fault==Model::Denied?Rejected:Unconfirmed));
        if(fault==Model::Denied) assert((g.status()>>16)==65533);
    }
    Model m;m.initialize(); Governor g;
    m.page[1]=0;
    assert(!g.probe(m) && g.state==Busy && !m.commands);
    m.page[1]=1;
    Governor h;assert(h.probe(m));
    m.page[6]^=1;
    assert(!h.tick(m,s) && h.state==Changed && !m.sets);
    Model cap;cap.initialize();cap.upper=5;Governor k;assert(k.probe(cap));
    assert(k.tick(cap,s) && cap.actual[0]==cap.level(0,5));
    cap.upper=8;
    for(unsigned i=0;i<10;++i) assert(k.tick(cap,s));
    assert(cap.actual[0]==cap.level(0,8));
    Model idle;idle.initialize();Governor clean;assert(clean.probe(idle));
    Sample blank[3]{};
    assert(clean.tick(idle,blank) && clean.state==Waiting && !idle.sets);
    for(auto &sensor:blank) {sensor.peak=856;sensor.valid=true;}
    assert(clean.tick(idle,blank) && clean.state==Thermal && idle.sets==3);
    for(unsigned i=0;i<3;++i) assert(idle.actual[i]==idle.level(i,0));
    for(unsigned hint: {0u,1u,2u,3u}) {
        Model ui;ui.initialize();ui.actual[0]=ui.level(0,0);Governor g;
        assert(g.probe(ui));
        Sample burst[3]={{720,2,490,true},{1930,61,490,true},{0,0,485,true}};
        const unsigned expected[]={2,4,6,7};
        assert(g.tick(ui,burst,hint));
        assert(g.cluster[0].current==expected[hint] && g.cluster[1].current==(hint==3?7:6));
        assert(g.cluster[2].current==g.cluster[2].initial);
        burst[2].peak=815;
        assert(g.tick(ui,burst,3) && g.cluster[0].current<=2 && g.cluster[1].current<=2);
        burst[2].valid=false;
        assert(g.tick(ui,burst,3) && g.cluster[0].current==0);
    }
    live.initialize();
    samples[0][0].update(50000,1,1);
    samples[0][0].update(100000,150000001,960001);
    startCpuGovernor();startCpuGovernor();
    assert(exits==1 && releases==2 && yoga_cpu_snapshot(0)==Halted);
    assert(live.sets==2 && yoga_cpu_snapshot(7)==live.level(0,2));
    assert(yoga_cpu_snapshot(4)==yoga_cpu_snapshot(7) && yoga_cpu_snapshot(5)==Unknown);
    assert(yoga_cpu_snapshot(1)==((1u<<31)|(450u<<20)));
    puts("PASS CPUCP SCMI v2/v3/v4, paged per-cluster OPPs, AMU expiry, thermal clamps, "
         "readback, channel faults, shutdown and map release");
}
