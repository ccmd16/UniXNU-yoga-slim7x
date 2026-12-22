/* SPDX-License-Identifier: MIT */
#pragma once
// Linux test declarations for the production owner. Keep the same native
// transport, wire model, lease and publishers as the release fault sweep.
#define YOGA_IRQ_HOST_TEST 1
static unsigned yogaKernelPageSize=4096;
#define PAGE_SIZE yogaKernelPageSize
#define OSDeclareDefaultStructors(x)
#define OSDefineMetaClassAndStructors(x,y)
using IOReturn=int;
using UInt32=uint32_t;
using vm_size_t=uintptr_t;
constexpr UInt32 kIOMessageSystemWillRestart=1,kIOMessageSystemWillPowerOff=2;
struct IONotifier {
    using Action=IOReturn(*)(void *,void *,UInt32,IOService *,void *,vm_size_t);
    bool ready=true,deny=false;
    Action fn=nullptr;
    void *target=nullptr;
    void remove(){assert(fn);fn=nullptr;target=nullptr;}
    void send(UInt32 type){assert(fn && !fn(target,nullptr,type,nullptr,nullptr,0));}
};
static IONotifier pm;
IOService *IOService::getPMRootDomain() {
    static IOService root;
    return pm.ready?&root:nullptr;
}
static auto *registerPrioritySleepWakeInterest(IONotifier::Action fn,void *target,void *) {
    assert(!pm.fn && pm.ready);
    if(pm.deny) return static_cast<IONotifier*>(nullptr);
    pm.fn=fn;pm.target=target;
    return &pm;
}
constexpr int kIOReturnSuccess=0, kIOInterruptTypeLevel=1;
static const OSObject *kOSBooleanTrue=nullptr;
class OSSymbol final: public OSObject {};
class OSArray final: public OSObject {
public:
    std::vector<OSObject*> data;
    unsigned getCount() { return unsigned(data.size()); }
    OSObject *getObject(unsigned i) {return data.at(i);}
};
class IOTimerEventSource {
    using Action=void(*)(OSObject*,IOTimerEventSource*);
    OSObject *client;
    Action action;
public:
    unsigned delay=0;
    bool fail=false;
    static auto *timerEventSource(OSObject *c,Action fn) {
        auto *t=new IOTimerEventSource;
        t->client=c;t->action=fn;return t;
    }
    int setTimeoutMS(unsigned ms){delay=ms*1000;return fail ? -1 : 0;}
    int setTimeoutUS(unsigned us){
        assert(us==100 || us==250 || (us>=500 && us<=2000));
        delay=us;return fail ? -1 : 0;
    }
    void cancelTimeout(){delay=0;}
    void tick(){assert(delay);fixture_delay(delay);delay=0;action(client,this);}
    void release(){assert(!delay);delete this;}
};
class IOInterruptEventSource {
public:
    using Action=void(*)(OSObject*,IOInterruptEventSource*,int);
    bool enabled=false, inAction=false;
    OSObject *owner=nullptr;
    Action fn=nullptr;
    unsigned queued=0;
    static auto *interruptEventSource(OSObject *o, Action action,IOService *line=nullptr,int index=0) {
        assert(index==0 && (!line || (line->isOpen(static_cast<IOService*>(o)) && line->trigger==1)));
        auto *s=new IOInterruptEventSource;
        s->owner=o;s->fn=action;return s;
    }
    void enable(){enabled=true;}
    void disable(){enabled=false;}
    void interruptOccurred(void *,IOService *,int index) {
        assert(index==0 && enabled && tlmm.context && !tlmm.masked && (!(tlmm.cfg&1u) || tlmm.failWrite));
        ++queued;
    }
    void deliver(){assert(queued);unsigned count=queued;queued=0;wake(int(count));}
    void wake(int count=1){
        assert(enabled && !inAction);
        inAction=true;fn(owner,this,count);inAction=false;
    }
    void release(){assert(!enabled && !inAction && !tlmm.context);delete this;}
};
class IOWorkLoop {
public:
    IOTimerEventSource *timer=nullptr;
    IOInterruptEventSource *irq=nullptr;
    bool reject=false;
    static auto *workLoop(){return new IOWorkLoop;}
    int addEventSource(IOTimerEventSource *s){assert(!timer);timer=s;return 0;}
    int addEventSource(IOInterruptEventSource *s){if(reject)return -1;assert(!irq);irq=s;return 0;}
    void removeEventSource(IOTimerEventSource *s){assert(timer==s);timer=nullptr;}
    void removeEventSource(IOInterruptEventSource *s){assert(irq==s && !irq->enabled);irq=nullptr;}
    template<class Action> int runAction(Action fn,OSObject *client){
        return fn(client,nullptr,nullptr,nullptr,nullptr);
    }
    void release(){assert(!timer && !irq);delete this;}
};
static int pendingLeds=-1;
extern "C" bool yoga_take_pending_leds(void *device,uint8_t *bits) {
    assert(device && bits);
    if(pendingLeds<0) return false;
    *bits=uint8_t(pendingLeds);
    pendingLeds=-1;
    return true;
}
#include "../package/yoga-input-lab/YogaQup0KeyboardOwner.cpp"
static unsigned makeHints;
extern "C" unsigned yoga_ui_event(unsigned kind) {
    assert(kind==yoga::ui::Make || kind==yoga::ui::Scroll);
    if(kind==yoga::ui::Make) ++makeHints;
    return 0;
}
#undef PAGE_SIZE

