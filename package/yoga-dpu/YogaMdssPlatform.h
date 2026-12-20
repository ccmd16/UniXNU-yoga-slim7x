// SPDX-License-Identifier: MIT
// 83ED boot mode only. No switch to a new mode, gate vote, ICC request,
// stream reassignment, register probing outside the board description or
// secret physical-to-IOVA fallback. Acquired on the display workloop.
#pragma once
#include "YogaMdssBuffers.h"
#include "YogaDpuSmmu.h"
#include "YogaVigScanout.h"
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
    // Stable fb_gate identifiers. Do not derive an MMIO address from a
    // telemetry field. Only the existing two read-only windows are used.
    enum class Gate : uint8_t {
        Ready, Power, GdscBefore, GccHfAxi, Ahb, Mdp, MdpLut, Vsync,
        Dp3Link, Dp3Intf, Dp3Pixel0, GdscAfter
    };
    enum class Reason : uint8_t { Ready, Power, Read, DomainOff, NotEnabled, Halted };
    enum : uint32_t { Hwcg=1u<<18, FsmOn=1u<<19, VsyncOff=1u<<28,
                      VsyncRead=1u<<29, Dp3Shared=1u<<30, CounterEnabled=1u<<31 };
    struct Clocks {
        Gate gate=Gate::Ready;
        Reason why=Reason::Ready;
        uint32_t flags=0;
        bool ready() const {return why==Reason::Ready;}
        bool settling() const {return why==Reason::Halted || why==Reason::DomainOff;}
        uint32_t packed() const {return unsigned(gate)|(unsigned(why)<<4)|flags;}
    };
    // Linux drivers/clk/qcom/{gcc-x1e80100,dispcc-x1e80100,clk-branch,gdsc}.c
    // clk_branch2_check_halt accepts CLK_OFF=0 or NOC_FSM_STATUS=ON.
    // GCC DISP HF AXI is HALT_SKIP with HWCG at bit 1. Inherited firmware
    // must still explicitly enable it. Only this branch may idle under HWCG.
    static Clocks running(IOMemoryMap *disp,IOMemoryMap *gcc) {
        constexpr struct {Gate gate; uint16_t off;} checks[]={
            {Gate::GdscBefore,0x1000}, {Gate::GccHfAxi,0x0c}, {Gate::Ahb,0xa8},
            {Gate::Mdp,0x0c},
            {Gate::Dp3Link,0x98}, {Gate::Dp3Intf,0x9c}, {Gate::Dp3Pixel0,0x94},
            {Gate::GdscAfter,0x1000}
        };
        uint32_t flags=0;
        for(const auto &c:checks) {
            const bool axi=c.gate==Gate::GccHfAxi;
            uint32_t state=0;
            if(!word(axi?gcc:disp,c.off,state)) return {c.gate,Reason::Read,flags};
            const auto detail=flags|((state>>28)<<12)|((state&3u)<<16);
            const bool high=state>>31;
            if(c.gate==Gate::GdscBefore || c.gate==Gate::GdscAfter) {
                if(!high) return {c.gate,Reason::DomainOff,detail};
                continue;
            }
            // DPTX3 LINK, LINK_INTF and PIXEL0 are branch2 clocks. Accept
            // inherited running hardware without requiring a local vote.
            // A halted branch still blocks access to the DP3 registers.
            if(!(state&1u)) {
                if(c.gate!=Gate::Dp3Link && c.gate!=Gate::Dp3Intf && c.gate!=Gate::Dp3Pixel0)
                    return {c.gate,Reason::NotEnabled,detail};
                flags|=Dp3Shared;
            }
            const bool hwcg=axi && (state&2u);
            if(hwcg) flags|=Hwcg;
            if(!high) continue;
            if(((state>>28)&7u)==2u) flags|=FsmOn;
            else if(!hwcg) return {c.gate,Reason::Halted,detail};
        }
        return {Gate::Ready,Reason::Ready,flags};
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
    DpuSmmu smmu{};
    VigScanout vig{};
    OSObject *scanSurface{}, *candidate{};
    using Result=VigScanout::Result;
    bool direct{},adopting{},checking{},returning{};
    uint32_t checkFrame{};
    uint32_t installed{},flips{},restores{},fault{},cause{};
    uint64_t badAddress{};
    void recordCB() {
        if(smmu.reason()) __atomic_store_n(&cause,smmu.reason(),__ATOMIC_RELEASE);
        if(smmu.fsr()) {
            __atomic_store_n(&badAddress,smmu.far(),__ATOMIC_RELEASE);
            __atomic_store_n(&fault,smmu.fsr(),__ATOMIC_RELEASE);
        }
    }
    Result returnGop() {
        if(!vig.valid) return Result::Visible;
        if(!clocked() || !validGop(console,firmware)) return Result::Fault;
        const bool moved=vig.dirty || vig.front!=vig.boot;
        const auto result=vig.restore(*this);
        returning=result==Result::Pending;
        if(result!=Result::Visible) return result;
        if(moved) __atomic_add_fetch(&restores,1u,__ATOMIC_RELAXED);
        smmu.discard();
        if(scanSurface) {scanSurface->release();scanSurface=nullptr;}
        if(candidate) {candidate->release();candidate=nullptr;}
        return Result::Visible;
    }
    Result dropCB() {
        direct=adopting=checking=false;
        recordCB();
        const auto result=returnGop();
        if(result==Result::Fault && !clockDenied) vigFault();
        if(result!=Result::Visible) return result;
        const bool closed=smmu.close();
        recordCB(); // include faults first observed while restoring the bank
        if(!closed) return Result::Fault;
        vig={};
        return Result::Visible;
    }
    DisplayBuffers buffers{};
    Binding grant{};
    Beam baseline{};
    scanout::Backing backing{};
    uint64_t serial{},console{};
    uint32_t live{},closing{},attempt{},history{},published{},drained{},halted{};
    uint32_t standby{},systemStop{},gateReport{},clockRetry{};
    bool pause{},wake{},clockDenied{},probeReadDenied{};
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
              unsigned(r),(unsigned long long)grant.epoch,unsigned(direct || (dma && connected)),smmu.held()?smmu.reason():window.reason());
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
    // The display workloop is the only writer. The log thread only reads
    // the last complete word. Closing a failed session preserves the cause.
    static constexpr uint32_t kTimingMask=31u<<20, kReservation=1u<<25,
                              kReservationChecked=1u<<26, kChecked=1u<<27;
    void timingIssue(Status status) {
        const uint32_t old=clockStatus();
        if(status!=Status::Ready && !(old&kTimingMask))
            __atomic_store_n(&gateReport,old|((unsigned(status)+1u)<<20),__ATOMIC_RELEASE);
    }
    BootMode::Clocks checkClocks() {
        const auto result=powered()?BootMode::running(disp,gcc):
            BootMode::Clocks{BootMode::Gate::Power,BootMode::Reason::Power};
        const auto previous=clockStatus();
        const auto next=(previous&~0x3ffffu)|kChecked|(clockRetry<<8)|result.packed();
        if(previous!=next) __atomic_store_n(&gateReport,next,__ATOMIC_RELEASE);
        return result;
    }
    bool clocked() {
        // A failed gate check after acquisition ends the claim. In particular,
        // a fallback timing-only bind must not retry the failed register.
        if(!clockDenied && checkClocks().ready()) return true;
        clockDenied=true;
        return false;
    }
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
            },
            [](void *ctx,Status status) {
                auto &s=*static_cast<HamoaPanel *>(ctx);
                if(status==Status::ReadFailed) s.probeReadDenied=true;
                s.timingIssue(status);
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
        if(!clocked()) return Resource::ClockOff;
        if(!BootMode::word(mdp,0x4014,left) || !BootMode::word(mdp,0x6014,right))
            return Resource::WrongDisplay;
        if(!left || left!=right || (left&4095u)) return Resource::NotBootPlanes;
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
    Status ensureCounters() {
        // The timing provider probes during bindPanel(), before the first
        // explicit sampleTiming(). Enable only the running INTF5 engine.
        constexpr uint32_t enable=0x390a8;
        uint32_t value=0;
        if(!rd(enable,value)) return Status::ReadFailed;
        if((value&3u)==3u) return Status::Ready;
        if(!rd(0x39000,value)) return Status::ReadFailed;
        if(!(value&1u)) return Status::Fingerprint;
        clearMap(mdp);
        mdp=BootMode::map(BootMode::blocks,true);
        if(!mdp || stopping() || revoked() || !clocked() || !firmwareCurrent(console) ||
           !wr(enable,3)) return Status::ReadFailed;
        barrier();
        if(!rd(enable,value)) return Status::ReadFailed;
        if((value&3u)!=3u) return Status::CountersOff;
        __atomic_fetch_or(&gateReport,BootMode::CounterEnabled,__ATOMIC_RELEASE);
        clearMap(mdp);
        mdp=BootMode::map(BootMode::blocks);
        return mdp?Status::Ready:Status::ReadFailed;
    }
    void setup() {
        if(revoked() || !powered() || !BootMode::board(nub) || !BootMode::sleepDisabled() ||
           !firmwareCurrent(console)) {
            refuse(Resource::NoPower); return;
        }
        if(!disp && !gcc) {
            auto *parent=nub->copyProperty("iommu-parent");
            if(parent) parent->release();
            else {
                const unsigned evidence=kReservationChecked|
                    (DisplayBuffers::hasReservation(console)?kReservation:0u);
                __atomic_store_n(&gateReport,evidence,__ATOMIC_RELEASE);
            }
            disp=BootMode::map(BootMode::clocks);
            gcc=BootMode::map(BootMode::clocks+2);
        }
        if(!disp || !gcc) {refuse(Resource::NoClocks);return;}
        const auto clocks=checkClocks();
        if(!clocks.ready()) {
            // Asynchronous, cold acquisition only. Recheck ownership,
            // policy and both GDSC samples before mapping MDP/DP3. Do not
            // retry lost enables, failed reads or a live session.
            if(clocks.settling() && clockRetry<4 && !stopping() && !revoked() &&
               timer->setTimeoutMS(1)==kIOReturnSuccess) {
                ++clockRetry;
                return;
            }
            refuse(Resource::ClockOff);return;
        }
        // eDP video timing comes from DP3. Observe VSYNC once per
        // acquisition, without making an optional clock a hard gate.
        uint32_t vsync=0,observation=0;
        if(!BootMode::word(disp,0x24,vsync)) observation=BootMode::VsyncRead;
        else if(!(vsync&1u) || ((vsync>>31) && ((vsync>>28)&7u)!=2u)) observation=BootMode::VsyncOff;
        __atomic_fetch_or(&gateReport,observation,__ATOMIC_RELEASE);
        IOLog("Yoga MDSS: vsync_clk=%x observations=%x\n",vsync,clocks.flags|observation);
        mdp=BootMode::map(BootMode::blocks);
        ahb=BootMode::map(BootMode::blocks+2);
        link=BootMode::map(BootMode::blocks+4);
        if(!mdp || !ahb || !link || serial>UINT64_MAX-3) {refuse(Resource::WrongDisplay);return;}
        const auto counters=ensureCounters();
        if(counters!=Status::Ready) {timingIssue(counters);refuse(Resource::NoCounter);return;}
        grant={console,++serial,BootTiming,522540000,{},{}};
        if(!bind(false)) {refuse(Resource::NoCounter);return;}
        // Measure actual activity independently from the software heartbeat.
        // The firmware presentation path remains live during this interval.
        auto start=dp3::sampleTiming(grant.epoch,baseline);
        if(start==Status::Unstable && !stopping() && !revoked())
            start=dp3::sampleTiming(grant.epoch,baseline);
        if(start!=Status::Ready) {timingIssue(start);refuse(Resource::NoCounter);return;}
        if(timer->setTimeoutMS(1020)!=kIOReturnSuccess) refuse(Resource::NoTimer);
    }
    void startCB() {
        if(!clocked() || !validGop(console,firmware)) {refuse(Resource::WrongDisplay);return;}
        if(adopting) {
            const auto result=vig.adopt(*this,console);
            if(result==Result::Pending && ++attempt<=64 && timer->setTimeoutMS(1)==kIOReturnSuccess) return;
            if(result!=Result::Ready) {vigFault();refuse(Resource::NotBootPlanes);return;}
            adopting=false;
            if(!smmu.open(nub,display,console) || !smmu.poll() || revoked()) {
                refuse(Resource::NoDomain);return;
            }
            if(!rd(VigScanout::frame,checkFrame)) {
                timingIssue(Status::ReadFailed);refuse(Resource::NoCounter);return;
            }
            checking=true;
            if(timer->setTimeoutMS(52)!=kIOReturnSuccess) refuse(Resource::NoTimer);
            return;
        }
        // Observe the first three scans of the identity mapping without
        // blocking the workloop. Do not expose a new IOVA until verified.
        uint32_t frame=0;
        if(!smmu.poll()) {refuse(Resource::NoDomain);return;}
        if(!rd(VigScanout::frame,frame)) {timingIssue(Status::ReadFailed);refuse(Resource::NoCounter);return;}
        if(frame-checkFrame<3) {timingIssue(Status::RateMismatch);refuse(Resource::NoCounter);return;}
        if(timer->setTimeoutMS(16)!=kIOReturnSuccess) {refuse(Resource::NoTimer);return;}
        attempt=0;
        checking=false;
        direct=true;
        report(Resource::Native);
    }
    void calibrate() {
        Beam last{};
        const auto status=dp3::sampleTiming(grant.epoch,last);
        if((status==Status::Busy || status==Status::Unstable) && ++attempt<=4 &&
           timer->setTimeoutMS(3)==kIOReturnSuccess) return;
        attempt=0;
        const auto check=status!=Status::Ready ? status :
            last.hz!=baseline.hz ? Status::RateMismatch :
            last.ns<=baseline.ns ? Status::Clock :
            panel::measure(last.hz,last.frame-baseline.frame,last.ns-baseline.ns).status;
        if(check!=Status::Ready) {timingIssue(check);refuse(Resource::NoCounter);return;}
        baseline={};
        // A matching, advancing DP3+INTF5 timing is mandatory before any
        // attempt to inspect an already configured display DMA domain.
        if(!scanout::unbindPanel(grant.epoch)) {refuse(Resource::NoCounter);return;}
        connected=false;
        grant.epoch=++serial;
        if(nub->getProperty("mdss-smmu-cb4")) {
            if(last.hz!=60 || nub->getProperty("iommu-parent") || !clocked() ||
               !firmwareCurrent(console) || !validGop(console,firmware)) {
                refuse(Resource::WrongDisplay);return;
            }
            clearMap(mdp);
            mdp=BootMode::map(BootMode::blocks,true);
            if(!mdp) {refuse(Resource::NotBootPlanes);return;}
            adopting=true;
            startCB();
            return;
        }
        const auto route=allocate();
        if(route==Resource::ClockOff || route==Resource::WrongDisplay) {refuse(route);return;}
        if(route==Resource::Native) {
            mdp->release();
            mdp=BootMode::map(BootMode::blocks,true);
            if(mdp && bind(true)) {report(Resource::Native);return;}
            // A different but readable boot layout may retain timing.
            // A guarded DP3 or VIG fault forbids any subsequent re-probe.
            if(probeReadDenied) {refuse(Resource::WrongDisplay);return;}
            if(connected || failed || clockDenied) {refuse(Resource::NotBootPlanes);return;}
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
    void refuse(Resource r) {
        pause=wake=false;
        report(clockDenied && r!=Resource::Quarantined?Resource::ClockOff:r);
        drain();
    }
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
        const auto cb=(adopting || checking || vig.valid || smmu.held())?dropCB():Result::Visible;
        if(cb==Result::Pending && timer && timer->setTimeoutMS(1)==kIOReturnSuccess) {
            report(Resource::Draining);
            return;
        }
        if(cb!=Result::Visible || !releaseDma()) {
            // No descriptor, surface, PTE or map can be retired on an unknown latch.
            if(timer) timer->cancelTimeout();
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
    void acceptSurface() {
        smmu.latched();
        if(scanSurface) scanSurface->release();
        scanSurface=candidate;
        candidate=nullptr;
    }
    void vigFault() {
        if(!smmu.reason()) __atomic_store_n(&cause,0x100u,__ATOMIC_RELEASE);
    }
    Result progressCB() {
        // poll() below checks the CB for an in-flight native flip. Other
        // paths still require a healthy domain before a new observation.
        if((returning || !vig.pending.mask) && !smmu.poll()) return Result::Fault;
        if(!returning && !vig.pending.mask) {
            if(!vig.waits) return Result::Ready;
            const auto result=vig.idle(*this);
            if(result==Result::Fault) vigFault();
            return result;
        }
        const bool restoring=returning;
        const auto result=restoring?returnGop():vig.poll(*this);
        if(result==Result::Visible && !restoring) {
            acceptSurface();
            __atomic_add_fetch(&flips,1u,__ATOMIC_RELEASE);
        } else if(result==Result::Fault) vigFault();
        return result;
    }
    void run() {
        if(!active() || __atomic_load_n(&halted,__ATOMIC_ACQUIRE)) return;
        if(stopping()) {drain();return;}
        if(revoked()) {stop();return;}
        if(adopting || checking) {startCB();return;}
        if(direct) {
            if(!clocked() || progressCB()==Result::Fault) refuse(Resource::NoDomain);
            else if(timer->setTimeoutMS(16)!=kIOReturnSuccess) refuse(Resource::NoTimer);
            return;
        }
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
        clockRetry=0;
        clockDenied=probeReadDenied=false;
        __atomic_store_n(&gateReport,0u,__ATOMIC_RELEASE);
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
    template<class Sample> void sample(Sample &s) const {
        s.cbFlips=__atomic_load_n(&flips,__ATOMIC_ACQUIRE);
        s.cbMaps=__atomic_load_n(&installed,__ATOMIC_RELAXED);
        s.cbRestores=__atomic_load_n(&restores,__ATOMIC_RELAXED);
        s.cbFsr=__atomic_load_n(&fault,__ATOMIC_ACQUIRE);
        s.cbFar=__atomic_load_n(&badAddress,__ATOMIC_ACQUIRE);
        s.cbReason=__atomic_load_n(&cause,__ATOMIC_ACQUIRE);
    }
    bool rd(uint32_t off,uint32_t &v) const {
        // The frame counter, unlike a gate, has a valid all-ones value.
        if(off==VigScanout::frame && owns() && mdp && mdp->getLength()>=off+4u)
            return BootMode::read(reinterpret_cast<const volatile uint32_t *>(mdp->getVirtualAddress()+off),v);
        return owns() && BootMode::word(mdp,off,v);
    }
    bool wr(uint32_t off,uint32_t v) const {
        if(!owns() || !mdp || (mdp->getMapOptions()&kIOMapReadOnly) ||
           (off&3u) || uint64_t(off)+4>mdp->getLength()) return false;
        uint64_t esr=0;
        return yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(mdp->getVirtualAddress()+off),v,&esr) && !esr;
    }
    static void barrier() {
#if defined(__aarch64__)
        __asm__ volatile("dsb sy" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    }
    static uint64_t us() {
        uint64_t ns=0;
        absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
        return ns/1000;
    }
    bool healthy() {return !revoked() && smmu.poll();}
    bool nativeCB() const {return direct && loop && loop->inGate() && !stopping() && !revoked();}
    bool pendingCB() {
        if(!nativeCB()) return stopping() && smmu.held() && !revoked();
        if(clocked()) {
            const auto result=progressCB();
            if(result!=Result::Fault) return result==Result::Pending;
        }
        refuse(Resource::NoDomain);
        return smmu.held() && !revoked();
    }
    bool firmwareCB() {
        if(!direct) return !smmu.held() || (checking && !stopping() && !revoked());
        if(!nativeCB()) return false;
        if(clocked() && smmu.poll()) {
            const auto result=returnGop();
            if(result==Result::Visible) return true;
            if(result==Result::Pending) return false;
            vigFault();
        }
        refuse(Resource::NoDomain);
        return !smmu.held();
    }
    Direct presentCB(IOMemoryDescriptor *mem,OSObject *surface,uint64_t skip,bool wide,
                     void *ctx,bool (*current)(void *)) {
        if(!nativeCB() || !surface || !current) return Direct::Blocked;
        uint32_t addr=0;
        const auto progress=clocked() && firmwareCurrent(console)?progressCB():Result::Fault;
        if(progress==Result::Pending) return Direct::Pending;
        const auto previous=smmu.maps();
        const bool staged=progress!=Result::Fault && smmu.stage(mem,skip,kBytes,addr);
        if(smmu.maps()!=previous) __atomic_add_fetch(&installed,1u,__ATOMIC_RELAXED);
        if(staged) {
            candidate=surface;
            candidate->retain();
            const auto result=vig.present(*this,addr,wide,[&] {
                return nativeCB() && current(ctx);
            });
            if(result==Result::Pending && vig.pending.mask) return Direct::Pending;
            if(result==Result::Retry || result==Result::Pending) {
                // No register stores. Retry a transient pre-existing CTL
                // flush without retiring the active slot or switching to GOP.
                smmu.discard();
                candidate->release();candidate=nullptr;
                return result==Result::Retry?Direct::Retry:Direct::Pending;
            }
            if(result==Result::Visible) {
                // Already scanning this slot and format. Keep a reference
                // to the supplied surface, but count no extra hardware flip.
                acceptSurface();
                return Direct::Visible;
            }
            vigFault();
        } else if(progress!=Result::Fault && smmu.ready()) {
            // An unsupported plane needs a confirmed firmware latch first.
            if(firmwareCB()) return Direct::Gop;
            return returning?Direct::Pending:Direct::Blocked;
        }
        refuse(Resource::NoDomain);
        return !smmu.held()?Direct::Gop:revoked()?Direct::Blocked:Direct::Pending;
    }
    uint32_t status() const {return __atomic_load_n(&published,__ATOMIC_ACQUIRE);}
    uint32_t clockStatus() const {return __atomic_load_n(&gateReport,__ATOMIC_ACQUIRE);}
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
        __atomic_store_n(&gateReport,0u,__ATOMIC_RELEASE);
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
