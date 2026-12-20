// SPDX-License-Identifier: MIT
// Production owner, DMA guard, panel, queue, PM and lifecycle. Every address
// below indexes an in-process fixture, never a physical mapping.
#define YOGA_SCANOUT_TEST 1
#define YOGA_DPU_BUFFER_FIXTURE 1
#define YOGA_DMA_WINDOW_FIXTURE 1
#include "yoga-dpu-hamoa.cpp"
#include <new>
#include "../yoga-display/YogaPanelSession.h"
using namespace yoga::scanout;
using Queue=Channel<Provider>;
using IOOptionBits=unsigned;
using IOByteCount=uint64_t;
using UInt32=unsigned;
using IOReturn=int;
using vm_size_t=uintptr_t;
using IOPMDriverAssertionID=uint64_t;
constexpr unsigned kIOMapAnywhere=2,kIOMapReadOnly=flags.readOnly,kIOMapCacheMask=flags.cacheMask,
    kIOMapInhibitCache=flags.inhibitCache,kIOMemoryMapperNone=flags.mapperNone,kIODirectionOut=4,
    kIODMAMapReadAccess=1,kIOMemoryIncoherentIOStore=2,
    kIOPMDriverAssertionPreventSystemIdleSleepBit=2,kIOPMDriverAssertionLevelOn=255,
    kIOMessageSystemWillSleep=1,kIOMessageSystemWillPowerOff=2,kIOMessageSystemWillRestart=3,
    kIOMessageSystemPagingOff=4,gIODTPlane=0,kIOReturnSuccess=0,PAGE_SIZE=4096;
