// SPDX-License-Identifier: MIT
// Production controller, slot channel and NativeLegacyDisplay wait methods.
// The simulated mappings live entirely in normal memory. No physical I/O.
#define PORT_TEST 1
#define YOGA_SCANOUT_TEST 1
#define YOGA_IOSURFACE_PROVIDER 1
#include "yoga-dpu-hamoa.cpp"
#include "../yoga-display/YogaPanelSession.h"
#include "../yoga-display/YogaProducerEpoch.h"
static unsigned changed;
extern "C" bool yoga_adreno_capture(const uint64_t *,uint32_t *s,uint64_t *gen) {
    s[0]=s[1]=45; s[2]=changed==2?2:1; s[3]=0;
    *gen=0x100000001ull+(changed==1);
    return changed!=3;
}
class IOService {};
class IOMemoryMap {};
namespace yoga::dpu::hamoa {
unsigned shutdowns=0,suspends=0,wakes=0;
bool cbReady=true,cbWaiting=false;
bool cb4Firmware(){return cbReady;}
bool cb4Pending(){return cbWaiting;}
static unsigned delay=500,irqDone,watchdogs;
unsigned vblankDelay(){return delay;}
void panelWakeStat(bool watchdog){++(watchdog?watchdogs:irqDone);}
uint64_t cb4TakeLatch(uint64_t serial,void *surface,void *mem,bool wide) {
    return serial==37 && surface && mem && wide && !cbWaiting?42:0;
}
bool cb4Active(){return true;}
bool modeHeld(){return true;}
void relinquishMode(IOService *d){assert(d);++shutdowns;}
void logicalPower(IOService *d,IOMemoryMap *map,bool on) {
    assert(d && map);
    if(on) ++wakes;
    else ++suspends;
}
}
namespace {
using namespace yoga::scanout;
using Queue=Channel<Provider>;
alignas(4096) uint32_t sourceImage[yoga::xr10::pixels];
alignas(4096) uint32_t buffers[3][yoga::xr10::pixels];
constexpr uint64_t console=0x90000000;
bool corrupt;
bool render(uintptr_t input,uint64_t length,void (*stripe)(void *,unsigned),void *ctx) {
    assert(input==uintptr_t(sourceImage) && length==kBytes);
    for(unsigned i=23;i;--i) stripe(ctx,i-1);
    if(corrupt) sourceImage[40*2944+368]^=4;
    return true;
}
struct Display:IOService {
    using OSObject=Display;
    using NativeLegacyDisplay=Display;
    static constexpr unsigned kRequestSurfaces=0;
    struct OriginalLegacySwapRequest {OSObject *surface;} a{this},b{this};
    int memory{};
    int *native_legacy_surface_descriptor(OSObject *s){return s==this?&memory:nullptr;}
    void noteScanTaken(const OriginalLegacySwapRequest *r,int *m){assert(r==head && m==&memory);}
    bool traceGpuComplete=true,fenceCaptured=true,yogaInvalid=false,yogaEpochHeld=true;
    unsigned fenceTarget=42;
    yoga::producer::Snapshot yogaCaptured{42,42,1,0,0x100000001ull};
    yoga::producer::Surface yogaSurfaceKey{};
    const OriginalLegacySwapRequest *head=&a,*fenceFor=nullptr;
    bool primary=true, logicalPM=true, transferred=false, shadowValid=true;
    IOMemoryMap map;
    IOMemoryMap *bootMapping=&map;
    unsigned done=0, retry=0, errors=0, format=0;
    uint64_t clock=1, id=13;
    enum { kIOReturnSuccess=0, kIOReturnNotReady=-1 };
    struct Timer {
        int status=0;
        bool armed=false, released=false;
        void (*handler)(OSObject *,Timer *)=nullptr;
        static Timer *timerEventSource(OSObject *d,void (*fn)(OSObject *,Timer *)) {
            if(!d->allocate) return nullptr;
            d->drain.released=false;
            d->drain.handler=fn;
            return &d->drain;
        }
        void release() {assert(!armed && !released);released=true;}
        void cancelTimeout() { armed=false; }
        int setTimeoutUS(unsigned us) {assert((us==500 || us==16666) && !released);armed=!status;return status;}
    } timer, drain, *fenceTimer=&timer;
    using IOTimerEventSource=Timer;
    bool allocate=true, add=true, added=false;
    Display *getWorkLoop() { return this; }
    int addEventSource(Timer *t) {
        assert(t==&drain && !added);
        added=add;
        return add?kIOReturnSuccess:kIOReturnNotReady;
    }
    void removeEventSource(Timer *t) {
        assert(t==&drain && added);
        added=false;
    }
    uint64_t traceId(const OriginalLegacySwapRequest *r) {return r==head?id:0;}
    static inline unsigned pm=3;
    static unsigned yoga_scanout_generation() {return pm;}
    const OriginalLegacySwapRequest *pendingSwapRequest(){return head;}
    bool isValidated(const OriginalLegacySwapRequest *r) {return r && r==head;}
    void countFormat(unsigned f) {format=f;}
    uint64_t nowUs() {return clock;}
    uint64_t mach_absolute_time(){return 42;}
    void finishTransfer(const OriginalLegacySwapRequest *r,bool force,uint64_t ns) {
        assert(!force && ns==42 && isValidated(r) && transferred && !yogaRequest);
        ++done;
        transferred=false;
    }
    void kickSwapQueue(){assert(!transferred && !yogaRequest);++retry;}
    void native_legacy_transfer_observed(int status,const OriginalLegacySwapRequest *,unsigned bytes) {
        if(status==kIOReturnSuccess && bytes==yoga::dpu::hamoa::kBytes) return;
        assert(status==kIOReturnNotReady && !bytes);
        ++errors;
    }
#include "../yoga-display/YogaNativeFlip.inc"
    Timer refresh, *vsyncTimer=&refresh;
    bool vsyncArmed=true,gated=true,publish=true;
    unsigned vsyncHz=60,updates=0;
    uint64_t vsyncInterval=16666666, vsyncPllAnchor=1, measuredPeriod=1, lastConfirmedLatchAbs=1;
    struct Period {void reset(){}} periodEst;
    bool inGate(){return gated;}
    void nanoseconds_to_absolutetime(uint64_t n,uint64_t *out){*out=n;}
    bool native_legacy_set_refresh_properties(void *owner){
        assert(owner==this && !vsyncArmed && !refresh.armed && vsyncHz==yogaMeasuredHz);
        return publish;
    }
    void native_legacy_vsync_observed(unsigned event,unsigned hz){
        assert(event==(publish?6u:7u) && hz==vsyncHz);++updates;
    }
    void armVsync(){vsyncArmed=refresh.armed=true;}
#include "../yoga-display/YogaMeasuredVsync.inc"
    void tick() {
        assert((timer.armed!=drain.armed) && transferred && yogaRequest);
        clock+=500;
        if(drain.armed) {
            drain.armed=false;
            drain.handler(this,&drain);
        } else {
            timer.armed=false;
            yogaPanelTick();
        }
    }
    ~Display() {yogaReleaseDrain();assert(!added && !timer.armed && !yogaRequest);}
};
struct Fixture {
    Rig rig{};
    PanelSession client{};
    Display display{};
    unsigned writers=0, ends=0, aborts=0;
    bool allow=true;
    static bool begin(void *ctx,uint64_t generation,unsigned i) {
        auto &f=*static_cast<Fixture *>(ctx);
        assert(generation==epoch && i<3);
        if(!f.allow) return false;
        assert(!f.writers++);
        assert(Queue::restore()==Step::Blocked); // no reentrant switch or detach
        return true;
    }
    static bool end(void *ctx,uint64_t generation,unsigned i,bool sync) {
        auto &f=*static_cast<Fixture *>(ctx);
        assert(f.writers--==1 && generation==epoch && i<3);
        if(sync) ++f.ends; else ++f.aborts;
        return true;
    }
    Backing backing{console,{},this,begin,end};
    Fixture() {
        for(unsigned i=0;i<3;++i) backing.slots[i]={buffers[i],rig.b.slot[i].iova,kBytes};
    }
    bool connect() {
        return client.connect(rig.b,rig.platform,rig.maps[0],rig.maps[1],rig.maps[2],&task,
                              flags,console,&backing);
    }
    Step queue() {
        return Queue::queue(console,sourceImage,kBytes,render,[]{return true;});
    }
    Step submit() {
        return display.yogaSubmit(Queue::ticket(),display.head,display.pm,console,sourceImage,kBytes,render);
    }
    void startFrame() {
        const auto step=submit();
        assert(step==Step::Submitted);
        display.yogaAwait(display.head,display.pm,step,Queue::ticket());
        assert(!display.shadowValid);
    }
    ~Fixture() {
        assert(!client.epoch() && !Queue::attached() && !writers && rig.pins==rig.unpins);
    }
};
void rotate() {
    Fixture f;
    auto &d=f.display;
    uint64_t cost[LatchTiming::Width]{};
    assert(timing.snapshot(cost) && cost[LatchTiming::Xr]==0);
    assert(f.queue()==Step::Firmware && !f.ends);
    assert(f.connect() && !f.connect());
    assert(Queue::queue(console,buffers[0],kBytes,nullptr,[]{return true;})==Step::Blocked);
    assert(Queue::queue(console+1,sourceImage,kBytes,nullptr,[]{return true;})==Step::Blocked);
    assert(Queue::queue(console,sourceImage,kBytes-1,nullptr,[]{return true;})==Step::Blocked);
    assert(!f.ends && !f.aborts);
    corrupt=true;
    assert(f.queue()==Step::Blocked && f.aborts==1 && f.rig.mdp[first]==gop);
    corrupt=false;
    for(unsigned i=0;i<6;++i) {
        sourceImage[0]=0x3ff00000u | (i<<2);
        f.startFrame();
        assert(f.queue()==Step::Blocked && f.ends==i+1);
        assert(f.rig.mdp[first]==f.rig.b.slot[i%3].iova && f.rig.mdp[first]==f.rig.mdp[second]);
        assert(buffers[i%3][0]==(0xffff0000u|i));
        if(i) assert(buffers[(i+2)%3][0]==(0xffff0000u|(i-1)));
        d.tick(); // VIG address matches, flush still pending
        f.rig.mdp[flush]=0;
        d.tick(); // flush cleared but no frame boundary
        assert(timing.snapshot(cost) && cost[LatchTiming::Xr]==i);
        assert(d.done==i);
        f.rig.edge();
        d.tick();
        assert(d.done==i+1 && !d.transferred && d.format==9);
        assert(timing.snapshot(cost) && cost[LatchTiming::Xr]==i+1 &&
               cost[LatchTiming::PrepareUs]==0 && cost[LatchTiming::LatchUs]==(i+1)*1500);
        assert(Queue::poll(Queue::ticket())==Step::Blocked); // no second latch
        ++d.id;
    }
    assert(d.yogaNeedFirmware(d.head));
    d.tick();
    assert(!d.retry);
    f.rig.edge();
    d.tick();
    assert(d.retry==1 && d.done==6 && !d.errors && !d.yogaNeedFirmware(d.head));
    assert(timing.snapshot(cost) && cost[LatchTiming::Xr]==6);
    LatchTiming isolated{};
    isolated.record(Input::Bgra,110,3510,16777);
    isolated.record(Input::Blank,1,101,16669);
    isolated.record(Input::Xr10,9,8,10);
    isolated.record(Input::Xr10,1,3,2);
    assert(isolated.snapshot(cost) && !cost[0] && cost[1]==1 && cost[2]==1 &&
           cost[3]==3500 && cost[4]==29835 && cost[5]==1);
    ++isolated.version; // writer preempted, no spin from a panic snapshot
    assert(!isolated.snapshot(cost));
    assert(f.client.disconnect(epoch));
}
void normalSlots() {
    auto plain=[](uint32_t format,uint32_t n,uint64_t base,uint64_t w,uint64_t h,uint64_t pitch,uint64_t bytes) {
        return plainBgra(format,n,base,w,h,pitch,bytes);
    };
    constexpr uint32_t bgra=0x42475241;
    assert(plain(bgra,0,0,2944,1840,kPitch,kBytes));
    for(unsigned fmt:{0x26424741u,0x52476841u,0x62336138u})
        assert(!plain(fmt,0,0,2944,1840,kPitch,kBytes));
    assert(!plain(bgra,1,0,2944,1840,kPitch,kBytes));
    assert(!plain(bgra,0,4,2944,1840,kPitch,kBytes));
    assert(!plain(bgra,0,0,2943,1840,kPitch,kBytes));
    assert(!plain(bgra,0,0,2944,1839,kPitch,kBytes));
    assert(!plain(bgra,0,0,2944,1840,kPitch+4,kBytes));
    assert(!plain(bgra,0,0,2944,1840,kPitch,kBytes-1));
    assert(!plain(bgra,0,0,2944,1840,kPitch,1ull<<32));
    Fixture f;
    auto &d=f.display;
    assert(f.connect());
    const auto t=Queue::ticket();
    auto enqueue=[&](Input input,const uint32_t *src,uint64_t size,yoga::xr10::Dispatch dispatch) {
        return d.yogaSubmit(t,d.head,d.pm,console,src,size,dispatch,input);
    };
    assert(enqueue(Input::Blank,sourceImage,kBytes,render)==Step::Blocked);
    assert(enqueue(Input::Blank,nullptr,0,render)==Step::Blocked);
    assert(enqueue(Input::Bgra,nullptr,0,nullptr)==Step::Blocked);
    assert(enqueue(Input::Bgra,sourceImage,kBytes-4,render)==Step::Blocked);
    assert(enqueue(Input(99),sourceImage,kBytes,render)==Step::Blocked);
    assert(!f.ends && !f.rig.stores && !d.done);
    // A pure black swap needs neither a producer nor an Adreno fence.
    auto blank=[&](unsigned slot) {
        const auto done=d.done;
        yoga::producer::Guard ignored{{},nullptr,
            [](void *,yoga::producer::Snapshot &) {assert(false);return false;}};
        const auto status=d.yogaSubmit(t,d.head,d.pm,console,nullptr,0,nullptr,Input::Blank,&ignored);
        assert(status==Step::Submitted && f.rig.mdp[first]==f.rig.b.slot[slot].iova);
        d.yogaAwait(d.head,d.pm,status,t,Input::Blank);
        for(auto pixel:buffers[slot]) assert(pixel==0xff000000u);
        d.tick();assert(d.done==done);
        f.rig.edge();d.tick();assert(d.done==done+1);
        ++d.id;
    };
    blank(0);
    assert(d.done==1 && Queue::ticket()==t);
    f.startFrame();
    f.rig.edge();d.tick();
    ++d.id;
    assert(Queue::ticket()==t && d.done==2);
    for(unsigned i=0;i<kBytes/4;++i) sourceImage[i]=i*0x700311u;
    corrupt=true;
    assert(enqueue(Input::Bgra,sourceImage,kBytes,render)==Step::Blocked);
    assert(f.aborts==1 && f.rig.mdp[first]==f.rig.b.slot[1].iova);
    corrupt=false;
    const auto step=enqueue(Input::Bgra,sourceImage,kBytes,render);
    assert(step==Step::Submitted && f.rig.mdp[first]==f.rig.b.slot[2].iova);
    d.yogaAwait(d.head,d.pm,step,t,Input::Bgra);
    for(unsigned i=0;i<kBytes/4;++i) assert(buffers[2][i]==(0xff000000u|sourceImage[i]));
    d.tick();assert(d.done==2);
    f.rig.edge();d.tick();
    assert(d.done==3 && d.format==8 && Queue::ticket()==t);
    ++d.id;
    blank(0);
    assert(Queue::ticket()==t && !f.client.disconnect(epoch));
    f.rig.edge();
    assert(f.client.disconnect(epoch));
    std::puts("PASS guarded blank/XR10/BGRA transitions, opaque pixels and latch-only completion");
}
// Pixel zero is outside the old sparse grid. A leading-stripe change must
// stop the first VIG write even if the producer counters did not change.
bool raceAfterFirstStripe(uintptr_t input,uint64_t length,void (*stripe)(void *,unsigned),void *ctx) {
    assert(input==uintptr_t(sourceImage) && length==kBytes);
    stripe(ctx,0);
    sourceImage[0]^=0xfc;
    for(unsigned i=1;i<yoga::xr10::stripes;++i) stripe(ctx,i);
    return true;
}
void producerRace(Input input,unsigned where) {
    using yoga::producer::Guard;
    using yoga::producer::Snapshot;
    Fixture f;
    auto &d=f.display;
    assert(f.connect());
    f.startFrame();
    f.rig.edge();d.tick();
    ++d.id;
    const auto t=Queue::ticket();
    const auto writes=f.rig.stores;
    const auto oldFront=f.rig.mdp[first];
    const auto oldPixel=buffers[0][0];
    assert(writes==3 && f.ends==1 && d.done==1 && Queue::ticket()==t);
    sourceImage[0]=0;
    struct State {
        Fixture *owner;
        unsigned where, reads;
        Snapshot value;
    } state{&f,where,0,{7,7,1,0,0x100000009ull}};
    const auto sample=+[](void *ctx,Snapshot &result) {
        auto &s=*static_cast<State *>(ctx);
        ++s.reads;
        result=s.value;
        // Trigger either during conversion, in cache maintenance, or
        // at a sparse sample site that causes Prepare::run to fail first.
        if(s.where==3 || (s.where==0 && sourceImage[0]) ||
           (s.where==1 && s.owner->ends>1) ||
           (s.where==2 && s.owner->aborts)) {
            // A generation change alone disqualifies the capture, even
            // before the new job appears in the global submitted prefix.
            if(s.where!=0) ++result.issued;
            ++result.generation;
        }
        return true;
    };
    Guard guard{state.value,&state,sample};
    auto submit=[&](Guard &g,yoga::xr10::Dispatch dispatch) {
        return d.yogaSubmit(t,d.head,d.pm,console,sourceImage,kBytes,dispatch,input,&g);
    };
    corrupt=where==2;
    const auto step=submit(guard,where==0 || where==4?raceAfterFirstStripe:render);
    corrupt=false;
    assert(step==Step::Blocked && !guard.ok() && !f.writers);
    assert(f.aborts==unsigned(where==0 || where==2 || where==4) && f.ends==1+unsigned(where==1));
    if(where==4) assert(!guard.changed && !guard.unavailable &&
                       guard.result==yoga::producer::Check::Retry);
    assert(f.rig.stores==writes && f.rig.mdp[first]==oldFront && f.rig.mdp[second]==oldFront);
    assert(!f.rig.mdp[flush] && buffers[0][0]==oldPixel);
    assert(d.done==1 && !d.transferred && !d.yogaRequest && !d.timer.armed && !d.drain.armed);
    const auto reads=state.reads;
    assert(!guard.validate() && state.reads==reads); // no query after loss
    // The retry has a new completed prefix and must overwrite the whole
    // same free slot. No request completed or moved to GOP in between.
    state.value={8,8,1,0,0x10000000aull};
    state.where=4;
    Guard retry{state.value,&state,sample};
    assert(submit(retry,render)==Step::Submitted && retry.ok() && state.reads>reads);
    assert(f.rig.mdp[first]==f.rig.b.slot[1].iova && d.done==1);
    const auto wanted=input==Input::Bgra?(0xff000000u|sourceImage[0]):Prepare::bgra(sourceImage[0]);
    assert(buffers[1][0]==wanted);
    d.yogaAwait(d.head,d.pm,Step::Submitted,t,input);
    f.rig.edge();d.tick();
    assert(d.done==2 && !f.client.disconnect(epoch));
    f.rig.edge();
    assert(f.client.disconnect(epoch));
}
void cancel(unsigned which) {
    Fixture f;
    auto &d=f.display;
    assert(f.connect());
    f.startFrame();
    if(which==0) { d.head=&d.b; d.tick(); }
    if(which==1) { ++d.pm; d.tick(); }
    if(which==2) { ++d.id; d.tick(); } // same head address, different validated request
    if(which==3) { d.yogaPower(false); d.yogaPanelTick(); assert(!d.retry && d.yogaPaused); }
    if(which==4) d.yogaCancelFlip();
    assert(!d.done && d.errors==unsigned(which<3) && !d.transferred && !d.timer.armed && !d.drain.armed);
    assert(!f.client.disconnect(epoch));
    f.rig.edge();
    assert(!f.client.disconnect(epoch)); // firmware address pending
    f.rig.edge();
    assert(f.client.disconnect(epoch));
    if(which==3) {
        ++d.pm;
        d.yogaPower(true);
        d.yogaPower(true);
        assert(!d.yogaPaused && d.retry==1);
    }
}
void recover(unsigned which) {
    Fixture f;
    auto &d=f.display;
    assert(f.connect() && d.yogaReserveDrain());
    if(which==0) d.timer.status=1;
    if(which==3) {
        corrupt=true;
        auto step=f.submit();
        corrupt=false;
        assert(step==Step::Blocked && f.aborts==1);
        d.yogaAwait(d.head,d.pm,step,Queue::ticket());
    } else {
        f.startFrame();
        if(which==1) {d.clock+=50000; d.tick();}
        if(which==2) {d.timer.status=1; d.tick();}
        assert(d.drain.armed && d.yogaRestoring && !d.timer.armed && !d.retry);
        f.rig.edge();
        d.tick();
        assert(f.rig.mdp[first]==gop && d.drain.armed && !d.retry);
        f.rig.edge();
        d.tick();
    }
    assert(d.retry==1 && d.yogaGopRetry==d.traceId(d.head) && d.errors==1);
    assert(!d.done && !d.transferred && !d.drain.armed && !d.timer.armed);
    d.drain.handler(&d,&d.drain); // queued wake after the grant was restored
    assert(d.retry==1 && !d.done);
    auto writes=f.ends;
    assert(f.submit()==Step::Firmware && f.submit()==Step::Firmware && f.ends==writes);
    ++d.id;
    d.timer.status=0;
    f.startFrame(); // next validated head may use DPU again
    f.rig.edge();
    d.tick();
    assert(d.done==1 && f.ends==writes+1 && !f.client.disconnect(epoch));
    f.rig.edge();
    assert(f.client.disconnect(epoch));
}
void staleTicket() {
    Fixture f;
    auto &d=f.display;
    assert(f.connect());
    const auto ticket=Queue::ticket();
    f.startFrame();
    f.rig.edge();
    assert(!f.client.disconnect(epoch));
    f.rig.edge();
    assert(f.client.disconnect(epoch));
    PanelSession other;
    assert(other.connect(f.rig.b,f.rig.platform,f.rig.maps[0],f.rig.maps[1],f.rig.maps[2],&task,
                         flags,console,&f.backing));
    assert(Queue::ticket()!=ticket && f.queue()==Step::Submitted);
    const auto before=f.rig.pins;
    d.tick();
    assert(!d.done && !d.retry && d.errors==1 && f.rig.pins==before);
    assert(Queue::restore(ticket)==Step::Blocked && Queue::poll(ticket)==Step::Blocked);
    assert(f.rig.pins==before);
    f.rig.edge();
    assert(!other.disconnect(epoch));
    f.rig.edge();
    assert(other.disconnect(epoch));
}
void reserveAndBound(bool frozen) {
    Fixture f;
    auto &d=f.display;
    assert(f.connect());
    d.allocate=false;
    assert(f.submit()==Step::Firmware && !d.added && !f.ends);
    d.allocate=true;
    d.add=false;
    assert(f.submit()==Step::Firmware && !d.added && d.drain.released && !f.ends);
    d.add=true;
    d.timer.status=1;
    f.startFrame();
    assert(d.drain.armed);
    if(frozen) {
        for(unsigned n=0;n<200;++n) {d.tick(); d.clock-=500;}
    } else {d.clock+=100000; d.tick();}
    assert(!d.done && !d.retry && !d.timer.armed && !d.drain.armed && d.yogaAbandoned);
    f.rig.time+=100000000;
    assert(!f.client.disconnect(epoch));
    f.rig.fetchedStopped=true;
    assert(f.client.disconnect(epoch));
}
void stopWhileDraining() {
    Fixture f;
    auto &d=f.display;
    assert(f.connect());
    d.timer.status=1;
    f.startFrame();
    assert(d.drain.armed);
    auto pins=f.rig.pins;
    d.yogaStopping=true;
    d.yogaCancelFlip();
    d.yogaReleaseDrain();
    d.drain.handler(&d,&d.drain);
    d.yogaPower(true);
    assert(!d.retry && !d.done && !d.drain.armed && !d.added && f.rig.pins==pins);
    assert(f.submit()==Step::Blocked && f.rig.pins==pins);
    f.rig.edge();
    assert(!f.client.disconnect(epoch));
    f.rig.edge();
    assert(f.client.disconnect(epoch));
}
void loss() {
    Fixture f;
    assert(f.connect());
    f.startFrame();
    f.rig.deny=true;
    f.display.tick();
    assert(!f.display.done && !f.client.disconnect(epoch) && Queue::attached());
    assert(f.queue()==Step::Blocked && f.ends==1);
    f.rig.fetchedStopped=true;
    assert(f.client.disconnect(epoch));
}
void invalid(unsigned which) {
    Fixture f;
    if(which==0) f.backing.slots[2].cpu=buffers[0];
    if(which==1) --f.backing.slots[0].bytes;
    if(which==2) f.backing.slots[0].iova=gop;
    if(which==3) ++f.backing.slots[1].cpu;
    if(which==4) f.backing.end=nullptr;
    assert(!f.connect() && !f.ends && f.rig.mdp[first]==gop);
}
}
int main() {
    {
        Display d;
        d.refresh.armed=true;
        d.gated=false;d.yogaFollowRate(90103);d.gated=true;
        for(auto bad:{0u,44999u,125001u}) d.yogaFollowRate(bad);
        assert(!d.updates && d.vsyncHz==60);
        d.vsyncHz=90; // 83ED publishes a fixed rate before the first calibration.
        d.yogaFollowRate(90103);d.yogaFollowRate(90103);
        assert(d.updates==1 && d.refresh.armed && d.vsyncArmed && d.vsyncHz==90);
        assert(d.vsyncInterval==11111111 && !d.measuredPeriod && !d.vsyncPllAnchor);
        d.yogaFollowRate(45000);assert(d.vsyncHz==45 && d.vsyncInterval==22222222);
        d.yogaFollowRate(125000);assert(d.vsyncHz==125 && d.vsyncInterval==8000000);
        d.yogaFollowRate(59804);assert(d.vsyncHz==60 && d.vsyncInterval==16666666);
        d.publish=false;d.yogaFollowRate(90103);
        assert(d.updates==5 && d.yogaRetryRefresh && d.vsyncHz==90 && d.vsyncArmed);
        d.publish=true;d.yogaFollowRate(90103);d.yogaFollowRate(90103);
        assert(d.updates==6 && !d.yogaRetryRefresh);
    }
    {
        Display d;
        cbWaiting=true;
        d.yogaWaitCB(d.head,true,37,true);
        d.tick();assert(!d.done && !d.retry);
        cbWaiting=false;
        d.tick();assert(d.done==1 && d.format==9 && !d.retry && !d.fenceFor && !d.yogaCbSerial);
    }
    for(changed=1;changed<=4;++changed) {
        Display d;
        d.yogaWaitCB(d.head,true,changed==4?38:37,true);
        d.tick();assert(d.retry==1 && !d.done && d.yogaCbRecheck && !d.yogaCbSerial);
    }
    changed=0;
    {
        Display d; delay=16666;
        d.yogaWaitCB(d.head,true,37,true);
        assert(d.drain.armed && d.yogaAwaitingIrq);
        d.yogaPanelTick(true);
        d.yogaPanelTick(true);
        assert(irqDone==1 && !watchdogs && d.done==1 && !d.drain.armed);
        d.yogaWaitCB(d.head,true,37,true);
        d.tick();
        assert(irqDone==1 && watchdogs==1 && d.done==2);
        delay=500;
    }
    {
        Display d;
        cbWaiting=true;
        d.yogaWaitCB(d.head,true);
        d.tick();
        assert(d.fenceFor==d.head && d.transferred && !d.retry && !d.done);
        cbWaiting=false;
        d.tick();
        assert(d.fenceFor==d.head && !d.transferred && d.retry==1 && !d.done);
        d.fenceFor=nullptr;
        cbReady=false;
        assert(d.yogaNeedFirmware(d.head) && d.transferred && !d.fenceFor);
        cbReady=true;
        d.tick();
        assert(d.retry==2 && !d.errors && !d.transferred);
        d.yogaWaitCB(d.head,true);
        ++d.id;
        d.tick();
        assert(!d.fenceFor && !d.transferred && d.retry==2);
        d.yogaWaitCB(d.head,true);
        d.yogaCancelFlip();
        assert(!d.fenceFor && !d.transferred && !d.drain.armed);
        d.yogaWaitCB(d.head,true);
        cbWaiting=true;
        for(unsigned i=0;i<200;++i) d.tick();
        cbWaiting=false;
        assert(!d.fenceFor && !d.transferred && d.errors==1 && d.retry==2 && !d.done);
        std::puts("PASS CB4 asynchronous latch, restore, stale head, cancellation and timeout");
    }
    rotate();
    assert(yoga::scanout::read(Queued)==6 && yoga::scanout::read(Confirmed)==6);
    for(unsigned i=0;i<5;++i) {cancel(i); invalid(i);}
    for(unsigned i=0;i<4;++i) recover(i);
    staleTicket();
    reserveAndBound(false);
    reserveAndBound(true);
    stopWhileDraining();
    assert(shutdowns==1 && suspends==1 && wakes==1);
    normalSlots();
    for(auto input:{Input::Xr10,Input::Bgra})
        for(unsigned where=0;where<5;++where) producerRace(input,where);
    std::puts("PASS XR10/BGRA: producer changed during copy or sync, no flip until a fresh capture");
    loss();
    std::puts("PASS Hamoa XR10 rotation, latch-only retirement, PM, stale ticket, bounded GOP retry, grant loss");
}
