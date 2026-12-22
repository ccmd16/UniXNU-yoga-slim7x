// SPDX-License-Identifier: MIT
// 83ED boot mode only. No switch to a new mode, gate vote, ICC request,
// stream reassignment, register probing outside the board description or
// secret physical-to-IOVA fallback. Acquired on the display workloop.
#pragma once
#include "YogaMdssBuffers.h"
#include "YogaDpuSmmu.h"
#include "YogaVigScanout.h"
#include "YogaIntf5Counters.h"
#include "../yoga-usb/YogaInteraction.h"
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
#ifndef YOGA_DPU_BUFFER_FIXTURE
extern "C" uint64_t yoga_halt_event(const char *,const char *,uint64_t,uint64_t);
void startPanelEvents(IOService *,IOService *,IOMemoryMap *,uint32_t);
bool stopPanelEvents();
void samplePanelEvents(uint32_t *,uint32_t *,uint32_t *);
#endif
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
#ifndef YOGA_DPU_BUFFER_FIXTURE
    unsigned eventRetries{};
#endif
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
    uint32_t checkFrame{},repeats{},measuredRate{},timerRate{};
    uint64_t checkUs{};
    bool newLatch=false, pathLost=false;
    // Nonzero serials name CTL commits, never an idle/busy observation.
    // The display workloop serializes submission, both timers and teardown.
    uint64_t commitSerial{},submittedUs{},prepareUs{},latchAbs{};
    uint32_t costSeq{},cost[5]{};
    uint32_t cadence[5]{},previousFrame{};
    bool previousValid=false;
    void recordLatch(uint64_t stamp) {
        if(stamp<submittedUs || submittedUs<prepareUs || stamp-prepareUs>UINT32_MAX) return;
        (void)yoga_ui_event(yoga::ui::Latch);
        const auto latency=uint32_t(stamp-submittedUs);
        __atomic_add_fetch(&costSeq,1u,__ATOMIC_ACQ_REL);
        // Actual INTF5 edges between fresh latches. Long gaps include idle,
        // and a mode/PM or firmware handoff starts a new observation series.
        if(previousValid) {
            const uint32_t periods=vig.observedFrame-previousFrame;
            if(periods) __atomic_add_fetch(&cadence[periods<4?periods-1:3],1u,__ATOMIC_RELAXED);
        }
        previousFrame=vig.observedFrame;
        previousValid=true;
        __atomic_store_n(&cadence[4],uint32_t(submittedUs-prepareUs),__ATOMIC_RELAXED);
        __atomic_add_fetch(&cost[0],1u,__ATOMIC_RELAXED);
        __atomic_add_fetch(&cost[1],uint32_t(submittedUs-prepareUs),__ATOMIC_RELAXED);
        __atomic_add_fetch(&cost[2],latency,__ATOMIC_RELAXED);
        __atomic_store_n(&cost[3],latency,__ATOMIC_RELAXED);
        __atomic_add_fetch(&costSeq,1u,__ATOMIC_RELEASE);
    }
    Intf5Counters counters{};
    // Published independently of the retained device mappings. Keep the
    // first actionable rejection through teardown and final log capture.
    uint32_t intfReport[9]{},timingReport[13]{},vigReport[6]{};
    void publishIntf(Intf5Counters::Phase phase,uint32_t mhz=0) {
        const auto &c=counters;
        const auto &t=c.mode;
        const uint32_t raw[]={c.te,t.hs,t.period,t.start,t.end,t.linkTotal,t.linkStart,t.active,
                              c.route,c.pipes,c.valid,c.issue,t.status};
        for(unsigned i=0;i<13;++i) __atomic_store_n(&timingReport[i],raw[i],__ATOMIC_RELAXED);
        const uint32_t words[]={phase,c.enBefore,c.enAfter,c.l0,c.l1,c.f0,c.f1,mhz,c.actions};
        for(unsigned i=1;i<9;++i) __atomic_store_n(&intfReport[i],words[i],__ATOMIC_RELAXED);
        __atomic_store_n(&intfReport[0],words[0],__ATOMIC_RELEASE);
    }
    void publishVig(uint32_t stage) {
        if(__atomic_load_n(&vigReport[0],__ATOMIC_RELAXED)>=6u) return;
        const auto &err=vig.issue;
        const uint32_t words[]={err.stage?err.stage:stage,err.offset,err.expected,err.actual,
                                vig.xrActive?VigScanout::xr:vig.saved[0].format,vig.lastFlush};
        for(unsigned i=1;i<6;++i) __atomic_store_n(&vigReport[i],words[i],__ATOMIC_RELAXED);
        __atomic_store_n(&vigReport[0],words[0],__ATOMIC_RELEASE);
    }
    uint32_t installed{},flips{},restores{},fault{},cause{},importDeclines{},lastDecline{};
    uint32_t readbackReport[4]{};
    uint64_t badAddress{};
    void recordCB() {
        // Single workloop writer. Keep the first mismatch through rollback,
        // close and logical wake. Publish its mask last for the log reader.
        const auto *rb=smmu.readback();
        if(rb[3] && !__atomic_load_n(&readbackReport[3],__ATOMIC_RELAXED)) {
            for(unsigned i=0;i<3;++i) __atomic_store_n(&readbackReport[i],rb[i],__ATOMIC_RELAXED);
            __atomic_store_n(&readbackReport[3],rb[3],__ATOMIC_RELEASE);
        }
        if(smmu.reason()) __atomic_store_n(&cause,smmu.reason(),__ATOMIC_RELEASE);
        if(smmu.fsr()) {
            __atomic_store_n(&badAddress,smmu.far(),__ATOMIC_RELEASE);
            __atomic_store_n(&fault,smmu.fsr(),__ATOMIC_RELEASE);
        }
    }
    Result returnGop() {
        if(!vig.valid) return Result::Visible;
        if(!clocked() || !validGop(console,firmware) || !currentCBPath() ||
           (smmu.held() && !smmu.translationOwned())) return Result::Fault;
        const bool moved=vig.dirty || vig.front!=vig.boot;
        const auto result=vig.restore(*this);
        if(moved) publishVig(result==Result::Visible?5u:3u);
        returning=result==Result::Pending;
        if(result!=Result::Visible) return result;
        if(moved) __atomic_add_fetch(&restores,1u,__ATOMIC_RELAXED);
        previousValid=false;
        newLatch=false;
        smmu.discard();
        if(scanSurface) {scanSurface->release();scanSurface=nullptr;}
        if(candidate) {candidate->release();candidate=nullptr;}
        return Result::Visible;
    }
    Result dropCB() {
        direct=adopting=checking=false;
        recordCB();
        const auto result=returnGop();
        if(result==Result::Fault) {
            recordCB(); // a final ownership check can itself be the first mismatch
            if(!clockDenied) vigFault();
        }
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
            },
            [](void *ctx) {
                return (static_cast<HamoaPanel *>(ctx)->timerRate+500u)/1000u;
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
    friend struct Intf5Counters;
    Status readBootTiming(bool compare) {
        auto &c=counters;
        const auto previous=c.mode;
        auto &t=c.mode;
        c.valid=0;
        c.issue=Intf5Counters::InvalidAccess;
        if(!rd(0x39000,c.te) || !rd(0x39008,t.hs) || !rd(0x3900c,t.period))
            return Status::ReadFailed;
        c.valid=1;
        if(!rd(0x3926c,t.status)) return Status::ReadFailed;
        c.valid|=8;
        if(!(t.status&1u)) {c.issue=Intf5Counters::EngineOff;return Status::Fingerprint;}
        if(!t.running()) {c.issue=Intf5Counters::Period;return Status::Fingerprint;}
        if(!rd(0x3901c,t.start) || !rd(0x39024,t.end) ||
           !BootMode::word(link,0x1c,t.linkTotal) || !BootMode::word(link,0x20,t.linkStart) ||
           !BootMode::word(link,0x28,t.active)) return Status::ReadFailed;
        c.valid|=2;
        if(!t.panelActive() || (!vig.valid && !validGop(console,firmware))) {
            c.issue=Intf5Counters::Geometry;
            return Status::Fingerprint;
        }
        if(compare && !previous.same(t)) {
            c.issue=Intf5Counters::Changed;
            return Status::Unstable;
        }
        c.issue=Intf5Counters::Good;
        return Status::Ready;
    }
    Status checkIntf5Route() {
        auto &c=counters;
        if(!rd(VigScanout::intfActive,c.route) || !rd(VigScanout::fetchActive,c.pipes)) {
            c.issue=Intf5Counters::InvalidAccess;
            return Status::ReadFailed;
        }
        c.valid|=4;
        if(!VigScanout::validRoute(c.route)) {c.issue=Intf5Counters::Route;return Status::CountersOff;}
        if(!VigScanout::validFetch(c.pipes)) {c.issue=Intf5Counters::Fetch;return Status::CountersOff;}
        return Status::Ready;
    }
    bool currentCBPath() {
        // Recheck after any yielding surface preparation, before acknowledging
        // a flush and before restoring the boot layout. Once ownership is
        // uncertain never adopt the new register values as our own.
        if(pathLost) return false;
        auto status=readBootTiming(true);
        if(status==Status::Ready) status=checkIntf5Route();
        if(status==Status::Ready) return true;
        pathLost=true;
        publishIntf(status==Status::ReadFailed?Intf5Counters::Access:Intf5Counters::WrongMode,measuredRate);
        return false;
    }
    bool writableMdp() {
        if(!mdp || stopping() || revoked() || !firmwareCurrent(console) || !clocked()) return false;
        if(mdp->getMapOptions()&kIOMapReadOnly) {
            clearMap(mdp);
            mdp=BootMode::map(BootMode::blocks,true);
        }
        return mdp && !stopping() && !revoked() && owns();
    }
    void counterFailure(Status reason,uint32_t mhz=0) {
        publishIntf(reason==Status::CountersOff ? Intf5Counters::Stalled :
                    reason==Status::ReadFailed ? Intf5Counters::Access :
                    reason==Status::RateMismatch ? Intf5Counters::WrongRate : Intf5Counters::WrongMode,mhz);
        timingIssue(reason);
        refuse(Resource::NoCounter);
    }
    void prepareTiming() {
        if(stopping() || revoked() || !firmwareCurrent(console) || !powered()) {
            refuse(Resource::NoPower);return;
        }
        if(counters.waiting() && !clocked()) {refuse(Resource::ClockOff);return;}
        const auto status=counters.probe(*this,grant.directObserver);
        if(status==Status::Waiting) {
            publishIntf(counters.step==Intf5Counters::Inspect ? Intf5Counters::Probe :
                        counters.step==Intf5Counters::Settle ? Intf5Counters::Write : Intf5Counters::Verify);
            if(timer->setTimeoutMS(counters.delayMs)!=kIOReturnSuccess) refuse(Resource::NoTimer);
            return;
        }
        if(status!=Status::Ready) {counterFailure(status);return;}
        if((counters.actions&Intf5Counters::TriedEnable) && (counters.enAfter&3u)==3u)
            __atomic_fetch_or(&gateReport,BootMode::CounterEnabled,__ATOMIC_RELEASE);
        grant.countersMoving=counters.observed();
        counters.step=Intf5Counters::Initial;
        if(!grant.directObserver && !(mdp->getMapOptions()&kIOMapReadOnly)) {
            clearMap(mdp);
            mdp=BootMode::map(BootMode::blocks);
            if(!mdp) {counterFailure(Status::ReadFailed);return;}
        }
        publishIntf(Intf5Counters::Verify);
        if(!bind(false)) {
            publishIntf(probeReadDenied?Intf5Counters::Access:Intf5Counters::WrongMode);
            refuse(Resource::NoCounter);return;
        }
        // An EN echo or a moving line alone cannot authorize display DMA.
        auto start=dp3::sampleTiming(grant.epoch,baseline);
        if(start==Status::Unstable && !stopping() && !revoked())
            start=dp3::sampleTiming(grant.epoch,baseline);
        if(start!=Status::Ready) {counterFailure(start);return;}
        if(grant.directObserver && !counters.mode.same(baseline.timing)) {
            counters.mode=baseline.timing;
            counters.issue=Intf5Counters::Changed;
            counterFailure(Status::Unstable);return;
        }
        counters.mode=baseline.timing;
        counters.valid|=10;
        counters.f0=baseline.frame;
        counters.l0=baseline.line;
        publishIntf(Intf5Counters::Measure);
        if(timer->setTimeoutMS(1020)!=kIOReturnSuccess) refuse(Resource::NoTimer);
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
        // Keep a timing observer bound during direct scanout. The same
        // workloop owns the writable MDP mapping, never a second alias.
        static constexpr uint64_t cb4Page[]={0x15084000,4096};
        const bool cb4=nub->getProperty("mdss-smmu-cb4")!=nullptr;
        if(cb4 && (!BootMode::matches(nub,"mdss-smmu-cb4",cb4Page,sizeof(cb4Page)) ||
                   nub->getProperty("iommu-parent"))) {refuse(Resource::WrongBoard);return;}
        mdp=BootMode::map(BootMode::blocks,cb4);
        ahb=BootMode::map(BootMode::blocks+2);
        link=BootMode::map(BootMode::blocks+4);
        if(!mdp || !ahb || !link || serial>UINT64_MAX-3) {refuse(Resource::WrongDisplay);return;}
        grant={console,++serial,BootTiming,0,{},{},false,cb4};
        prepareTiming();
    }
    void startCB() {
        if(!clocked() || !validGop(console,firmware)) {refuse(Resource::WrongDisplay);return;}
        // Wait out firmware's last update before interpreting CTL routing.
        if(adopting) {
            const auto idle=vig.idle(*this);
            if(idle!=Result::Ready) {
                publishVig(1);
                if(idle==Result::Pending && ++attempt<=64 && timer->setTimeoutMS(1)==kIOReturnSuccess) return;
                vigFault();refuse(Resource::NotBootPlanes);return;
            }
        }
        // Revalidate the measured mode after every asynchronous wait,
        // including the three identity scans, before exposing a new IOVA.
        const auto current=readBootTiming(true);
        if(current!=Status::Ready) {
            pathLost=vig.valid;
            counterFailure(current,measuredRate);return;
        }
        const auto route=checkIntf5Route();
        if(route!=Status::Ready) {
            pathLost=vig.valid;
            publishIntf(route==Status::ReadFailed?Intf5Counters::Access:Intf5Counters::WrongMode,measuredRate);
            refuse(Resource::NotBootPlanes);return;
        }
        publishIntf(Intf5Counters::Measured,measuredRate);
        if(adopting) {
            const auto result=vig.adopt(*this,console);
            publishVig(result==Result::Ready?2u:1u);
            if(result==Result::Pending && ++attempt<=64 && timer->setTimeoutMS(1)==kIOReturnSuccess) return;
            if(result!=Result::Ready) {vigFault();refuse(Resource::NotBootPlanes);return;}
            adopting=false;
            if(!smmu.open(nub,display,console) || !smmu.poll() || revoked()) {
                refuse(Resource::NoDomain);return;
            }
            if(!rd(VigScanout::frame,checkFrame)) {counterFailure(Status::ReadFailed);return;}
            checkUs=us();
            checking=true;
            if(timer->setTimeoutMS(panel::delayMs(measuredRate,3)+1)!=kIOReturnSuccess)
                refuse(Resource::NoTimer);
            return;
        }
        // Observe the first three scans of the identity mapping without
        // blocking the workloop. Do not expose a new IOVA until verified.
        uint32_t frame=0;
        if(!smmu.poll() || !smmu.translationOwned()) {refuse(Resource::NoDomain);return;}
        if(!rd(VigScanout::frame,frame)) {counterFailure(Status::ReadFailed);return;}
        const auto now=us();
        if(now<checkUs || frame-checkFrame<3 ||
           !panel::plausible(frame-checkFrame,now-checkUs,measuredRate)) {
            counterFailure(Status::RateMismatch,measuredRate);return;
        }
        if(timer->setTimeoutMS(panel::delayMs(measuredRate,1))!=kIOReturnSuccess) {refuse(Resource::NoTimer);return;}
        attempt=0;
        checking=false;
        direct=true;
        previousValid=false;
        report(Resource::Native);
        followPanelRate(display,timerRate);
#ifndef YOGA_DPU_BUFFER_FIXTURE
        startPanelEvents(display,nub,mdp,timerRate);
#endif
    }
    void calibrate() {
        Beam last{};
        const auto status=dp3::sampleTiming(grant.epoch,last);
        if((status==Status::Busy || status==Status::Unstable) && ++attempt<=4 &&
           timer->setTimeoutMS(3)==kIOReturnSuccess) return;
        attempt=0;
        if(status!=Status::Ready) {counterFailure(status);return;}
        counters.f1=last.frame;
        counters.l1=last.line;
        if(last.frame!=baseline.frame) counters.actions|=Intf5Counters::FrameMoved;
        if(last.line!=baseline.line) counters.actions|=Intf5Counters::LineMoved;
        if(!baseline.timing.same(last.timing)) {
            counters.mode=last.timing;
            counters.issue=Intf5Counters::Changed;
            counterFailure(Status::Unstable);return;
        }
        if(last.hz!=baseline.hz) {counterFailure(Status::RateMismatch);return;}
        const auto rate=panel::calibrate(baseline,last,&timerRate);
        if(rate.status!=Status::Ready) {counterFailure(rate.status,rate.milliHz);return;}
        measuredRate=rate.milliHz;
        publishIntf(Intf5Counters::Measured,measuredRate);
        baseline={};
        if(grant.directObserver) {
            if(!clocked() || !firmwareCurrent(console) || !validGop(console,firmware)) {
                refuse(Resource::WrongDisplay);return;
            }
            adopting=true;
            startCB();
            return;
        }
        if(!scanout::unbindPanel(grant.epoch)) {refuse(Resource::NoCounter);return;}
        connected=false;
        grant.epoch=++serial;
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
        grant={console,++serial,BootTiming,0,{},{}};
        if(mdp && bind(false)) {report(Resource::Timing);return;}
        refuse(Resource::NoCounter);
    }
    static IOReturn power(void *ctx,void *,UInt32 msg,IOService *,void *arg,vm_size_t size) {
        if(msg!=kIOMessageSystemWillSleep && msg!=kIOMessageSystemWillPowerOff &&
           msg!=kIOMessageSystemWillRestart && msg!=kIOMessageSystemPagingOff)
            return kIOReturnSuccess;
        auto &s=*static_cast<HamoaPanel *>(ctx);
#ifndef YOGA_DPU_BUFFER_FIXTURE
        struct Notice {
            uint64_t id,begin;
            ~Notice() {if(begin) yoga_halt_event("client","MDSS",id,begin);}
        } notice{msg,msg==kIOMessageSystemWillSleep?0ull:yoga_halt_event("client","MDSS",msg,0)};
#endif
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
#ifndef YOGA_DPU_BUFFER_FIXTURE
        // A concurrent hard IRQ or AUX transaction still owns its mapping.
        if(!stopPanelEvents()) {
            if(timer && ++eventRetries<=80 && timer->setTimeoutMS(1)==kIOReturnSuccess) {
                report(Resource::Draining);
                return;
            }
            failed=true;report(Resource::Quarantined);
            __atomic_store_n(&drained,1u,__ATOMIC_RELEASE);
            acknowledge();
            return;
        }
        eventRetries=0;
#endif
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
        if(vig.issue.stage) publishVig(vig.issue.stage);
        if(!smmu.reason()) __atomic_store_n(&cause,0x100u,__ATOMIC_RELEASE);
    }
    Result progressCB() {
        // poll() below checks the CB for an in-flight native flip. Other
        // paths still require a healthy domain before a new observation.
        if((returning || !vig.pending.mask) && !smmu.poll()) return Result::Fault;
        if(!returning && !vig.pending.mask && !currentCBPath()) return Result::Fault;
        if(!returning && !vig.pending.mask) {
            if(!vig.waits) return Result::Ready;
            const auto result=vig.idle(*this);
            if(result==Result::Fault) vigFault();
            return result;
        }
        const bool restoring=returning;
        const auto result=restoring?returnGop():vig.poll(*this);
        if(result==Result::Visible && !restoring) {
            const auto stamp=mach_absolute_time();
            // The stream may have been rerouted after submission. Check at
            // retirement, not on every 500 us poll of a pending CTL flush.
            if(!smmu.translationOwned()) return Result::Fault;
            uint64_t ns=0;
            absolutetime_to_nanoseconds(stamp,&ns);
            recordLatch(ns/1000);
            latchAbs=stamp;
            acceptSurface();
            newLatch=true;
            publishVig(4);
            __atomic_add_fetch(&flips,1u,__ATOMIC_RELEASE);
        } else if(result==Result::Fault) vigFault();
        return result;
    }
    void run() {
        if(!active() || __atomic_load_n(&halted,__ATOMIC_ACQUIRE)) return;
        if(stopping()) {drain();return;}
        if(revoked()) {stop();return;}
        if(counters.waiting()) {prepareTiming();return;}
        if(adopting || checking) {startCB();return;}
        if(direct) {
            if(!clocked() || progressCB()==Result::Fault) refuse(Resource::NoDomain);
            else if(timer->setTimeoutMS(panel::delayMs(measuredRate,1))!=kIOReturnSuccess) refuse(Resource::NoTimer);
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
        counters={};
        measuredRate=timerRate=0;
        pathLost=false;
        publishIntf(Intf5Counters::None);
        newLatch=false;
        for(auto &v:vigReport) __atomic_store_n(&v,0u,__ATOMIC_RELAXED);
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
        s.cbRepeats=__atomic_load_n(&repeats,__ATOMIC_ACQUIRE);
#ifndef YOGA_DPU_BUFFER_FIXTURE
        samplePanelEvents(s.vblank,s.backlight,s.backlightInput);
#endif
        const auto version=__atomic_load_n(&costSeq,__ATOMIC_ACQUIRE);
        for(unsigned i=0;i<5;++i) s.cbUs[i]=__atomic_load_n(&cost[i],__ATOMIC_RELAXED);
        for(unsigned i=0;i<5;++i) s.pace[i]=__atomic_load_n(&cadence[i],__ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        s.cbUsValid=!(version&1u) && version==__atomic_load_n(&costSeq,__ATOMIC_RELAXED);
        s.imports[0]=__atomic_load_n(&importDeclines,__ATOMIC_ACQUIRE);
        s.imports[1]=__atomic_load_n(&lastDecline,__ATOMIC_RELAXED);
        for(unsigned i=0;i<9;++i) s.intf5[i]=__atomic_load_n(&intfReport[i],__ATOMIC_ACQUIRE);
        for(unsigned i=0;i<13;++i) s.timing[i]=__atomic_load_n(&timingReport[i],__ATOMIC_RELAXED);
        for(unsigned i=0;i<6;++i) s.vig[i]=__atomic_load_n(&vigReport[i],__ATOMIC_ACQUIRE);
        s.cbReason=__atomic_load_n(&cause,__ATOMIC_ACQUIRE);
        s.cbReadback[3]=__atomic_load_n(&readbackReport[3],__ATOMIC_ACQUIRE);
        for(unsigned i=0;i<3;++i)
            s.cbReadback[i]=s.cbReadback[3]?__atomic_load_n(&readbackReport[i],__ATOMIC_RELAXED):0;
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
    uint32_t cadenceMilliHz() const {return measuredRate;}
    bool healthy() {return !revoked() && smmu.poll() && currentCBPath();}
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
    // Only after pendingCB() has checked the live path on this same gate.
    // A completion may have been observed by the slower maintenance timer.
    uint64_t takeLatch(uint64_t token,OSObject *surface,IOMemoryDescriptor *mem,bool wide) {
        if(!token || token!=commitSerial || !nativeCB() || !newLatch || !latchAbs ||
           returning || vig.pending.mask || !surface || scanSurface!=surface ||
           vig.xrActive!=wide || !smmu.scanning(mem)) return 0;
        newLatch=false;
        __atomic_add_fetch(&cost[4],1u,__ATOMIC_RELAXED);
        return latchAbs;
    }
    Direct presentCB(IOMemoryDescriptor *mem,OSObject *surface,uint64_t skip,bool wide,
                     void *ctx,bool (*current)(void *),uint64_t *token=nullptr) {
        if(token) *token=0;
        if(!nativeCB() || !surface || !current) return Direct::Blocked;
        const auto begin=us();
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
            if(result==Result::Pending && vig.pending.mask) {
                newLatch=false;
                latchAbs=0;
                prepareUs=begin;
                submittedUs=vig.started;
                if(!++commitSerial) ++commitSerial;
                if(token) *token=commitSerial;
                publishVig(3);
                return Direct::Pending;
            }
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
                if(!newLatch) __atomic_add_fetch(&repeats,1u,__ATOMIC_RELAXED);
                newLatch=false;
                acceptSurface();
                return Direct::Visible;
            }
            vigFault();
        } else if(progress!=Result::Fault && smmu.ready()) {
            __atomic_store_n(&lastDecline,smmu.importReason(),__ATOMIC_RELAXED);
            __atomic_add_fetch(&importDeclines,1u,__ATOMIC_RELEASE);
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
    bool auxAllowed() const {return active() && !__atomic_load_n(&halted,__ATOMIC_ACQUIRE);}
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
