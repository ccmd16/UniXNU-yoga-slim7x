// SPDX-License-Identifier: MIT
// Production controller, slot channel and NativeLegacyDisplay wait methods.
// The simulated mappings live entirely in normal memory. No physical I/O.
#define PORT_TEST 1
#define YOGA_SCANOUT_TEST 1
#include "yoga-dpu-hamoa.cpp"
#include "../yoga-display/YogaPanelSession.h"
class IOService {};
class IOMemoryMap {};
namespace yoga::dpu::hamoa {
unsigned shutdowns=0,suspends=0,wakes=0;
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
    struct OriginalLegacySwapRequest {} a,b;
    const OriginalLegacySwapRequest *head=&a;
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
        int setTimeoutUS(unsigned us) {assert(us==500 && !released);armed=!status;return status;}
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
        assert(status==kIOReturnNotReady && !bytes);
        ++errors;
    }
#include "../yoga-display/YogaNativeFlip.inc"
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
        assert(d.done==i);
        f.rig.edge();
        d.tick();
        assert(d.done==i+1 && !d.transferred && d.format==9);
        assert(Queue::poll(Queue::ticket())==Step::Blocked); // no second latch
        ++d.id;
    }
    assert(d.yogaNeedFirmware(d.head));
    d.tick();
    assert(!d.retry);
    f.rig.edge();
    d.tick();
    assert(d.retry==1 && d.done==6 && !d.errors && !d.yogaNeedFirmware(d.head));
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
    rotate();
    assert(yoga::scanout::read(Queued)==6 && yoga::scanout::read(Confirmed)==6);
    for(unsigned i=0;i<5;++i) {cancel(i); invalid(i);}
    for(unsigned i=0;i<4;++i) recover(i);
    staleTicket();
    reserveAndBound(false);
    reserveAndBound(true);
    stopWhileDraining();
    assert(shutdowns==1 && suspends==1 && wakes==1);
    loss();
    std::puts("PASS Hamoa XR10 rotation, latch-only retirement, PM, stale ticket, bounded GOP retry, grant loss");
}