extern "C" bool armcpu_yoga_gpio67_claim(IOService *client,bool(*notify)(void *),void *context) {
    assert(tlmm.board && currentlyOwned && !tlmm.client && tlmm.masked);
    ++tlmm.claims;
    if(tlmm.busy) return false;
    tlmm.client=client;tlmm.notify=notify;tlmm.context=context;
    return true;
}
extern "C" bool armcpu_yoga_gpio67_owned(IOService *c) {
    if(++tlmm.jointChecks==tlmm.denyJointAt) return false;
    return tlmm.client==c && currentlyOwned && !tlmm.revoked;
}
extern "C" bool armcpu_yoga_gpio67_rearm(IOService *c) {
    assert(tlmm.client==c && tlmm.masked && !tlmm.quiet && !(tlmm.cfg&1u));
    if(tlmm.armFailure) return false;
    ++tlmm.rearms;
    tlmm.masked=false;
    return true;
}
extern "C" bool armcpu_yoga_gpio67_quiesce(IOService *c) {
    assert(tlmm.client==c && !tlmm.quiet);
    tlmm.quiet=true;
    tlmm.masked=true;
    return true;
}
extern "C" bool armcpu_yoga_gpio67_release(IOService *c,bool clean) {
    assert(tlmm.client==c && tlmm.quiet && tlmm.masked);
    tlmm.clean=clean && !tlmm.releaseFailure;
    tlmm.client=nullptr;tlmm.notify=nullptr;tlmm.context=nullptr;
    ++tlmm.releases;
    return tlmm.clean;
}