void *kernel_task=&task;
constexpr auto TASK_NULL=nullptr;
constexpr unsigned kIOMapCopybackCache=0x30,kIOMapWriteCombineCache=0x40;
enum Fault {None,NoRange,High,Duplicate,InVideo,Hole,MapMissing,MapShort,WrongPa,ReadOnly,Uncached};
static Fault dmaFault;
unsigned reservedUse;
extern "C" bool yoga_mdss_reserved_slots(uint64_t out[3],uint64_t bytes);
#define OSDynamicCast(t,p) dynamic_cast<t *>(p)
struct OSObject {
    unsigned refs=1;
    virtual ~OSObject()=default;
    void retain() {assert(refs);++refs;}
    virtual void release() {assert(refs);--refs;}
};
struct OSData final:OSObject {
    const void *data=nullptr;
    unsigned size=0;
    const void *getBytesNoCopy() const {return data;}
    unsigned getLength() const {return size;}
};
class IORegistryEntry:public OSObject {
public:
    static IORegistryEntry *fromPath(const char *path,unsigned);
    IORegistryEntry *getParentEntry(unsigned);
    OSObject *getProperty(const char *name);
};
struct IOPowerStateChangeNotification {void *powerRef;unsigned long returnValue;};
struct IOTimerEventSource:OSObject {
    using Fn=void(*)(OSObject *,IOTimerEventSource *);
    OSObject *owner{};
    Fn action{};
    unsigned armed{};
    static IOTimerEventSource *timerEventSource(OSObject *,Fn);
    void cancelTimeout() {armed=0;}
    int setTimeoutMS(unsigned ms) {armed=ms;return 0;}
    void fire() {assert(armed);armed=0;action(owner,this);}
} wakeTimer;
IOTimerEventSource *IOTimerEventSource::timerEventSource(OSObject *owner,Fn fn) {
    wakeTimer.retain();
    wakeTimer.owner=owner;
    wakeTimer.action=fn;
    return &wakeTimer;
}
struct IOWorkLoop:OSObject {
    bool installed=false;
    bool gated=true;
    bool inGate() const {return gated;}
    bool onThread() const {return gated;}
    int addEventSource(IOTimerEventSource *) {assert(!installed);installed=true;return 0;}
    void removeEventSource(IOTimerEventSource *) {assert(installed);installed=false;}
} gate;
void IOSleep(unsigned ms) {
    assert(ms==1 && !gate.inGate());
    gate.gated=true;
    wakeTimer.fire();
    gate.gated=false;
}
class IOService;
struct IONotifier {
    int (*fn)(void *,void *,UInt32,IOService *,void *,vm_size_t);
    void *ctx;
    void remove() {assert(fn);fn=nullptr;}
} priority;
IONotifier *registerPrioritySleepWakeInterest(decltype(priority.fn) fn,void *ctx) {
    assert(!priority.fn);
    priority={fn,ctx};
    return &priority;
}
unsigned acks;
void acknowledgeSleepWakeNotification(void *ref) {assert(ref==&acks);++acks;}
struct Iterator:OSObject {unsigned count=0;OSObject *getNextObject();};
class IOPMrootDomain;
class IOService:public IORegistryEntry {
public:
    IOService *holder=nullptr;
    IOService *provider=nullptr;
    unsigned power=1;
    bool inactive=false;
    bool isInactive() const {return inactive;}
    bool isOpen(IOService *who=nullptr) const {return who?holder==who:holder!=nullptr;}
    bool open(IOService *who) {if(holder) return false;holder=who;return true;}
    void close(IOService *who) {assert(holder==who);holder=nullptr;}
    unsigned getDeviceMemoryCount() {return 0;}
    unsigned getPowerState() {return power;}
    IOWorkLoop *getWorkLoop() {return &gate;}
    IOService *getProvider() {return provider;}
    OSObject *copyProperty(const char *);
    static Iterator *getMatchingServices(OSObject *);
    static OSObject *nameMatching(const char *) {static OSObject dict;dict.retain();return &dict;}
    static IOPMrootDomain *getPMRootDomain();
};
class IOPlatformDevice final:public IOService {};
class IOPMrootDomain:public IOService {
public:
    unsigned level=0;
    unsigned createPMAssertion(unsigned,unsigned n,IOService *,const char *) {assert(!level);level=n;return 6;}
    unsigned getPMAssertionLevel(unsigned) {return level;}
    void releasePMAssertion(unsigned id) {assert(id==6);level=0;}
} powerRoot;
struct IODMAMapSpecification {uint64_t alignment;IOService *device;unsigned numAddressBits;};
IOService fb;
IOPlatformDevice board;
IORegistryEntry arm,defaults;
IOPMrootDomain *IOService::getPMRootDomain() {return &powerRoot;}
unsigned matches=1;
Iterator *IOService::getMatchingServices(OSObject *) {
    static Iterator iter;
    iter.retain();
    iter.count=matches;
    return &iter;
}
OSObject *Iterator::getNextObject() {if(!count) return nullptr;--count;return &board;}
IORegistryEntry *IORegistryEntry::fromPath(const char *path,unsigned) {
    auto *n=!strcmp(path,"/arm-io")?&arm:&defaults;
    n->retain();
    return n;
}
IORegistryEntry *IORegistryEntry::getParentEntry(unsigned) {return &arm;}
constexpr uint64_t boot=0x90000000u;
constexpr uint64_t dmaBase=0xa0000000u;
constexpr uint64_t dmaStride=0x2000000u;
Rig rig;
alignas(4096) uint32_t output[3][kBytes/4],image[kBytes/4],framebuffer[kBytes/4],smmu[3][1024],disp[2048],gcc[1024];
const uint32_t *mustPublish;
uint64_t mach_absolute_time() {return rig.time;}
void absolutetime_to_nanoseconds(uint64_t v,uint64_t *ns) {*ns=v;}
void IOLog(const char *,...) {}
unsigned ioReads,mmuReads;
const volatile uint32_t *readFault;
unsigned denyNth, faultReads, faultAt;
unsigned crossedFrame,crossedAgain,frameReads,gdscDrop,gdscReads;
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *p,uint32_t value,uint64_t *esr) {
    assert(board.isOpen(&fb) && powerRoot.level && priority.fn);
    assert(p==rig.mdp+first || p==rig.mdp+second || (p==rig.mdp+flush && value==3));
    // The old GOP must already show the latched frame before the FIRST
    // address store, even when a stop races with the next swap.
    if(mustPublish && p==rig.mdp+first && value==boot)
        assert(!memcmp(framebuffer,mustPublish,kBytes));
    *p=value;
    *esr=0;
    return true;
}
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *p,uint32_t *v,uint64_t *esr) {
    assert(board.isOpen(&fb) && powerRoot.level && priority.fn);
    ++ioReads;
    if(uintptr_t(p)>=uintptr_t(smmu) && uintptr_t(p)<uintptr_t(smmu)+sizeof(smmu)) ++mmuReads;
    if(p==readFault && ++faultReads>=denyNth) {
        if(!faultAt) faultAt=ioReads;
        *esr=1;*v=1;return false;
    }
    if(p==rig.mdp+frame && crossedFrame) {
        ++frameReads;
        if(frameReads==crossedFrame) ++rig.mdp[frame];
        if(frameReads==crossedAgain) ++rig.mdp[frame];
    }
    *v=(p==disp+0x1000/4 && gdscDrop && ++gdscReads==gdscDrop)?0:*p;
    *esr=0;
    return true;
}
extern "C" bool yoga_mdss_reserved_slots(uint64_t out[3],uint64_t bytes) {
    assert(bytes==kBytes);
    ++reservedUse;
    for(unsigned i=0;i<3;++i) out[i]=dmaBase+i*dmaStride;
    switch(dmaFault) {
        case NoRange:return false;
        case High:out[2]=0x100000000ull;break;
        case Duplicate:out[2]=out[0]+0x3000;break;
        case InVideo:out[1]=boot;break;
        case Hole:out[0]=0x40000000;break;
        default:break;
    }
    return true;
}
unsigned reservedMaps,cacheStores;
bool badSync;
class IOMemoryMap:public OSObject {
public:
    uint64_t pa=0,len=0;
    uintptr_t va=0;
    IOOptionBits opts=0;
    void *getAddressTask() {return kernel_task;}
    uint64_t getPhysicalSegment(uint64_t off,uint64_t *span,unsigned mask) {
        assert(!off && mask==kIOMemoryMapperNone);*span=len;return pa;
    }
    uint64_t getLength() {return len;}
    uintptr_t getVirtualAddress() {return va;}
    unsigned getMapOptions() {return opts;}
    bool cleanReservation(uint32_t *p,uint64_t n) {
        assert(uintptr_t(p)==va && n==len && n==kBytes && (opts&kIOMapCacheMask)==kIOMapCopybackCache);
        ++cacheStores;
        return !badSync;
    }
    void release() override {OSObject::release();if(!refs) delete this;}
} consoleMapping;
struct IODeviceMemory:OSObject {
    uint64_t pa,len;
    static unsigned maps;
    static IODeviceMemory *withRange(uint64_t p,uint64_t n) {
        assert(board.isOpen(&fb));
        auto *m=new IODeviceMemory;
        m->pa=p;m->len=n;
        return m;
    }
    void release() override {delete this;}
    IOMemoryMap *map(unsigned opts) {
        ++maps;
        auto *m=new IOMemoryMap;
        m->pa=pa;m->len=len;m->opts=opts;
        if(pa!=0xae01000) assert(opts&kIOMapReadOnly);
        switch(pa) {
        case 0xae01000:m->va=uintptr_t(rig.mdp);break;
        case 0xaea0000:m->va=uintptr_t(rig.edp);break;
        case 0xaea0400:m->va=uintptr_t(rig.edp)+0x400;break;
        case 0xaf08000:m->va=uintptr_t(disp);break;
        case 0x127000:m->va=uintptr_t(gcc);break;
        case 0x15000000:m->va=uintptr_t(smmu[0]);break;
        case 0x15001000:m->va=uintptr_t(smmu[1]);break;
        case 0x15084000:m->va=uintptr_t(smmu[2]);break;
        default:assert(false);
        }
        return m;
    }
};
unsigned IODeviceMemory::maps;
unsigned allocated,wired;
bool badPage,aliasPage;
struct IOBufferMemoryDescriptor:OSObject {
    unsigned index;
    bool prepared=false;
    static IOBufferMemoryDescriptor *allocate() {
        assert(allocated<3);
        auto *p=new IOBufferMemoryDescriptor;p->index=allocated++;
        return p;
    }
    static IOBufferMemoryDescriptor *inTaskWithOptions(void *t,unsigned,uint64_t n,uint64_t align) {
        assert(t==kernel_task && n==kBytes && align==4096);return allocate();
    }
    static IOBufferMemoryDescriptor *withAddressRange(uint64_t p,uint64_t n,unsigned o,void *t) {
        assert(t==TASK_NULL && n==kBytes && o==(kIODirectionOut|kIOMemoryMapperNone));
        assert(p==dmaBase+allocated*dmaStride);
        return allocate();
    }
    IOMemoryMap *map(unsigned opts) {
        assert(opts==(kIOMapAnywhere|kIOMapCopybackCache) && prepared);
        ++reservedMaps;
        if(index==1 && dmaFault==MapMissing) return nullptr;
        auto *v=new IOMemoryMap;
        v->opts=opts;v->pa=dmaBase+index*dmaStride;
        v->len=kBytes;v->va=uintptr_t(output[index]);
        if(index==1) switch(dmaFault) {
            case MapShort: --v->len;break;
            case WrongPa: v->pa+=4096;break;
            case ReadOnly: v->opts|=kIOMapReadOnly;break;
            case Uncached: v->opts=kIOMapInhibitCache;break;
            default:break;
        }
        return v;
    }
    unsigned getLength() {return kBytes;}
    uint64_t getPhysicalSegment(uint64_t off,uint64_t *span,unsigned mask) {
        assert(mask==kIOMemoryMapperNone && off<kBytes && prepared);
        *span=kBytes-off;
        if(index==1 && badPage && off==4096) return uint64_t(1)<<33;
        if(index==1 && aliasPage) return dmaBase+off;
        return dmaBase+dmaStride*index+off;
    }
    int prepare(unsigned) {assert(!prepared);prepared=true;++wired;return 0;}
    int complete(unsigned) {assert(prepared);prepared=false;--wired;return 0;}
    void *getBytesNoCopy() {assert(prepared);return output[index];}
    int performOperation(unsigned op,unsigned off,unsigned len) {
        assert(op==kIOMemoryIncoherentIOStore && !off && len==kBytes && prepared);
        ++cacheStores;return badSync?-1:0;
    }
    void release() override {assert(!prepared && index+1==allocated);--allocated;delete this;}
};
using IOMemoryDescriptor=IOBufferMemoryDescriptor;
bool mapperAttached,unmapFailed;
struct IOMapper:IOService {
    unsigned maps=0;
    unsigned getPageSize() {return 4096;}
    uint64_t mapToPhysicalAddress(uint64_t address) {
        return address<0x80000000u?address+0x40000000u:address;
    }
    int iovmMapMemory(IOBufferMemoryDescriptor *m,uint64_t off,uint64_t length,unsigned op,
                      IODMAMapSpecification *spec,void *,void *,uint64_t *pa,uint64_t *len) {
        assert(!off && length==kBytes && op==kIODMAMapReadAccess && spec->numAddressBits==32 &&
               spec->alignment==4096 && spec->device==&board && holder==&fb);
        *pa=0x60000000u+dmaStride*m->index;*len=kBytes;++maps;return 0;
    }
    int iovmUnmapMemory(IOBufferMemoryDescriptor *,void *,uint64_t,uint64_t) {
        if(unmapFailed) return -1;
        --maps;return 0;
    }
} iommu;
OSObject *IOService::copyProperty(const char *key) {
    assert(!strcmp(key,"iommu-parent"));
    if(!mapperAttached) return nullptr;
    iommu.retain();return &iommu;
}

