// SPDX-License-Identifier: MIT
// 83ED boot mode only. No switch to a new mode, gate vote, ICC request,
// SMMU configuration, register probing outside the board description or
// secret physical-to-IOVA fallback. Acquired on the display workloop.
#pragma once
#include "YogaMdssBuffers.h"
#include "YogaHamoaDma.h"
#ifndef YOGA_DPU_BUFFER_FIXTURE
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOLib.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/c++/OSData.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <kern/clock.h>
#endif

extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *,uint32_t *,uint64_t *);
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *,uint32_t,uint64_t *);

namespace yoga::dpu::hamoa {
bool firmwareCurrent(uint64_t address);
enum class Resource : unsigned {
    None, Unpublished, Ambiguous, WrongBoard, OpenBusy, MissingPolicy, NoRoot, NoTimer,
    WaitingPower, NoPower, NoClocks, ClockOff, WrongDisplay, NoCounter, NoDomain,
    NoBuffers, NotBootPlanes, Timing, Native, Draining, Quarantined, Released
};

struct BootMode {
    // /arm-io/yoga-mdss, not the parent's GIC ranges. Do not pass DT data
    // to an address constructor. Only the allowlisted constants below map.
    static constexpr uint64_t blocks[]={0xae01000,0x8f000,0xaea0000,0x200,0xaea0400,0xc00};
    static constexpr uint64_t clocks[]={0xaf08000,0x2000,0x127000,0x1000};
    static constexpr uint32_t topology[]={1,3,5,0,1},stream[]={0x1c00,2};
    static constexpr char compatible[]="lenovo,yoga-slim7x-mdss";

    static bool matches(IORegistryEntry *n,const char *name,const void *bytes,unsigned length) {
        if(!n) return false;
        auto *v=OSDynamicCast(OSData,n->getProperty(name));
        return v && v->getLength()==length && v->getBytesNoCopy() &&
               !memcmp(v->getBytesNoCopy(),bytes,length);
    }
    static bool board(IOService *nub) {
        return nub && OSDynamicCast(IOPlatformDevice,nub) && !nub->isInactive() &&
            !nub->getProperty("reg") && !nub->getProperty("ranges") && !nub->getDeviceMemoryCount() &&
            matches(nub,"compatible",compatible,sizeof(compatible)) &&
            matches(nub,"dpu-topology",topology,sizeof(topology)) &&
            matches(nub,"mdss-stream",stream,sizeof(stream)) &&
            matches(nub,"yoga-mdss-mmio",blocks,sizeof(blocks)) &&
            matches(nub,"mdss-clock-ro",clocks,sizeof(clocks));
    }
    static bool sleepDisabled() {
        auto *n=IORegistryEntry::fromPath("/defaults",gIODTPlane);
        const uint32_t disabled=1;
        const bool ok=matches(n,"sleep-disabled",&disabled,sizeof(disabled));
        if(n) n->release();
        return ok;
    }
    static IOMemoryMap *map(const uint64_t *pair,bool writable=false) {
        auto *m=IODeviceMemory::withRange(pair[0],pair[1]);
        if(!m) return nullptr;
        const IOOptionBits opts=IOOptionBits(kIOMapAnywhere)|IOOptionBits(kIOMapInhibitCache)|
                                (writable?0u:IOOptionBits(kIOMapReadOnly));
        IOMemoryMap *v=m->map(opts);
        m->release();
        if(!v) return nullptr;
        IOByteCount span=0;
        const auto flags=v->getMapOptions();
        const uintptr_t address=v->getVirtualAddress();
        if(!address || address>UINTPTR_MAX-pair[1] || ((address^pair[0])&4095u) ||
           v->getAddressTask()!=kernel_task || v->getLength()!=pair[1] ||
           v->getPhysicalSegment(0,&span,kIOMemoryMapperNone)!=pair[0] || span<pair[1] ||
           (flags&kIOMapCacheMask)!=kIOMapInhibitCache || bool(flags&kIOMapReadOnly)==writable) {
            v->release();
            return nullptr;
        }
        return v;
    }
    static bool read(const volatile uint32_t *address,uint32_t &out) {
        uint64_t esr=0;
        return yoga_safe_mmio_rd32(address,&out,&esr) && !esr;
    }
    static bool word(IOMemoryMap *v,uint32_t off,uint32_t &value) {
        return v && !(off&3u) && uint64_t(off)+4<=v->getLength() &&
               read(reinterpret_cast<const volatile uint32_t *>(v->getVirtualAddress()+off),value) &&
               value!=UINT32_MAX;
    }
    // Linux dispcc-x1e80100.c, gcc-x1e80100.c and gdsc.c. CBCR bit 31
    // must be clear AND the enable bit asserted. Check MDSS GDSC both sides.
    static bool running(IOMemoryMap *disp,IOMemoryMap *gcc) {
        uint32_t state;
        auto on=[&] {return word(disp,0x1000,state) && (state&0x80000000u);};
        if(!on() || !word(gcc,0xc,state) || (state&0x80000001u)!=1) return false;
        constexpr unsigned branches[]={0xa8,0xc,0x18,0x24,0x98,0x9c,0x94};
        for(auto off:branches)
            if(!word(disp,off,state) || (state&0x80000001u)!=1) return false;
        return on();
    }
};

class HamoaPanel final {
    IOService *nub{}, *display{};
    IOPMrootDomain *root{};
    IOPMDriverAssertionID assertion{};
    IONotifier *sleep{};
    IOTimerEventSource *timer{};
    IOWorkLoop *loop{};
    IOMemoryMap *mdp{}, *ahb{}, *link{}, *disp{}, *gcc{}, *firmware{};
    IOMapper *mapper{};
    DmaWindow window{};
    DisplayBuffers buffers{};
    Binding grant{};
    Beam baseline{};
    scanout::Backing backing{};
    uint64_t serial{},console{};
    uint32_t live{},closing{},attempt{},history{},published{},drained{},halted{};
    uint32_t standby{},systemStop{};
    bool pause{},wake{};
    bool opened{},pinned{},connected{},mapperOpen{},dma{},failed{};
    Resource state{};
    void *sleepRef{};
    static constexpr auto idleBit=kIOPMDriverAssertionPreventSystemIdleSleepBit;