// Inject parent summary IRQs at ArmCpu's callback boundary. The production
// TLMM dispatcher must mask/ack just the active child, leave the parent
// routable and defer all QUP/LED work until its event source runs.
static void exerciseGpio67(const IOPlatformDevice &board) {
    using Irq=yoga::keylease::KeyboardIrq;
    using Domain=yoga::keylease::Gpio67Domain;
    enum Case {Absent, WrongTopology, Page16K, Conflict, RejectSource, ParentBusy, BadPa,
               ConfigRead, MaskFail, AckFail, ArmFail, IgnoreEnable, Enabled, Pending, Ordinary,
               ColdKey, NoPM, LatePM, Backlog, TimerFirst, Storm, Miss, Revoke, RearmDenied,
               AckFault, StatusFault, RearmFault, EarlyIrq, Sibling, TimerStop, Halt, Restart,
               RestoreLost, RestoreChanged, Led, ShortWake, ShortTimer, Count};
    for(unsigned what=0;what<Count;++what) {
        fixture_reset();
        keys=stops=pointers=mmioReads=0;
        tlmm=Gpio67Registers{};
        tlmm.board=true;
        pm.ready=what!=LatePM;
        pm.deny=what==NoPM;
        yogaKernelPageSize=what==Page16K?16384:4096;
        IOPlatformDevice nub=board;
        const uint32_t wrong[]={3,67,8,373};
        if(what==WrongTopology) nub.put(Domain::property,wrong);
        else if(what!=Absent) nub.put(Domain::property,Domain::topology);
        if(what==Conflict) nub.put("yoga-keyboard-irq-service",wrong);
        if(what==ParentBusy) tlmm.busy=true;
        if(what==BadPa) tlmm.wrongMap=true;
        if(what==ConfigRead) tlmm.failRead=true;
        if(what==MaskFail) tlmm.failWrite=1;
        if(what==AckFail) tlmm.failWrite=2;
        if(what==ArmFail) tlmm.armFailure=true;
        if(what==IgnoreEnable) tlmm.ignoreEnable=true;
        if(what==EarlyIrq) tlmm.irqOnEnable=true;
        if(what==Enabled) tlmm.cfg=0xfe81;
        if(what==Pending) {tlmm.cfg=0x71;tlmm.status=1;}
        const uint32_t original=tlmm.cfg;
        const uint32_t enabled=(original&~0xffu)|0x71;
        YogaQup0KeyboardOwner owner;owner.parent=&nub;
        assert(owner.start(&nub));
        auto *wl=owner.getWorkLoop();
        wl->reject=what==RejectSource;
        auto tick=[&](){wl->timer->tick();};
        auto status=[](){return yoga_key_irq_snapshot()&65535u;};
        tick();
        assert((yoga_kbd_snapshot()&65535)==32 && !wl->irq);
        if(what==ColdKey) fixture_queue(1,0);
        tick();
        if(what==LatePM || what==NoPM) {
            assert(status()==Irq::PowerPending && !wl->irq && !tlmm.claims && !pm.fn);
            pm.ready=true;pm.deny=false;
            fixture_delay(1100000);tick();
        }
        if(what<Enabled) {
            assert(!tlmm.client && tlmm.masked && tlmm.cfg==original);
            if(what<=RejectSource) assert(!tlmm.claims);
            if(what<=ConfigRead) assert(!tlmm.changes);
            assert(status()==(what==Absent?Irq::Polling:what==IgnoreEnable?Irq::Revoked:Irq::Rejected));
            // A rejected grant must not disable the QUP owner.
            fixture_queue(1,0);tick();
            fixture_queue(0,0);tick();
            assert(keys==2 && !wl->irq && !yoga_key_tlmm_snapshot());
        } else {
            assert(tlmm.client && !tlmm.masked && tlmm.rearms==1 && !tlmm.status &&
                   wl->irq && wl->irq->enabled && status()==Irq::Active);
            if(what==EarlyIrq) {
                assert(wl->irq->queued==1 && tlmm.cfg==(enabled&~1u));
                wl->irq->deliver();
                assert(yoga_key_tlmm_snapshot()==1);
            }
            assert(tlmm.cfg==enabled);
            if(what==Storm) {
                for(unsigned n=0;n<256;++n) tlmm.signal(false);
                assert(tlmm.masked && !wl->irq->queued);
                tick();
                assert(status()==Irq::Storm && (yoga_key_arm_snapshot()&1));
                assert(yoga_key_tlmm_snapshot()==(256ull<<32));
            } else if(what==Miss) {
                for(unsigned i=0;i<3;++i) {
                    fixture_delay(30000);
                    fixture_queue(1-(i&1),0);tick();
                }
                assert(keys==3 && status()==Irq::Missed && !tlmm.client);
                fixture_queue(0,0);tick();assert(keys==4);
            } else if(what==Halt || what==Restart) {
                tlmm.signal();
                pm.send(what==Halt?kIOMessageSystemWillPowerOff:kIOMessageSystemWillRestart);
                assert(!tlmm.client && status()==Irq::Stopped && !wl->timer->delay);
            } else if(what==StatusFault || what==AckFault || what==RearmFault ||
                      what==Revoke || what==RearmDenied || what==TimerStop) {
                if(what==StatusFault) tlmm.failStatus=true;
                if(what==AckFault) tlmm.failWrite=tlmm.changes+2;
                tlmm.signal();
                if(what==RearmFault) tlmm.failWrite=tlmm.changes+2;
                if(what==Revoke) tlmm.revoked=true;
                if(what==RearmDenied) tlmm.denyJointAt=tlmm.jointChecks+2;
                if(what==TimerStop) wl->timer->fail=true;
                wl->irq->deliver();
                assert(!tlmm.client && !wl->irq->enabled);
                assert(status()==(what==TimerStop?Irq::Stopped:Irq::Revoked));
                if(what!=TimerStop) assert(yoga_key_irq_snapshot()>>48==1);
                if(what==RearmFault || what==AckFault || what==StatusFault)
                    assert(yoga_key_arm_snapshot()&2);
            } else if(what==ShortWake || what==ShortTimer) {
                // A fresh IRQ can arrive before its readable FIFO. A short
                // low at the next timer tick must still admit the report.
                const unsigned before=writes;
                const auto hintsBefore=makeHints;
                uint32_t baseline[8]{};
                yoga_key_detail(baseline);
                tlmm.signal();
                if(what==ShortWake) {
                    fixture_delay(2317);
                    wl->irq->deliver();
                    assert(wl->timer->delay==250 && writes==before && !keys);
                    assert(yoga_key_latency_snapshot()==((1ull<<48)|(1ull<<32)|2317));
                }
                fixture_queue(1,0);
                pulseLimit=8;pulseStart=pulseToCommand=0;
                tick();
                assert(keys==1 && pulseToCommand>=8 && !pulseLimit);
                if(what==ShortTimer) wl->irq->deliver();
                const auto timing=yoga_key_latency_snapshot();
                assert((timing>>48)==1 && ((timing>>16)&65535)>0 && !yoga_key_poll_snapshot());
                fixture_queue(0,0);tlmm.signal();wl->irq->deliver();
                assert(keys==2 && (yoga_key_latency_snapshot()>>48)==2 && !yoga_key_sync_snapshot());
                uint32_t detail[8]{};
                yoga_key_detail(detail);
                assert(detail[0]==baseline[0]+1 && detail[1]==baseline[1]+1);
                assert(detail[2] && detail[4] && detail[5] && makeHints==hintsBefore+1);
                if(what==ShortWake) assert(detail[6]==baseline[6]+1 && detail[7]>=2317);
            } else if(what==Backlog) {
                for(unsigned n=0;n<4;++n) fixture_queue(1-(n&1),0);
                tlmm.signal();
                wl->irq->deliver();
                assert(keys==2 && !(tlmm.cfg&1) && status()==Irq::MaskedWaitHigh && wl->timer->delay==100);
                tick();
                assert(keys==4 && tlmm.cfg==enabled && status()==Irq::Active);
                assert(yoga_key_irq_snapshot()==(1ull|(1ull<<16)|(2ull<<32)));
            } else {
                if(what==Sibling) {
                    tlmm.signal(false);
                    assert(!wl->irq->queued && tlmm.cfg==enabled);
                }
                const auto n=keys;
                for(unsigned i=n;i<2;++i) {
                    fixture_queue(1-i,0);
                    const unsigned old=writes;
                    tlmm.signal();
                    assert(writes==old && !tlmm.status && !(tlmm.cfg&1) && wl->irq->queued==1);
                    if(what==Led) pendingLeds=i?0:2;
                    if(what==TimerFirst) tick();
                    wl->irq->deliver();
                    assert(keys==i+1 && !tlmm.masked && tlmm.cfg==enabled && tlmm.rearms==1);
                    if(what==Led) {
                        fixture_led(i+1,i?0:2);
                        assert(yoga_led_snapshot()==i+1);
                    }
                }
                assert((yoga_key_tlmm_snapshot()&UINT32_MAX)==2-n+unsigned(what==EarlyIrq));
                assert((yoga_key_tlmm_snapshot()>>32)==unsigned(what==Sibling));
                assert(((yoga_key_irq_snapshot()>>32)&65535)==(what==TimerFirst?0u:2-n));
                if(what==RestoreLost) tlmm.releaseFailure=true;
                if(what==RestoreChanged) tlmm.cfg=0x5670;
            }
        }
        owner.stop(&nub);
        if(what==RestoreLost || what==RestoreChanged) assert(status()==Irq::Unrestored && !tlmm.clean);
        owner.free();
        assert(!currentlyOwned && !tlmm.client && !liveMaps && !nub.forClient && !pm.fn && stops==2);
        assert(tlmm.cfg==(what==RestoreChanged?0x5670u:original));
    }

    // After a real make, the low interval for a break can end before the
    // work loop sees it. Inject the interrupt at the production boundary.
    // Only TWO valid GETs can confirm a release. A high line, a pending
    // bit, elapsed time or motion by itself cannot establish key state.
    enum Pulse { Released, Held, Empty, NoLatch, AlreadyRead, TouchOnly,
                 TouchDuringWake, LostRearm, PhysicalFirst, NewLatch, RevokedAfterFirst,
                 TouchAfterFirst, StillDownAfterFirst, ReleasedPhysically, PulseCount };
    for(unsigned test=0;test<PulseCount;++test) {
        fixture_reset();
        keys=stops=pointers=mmioReads=0;
        tlmm=Gpio67Registers{};
        tlmm.board=pm.ready=true;
        pm.deny=false;
        yogaKernelPageSize=4096;
        IOPlatformDevice nub=board;
        nub.put(Domain::property,Domain::topology);
        YogaQup0KeyboardOwner owner;owner.parent=&nub;
        assert(owner.start(&nub));
        auto *wl=owner.getWorkLoop();
        auto tick=[&](unsigned usec){fixture_delay(usec);wl->timer->tick();};
        tick(0);tick(0);
        assert(wl->irq && (tlmm.cfg&1u) && !tlmm.masked && !keys);
        fixture_queue(1,0);tlmm.signal();
        if(test==AlreadyRead) tick(0); // timer wins, IRQ must not count the same latch twice
        wl->irq->deliver();
        assert(keys==1 && !yoga_key_sync_snapshot() && !tlmm.masked && yoga_key_tlmm_snapshot()==1);
        fixture_snapshot(test==Held?1:test==Empty?2:0);
        if(test==TouchOnly || test==TouchDuringWake) {
            unbuttonedMoves=1;fixture_mouse_move(4);
        }
        if(test==TouchOnly) tick(0);
        else if(test!=AlreadyRead) {
            if(test==LostRearm) tlmm.ignoreEnable=true;
            tlmm.signal(test!=NoLatch);
            if(test!=NoLatch) wl->irq->deliver();
            else assert(!wl->irq->queued);
        }
        assert(keys==1 && !yoga_key_sync_snapshot() && !yoga_key_poll_snapshot());
        if(test==TouchOnly || test==TouchDuringWake) assert(pointers==1);
        if(test==PhysicalFirst) fixture_queue(0,0);
        tick(300000);
        if(test==Released) {
            assert(yoga_key_sync_snapshot()==1 && keys==1);
            tick(10000);
            assert(yoga_key_sync_snapshot()==1 && keys==1);
            tick(50000);
            assert(yoga_key_sync_snapshot()==(2ull|(1ull<<48)) && keys==2);
        } else if(test>=NewLatch) {
            assert(yoga_key_sync_snapshot()==1 && keys==1);
            if(test==NewLatch) tlmm.signal();
            if(test==RevokedAfterFirst) tlmm.revoked=true;
            if(test==TouchAfterFirst) {unbuttonedMoves=1;fixture_mouse_move(4);}
            if(test==StillDownAfterFirst) fixture_snapshot(1);
            if(test==ReleasedPhysically) fixture_queue(0,0);
            tick(60000);
            if(test==NewLatch) wl->irq->deliver();
            if(test==StillDownAfterFirst) assert(yoga_key_sync_snapshot()==(2ull|(1ull<<16)));
            else assert(yoga_key_sync_snapshot()==1);
            if(test==TouchAfterFirst) assert(pointers==1 && !unbuttonedMoves);
            if(test==RevokedAfterFirst) assert(tlmm.masked && !tlmm.client);
            assert(keys==(test==ReleasedPhysically?2u:1u));
        } else if(test==Held) {
            assert(yoga_key_sync_snapshot()==(1ull|(1ull<<16)) && keys==1);
            tick(6000000);
            assert(yoga_key_sync_snapshot()==(1ull|(1ull<<16)) && keys==1);
        } else if(test==Empty) {
            for(unsigned i=1;i<=4;++i) {
                const auto n=i<3?i:3u;
                assert(yoga_key_sync_snapshot()==(n|(uint64_t(n)<<32)) && keys==1);
                tick(1100000);
                assert(yoga_key_sync_snapshot()==(n|(uint64_t(n)<<32)) && keys==1);
                if(i<4) {tlmm.signal();wl->irq->deliver();tick(0);}
            }
        } else {
            tick(1000000);
            assert(!yoga_key_sync_snapshot() && keys==(test==PhysicalFirst?2u:1u));
        }
        if(keys==1) {fixture_queue(0,0);tick(0);}
        assert(keys==2 && !(yoga_key_hold_snapshot()&65535));
        owner.stop(&nub);owner.free();
        assert(!currentlyOwned && !tlmm.client && !liveMaps && tlmm.masked &&
               tlmm.clean);
    }
    tlmm=Gpio67Registers{};
    printf("PASS GPIO67 TLMM owner: %d routes, %d release pulses, mask/ack, high drain, LED, revoke and restore\n",Count,PulseCount);
}