#include "YogaMdssPlatform.h"
bool originalConsole=true;
bool yoga::dpu::hamoa::firmwareCurrent(uint64_t pa) {return originalConsole && pa==boot;}
uint32_t disabled=1;
OSObject *IORegistryEntry::getProperty(const char *key) {
    static OSData result;
    static constexpr uint64_t geometry[]={0x15000000,4096,0x15001000,4096,0x15084000,4096};
#define PROPERTY(name,value) if(!strcmp(name,key)) {result.data=&value;result.size=sizeof(value);return &result;}
    if(this==&defaults) {PROPERTY("sleep-disabled",disabled)}
    if(this==&board) {
        PROPERTY("compatible",BootMode::compatible)
        PROPERTY("dpu-topology",BootMode::topology)
        PROPERTY("mdss-stream",BootMode::stream)
        PROPERTY("yoga-mdss-mmio",BootMode::blocks)
        PROPERTY("mdss-clock-ro",BootMode::clocks)
        PROPERTY("mdss-smmu-ro",geometry)
    }
#undef PROPERTY
    return nullptr;
}
namespace yoga::scanout {
PanelSession session;
bool bindPanel(const Binding &b,const Platform &p,IOMemoryMap *m,IOMemoryMap *a,IOMemoryMap *l,
               const Backing *out) {
    return session.connect(b,p,m,a,l,kernel_task,flags,boot,out);
}
bool unbindPanel(uint64_t e) {return session.disconnect(e);}
uint64_t boundEpoch() {return session.epoch();}
}
void clean() {
    assert(!bootPanel.active() && !bootPanel.parked() && !Queue::attached() && !wired && !allocated && !wakeTimer.armed);
    assert(!gate.installed && !powerRoot.level && !priority.fn && !board.holder);
    assert(fb.refs==1 && gate.refs==1 && consoleMapping.refs==1 && board.refs==1 &&
           wakeTimer.refs==1 && !iommu.maps && iommu.refs==1 && !iommu.holder);
}
void adopt() {bootPanel.start(&fb,boot,&consoleMapping);}
void warm(bool live=true) {
    wakeTimer.fire();
    assert(wakeTimer.armed==1020 && !Queue::attached() && !wired);
    rig.time+=1020000000;
    if(live) rig.mdp[frame]+=61;
    wakeTimer.fire();
}
void activate(bool live=true) {adopt();warm(live);}
Resource phase() {return Resource(bootPanel.status()&255);}
Resource cause() {return Resource((bootPanel.status()>>8)&255);}
void fallback(Resource reason) {
    activate();
    assert(phase()==Resource::Timing && cause()==reason && !Queue::attached() && !wired);
    bootPanel.stop();clean();
}
bool stripe(uintptr_t src,uint64_t n,void(*fn)(void *,unsigned),void *ctx) {
    assert(src==uintptr_t(image) && n==kBytes);
    for(unsigned i=0;i<23;++i) fn(ctx,i);
    return true;
}
void logical(bool on) {bootPanel.logicalPower(&fb,&consoleMapping,on);}
void freshBoot() {
    clean();
    bootPanel.~HamoaPanel();
    new (&bootPanel) HamoaPanel{};
    session.~PanelSession();
    new (&session) PanelSession{};
}
void earlyPowerCycle(bool calibrating) {
    adopt();
    if(calibrating) wakeTimer.fire();
    assert(phase()==Resource::WaitingPower && wakeTimer.armed==(calibrating?1020u:10u));
    const auto previous=boundEpoch();
    assert(bool(previous)==calibrating && !Queue::attached() && !wired);
    const auto probes=mmuReads;
    logical(false);
    assert(phase()==Resource::Released && bootPanel.parked() && !bootPanel.active());
    assert(!boundEpoch() && !board.holder && !wakeTimer.armed && !powerRoot.level && priority.fn);
    const auto reads=ioReads;
    fb.power=0;
    logical(true);
    assert(phase()==Resource::WaitingPower && wakeTimer.armed==10 && board.holder==&fb);
    wakeTimer.fire();
    assert(wakeTimer.armed==10 && ioReads==reads && !wired);
    fb.power=1;
    wakeTimer.fire();
    assert(wakeTimer.armed==1020 && boundEpoch() && boundEpoch()!=previous);
    assert(!Queue::attached() && !wired && probes==mmuReads);
    rig.time+=1020000000;
    rig.mdp[frame]+=61;
    wakeTimer.fire();
    assert(phase()==Resource::Native && Queue::ticket() && wired==3 && mmuReads>probes);
    bootPanel.stop(&fb);
    clean();
}
void powerCycle() {
    activate();
    auto firstTicket=Queue::ticket();
    assert(firstTicket && wired==3);
    logical(false);
    logical(false);
    assert(phase()==Resource::Released && bootPanel.parked() && !bootPanel.active());
    assert(!board.holder && !powerRoot.level && !wired && !wakeTimer.armed && priority.fn);
    auto reads=ioReads;
    bootPanel.logicalPower(&board,&consoleMapping,true);
    assert(!wakeTimer.armed && ioReads==reads);
    fb.power=0;
    logical(true);
    logical(true);
    assert(phase()==Resource::WaitingPower && !Queue::attached());
    wakeTimer.fire();
    assert(ioReads==reads && !wired && wakeTimer.armed==10);
    fb.power=1;
    warm();
    const auto secondTicket=Queue::ticket();
    assert(secondTicket && firstTicket!=secondTicket && wired==3 && phase()==Resource::Native);
    // An early wake must wait for both the outstanding frame and GOP.
    assert(Queue::queue(boot,image,kBytes,stripe,[]{return true;})==Step::Submitted);
    logical(false);
    logical(true);
    logical(true);
    assert(phase()==Resource::Draining && wired==3 && Queue::ticket()==secondTicket);
    rig.edge();
    wakeTimer.fire();
    assert(phase()==Resource::Draining && wired==3 && rig.mdp[first]==boot && rig.mdp[flush]);
    rig.edge();
    wakeTimer.fire();
    assert(phase()==Resource::WaitingPower && !Queue::attached() && !wired);
    warm();
    assert(phase()==Resource::Native && Queue::ticket()!=secondTicket);
    // A duplicate off after an early wake invalidates that request.
    assert(Queue::queue(boot,image,kBytes,stripe,[]{return true;})==Step::Submitted);
    rig.edge();
    assert(Queue::poll()==Step::Visible);
    logical(false);
    logical(true);
    logical(false);
    rig.edge();
    wakeTimer.fire();
    assert(bootPanel.parked() && !wakeTimer.armed && !wired);
    bootPanel.stop(&fb);
    reads=ioReads;
    logical(true);
    assert(reads==ioReads);
    clean();
}
void rejectWake(unsigned why) {
    activate();
    logical(false);
    assert(bootPanel.parked());
    const auto reads=ioReads;
    if(why==0) originalConsole=false;
    if(why==1) matches=2;
    if(why==2) board.inactive=true;
    if(why==3) board.holder=&board;
    if(why==4) disabled=0;
    if(why==5) fb.inactive=true;
    if(why==6) consoleMapping.opts=kIOMapReadOnly;
    if(why==7)
        assert(!priority.fn(priority.ctx,nullptr,kIOMessageSystemWillPowerOff,&fb,nullptr,0));
    if(why==8) bootPanel.logicalPower(&fb,nullptr,true);
    if(why==9) consoleMapping.opts=kIOMapCopybackCache;
    if(why==10) ++consoleMapping.va;
    logical(true);
    logical(true);
    assert(ioReads==reads && !wakeTimer.armed && !Queue::attached());
    originalConsole=true;
    matches=disabled=1;
    board.inactive=fb.inactive=false;
    consoleMapping.opts=kIOMapWriteCombineCache;
    consoleMapping.va=uintptr_t(framebuffer);
    board.holder=nullptr;
    if(why==7) {adopt();assert(ioReads==reads);freshBoot();}
    clean();
}
void clockChecks() {
    using Gate=BootMode::Gate;
    using Why=BootMode::Reason;
    constexpr unsigned checked=1u<<27, slots=(1u<<25)|(1u<<26);
    const auto before=mmuReads;
    auto expect=[](Gate gate,Why why,unsigned retry) {
        const auto v=bootPanel.clockStatus();
        assert((v&0xfff)==(unsigned(gate)|(unsigned(why)<<4)|(retry<<8)));
        assert((v&checked) && !(v&(31u<<20)));
    };
    // The order is the hardware read whitelist. In particular a failed
    // MMIO access must never be mistaken for an idle, retryable branch.
    struct Probe {uint32_t *word; Gate gate;};
    const Probe branches[]={{gcc+3,Gate::GccHfAxi}, {disp+0xa8/4,Gate::Ahb},
        {disp+3,Gate::Mdp}, {disp+6,Gate::MdpLut}, {disp+9,Gate::Vsync},
        {disp+0x98/4,Gate::Dp3Link}, {disp+0x9c/4,Gate::Dp3Intf}, {disp+0x94/4,Gate::Dp3Pixel0}};
    unsigned n=1;
    for(const auto &b:branches) {
        ++n;
        auto single=[&](Why why) {
            const unsigned reads=ioReads;
            const unsigned maps=IODeviceMemory::maps;
            adopt();wakeTimer.fire();
            assert(cause()==Resource::ClockOff && phase()==Resource::Released);
            expect(b.gate,why,0);
            assert(ioReads==reads+n && IODeviceMemory::maps==maps+2 && mmuReads==before);
            assert((bootPanel.clockStatus()&slots)==slots);
            clean();
        };
        readFault=b.word;single(Why::Read);readFault=nullptr;
        *b.word=UINT32_MAX;single(Why::Read);
        // An ON FSM or HWCG flag is insufficient without the enable.
        *b.word=0xa0000002;single(Why::NotEnabled);
        assert(((bootPanel.clockStatus()>>12)&63)==0x2a);
        // HWCG applies only to GCC. A different FSM must not pass.
        *b.word=b.gate==Gate::GccHfAxi?0x90000001:0x90000003;
        const auto mappings=IODeviceMemory::maps;
        adopt();
        for(unsigned retry=0;retry<=4;++retry) {
            wakeTimer.fire();
            expect(b.gate,Why::Halted,retry);
            if(retry<4) assert(wakeTimer.armed==1 && phase()==Resource::WaitingPower);
            assert(IODeviceMemory::maps==mappings+2 && mmuReads==before && !wired);
        }
        assert(cause()==Resource::ClockOff);
        clean();
        *b.word=1;
    }
    // Loss of power at the second sample is just as decisive. No mapping
    // outlives the claim if the policy changes during deferred setup.
    gdscReads=0;gdscDrop=2;
    const auto maps=IODeviceMemory::maps;
    adopt();wakeTimer.fire();
    expect(Gate::GdscAfter,Why::DomainOff,0);
    assert(wakeTimer.armed==1 && IODeviceMemory::maps==maps+2);
    gdscDrop=0;
    const auto reads=ioReads;
    disabled=0;wakeTimer.fire();disabled=1;
    assert(cause()==Resource::NoPower && ioReads==reads);
    clean();
    // Missing low-memory reservations are observable before DMA opens.
    dmaFault=NoRange;readFault=gcc+3;
    adopt();wakeTimer.fire();
    assert((bootPanel.clockStatus()&slots)==(1u<<26));
    dmaFault=None;readFault=nullptr;clean();
    // A disabled timing counter is never enabled by this driver. Preserve
    // the failed registration reason even after its monitor is detached.
    const auto count=(kDpuIntf5Off+0xa8u)/4;
    rig.mdp[count]=0;adopt();wakeTimer.fire();clean();
    assert(rig.mdp[count]==0 && mmuReads==before && cause()==Resource::NoCounter);
    assert(((bootPanel.clockStatus()>>20)&31u)==1+unsigned(Status::CountersOff));
    rig.mdp[count]=3;
    puts("PASS MDSS: GDSC bracket, 8 gated branches, no-vote/fault refusals, deferred probe, DP3 cause");
}
void settledBoot() {
    const auto before=mmuReads;
    const auto maps=IODeviceMemory::maps;
    gcc[3]=0x80000001;
    adopt();wakeTimer.fire();
    assert(wakeTimer.armed==1 && mmuReads==before && IODeviceMemory::maps==maps+2);
    // X1E HF-AXI idles under HWCG. The DISP MDP clock reports FSM ON.
    gcc[3]=0x80000003;disp[3]=0xa0000001;
    // Cross the frame boundary during the initial timing bracket.
    frameReads=0;crossedFrame=2;
    wakeTimer.fire();
    assert(frameReads>=4 && wakeTimer.armed==1020 && mmuReads==before && !wired);
    crossedFrame=0;
    rig.time+=1020000000;
    rig.mdp[frame]+=61;
    wakeTimer.fire();
    assert(phase()==Resource::Native && Queue::attached() && wired==3 && mmuReads>before);
    const auto v=bootPanel.clockStatus();
    assert((v&0xfff)==0x100 && (v&(3u<<18))==(3u<<18));
    const auto stores=cacheStores;
    assert(Queue::queue(boot,image,kBytes,stripe,[]{return true;})==Step::Submitted);
    assert(cacheStores==stores+1);
    rig.edge();
    assert(Queue::poll()==Step::Visible);
    bootPanel.stop();rig.edge();wakeTimer.fire();clean();
    gcc[3]=disp[3]=1;
    puts("PASS MDSS: gated AXI, FSM ON, transient halt, frame-edge retry, actual dual-pipe fixture latch");
}
void nativeAdmissionEdge() {
    // Six frame reads through timing-only bind, baseline and calibration.
    // Native admission brackets timing at 7/8, then rechecks after CTL/VIG
    // at 9. An edge on that last read must restart the whole observation.
    for(unsigned value:{0u,UINT32_MAX-61u}) {
        rig.mdp[frame]=value;
        crossedFrame=9;frameReads=0;
        activate();
        assert(phase()==Resource::Native && Queue::attached() && wired==3);
        assert(frameReads==12 && rig.mdp[frame]==uint32_t(value+62u));
        assert(!(bootPanel.clockStatus()&(31u<<20)) && !rig.mdp[flush]);
        crossedFrame=0;
        bootPanel.stop();clean();
    }
    // At most one retry shared with the timing bracket. The two additional
    // reads are from the existing timing-only fallback, with DMA released.
    for(unsigned edge:{8u,9u}) {
        crossedFrame=edge;crossedAgain=edge+3;frameReads=0;
        fallback(Resource::NotBootPlanes);
        assert(frameReads==crossedAgain+2);
        assert(((bootPanel.clockStatus()>>20)&31u)==1+unsigned(Status::Unstable));
    }
    // Two increments on one read simulate a discontinuous counter.
    crossedFrame=crossedAgain=9;frameReads=0;
    fallback(Resource::NotBootPlanes);
    assert(frameReads==11);
    crossedAgain=0;
    // Re-read CTL and both planes on retry. A fault anywhere in that
    // second observation ends all I/O, even on the final frame read.
    auto deny=[](unsigned index,unsigned denied) {
        readFault=rig.mdp+index;
        denyNth=denied;
        faultReads=faultAt=frameReads=0;
        activate();
        assert(faultReads==denied && faultAt==ioReads && cause()==Resource::WrongDisplay);
        assert(((bootPanel.clockStatus()>>20)&31u)==1+unsigned(Status::ReadFailed));
        clean();
    };
    for(unsigned n:{9u,10u,11u,12u}) deny(frame,n);
    deny(flush,2);
    deny(first,3);
    deny(second,3);
    readFault=nullptr;denyNth=crossedFrame=0;
    puts("PASS MDSS: native admission final frame edge, wrap, shared retry limit, jump and read faults");
}
void lostGate() {
    // Count gate checks through cold timing, calibration and native bind,
    // then force a guarded-read failure at each one, including the first
    // attempt to transition out of the timing-only owner.
    readFault=gcc+3;
    denyNth=~0u;
    faultReads=0;
    activate();
    assert(phase()==Resource::Native);
    const auto checks=faultReads;
    assert(checks>=6);
    bootPanel.stop();clean();
    for(unsigned n=1;n<=checks;++n) {
        faultAt=faultReads=0;denyNth=n;
        adopt();wakeTimer.fire();
        if(wakeTimer.armed==1020) {
            rig.time+=1020000000;
            rig.mdp[frame]+=61;
            wakeTimer.fire();
        }
        assert(faultAt==ioReads && !wakeTimer.armed && faultReads==n);
        assert((bootPanel.clockStatus()&255u)==0x23 && cause()==Resource::ClockOff);
        clean();
    }
    denyNth=0;
    for(const auto index:{first,second}) {
        readFault=rig.mdp+index;
        faultAt=faultReads=0;
        activate();
        assert(faultAt==ioReads && faultReads==1 && cause()==Resource::WrongDisplay);
        clean();
    }
    // First three DP3 reads are timing probe, baseline and calibration.
    // The native bind rechecks the counters and both source addresses.
    constexpr unsigned count=(kDpuIntf5Off+0xa8u)/4;
    for(const auto index:{count,first,second,flush}) {
        readFault=rig.mdp+index;
        denyNth=index==count?4:(index==flush?1:2);
        faultAt=faultReads=0;
        activate();
        assert(faultAt==ioReads && faultReads==denyNth && cause()==Resource::WrongDisplay);
        assert(((bootPanel.clockStatus()>>20)&31u)==1+unsigned(Status::ReadFailed));
        clean();
    }
    denyNth=0;
    readFault=nullptr;
    printf("PASS MDSS: all %u acquisition gate failures, DP3, CTL and both VIG read faults stop I/O\n",checks);
}
int main() {
    consoleMapping.pa=boot;consoleMapping.len=kBytes;consoleMapping.va=uintptr_t(framebuffer);
    consoleMapping.opts=kIOMapWriteCombineCache;
    rig.mdp[first]=rig.mdp[second]=boot;
    matches=0;adopt();clean();
    matches=2;adopt();clean();
    matches=1;disabled=0;adopt();clean();
    disabled=1;board.holder=&board;adopt();assert(cause()==Resource::OpenBusy);
    board.holder=nullptr;clean();
    assert(!ioReads && !IODeviceMemory::maps);
    fb.power=0;
    adopt();wakeTimer.fire();assert(wakeTimer.armed && !ioReads);
    fb.power=1;
    for(unsigned i=0;i<=4;++i) wakeTimer.fire();
    assert(cause()==Resource::ClockOff && (bootPanel.clockStatus()&255)==0x32);clean();
    disp[0x1000/4]=0x80000000;gcc[3]=1;
    for(auto off:{0xa8,0xc,0x18,0x24,0x94,0x98,0x9c}) disp[off/4]=1;
    clockChecks();
    activate(false);assert(!mmuReads && cause()==Resource::NoCounter);clean();
    assert(((bootPanel.clockStatus()>>20)&31u)==1+unsigned(Status::RateMismatch));
    smmu[0][8]=0x48000000|(13<<9)|1;
    smmu[0][9]=0x60000080;
    smmu[0][0x800/4]=0x80021c00;
    smmu[0][0xc00/4]=4;
    smmu[1][4]=1<<16;
    smmu[1][0x800/4+4]=1;
    smmu[2][0]=1;
    fallback(Resource::NoDomain);
    assert((bootPanel.status()>>16)==DmaWindow::NotIdentity);
    smmu[2][0]=0;
    settledBoot();
    nativeAdmissionEdge();
    lostGate();
    for(auto f:{NoRange,High,Duplicate,InVideo,Hole,MapMissing,MapShort,WrongPa,ReadOnly,Uncached}) {
        reservedMaps=0;
        dmaFault=f;
        fallback(Resource::NoBuffers);
        assert(reservedMaps==(f<=Hole ? 0u : 2u));
        const unsigned expected=f==NoRange?DisplayBuffers::NoReservation:
                                f<=Hole?DisplayBuffers::BadRanges:DisplayBuffers::BadMapping;
        assert((bootPanel.status()>>24)==expected);
    }
    dmaFault=None;
    badPage=true;fallback(Resource::NoBuffers);badPage=false;
    aliasPage=true;fallback(Resource::NoBuffers);aliasPage=false;
    mapperAttached=true;
    reservedUse=0;
    fallback(Resource::NoDomain);
    iommu.provider=&board;
    DisplayBuffers slots;
    Backing backing{};
    Binding grant{boot,epoch,BootPresent,522540000,{},{}};
    assert(iommu.open(&fb));
    assert(slots.open(&iommu,nullptr,&board,boot,{boot,kBytes},grant,backing));
    assert(slots.begin(1) && !slots.close() && slots.end(1,false));
    unmapFailed=true;
    assert(!slots.close() && iommu.maps==3 && wired==3 && allocated==3);
    unmapFailed=false;
    assert(slots.close());
    iommu.close(&fb);
    clean();
    activate();
    assert(phase()==Resource::Native && Queue::attached() && iommu.maps==3 && wired==3);
    gate.gated=false;
    assert(!priority.fn(priority.ctx,nullptr,kIOMessageSystemWillRestart,&fb,nullptr,0));
    gate.gated=true;
    freshBoot();
    mapperAttached=false;
    assert(!reservedUse);
    mmuReads=0;activate();
    assert(reservedUse==2); // Independent range preview and the live checked mapping.
    assert(phase()==Resource::Native && wired==3 && mmuReads>0 && mmuReads<128);
    const auto before=mmuReads;
    dp3::observe(generation);
    assert(before==mmuReads);
    const auto stores=cacheStores;
    badSync=true;
    assert(Queue::queue(boot,image,kBytes,stripe,[]{return true;})==Step::Blocked);
    assert(rig.mdp[first]==boot && !rig.mdp[flush]);
    badSync=false;
    // Simulate a bright boot screen, then two unrelated native frames.
    memset(framebuffer,0xff,kBytes);
    for(unsigned i=0;i<kBytes/4;++i) image[i]=i*0x31ab8fu;
    assert(Queue::queue(boot,image,kBytes,stripe,[]{return true;})==Step::Submitted);
    assert(rig.mdp[first]==dmaBase && rig.mdp[second]==dmaBase && cacheStores==stores+2);
    rig.edge();
    assert(Queue::poll()==Step::Visible);
    for(unsigned i=0;i<kBytes/4;++i) image[i]^=0x328afc51u;
    assert(Queue::queue(boot,image,kBytes,stripe,[]{return true;})==Step::Submitted);
    rig.edge();
    assert(Queue::poll()==Step::Visible && framebuffer[0]==UINT32_MAX);
    assert(rig.mdp[first]==dmaBase+dmaStride);
    mustPublish=output[1];
    memset(image,0,kBytes); // The producer can already be gone.
    IOPowerStateChangeNotification n{&acks,0};
    assert(!priority.fn(priority.ctx,nullptr,kIOMessageSystemWillSleep,&fb,&n,sizeof(n)));
    assert(n.returnValue==200000 && !acks && wakeTimer.armed && wired==3);
    wakeTimer.fire();
    assert(phase()==Resource::Draining && rig.mdp[first]==boot && wired==3 && !acks);
    mustPublish=nullptr;
    rig.edge();
    wakeTimer.fire();clean();
    assert(acks==1 && phase()==Resource::Released);
    freshBoot();
    consoleMapping.opts=kIOMapInhibitCache;
    earlyPowerCycle(false);
    earlyPowerCycle(true);
    powerCycle();
    for(unsigned why=0;why<=10;++why) rejectWake(why);
    activate();logical(false);logical(true);
    board.holder=&board; // Claim lost while waiting for power. Never close the new holder.
    logical(false);
    assert(board.holder==&board && !bootPanel.parked() && !wakeTimer.armed);
    board.holder=nullptr;
    clean();
    activate();logical(false);logical(true);
    warm(false);
    assert(cause()==Resource::NoCounter && !bootPanel.parked());
    clean();
    activate();
    disp[0x94/4]=0;
    dp3::observe(generation);
    assert(phase()==Resource::Quarantined && cause()==Resource::ClockOff && !rig.mdp[flush]);
    assert((bootPanel.clockStatus()&0xfff)==0x4a && !wakeTimer.armed);
    bootPanel.stop();clean();
    // A synchronous halt on the display gate cannot wait for itself.
    // Neither delayed wake nor a stale timer may re-read the controller.
    disp[0x94/4]=1;
    activate();
    assert(Queue::queue(boot,image,kBytes,stripe,[]{return true;})==Step::Submitted);
    logical(false);
    logical(true);
    assert(!priority.fn(priority.ctx,nullptr,kIOMessageSystemWillRestart,&fb,nullptr,0));
    const auto last=ioReads;
    wakeTimer.fire();
    logical(true);
    bootPanel.stop(&fb);
    assert(ioReads==last && phase()==Resource::Quarantined && wired==3 && !wakeTimer.armed);
    puts("PASS MDSS: PM revalidation, synchronous/async GOP restore, stale wake, halt, DMA quarantine");
}