    void report(Resource r) {
        if(state==r) return;
        state=r;
        if((r>=Resource::Unpublished && r<=Resource::NotBootPlanes && r!=Resource::WaitingPower)
           || r==Resource::Quarantined) history=(unsigned(r)<<8)|(window.reason()<<16)|(buffers.reason()<<24);
        __atomic_store_n(&published,history|unsigned(r),__ATOMIC_RELEASE);
        IOLog("Yoga MDSS: stage=%u epoch=%llu native=%u dma=%u\n",
              unsigned(r),(unsigned long long)grant.epoch,unsigned(dma && connected),window.reason());
    }
    bool stopping() const { return __atomic_load_n(&closing,__ATOMIC_ACQUIRE)!=0; }
    bool revoked() const {
        return failed || __atomic_load_n(&systemStop,__ATOMIC_ACQUIRE) ||
               __atomic_load_n(&halted,__ATOMIC_ACQUIRE);
    }
    bool owns() const {
        return opened && nub && !nub->isInactive() && nub->isOpen(display) && !failed &&
               !__atomic_load_n(&halted,__ATOMIC_ACQUIRE);
    }
    bool powered() const {
        return owns() && root && assertion && !root->isInactive() &&
            root->getPMAssertionLevel(idleBit)==kIOPMDriverAssertionLevelOn &&
            (stopping() || (!display->isInactive() && display->getPowerState()==1));
    }
    bool clocked() const { return powered() && BootMode::running(disp,gcc); }
    bool domainCurrent() const {
        return !dma || ((!mapper || (mapperOpen && mapper->isOpen(display))) && buffers.current());
    }
    bool pin(const Binding &b,Use use,uint32_t address) {
        if(!loop || !loop->inGate() || pinned || !b.epoch || b.epoch!=grant.epoch || b.held!=grant.held ||
           (stopping() && (use==Use::Observe || use==Use::Inspect ||
                            (use==Use::Program && address!=grant.boot.iova)))) return false;
        const bool clocks=clocked();
        // Timing-only reads never touch a display buffer. Verify the DMA
        // domain at every inspection, program and latch, not at every word.
        if(!clocks || (use!=Use::Observe && !domainCurrent())) {
            failed=true;
            history=(unsigned(clocks?Resource::NoDomain:Resource::ClockOff)<<8)|(window.reason()<<16);
            __atomic_store_n(&published,history|unsigned(Resource::Quarantined),__ATOMIC_RELEASE);
            return false;
        }
        if(use==Use::Program && (buffers.writing() ||
           (address!=grant.boot.iova && !buffers.consume(address)))) return false;
        pinned=true;
        return true;
    }
    bool prepareBoot(uint64_t epoch,uint32_t front) {
        if(!pinned || !connected || !dma || epoch!=grant.epoch || grant.held!=BootPresent ||
           buffers.writing() || !validGop(console,firmware) || !owns()) return false;
        const uint32_t *src=nullptr;
        const uintptr_t dst=firmware->getVirtualAddress();
        for(unsigned i=0;i<3;++i) {
            const auto &slot=backing.slots[i];
            if(slot.iova!=front) continue;
            if(slot.iova!=grant.slot[i].iova || slot.bytes!=kBytes || !slot.cpu ||
               !xr10::Frame::distinct(uintptr_t(slot.cpu),kBytes,dst,kBytes)) return false;
            src=slot.cpu;
            break;
        }
        if(!src) return false;
        // The retained boot mapping is WC or uncached, as established at
        // startHardware. Use aligned writes, not reads from the GOP aperture.
        auto *out=reinterpret_cast<volatile uint32_t *>(dst);
        for(unsigned row=0;row<kBytes/kPitch;++row) {
            if(__atomic_load_n(&halted,__ATOMIC_ACQUIRE)) return false;
            for(unsigned x=0;x<kPitch/4;++x) *out++=*src++;
        }
#if defined(__aarch64__)
        __asm__ volatile("dsb sy" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
        return owns() && validGop(console,firmware);
    }
    Platform port() {
        return {this,
            [](void *p,const Binding &b,Use u,uint32_t addr) {
                return static_cast<HamoaPanel *>(p)->pin(b,u,addr);
            },
            [](void *p,uint64_t epoch) {
                auto &s=*static_cast<HamoaPanel *>(p);
                return s.pinned && s.grant.epoch==epoch && !s.failed &&
                       !__atomic_load_n(&s.halted,__ATOMIC_ACQUIRE);
            },
            [](void *p,uint64_t epoch) {
                auto &s=*static_cast<HamoaPanel *>(p);
                bool ok=s.pinned && s.grant.epoch==epoch && !s.failed &&
                        !__atomic_load_n(&s.halted,__ATOMIC_ACQUIRE);
                s.pinned=false;
                return ok;
            },
            [](void *) -> uint64_t {
                uint64_t ns=0;
                absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
                return ns;
            },
            // Nothing in a PM request or clock failure proves fetch stopped.
            [](void *,uint64_t) { return false; },
            BootMode::read,
            [](void *ctx,volatile uint32_t *word,uint32_t value) {
                auto &s=*static_cast<HamoaPanel *>(ctx);
                if(!s.pinned || !s.dma || !s.mdp || s.failed || s.grant.held!=BootPresent ||
                   __atomic_load_n(&s.halted,__ATOMIC_ACQUIRE)) return false;
                auto *base=reinterpret_cast<volatile uint32_t *>(s.mdp->getVirtualAddress());
                if(word==base+0x15018/4) {
                    if(value!=3) return false;
                } else if((word!=base+0x4014/4 && word!=base+0x6014/4) ||
                          (value!=s.grant.boot.iova && value!=s.grant.slot[0].iova &&
                           value!=s.grant.slot[1].iova && value!=s.grant.slot[2].iova)) return false;
                uint64_t esr=0;
                return yoga_safe_mmio_wr32(word,value,&esr) && !esr;
            },
            [](void *ctx,uint64_t epoch,uint32_t front) {
                return static_cast<HamoaPanel *>(ctx)->prepareBoot(epoch,front);
            }};
    }
    static bool begin(void *arg,uint64_t epoch,unsigned slot) {
        auto &s=*static_cast<HamoaPanel *>(arg);
        return !s.stopping() && s.connected && epoch==s.grant.epoch && s.owns() &&
               s.dma && s.buffers.begin(slot);
    }
    static bool end(void *arg,uint64_t epoch,unsigned slot,bool commit) {
        auto &s=*static_cast<HamoaPanel *>(arg);
        const bool current=epoch==s.grant.epoch && !s.stopping() && s.owns();
        return s.buffers.end(slot,commit && current) && current;
    }
    bool bind(bool native) {
        grant.held=native?BootPresent:BootTiming;
        if(!clocked() || !domainCurrent() || stopping()) return false;
        const bool ok=scanout::bindPanel(grant,port(),mdp,ahb,link,native?&backing:nullptr);
        connected=scanout::boundEpoch()==grant.epoch;
        return ok && connected;
    }
    bool releaseDma() {
        if(!buffers.close()) return false;
        if(mapperOpen) {mapper->close(display);mapperOpen=false;}
        if(mapper) {mapper->release();mapper=nullptr;}
        window.close();
        dma=false;
        return true;
    }
    Resource allocate() {
        uint32_t left=0,right=0;
        if(!clocked() || !BootMode::word(mdp,0x4014,left) || !BootMode::word(mdp,0x6014,right) ||
           !left || left!=right || (left&4095u)) return Resource::NotBootPlanes;
        // The XNU mapper lookup can wait forever on a bare phandle. Accept
        // only an already published, dedicated, exclusively openable instance.
        OSObject *parent=nub->copyProperty("iommu-parent");
        IdentityDomain identity{};
        if(parent) {
            mapper=OSDynamicCast(IOMapper,parent);
            if(!mapper) {parent->release();return Resource::NoDomain;}
            if(mapper->getProvider()!=nub || !(mapperOpen=mapper->open(display)))
                return Resource::NoDomain;
        } else if(left!=console || !window.acquire(nub,grant.epoch,console,identity,display))
            return Resource::NoDomain;
        if(!buffers.open(mapper,mapper?nullptr:&identity,nub,console,{left,kBytes},grant,backing))
            return Resource::NoBuffers;
        dma=true;
        backing.owner=this;
        backing.begin=begin;
        backing.end=end;
        return Resource::Native;
    }
    void setup() {
        if(revoked() || !powered() || !BootMode::board(nub) || !BootMode::sleepDisabled() ||
           !firmwareCurrent(console)) {
            refuse(Resource::NoPower); return;
        }
        disp=BootMode::map(BootMode::clocks);
        gcc=BootMode::map(BootMode::clocks+2);
        if(!disp || !gcc) {refuse(Resource::NoClocks);return;}
        if(!clocked()) {refuse(Resource::ClockOff);return;}
        mdp=BootMode::map(BootMode::blocks);
        ahb=BootMode::map(BootMode::blocks+2);
        link=BootMode::map(BootMode::blocks+4);
        if(!mdp || !ahb || !link || serial>UINT64_MAX-3) {refuse(Resource::WrongDisplay);return;}
        grant={console,++serial,BootTiming,522540000,{},{}};
        if(!bind(false)) {refuse(Resource::NoCounter);return;}
        // Measure actual activity independently from the software heartbeat.
        // The firmware presentation path remains live during this interval.
        if(dp3::sampleTiming(grant.epoch,baseline)!=Status::Ready ||
           timer->setTimeoutMS(1020)!=kIOReturnSuccess) refuse(Resource::NoCounter);
    }
    void calibrate() {
        Beam last{};
        const auto status=dp3::sampleTiming(grant.epoch,last);
        if((status==Status::Busy || status==Status::Unstable) && ++attempt<=4 &&
           timer->setTimeoutMS(3)==kIOReturnSuccess) return;
        attempt=0;
        if(status!=Status::Ready || last.hz!=baseline.hz || last.ns<=baseline.ns ||
           panel::measure(last.hz,last.frame-baseline.frame,last.ns-baseline.ns).status!=Status::Ready) {
            refuse(Resource::NoCounter);return;
        }
        baseline={};
        // A matching, advancing DP3+INTF5 timing is mandatory before any
        // attempt to inspect an already configured display DMA domain.
        if(!scanout::unbindPanel(grant.epoch)) {refuse(Resource::NoCounter);return;}
        connected=false;
        grant.epoch=++serial;
        const auto route=allocate();
        if(route==Resource::Native) {
            mdp->release();
            mdp=BootMode::map(BootMode::blocks,true);
            if(mdp && bind(true)) {report(Resource::Native);return;}
            if(connected || failed) {refuse(Resource::NotBootPlanes);return;}
            if(mdp) mdp->release();
            mdp=BootMode::map(BootMode::blocks);
        }
        report(route==Resource::Native?Resource::NotBootPlanes:route);
        if(!releaseDma()) {refuse(Resource::Quarantined);return;}
        grant={console,++serial,BootTiming,522540000,{},{}};
        if(mdp && bind(false)) {report(Resource::Timing);return;}
        refuse(Resource::NoCounter);
    }
    static IOReturn power(void *ctx,void *,UInt32 msg,IOService *,void *arg,vm_size_t size) {
        if(msg!=kIOMessageSystemWillSleep && msg!=kIOMessageSystemWillPowerOff &&
           msg!=kIOMessageSystemWillRestart && msg!=kIOMessageSystemPagingOff)
            return kIOReturnSuccess;
        auto &s=*static_cast<HamoaPanel *>(ctx);
        // Logical display idle is reversible. A system transition permanently
        // disallows reacquiring this boot mode, also while the panel is parked.
        __atomic_store_n(&s.systemStop,1u,__ATOMIC_RELEASE);
        if(!s.active() || __atomic_load_n(&s.drained,__ATOMIC_ACQUIRE)) return kIOReturnSuccess;
        __atomic_store_n(&s.closing,1u,__ATOMIC_RELEASE);
        if(msg==kIOMessageSystemWillSleep && arg && size>=sizeof(IOPowerStateChangeNotification)) {
            auto *n=static_cast<IOPowerStateChangeNotification *>(arg);
            void *empty=nullptr;
            if(n->powerRef && __atomic_compare_exchange_n(&s.sleepRef,&empty,n->powerRef,false,
                                                         __ATOMIC_RELEASE,__ATOMIC_RELAXED))
                n->returnValue=200000; // async acknowledgement, bounded by PM
        }
        // XNU accepts delayed acknowledgement for sleep only. Legacy halt
        // notifications are synchronous. Never wait on the display workloop
        // itself, nor call remove() on our notifier from this callback.
        const bool scheduled=s.timer && s.timer->setTimeoutMS(1)==kIOReturnSuccess;
        if(scheduled && msg==kIOMessageSystemWillSleep) return kIOReturnSuccess;
        if(scheduled && s.loop && !s.loop->inGate() && !s.loop->onThread()) {
            for(unsigned n=0;n<120;++n) {
                if(__atomic_load_n(&s.drained,__ATOMIC_ACQUIRE)) return kIOReturnSuccess;
                IOSleep(1);
            }
        }
        // Do not allow a delayed timer to touch gated registers after
        // shutdown. Keep wired buffers if the boot latch was not proved.
        if(!__atomic_load_n(&s.drained,__ATOMIC_ACQUIRE)) {
            __atomic_store_n(&s.halted,1u,__ATOMIC_RELEASE);
            __atomic_store_n(&s.published,unsigned(Resource::Quarantined),__ATOMIC_RELEASE);
            s.acknowledge();
        }
        return kIOReturnSuccess;
    }
    void acknowledge() {
        auto *ref=__atomic_exchange_n(&sleepRef,nullptr,__ATOMIC_ACQ_REL);
        if(ref) acknowledgeSleepWakeNotification(ref);
    }
    static void clearMap(IOMemoryMap *&v) {if(v) v->release(); v=nullptr;}
    void refuse(Resource r) { pause=wake=false; report(r); drain(); }
    void drain() {
        __atomic_store_n(&closing,1u,__ATOMIC_RELEASE);
        if(connected && !scanout::unbindPanel(grant.epoch)) {
            if(!failed && ++attempt<=80 && timer && timer->setTimeoutMS(1)==kIOReturnSuccess) {
                report(Resource::Draining);
                return;
            }
            // Preserve descriptors, owner and wired memory on unknown latch.
            failed=true;
            report(Resource::Quarantined);
            __atomic_store_n(&drained,1u,__ATOMIC_RELEASE);
            acknowledge();
            return;
        }
        connected=false;
        if(!releaseDma()) {
            failed=true;report(Resource::Quarantined);
            __atomic_store_n(&drained,1u,__ATOMIC_RELEASE);
            acknowledge();return;
        }
        clearMap(link);clearMap(ahb);clearMap(mdp);clearMap(gcc);clearMap(disp);
        __atomic_store_n(&drained,1u,__ATOMIC_RELEASE);
        acknowledge();
        if(timer) timer->cancelTimeout();
        if(root && assertion) root->releasePMAssertion(assertion);
        assertion=0;
        const bool canPark=pause && owns() && !scanout::boundEpoch();
        if(opened) {
            if(nub->isOpen(display)) nub->close(display);
            opened=false;
        }
        // Unbind has positively restored GOP. No display DMA, clock maps,
        // board claim or power assertion survive logical idle. Keep only
        // identity references, the idle timer and the system veto notifier.
        if(canPark && !revoked()) {
            __atomic_store_n(&standby,1u,__ATOMIC_RELEASE);
            __atomic_store_n(&live,0u,__ATOMIC_RELEASE);
            report(Resource::Released);
            if(wake) resume();
            return;
        }
        release();
    }
    void release() {
        pause=wake=false;
        __atomic_store_n(&standby,0u,__ATOMIC_RELEASE);
        if(sleep) {sleep->remove();sleep=nullptr;}
        if(timer) {
            timer->cancelTimeout();
            loop->removeEventSource(timer);
            timer->release();
            timer=nullptr;
        }
        clearMap(firmware);
        if(nub) {nub->release();nub=nullptr;}
        if(display) {display->release();display=nullptr;}
        if(loop) {loop->release();loop=nullptr;}
        root=nullptr;
        __atomic_store_n(&live,0u,__ATOMIC_RELEASE);
        report(Resource::Released);
    }
    static void tick(OSObject *,IOTimerEventSource *);
    void run() {
        if(!active() || __atomic_load_n(&halted,__ATOMIC_ACQUIRE)) return;
        if(stopping()) {drain();return;}
        if(revoked()) {stop();return;}
        if(connected) {if(baseline.generation) calibrate();return;}
        if(!powered() && ++attempt<40 && timer->setTimeoutMS(10)==kIOReturnSuccess) return;
        attempt=0;
        setup();
    }
    static bool validGop(uint64_t address,IOMemoryMap *gop) {
        IOByteCount span=0;
        if(!address || !gop) return false;
        const auto type=gop->getMapOptions()&kIOMapCacheMask;
        const auto va=gop->getVirtualAddress();
        return (type==kIOMapInhibitCache || type==kIOMapWriteCombineCache) &&
               va && !(va&4095u) && va<=UINTPTR_MAX-kBytes && gop->getAddressTask()==kernel_task &&
               gop->getLength()==kBytes && !(address&4095u) && !(gop->getMapOptions()&kIOMapReadOnly) &&
               gop->getPhysicalSegment(0,&span,kIOMemoryMapperNone)==address && span>=kBytes &&
               firmwareCurrent(address);
    }
    bool findBoard(IOService *expected=nullptr) {
        auto *dict=IOService::nameMatching("yoga-mdss");
        if(!dict) {report(Resource::Unpublished);return false;}
        auto *iter=IOService::getMatchingServices(dict);
        dict->release();
        auto *tree=IORegistryEntry::fromPath("/arm-io",gIODTPlane);
        unsigned found=0;
        IOService *selected=nullptr;
        if(iter) {
            while(auto *obj=iter->getNextObject()) {
                auto *n=OSDynamicCast(IOService,obj);
                if(!n || !tree || n->getParentEntry(gIODTPlane)!=tree) continue;
                if(!found++) {selected=n;selected->retain();}
            }
            iter->release();
        }
        if(tree) tree->release();
        if(!found) {report(Resource::Unpublished);return false;}
        if(found!=1 || (expected && selected!=expected) || !BootMode::board(selected)) {
            selected->release();
            report(found!=1?Resource::Ambiguous:Resource::WrongBoard);
            return false;
        }
        if(expected) selected->release();
        else nub=selected;
        return true;
    }
    void claim() {
        attempt=0;
        baseline={};
        __atomic_store_n(&drained,0u,__ATOMIC_RELEASE);
        __atomic_store_n(&closing,0u,__ATOMIC_RELEASE);
        __atomic_store_n(&live,1u,__ATOMIC_RELEASE);
        __atomic_store_n(&standby,0u,__ATOMIC_RELEASE);
        if(revoked()) {refuse(Resource::NoPower);return;}
        if(!BootMode::sleepDisabled()) {refuse(Resource::MissingPolicy);return;}
        if(nub->isOpen() || !(opened=nub->open(display))) {refuse(Resource::OpenBusy);return;}
        if(!root || root!=IOService::getPMRootDomain() || root->isInactive()) {refuse(Resource::NoRoot);return;}
        if(!timer) {
            timer=IOTimerEventSource::timerEventSource(display,tick);
            if(!timer) {refuse(Resource::NoTimer);return;}
            if(loop->addEventSource(timer)!=kIOReturnSuccess) {
                timer->release();timer=nullptr;refuse(Resource::NoTimer);return;
            }
        }
        if(!sleep) sleep=registerPrioritySleepWakeInterest(power,this);
        if(!sleep) {refuse(Resource::NoPower);return;}
        assertion=root->createPMAssertion(idleBit,kIOPMDriverAssertionLevelOn,display,
            "org.unixnu.hamoa.mdss.active-scanout");
        if(!assertion) {refuse(Resource::NoPower);return;}
        report(Resource::WaitingPower);
        if(timer->setTimeoutMS(10)!=kIOReturnSuccess) refuse(Resource::NoTimer);
    }
    void resume() {
        if(!parked() || active() || state!=Resource::Released || !pause || !wake) return;
        if(revoked() || !__atomic_load_n(&drained,__ATOMIC_ACQUIRE) || scanout::boundEpoch() ||
           !display || display->isInactive() || !loop || !loop->inGate() ||
           loop!=display->getWorkLoop() || !sleep || !timer || !nub ||
           !validGop(console,firmware) || !findBoard(nub)) {release();return;}
        pause=wake=false;
        // getPowerState() can still be zero in setPowerState(1). The normal
        // startup timer waits for ordinal 1 and the new PM assertion before
        // reading clocks or registers, then repeats timing and DMA validation.
        claim();
    }
public:
    uint32_t status() const {return __atomic_load_n(&published,__ATOMIC_ACQUIRE);}
    bool active() const { return __atomic_load_n(&live,__ATOMIC_ACQUIRE)!=0; }
    bool parked() const { return __atomic_load_n(&standby,__ATOMIC_ACQUIRE)!=0; }
    void stop(IOService *owner=nullptr) {
        if(owner && owner!=display) return;
        pause=wake=false;
        if(parked()) release();
        else if(active() && !stopping()) drain();
    }
    void logicalPower(IOService *owner,IOMemoryMap *gop,bool on) {
        if(!owner || owner!=display || !loop || !loop->inGate()) return;
        if(!firmware || gop!=firmware || revoked()) {stop(owner);return;}
        wake=on;
        if(on) {if(pause && parked()) resume();return;}
        if(!active() || stopping()) return;
        // WaitingPower includes the read-only calibration window. An idle
        // transition there must restart the entire measurement on wake,
        // whether this is the first claim or a subsequent one. As for an
        // active session, only drain() can park after a confirmed unbind.
        pause=owns() && (state==Resource::Native || state==Resource::Timing ||
                         (state==Resource::WaitingPower && !dma));
        drain();
    }
    void start(IOService *fb,uint64_t address,IOMemoryMap *gop) {
        if(active() || parked() || __atomic_load_n(&systemStop,__ATOMIC_ACQUIRE) ||
           __atomic_load_n(&halted,__ATOMIC_ACQUIRE) || !fb || fb->isInactive() ||
           !address || !fb->getWorkLoop()) return;
        history=0;
        if(!validGop(address,gop)) {report(Resource::WrongDisplay);return;}
        if(!findBoard()) return;
        display=fb;
        display->retain();
        firmware=gop;
        firmware->retain();
        loop=fb->getWorkLoop();
        loop->retain();
        console=address;
        root=IOService::getPMRootDomain();
        failed=pause=wake=false;
        claim();
    }
};

inline HamoaPanel bootPanel{};
inline void HamoaPanel::tick(OSObject *,IOTimerEventSource *sender) {
    if(sender==bootPanel.timer) bootPanel.run();
}
} // namespace yoga::dpu::hamoa
