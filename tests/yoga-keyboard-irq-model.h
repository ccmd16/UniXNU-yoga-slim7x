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
    int setTimeoutUS(unsigned us){assert(us==500);delay=us;return fail ? -1 : 0;}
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
        assert(index==0 && enabled && tlmm.context==this && tlmm.masked);
        ++queued;
    }
    void deliver(){assert(queued);unsigned count=queued;queued=0;wake(int(count));}
    void wake(int count=1){
        assert(enabled && !inAction);
        inAction=true;fn(owner,this,count);inAction=false;
    }
    void release(){assert(!enabled && !inAction && tlmm.context!=this);delete this;}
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
extern "C" bool yoga_take_pending_leds(void*,uint8_t*) {return false;}
#include "../package/yoga-input-lab/YogaQup0KeyboardOwner.cpp"
#undef PAGE_SIZE

extern "C" bool armcpu_yoga_gpio67_claim(IOService *client,void(*notify)(void *),void *context) {
    assert(tlmm.board && currentlyOwned && !tlmm.client && tlmm.masked);
    ++tlmm.claims;
    if(tlmm.busy) return false;
    tlmm.client=client;tlmm.notify=notify;tlmm.context=context;
    return true;
}
extern "C" bool armcpu_yoga_gpio67_owned(IOService *c) {
    if(++tlmm.jointChecks==tlmm.denyJointAt) {
        tlmm.noMorePdc=true;
        return false;
    }
    return tlmm.client==c && currentlyOwned && !tlmm.revoked;
}
extern "C" bool armcpu_yoga_gpio67_rearm(IOService *c) {
    assert(armcpu_yoga_gpio67_owned(c) && tlmm.masked && !tlmm.quiet && !(tlmm.cfg&1) &&
           tlmm.enabled() && !(tlmm.pdcConfig&(tlmm.separate()?15u:23u)));
    if(tlmm.armFailure) return false;
    ++tlmm.rearms;
    tlmm.masked=false;
    return true;
}
extern "C" bool armcpu_yoga_gpio67_quiesce(IOService *c) {
    assert(tlmm.client==c && !tlmm.quiet);
    tlmm.quiet=true;
    tlmm.masked=true;
    return !tlmm.quietFailure;
}
extern "C" bool armcpu_yoga_gpio67_release(IOService *c,bool clean) {
    assert(tlmm.client==c && tlmm.quiet && tlmm.masked);
    tlmm.clean=clean && !tlmm.releaseFailure;
    tlmm.client=nullptr;tlmm.notify=nullptr;tlmm.context=nullptr;
    ++tlmm.releases;
    return tlmm.clean;
}

static void exerciseKeyboardIrq(const IOPlatformDevice &board) {
    using Irq=yoga::keylease::KeyboardIrq;
    enum Case {Absent, RawData, WrongGPIO, WrongPinSpec, WrongIRQ, Duplicate, NonSymbol, Edge, Busy,
               Reject, Tlmm, Direct, Late, Drop, Storm, Miss, Timer, Count};
    for(unsigned what=0;what<Count;++what) {
        fixture_reset();
        keys=stops=pointers=mmioReads=0;
        IOPlatformDevice nub=board;
        IOService endpoint;
        const uint32_t pinSpec[]={67,8}, qup[]={0,373,4}, gpio3[]={3,8};
        const uint32_t pdc[]={88,563,595},tlmm[]={67,208,240};
        OSData slot(what==WrongPinSpec?gpio3:pinSpec,sizeof(pinSpec));
        OSArray specs,controllers;
        specs.data.push_back(&slot);
        OSSymbol name;
        controllers.data.push_back(what==NonSymbol?static_cast<OSObject*>(&endpoint):&name);
        if(what==Duplicate) specs.data.push_back(&slot);
        endpoint.objects["IOInterruptControllers"]=&controllers;
        endpoint.objects["IOInterruptSpecifiers"]=&specs;
        endpoint.put("compatible","lenovo,yoga-slim7x-kbd-irq");
        endpoint.put("hid-attention-gpio",what==WrongGPIO?3u:67u);
        endpoint.put("interrupts",pinSpec);
        if(what==WrongIRQ) endpoint.put("yoga-keyboard-irq-route",qup);
        else if(what==Tlmm) endpoint.put("yoga-keyboard-irq-route",tlmm);
        else endpoint.put("yoga-keyboard-irq-route",pdc);
        if(what==Edge) endpoint.trigger=0;
        if(what==Busy) endpoint.allowOpen=false;
        if(what==RawData) nub.put(Irq::link,pinSpec);
        else if(what!=Absent && what!=Late) nub.objects[Irq::link]=&endpoint;
        YogaQup0KeyboardOwner owner;owner.parent=&nub;
        assert(owner.start(&nub));
        auto *wl=owner.getWorkLoop();
        wl->reject=what==Reject;
        wl->timer->tick();
        assert((yoga_kbd_snapshot()&65535)==32 && !wl->irq);
        wl->timer->tick();
        auto status=[](){return yoga_key_irq_snapshot()&65535u;};
        if(what==Late) {
            assert(status()==Irq::Polling && !wl->irq);
            nub.objects[Irq::link]=&endpoint;
            fixture_delay(1100000);wl->timer->tick();
        }
        if(what<Tlmm) {
            assert(!wl->irq && !endpoint.forClient &&
                   status()==(what==Absent?Irq::Polling:Irq::Rejected));
            fixture_queue(1,0);wl->timer->tick();
            fixture_queue(0,0);wl->timer->tick();
            assert(keys==2);
            if(what==Absent) {
                for(unsigned i=0;i<2;++i) {
                    pulseLimit=16;pulseStart=pulseToCommand=0;
                    fixture_queue(1-i,0);wl->timer->tick();
                    assert(pulseToCommand && pulseToCommand<16 && !pulseLimit && keys==i+3);
                }
                fixture_delay(33000);
                auto before=mmioReads,w=writes;
                wl->timer->tick();
                assert(mmioReads-before<20 && writes==w && keys==4);
            }
        } else {
            assert(wl->irq && wl->irq->enabled && endpoint.isOpen(&owner) && status()==Irq::Active);
            if(what==Drop) {
                unsigned reads=mmioReads,before=writes;
                nub.objects.erase(Irq::link);
                wl->irq->wake();
                assert(mmioReads==reads && writes==before && !wl->irq->enabled && status()==Irq::Revoked);
            } else if(what==Storm) {
                unsigned before=writes;
                for(unsigned i=0;i<8;++i) wl->irq->wake();
                assert(writes==before && !keys && !wl->irq->enabled && status()==Irq::Storm);
            } else if(what==Miss) {
                for(unsigned i=0;i<3;++i) {
                    fixture_delay(30000);
                    fixture_queue(1-(i&1),0);wl->timer->tick();
                }
                assert(keys==3 && !wl->irq->enabled && status()==Irq::Missed);
                fixture_queue(0,0);
            } else if(what==Timer) {
                wl->timer->fail=true;wl->irq->wake();
                assert(!wl->irq->enabled && !wl->timer->delay && status()==Irq::Stopped);
                assert((yoga_kbd_snapshot()&65535)==33 && !liveMaps);
            } else {
                // Coalescing is advisory, one press and one physical break.
                for(unsigned i=0;i<2;++i) {
                    pulseLimit=16;pulseStart=pulseToCommand=0;
                    fixture_queue(1-i,0);wl->irq->wake(63);
                    assert(pulseToCommand && pulseToCommand<16 && !pulseLimit && keys==i+1);
                }
                assert(yoga_key_irq_snapshot()==(1ull|(2ull<<16)|(2ull<<32)));
                auto before=writes;
                wl->timer->tick();
                assert(keys==2 && writes==before);
            }
            if(what==Storm || what==Drop || what==Miss) {
                assert(yoga_key_irq_snapshot()>>48==1);
                wl->timer->tick();
                assert(!wl->irq && !endpoint.forClient);
                if(what==Miss) assert(keys==4);
                else {
                    fixture_queue(1,0);wl->timer->tick();
                    fixture_queue(0,0);wl->timer->tick();assert(keys==2);
                }
            }
        }
        owner.stop(&nub);
        owner.free();
        assert(!currentlyOwned && !liveMaps && !endpoint.forClient && endpoint.refs==1 &&
               !nub.forClient && stops==2);
    }
    puts("PASS owner IRQ: 17 routes, live claim, short make/break, revoke, misses, storm, bounded polling burst");
}

// The real parent dispatcher is covered separately. This injects its
// one-shot callback at the boundary and runs both production work-loop sources.
static void exerciseGpio67(const IOPlatformDevice &board) {
    using Irq=yoga::keylease::KeyboardIrq;
    using Domain=yoga::keylease::Gpio67Domain;
    using Stage=Domain::Stage;
    using Cause=Domain::Cause;
    const auto checkArm=[](Stage stage,Cause cause,unsigned attempts=0,
                           unsigned ok=0,unsigned drain=0) {
        assert(yoga_key_arm_snapshot()==(uint64_t(stage)|(uint64_t(cause)<<8)|
               (uint64_t(attempts)<<16)|(uint64_t(ok)<<32)|(uint64_t(drain)<<48)));
    };
    {
        // An arbitrary predicate cannot stand in for ArmCpu's joint lease.
        fixture_reset();
        IOPlatformDevice nub=board;
        nub.put(Domain::property,Domain::topology);
        nub.put("yoga-keyboard-pdc-ap",Domain::pdcWindow);
        nub.put("yoga-keyboard-pdc-owner",Domain::apOwner);
        IOService client;client.parent=&nub;
        yoga::keylease::ResourceClaim r;
        const yoga::keylease::IrqDomain irq{armcpu_yoga_kbd_irq_domain(),armcpu_yoga_kbd_irq_reserve,
                                            armcpu_yoga_kbd_irq_owned,armcpu_yoga_kbd_irq_release};
        assert(r.acquireReadOnly(&nub,&client,irq)==yoga::keylease::Acquire::ReadyReadOnly);
        assert(Domain::matches(r));
        const unsigned reads=mmioReads,checks=maskedChecks;
        r.irq.domain=&nub;
        assert(!Domain::matches(r));
        r.irq=irq;r.irq.stillMaskedOwner=owns;
        assert(!Domain::matches(r) && reads==mmioReads && checks==maskedChecks);
        r.irq=irq;
        r.releaseReadOnly();
    }
    enum Case { WrongTopology, NoWindow, WideWindow, Page16K, Legacy, NoOwner, WrongOwner, Conflict,
        PdcMap, PdcInfo, PdcBank, PdcMode, PdcPending, PdcVersion, Pdc32Busy, PdcType, V27,
        Spi, NoPin, NoParam, PdcRead, PinEnabled, RawPending, Pending, ParentBusy, BadPa, InitialFail,
        ConfigFail, Ignored, SiblingRace, BankReadback, ArmFail, Ordinary, V31, V32, Raw, ForeignTarget,
        Passthrough, NoPM, ColdKey, LatePM, Revoke, Remux, UnexpectedLatch, PdcChanged, ParentChanged, ChangedInfo, ReadFail,
        FailAck, AckSticky, Rearm, DenyFinish, DenyRearm, LongDrain, Storm, StormV32,
        StormRevoke, StormStop, PendingStop, TimerStop, Restart, Halt, Backlog, Mixed,
        TimerFirst, QuietFail, ReleaseFail, IdleRemux, IdlePdc, SiblingChanged, AckRace,
        NewPulse, NewPulseV32, PulseTrain, PulsePoll, Count };
    // One-shot refusals at each joint ownership check from IRQ entry to
    // parent rearm. v3.2 has one fewer bank read in each full sample.
    // A second check would succeed, so the driver must latch the first denial.
    unsigned rearmProof=0;
    constexpr unsigned v30Checks=33, v32Checks=28;
    for(unsigned scenario=0;scenario<Count+v30Checks+v32Checks;++scenario) {
        const bool v32=scenario>=Count+v30Checks;
        const unsigned failAt=scenario<Count ? 0 : scenario-Count+1-(v32?v30Checks:0);
        const unsigned what=failAt ? unsigned(v32?V32:Ordinary) : scenario;
        fixture_reset();
        keys=stops=pointers=mmioReads=0;
        tlmm=Gpio67Registers{};
        tlmm.board=true;
        pm.ready=what!=LatePM;
        pm.deny=what==NoPM;
        yogaKernelPageSize=what==Page16K?16384:4096;
        IOPlatformDevice nub=board;
        const uint32_t qup[]={2,67,8,373,88,563}, topo[]={2,67,8,208,88,563};
        const uint32_t grant[]={88,2,24},deny[]={87,2,23};
        const uint64_t wide[]={0xb220000,65536},pdc[]={0xb220000,8192};
        if(what==WrongTopology) nub.put(Domain::property,qup);
        else nub.put(Domain::property,topo);
        if(what==WideWindow) nub.put("yoga-keyboard-pdc-ap",wide);
        else if(what!=NoWindow) nub.put("yoga-keyboard-pdc-ap",pdc);
        if(what==Legacy) nub.put("yoga-keyboard-pdc-ro",pdc);
        if(what==WrongOwner) nub.put("yoga-keyboard-pdc-owner",deny);
        else if(what!=NoOwner) nub.put("yoga-keyboard-pdc-owner",grant);
        if(what==Conflict) nub.put(Irq::link,qup);
        if(what==PdcMap) failMap=0xb220000;
        if(what==PdcInfo) failMap=0xb221000;
        if(what==PdcBank) tlmm.pdcBank|=1u<<24;
        if(what==PdcMode) tlmm.pdcConfig|=32;
        if(what==PdcType) tlmm.pdcConfig|=1;
        if(what==PdcPending) tlmm.pdcConfig|=16;
        if(what==PdcVersion) tlmm.revision=0;
        if(what==Pdc32Busy || what==V32 || what==StormV32 || what==NewPulseV32) {
            tlmm.revision=0x30200;
            tlmm.pdcConfig=what==Pdc32Busy?24:16;
        }
        if(what==V27) tlmm.revision=0x20700;
        if(what==V31) tlmm.revision=0x30105;
        if(what==Spi) tlmm.count=89|(73u<<8);
        if(what==NoPin) tlmm.count=47|(41u<<8);
        if(what==NoParam) tlmm.count=0;
        if(what==PdcRead) tlmm.failRead=true;
        if(what==ParentBusy) tlmm.busy=true;
        if(what==ForeignTarget) tlmm.cfg=0;
        if(what==PinEnabled) tlmm.cfg=0x71;
        if(what==RawPending) {tlmm.cfg=0x70;tlmm.status=1;}
        if(what==Pending) tlmm.status=1;
        if(what==BadPa) tlmm.wrongMap=true;
        if(what==InitialFail) tlmm.failWrite=1;
        if(what==ConfigFail) tlmm.failWrite=2;
        if(what==Ignored) tlmm.dropBank=true;
        if(what==SiblingRace) tlmm.alterBankAt=4;
        if(what==BankReadback) tlmm.alterBankAt=5;
        if(what==ArmFail) tlmm.armFailure=true;
        if(what==Raw) tlmm.cfg=0x70;
        if(what==Passthrough) tlmm.pdcConfig=0;
        const uint32_t original=tlmm.cfg,bank=tlmm.pdcBank,pdcConfig=tlmm.pdcConfig;
        YogaQup0KeyboardOwner owner;owner.parent=&nub;
        assert(owner.start(&nub));
        auto *wl=owner.getWorkLoop();
        wl->timer->tick();
        const auto before=maps;
        if(what==ColdKey) fixture_queue(1,0);
        wl->timer->tick();
        if(what==Page16K) assert(maps==before && !tlmm.claims);
        failMap=0;
        auto status=[]()->unsigned{return unsigned(yoga_key_irq_snapshot()&65535u);};
        if(what==ColdKey) {
            assert(keys==1 && !tlmm.claims && !tlmm.changes && !wl->irq && status()==Irq::Polling);
            fixture_queue(0,0);wl->timer->tick();
            assert(keys==2);
            keys=0;
            fixture_delay(1100000);wl->timer->tick();
        }
        if(what==LatePM || what==NoPM) {
            assert(status()==Irq::PowerPending && !wl->irq && !tlmm.claims && !pm.fn);
            fixture_queue(1,0);wl->timer->tick();
            fixture_queue(0,0);wl->timer->tick();
            assert(keys==2);
            keys=0;
            pm.ready=true;pm.deny=false;
            fixture_delay(1100000);wl->timer->tick();
        }
        if(what<Ordinary) {
            assert(!tlmm.client && !wl->irq && tlmm.masked && !tlmm.acks && tlmm.cfg==original);
            if(what<=Conflict) assert(status()==Domain::Denied);
            else if(what<=PdcRead || what==BadPa) assert(status()==Domain::PdcBusy);
            else if(what==ParentBusy) assert(status()==Domain::ParentBusy);
            else if(what<=Pending) assert(status()==Domain::PinBusy);
            else if(what<ArmFail) assert(status()==Domain::Unrestored);
            else assert(status()==Domain::ArmFailed);
            if(what<ParentBusy) assert(!tlmm.claims);
            if(what<InitialFail) assert(!tlmm.changes);
            if(what==SiblingRace) assert(!tlmm.changes && tlmm.pdcBank==(bank^(1u<<10)));
            if(what==BankReadback) assert(tlmm.changes==1 && tlmm.pdcBank==(bank^(1u<<10)^(1u<<24)));
            if(what==ConfigFail) assert(tlmm.changes==2);
            if(what==Ignored) assert(tlmm.changes==1 && tlmm.pdcBank==bank);
            if(what==InitialFail) checkArm(Stage::OpenBank,Cause::Write);
            if(what==ConfigFail) checkArm(Stage::OpenConfig,Cause::Write);
            if(what==Ignored || what==SiblingRace || what==BankReadback)
                checkArm(Stage::OpenBank,Cause::Bank);
            if(what==ArmFail) checkArm(Stage::OpenParent,Cause::Parent);
            fixture_queue(1,0);wl->timer->tick();
            fixture_queue(0,0);wl->timer->tick();
            assert(keys==2);
        } else {
            assert(tlmm.client && !tlmm.masked && tlmm.cfg==original && tlmm.enabled() &&
                   wl->irq && wl->irq->enabled && status()==Irq::Active);
            const unsigned initial=(what==V32 || what==StormV32 || what==NewPulseV32 || what==Passthrough)?1:2;
            const unsigned idle=writes;
            wl->timer->tick();
            assert(!keys && writes==idle && tlmm.changes==initial);
            const auto signal=[](bool own=true) {
                const unsigned before=mmioReads,prior=writes+tlmm.changes;
                tlmm.signal(own);
                assert(mmioReads==before && writes+tlmm.changes==prior);
            };
            if(failAt) {
                fixture_queue(1,0);signal();
                const unsigned sample=v32?6u:7u;
                const unsigned previous=mmioReads,stores=writes;
                tlmm.denyJointAt=tlmm.jointChecks+failAt;
                wl->irq->deliver();
                // begin: sample. finish: lease. arm: sample, ack sample,
                // write, readback, resample and final parent lease.
                const unsigned writeAt=3*sample+2, readback=v32?1u:2u;
                const Stage expected=failAt<=sample ? Stage::BeginCheck :
                    failAt==sample+1 ? Stage::FinishCheck :
                    failAt<=2*sample+1 ? Stage::ArmSample :
                    failAt<writeAt ? Stage::AckCheck : failAt==writeAt ? Stage::AckWrite :
                    failAt<=writeAt+readback ? Stage::AckReadback :
                    failAt<=writeAt+readback+sample ? Stage::AckResample : Stage::ArmParent;
                checkArm(expected,Cause::Lease,failAt>sample+1);
                assert(tlmm.noMorePdc && tlmm.jointChecks==tlmm.denyJointAt &&
                       tlmm.changes==initial+(failAt>writeAt) && status()==Domain::Unrestored &&
                       keys==unsigned(failAt>sample) && !tlmm.client && tlmm.masked);
                if(failAt<=sample) assert(mmioReads==previous+failAt-1 && writes==stores);
            } else if(what<=LatePM) {
                for(unsigned i=0;i<2;++i) {
                    fixture_queue(1-i,0);
                    signal(what!=Passthrough);
                    assert(tlmm.masked && keys==i);
                    const unsigned solo=maskedChecks,joint=tlmm.jointChecks,reads=mmioReads;
                    tlmm.readsAtCmd=0;
                    wl->irq->deliver();
                    if(what==Ordinary || what==V32) {
                        // One joint lease proof per TLMM/PDC read. No
                        // separate QUP check for those exact same reads.
                        assert(tlmm.jointAtCmd-joint==(what==V32 ? 6u:7u));
                        // Two immediately duplicated ownership scans
                        // removed. Each MMIO still has a fresh lease.
                        assert(tlmm.maskedAtCmd-solo==108);
                        assert(tlmm.readsAtCmd-reads==(what==V32 ? 105u:106u));
                        // The stub makes one last self-check inside rearm.
                        if(what==Ordinary) rearmProof=tlmm.jointChecks-joint-1;
                        printf("GPIO67 PDC %x %s before CMD0: QUP %u joint %u reads %u\n",
                               tlmm.revision,i?"break":"make",tlmm.maskedAtCmd-solo,
                               tlmm.jointAtCmd-joint,tlmm.readsAtCmd-reads);
                    }
                    assert(!tlmm.masked && tlmm.acks==(what==Passthrough?0u:i+1) && tlmm.rearms==i+2 &&
                           tlmm.cfg==original && keys==i+1);
                }
                assert(yoga_key_irq_snapshot()==(1ull|(2ull<<16)|(2ull<<32)));
                checkArm(Stage::None,Cause::None,2,2);
            } else if(what==Backlog || what==Mixed) {
                for(unsigned i=0;i<4;++i) fixture_queue(!(i&1),what==Mixed && i<2);
                signal();wl->irq->deliver();
                assert(keys==2 && pointers==unsigned(what==Mixed) && tlmm.masked &&
                       tlmm.cfg==original && !tlmm.acks && wl->timer->delay==500);
                wl->timer->tick();
                assert(keys==4 && pointers==2u*unsigned(what==Mixed) && !tlmm.masked &&
                       tlmm.cfg==original && tlmm.acks==1 && wl->timer->delay==1000);
                assert(yoga_key_irq_snapshot()==(1ull|(1ull<<16)|(4ull<<32)));
            } else if(what==PulsePoll) {
                // Reproduce the visible 11/0/1 IRQ counters, without
                // assuming a sticky ACK was the actual hardware cause.
                for(unsigned i=1;i<=11;++i) {
                    if(i==11) tlmm.stickyStatus=true;
                    signal();wl->irq->deliver();
                    if(i>=8) {fixture_delay(260000);wl->timer->tick();}
                }
                assert(status()==Domain::Unrestored && !keys && !tlmm.client && tlmm.masked);
                assert((yoga_key_irq_snapshot()>>16)==(11ull|(1ull<<32)));
                checkArm(Stage::AckLevel,Cause::Sticky,11,10);
                // Warm the regular timer path with a cancelled cold
                // admission. Then replay periodic levels as a function
                // of elapsed MMIO work, independent of GPIO read count.
                transientKey=true;wl->timer->tick();
                assert(!keys && !wl->irq && writes==idle);
                unsigned n=0;
                for(unsigned period:{17u,24u,30u,32u,35u,67u}) {
                    pulsePeriod=period;
                    for(unsigned i=0;i<2;++i) {
                        fixture_queue(1-i,0);fixture_queue(1-i,2);
                        pulseStart=pulseToCommand=0;pulseLimit=8;
                        fixture_delay(1000);wl->timer->tick();
                        ++n;
                        assert(keys==n && pointers==n && !pulseLimit && pulseToCommand<8);
                        assert(uint32_t(yoga_key_recheck_snapshot())==n*0x10001u);
                        assert(uint8_t(yoga_key_recheck_snapshot()>>48)==Domain::CommitFailed);
                    }
                }
                pulsePeriod=0;
                assert(!yoga_key_sync_snapshot() && !tlmm.client && tlmm.masked && !wl->irq);
                printf("PASS GPIO67 poll fallback: 11 empty IRQs, 6 pulse periods, %u key + %u pointer reports\n",
                       keys,pointers);
            } else if(what==PulseTrain) {
                // Each pulse ends before the original post-clock check.
                // Only a *new* physical low can admit a single CMD0.
                for(unsigned i=0;i<20;++i) {
                    fixture_queue(!(i&1),0);fixture_queue(!(i&1),2);
                    pulseStart=pulseToCommand=0; pulseLimit=8;
                    nextPulseAt=2+i%3;
                    signal();wl->irq->deliver();
                    assert(keys==i+1 && pointers==i+1 && !nextPulseAt && !pulseLimit);
                    assert(pulseToCommand && pulseToCommand<8 && status()==Irq::Active && !tlmm.masked);
                    assert(uint32_t(yoga_key_recheck_snapshot())==((i+1)*0x10001u));
                }
                assert(!yoga_key_sync_snapshot());
            } else if(what==NewPulse || what==NewPulseV32) {
                // Old latch read back clear, then a *different* edge
                // ended during the pin/owner checks. Do not quarantine,
                // synthesize a key, issue a query or rearm over the latch.
                tlmm.relatchAfterAck=2;
                signal();wl->irq->deliver();
                assert(tlmm.masked && !keys && tlmm.acks==1 && wl->timer->delay==500 &&
                       tlmm.client && !tlmm.relatchAfterAck && writes==idle);
                assert(yoga_key_recheck_snapshot()==(1ull<<32));
                checkArm(Stage::None,Cause::None,1,0,1);
                wl->timer->tick();
                checkArm(Stage::None,Cause::None,2,1,1);
                assert(!keys && !tlmm.masked && tlmm.acks==2 &&
                       status()==Irq::Active && writes==idle);
                for(unsigned i=0;i<2;++i) {
                    fixture_queue(1-i,0);signal();wl->irq->deliver();
                    assert(!tlmm.masked && keys==i+1 && status()==Irq::Active);
                }
            } else if(what==AckRace) {
                fixture_queue(1,0);
                tlmm.raceAck=true;
                signal();wl->irq->deliver();
                assert(tlmm.masked && keys==1 && tlmm.acks==1 && wl->timer->delay==500);
                wl->timer->tick();
                assert(!tlmm.masked && keys==2 && tlmm.acks==2 && status()==Irq::Active);
            } else if(what==SiblingChanged) {
                tlmm.pdcBank^=1u<<10;
            } else if(what==TimerFirst) {
                for(unsigned i=0;i<12;++i) {
                    fixture_queue(!(i&1),0);
                    signal();wl->timer->tick();wl->irq->deliver();
                    assert(status()==Irq::Active && !tlmm.masked && keys==i+1);
                }
            } else if(what==PendingStop) {
                signal();
                assert(wl->irq->queued==1);
            } else if(what==ReleaseFail) {
                tlmm.releaseFailure=true;
                pm.send(kIOMessageSystemWillPowerOff);
                assert(!tlmm.client && tlmm.masked && !tlmm.clean && !tlmm.context &&
                       status()==Domain::Unrestored && !wl->irq->enabled &&
                       tlmm.pdcConfig==pdcConfig && tlmm.pdcBank==bank);
            } else if(what==QuietFail) {
                tlmm.quietFailure=true;
                pm.send(kIOMessageSystemWillRestart);
                assert(!tlmm.client && tlmm.masked && tlmm.quiet && !tlmm.clean &&
                       status()==Domain::Unrestored && !wl->irq->enabled && tlmm.changes==initial);
            } else if(what==IdleRemux || what==IdlePdc) {
                if(what==IdleRemux) tlmm.cfg=0x40;
                else tlmm.pdcBank^=1u<<24;
                fixture_delay(16000);wl->timer->tick();
                assert(!tlmm.client && tlmm.quiet && tlmm.masked && !tlmm.clean &&
                       status()==Domain::Unrestored && tlmm.changes==initial && !tlmm.acks);
                fixture_queue(1,0);wl->timer->tick();
                fixture_queue(0,0);wl->timer->tick();
                assert(keys==2 && !wl->irq && tlmm.changes==initial);
            } else if(what==Halt || what==Restart) {
                pm.send(3);
                assert(tlmm.client && !tlmm.masked);
                signal();
                pm.send(what==Halt?kIOMessageSystemWillPowerOff:kIOMessageSystemWillRestart);
                assert(!tlmm.client && tlmm.masked && !wl->timer->delay &&
                       status()==Irq::Stopped && !wl->irq->enabled && !keys);
                pm.send(kIOMessageSystemWillPowerOff);
                assert(tlmm.releases==1);
            } else if(what==LongDrain) {
                // One physical IRQ, then more than eight empty reads on a
                // still-low pin. Give each pass a real pointer packet too.
                tlmm.heldLow=true;
                signal();
                for(unsigned i=0;i<12;++i) {
                    fixture_enqueue_empty(i&1);
                    fixture_queue(!(i&1),2);
                    if(i) wl->timer->tick(); else wl->irq->deliver();
                    assert(!keys && pointers==i+1 && tlmm.client && tlmm.masked &&
                           !tlmm.acks && tlmm.rearms==1 && wl->irq->enabled);
                    assert(yoga_key_irq_snapshot()>>16==1);
                    if(i<8) assert(wl->timer->delay==500);
                    else assert(wl->timer->delay>=1000 && status()==17);
                }
                tlmm.heldLow=false;
                wl->timer->tick();
                assert(status()==Irq::Active && !tlmm.masked && tlmm.acks==1 && tlmm.rearms==2);
                fixture_queue(1,0);signal();wl->irq->deliver();
                fixture_queue(0,0);signal();wl->irq->deliver();
                assert(keys==2 && tlmm.rearms==4 && !tlmm.masked &&
                       yoga_key_irq_snapshot()==(1ull|(3ull<<16)|(2ull<<32)));
            } else if(what>=Storm && what<=StormStop) {
                for(unsigned i=0;i<8;++i) {signal();wl->irq->deliver();}
                assert(status()==18 && !keys && tlmm.client && tlmm.masked &&
                       tlmm.cfg==original && tlmm.acks==7 && tlmm.rearms==8);
                assert(wl->timer->delay>=1000 && yoga_key_irq_snapshot()>>16==8);
                if(what==StormStop) {
                    pm.send(kIOMessageSystemWillRestart);
                    assert(!tlmm.client && tlmm.masked && !wl->timer->delay && status()==Irq::Stopped);
                } else if(what==StormRevoke) {
                    tlmm.revoked=true;
                    wl->timer->tick();
                    assert(!tlmm.client && status()==Domain::Unrestored && tlmm.masked &&
                           !wl->irq->enabled && tlmm.acks==7 && tlmm.rearms==8);
                } else {
                    // Neither idle time shorter than the cooldown nor
                    // a pointer packet may trigger early re-enablement.
                    fixture_queue(1,2);fixture_delay(210000);wl->timer->tick();
                    assert(status()==18 && pointers==1 && !keys && tlmm.rearms==8 && tlmm.masked);
                    fixture_delay(50000);wl->timer->tick();
                    assert(status()==Irq::Active && !tlmm.masked && tlmm.acks==8 && tlmm.rearms==9);
                    // Another false wake can trigger only ONE retry.
                    signal();wl->irq->deliver();
                    assert(status()==18 && tlmm.masked && tlmm.rearms==9 && !keys);
                    fixture_queue(1,0);fixture_queue(0,2);wl->timer->tick();
                    assert(status()==18 && tlmm.masked && keys==1 && pointers==2);
                    fixture_queue(0,0);wl->timer->tick();
                    assert(status()==18 && tlmm.masked && keys==2 && yoga_key_irq_snapshot()>>16==9);
                    tlmm.heldLow=true;
                    fixture_enqueue_empty(0);fixture_delay(260000);wl->timer->tick();
                    assert(status()==17 && tlmm.masked && tlmm.rearms==9 && wl->timer->delay>=1000);
                    tlmm.heldLow=false;wl->timer->tick();
                    assert(status()==Irq::Active && !tlmm.masked && tlmm.rearms==10);
                    signal();wl->irq->deliver();
                    assert(status()==Irq::Active && !tlmm.masked && tlmm.rearms==11);
                    fixture_queue(1,0);signal();wl->irq->deliver();
                    fixture_queue(0,0);signal();wl->irq->deliver();
                    assert(keys==4 && !tlmm.masked && tlmm.rearms==13 &&
                           yoga_key_irq_snapshot()==(1ull|(12ull<<16)|(2ull<<32)));
                }
            } else {
                signal();
                if(what==Revoke) tlmm.revoked=true;
                if(what==Remux) tlmm.cfg=0x40;
                if(what==UnexpectedLatch) tlmm.status=1;
                if(what==PdcChanged) tlmm.pdcBank^=1u<<24;
                if(what==ChangedInfo) ++tlmm.revision;
                if(what==ParentChanged) nub.put("yoga-keyboard-pdc-owner",deny);
                if(what==ReadFail) tlmm.failRead=true;
                if(what==FailAck) tlmm.failWrite=3;
                if(what==AckSticky) tlmm.stickyStatus=true;
                if(what==Rearm) tlmm.armFailure=true;
                if(what==DenyFinish) tlmm.denyJointAt=tlmm.jointChecks+8;
                if(what==DenyRearm) {
                    assert(rearmProof>8);
                    tlmm.denyJointAt=tlmm.jointChecks+rearmProof;
                }
                if(what==TimerStop) wl->timer->fail=true;
                wl->irq->deliver();
                assert(!tlmm.client && tlmm.masked && !keys && !wl->irq->enabled);
                if(what>=Revoke && what<=ReadFail)
                    assert(status()==Domain::Unrestored && tlmm.changes==initial && !tlmm.acks);
                if(what==FailAck) assert(status()==Domain::Unrestored && !tlmm.acks);
                if(what==FailAck) checkArm(Stage::AckWrite,Cause::Write,1);
                if(what==Remux || what==UnexpectedLatch) checkArm(Stage::BeginCheck,Cause::Pin);
                if(what==PdcChanged) checkArm(Stage::BeginCheck,Cause::Bank);
                if(what==ChangedInfo) checkArm(Stage::BeginCheck,Cause::PdcInfo);
                if(what==ReadFail) checkArm(Stage::BeginCheck,Cause::Read);
                if(what==AckSticky) {
                    checkArm(Stage::AckLevel,Cause::Sticky,1);
                    assert(status()==Domain::Unrestored && tlmm.acks==1);
                    assert(uint8_t(yoga_key_recheck_snapshot()>>48)==Domain::CommitFailed);
                }
                if(what==Rearm) assert(status()==Domain::ArmFailed && tlmm.acks==1);
                if(what==Rearm) checkArm(Stage::ArmParent,Cause::Parent,1);
                if(what==DenyFinish || what==DenyRearm)
                    assert(tlmm.noMorePdc && status()==Domain::Unrestored &&
                           tlmm.jointChecks==tlmm.denyJointAt && tlmm.acks==(what==DenyRearm));
                if(what==TimerStop) assert(status()==Irq::Stopped && !liveMaps);
                if(what==Revoke || what==Rearm) {
                    fixture_queue(1,0);wl->timer->tick();
                    fixture_queue(0,0);wl->timer->tick();
                    assert(keys==2 && !wl->irq && tlmm.masked && !tlmm.client);
                }
            }
        }
        const auto beforeStop=yoga_key_arm_snapshot();
        owner.stop(&nub);owner.free();
        assert(beforeStop==yoga_key_arm_snapshot());
        assert(!pm.fn && !currentlyOwned && !liveMaps && !tlmm.client && !tlmm.context &&
               tlmm.masked && !nub.forClient && stops==2);
        assert(tlmm.releases==tlmm.claims-(what==ParentBusy?1u:0u));
        if(what!=Remux && what!=IdleRemux) assert(tlmm.cfg==original);
        if(what==Raw || what==RawPending || what==UnexpectedLatch) assert(tlmm.status==1);
        if(tlmm.releases) assert(tlmm.quiet && tlmm.clean==(status()!=Domain::Unrestored));
        if(status()!=Domain::Unrestored) {
            assert(tlmm.pdcConfig==pdcConfig);
            assert(tlmm.pdcBank==(what==SiblingChanged?(bank^(1u<<10)):bank));
        }
    }
    puts("PASS GPIO67: refusal at each of 7+6 guarded domain reads, no subsequent MMIO");
    puts("PASS GPIO67: arm failure stage and cause survive retirement, 33+28 lease guards");
    unsigned triggerCases=0;
    auto trigger=[&](uint32_t rev,unsigned type,bool masked,Gpio67Registers::TypeTest effect) {
        using Model=Gpio67Registers;
        ++triggerCases;
        fixture_reset();
        keys=stops=pointers=mmioReads=0;
        tlmm=Model{};
        tlmm.board=pm.ready=true;
        pm.deny=false;
        yogaKernelPageSize=4096;
        IOPlatformDevice nub=board;
        nub.put(Domain::property,Domain::topology);
        nub.put("yoga-keyboard-pdc-ap",Domain::pdcWindow);
        nub.put("yoga-keyboard-pdc-owner",Domain::apOwner);
        tlmm.revision=rev;
        tlmm.typeTest=effect;
        if(effect==Model::WriteFailed) tlmm.failWrite=1;
        if(effect==Model::ArmFailed) tlmm.armFailure=true;
        const auto original=type|(masked?(tlmm.separate()?8u:16u):0u);
        const auto bank=tlmm.pdcBank;
        tlmm.pdcConfig=original;
        YogaQup0KeyboardOwner owner;owner.parent=&nub;
        assert(owner.start(&nub));
        auto *wl=owner.getWorkLoop();
        wl->timer->tick();
        wl->timer->tick();
        const auto status=[](){return unsigned(yoga_key_irq_snapshot()&65535u);};
        const bool invalid=type==1 || type==3 || type==5;
        if(invalid || effect==Model::IgnoreType || effect==Model::BadTypeReadback ||
           effect==Model::PendingBeforeType || effect==Model::KeyBeforeType ||
           effect==Model::ArmFailed || effect==Model::WriteFailed) {
            assert(!tlmm.enabled() && !wl->irq && !tlmm.client && !tlmm.acks);
            assert(!keys || (effect==Model::KeyBeforeType && keys==1));
            assert(status()==(invalid?Domain::PdcBusy:effect==Model::ArmFailed?
                               Domain::ArmFailed:Domain::Unrestored));
            if(invalid) assert(!tlmm.claims && !tlmm.changes && tlmm.pdcConfig==original);
            if(effect==Model::KeyBeforeType) assert(!tlmm.changes && tlmm.pdcConfig==original);
            if(effect==Model::WriteFailed) assert(tlmm.changes==1 && tlmm.pdcConfig==original);
            if(effect==Model::WriteFailed) checkArm(Stage::OpenType,Cause::Write);
            if(effect==Model::PendingBeforeType) checkArm(Stage::OpenType,Cause::Pending);
            if(effect==Model::KeyBeforeType) checkArm(Stage::OpenType,Cause::Attention);
            if(effect==Model::BadTypeReadback) checkArm(Stage::OpenType,Cause::Read);
            if(effect==Model::IgnoreType) checkArm(Stage::OpenType,Cause::Config);
            if(effect==Model::PendingBeforeType)
                assert(!tlmm.changes && tlmm.pdcConfig==(original|tlmm.pending()));
            const auto writesBefore=tlmm.changes;
            if(effect!=Model::KeyBeforeType) fixture_queue(1,0);
            wl->timer->tick();
            fixture_queue(0,0);wl->timer->tick();
            assert(keys==2 && tlmm.changes==writesBefore);
        } else {
            assert(wl->irq && !tlmm.masked && tlmm.enabled() && status()==Irq::Active);
            assert(tlmm.typeWrites==unsigned(type!=0) && !(tlmm.pdcConfig&7u));
            if(effect==Model::KeyOnChange || effect==Model::Phantom) {
                assert((tlmm.pdcConfig&tlmm.pending()) && !tlmm.acks);
                // The timer can win the race. Only a real queued report
                // produces a key. A polarity artifact never synthesizes one.
                tlmm.signal(false);wl->irq->deliver();
                assert(keys==unsigned(effect==Model::KeyOnChange) && tlmm.acks==1);
            }
            for(unsigned i=keys;i<2;++i) {
                fixture_queue(1-i,0);tlmm.signal();wl->irq->deliver();
                assert(keys==i+1 && !tlmm.masked && status()==Irq::Active);
            }
        }
        if(effect==Model::KeyBeforeRestore) fixture_queue(1,0);
        owner.stop(&nub);owner.free();
        assert(!currentlyOwned && !tlmm.client && !liveMaps && tlmm.masked &&
               !tlmm.enabled() && tlmm.pdcBank==bank && tlmm.releases==tlmm.claims);
        if(effect==Model::KeyBeforeRestore) {
            assert(!tlmm.clean && status()==Domain::Unrestored && tlmm.typeWrites==1 &&
                   !(tlmm.pdcConfig&7) && !fixture_line(0));
        } else if(effect==Model::ArmFailed) {
            assert(tlmm.clean && tlmm.typeWrites==2 && tlmm.pdcConfig==original);
        } else if(effect==Model::BadRestore || effect==Model::PendingOnRestore) {
            assert(!tlmm.clean && status()==Domain::Unrestored && tlmm.typeWrites==2);
            if(effect==Model::PendingOnRestore) assert(tlmm.pdcConfig==(original|tlmm.pending()));
        } else if(!invalid && (effect==Model::Normal || effect==Model::KeyOnChange ||
                              effect==Model::Phantom)) {
            assert(status()==Irq::Stopped && tlmm.clean && tlmm.pdcConfig==original &&
                   tlmm.typeWrites==(type?2u:0u));
        } else assert(invalid || (!tlmm.clean && status()==Domain::Unrestored));
    };
    for(uint32_t rev:{0x30000u,0x30105u,0x30200u}) {
        for(unsigned type=0;type<8;++type)
            for(bool masked:{false,true}) trigger(rev,type,masked,Gpio67Registers::Normal);
        for(auto test:{Gpio67Registers::KeyOnChange,Gpio67Registers::Phantom,Gpio67Registers::IgnoreType,
                       Gpio67Registers::BadTypeReadback,Gpio67Registers::BadRestore,
                       Gpio67Registers::PendingOnRestore,Gpio67Registers::PendingBeforeType,
                       Gpio67Registers::KeyBeforeType,Gpio67Registers::KeyBeforeRestore,
                       Gpio67Registers::ArmFailed,Gpio67Registers::WriteFailed})
            trigger(rev,4,true,test);
    }
    // After a real make, the low interval for a break can end before the
    // work loop sees it. Inject the interrupt at the production boundary.
    // Only TWO valid GETs can confirm a release. A high line, a pending
    // bit, elapsed time or motion by itself cannot establish key state.
    enum Pulse { Released, Held, Empty, NoLatch, AlreadyRead, TouchOnly,
                 TouchDuringWake, LostRearm, PhysicalFirst, NewLatch, RevokedAfterFirst,
                 TouchAfterFirst, StillDownAfterFirst, ReleasedPhysically, PulseCount };
    for(uint32_t rev:{0x30000u,0x30200u}) for(unsigned test=0;test<PulseCount;++test) {
        fixture_reset();
        keys=stops=pointers=mmioReads=0;
        tlmm=Gpio67Registers{};
        tlmm.board=pm.ready=true;
        tlmm.revision=rev;
        tlmm.pdcConfig=tlmm.separate()?8:16;
        pm.deny=false;
        yogaKernelPageSize=4096;
        IOPlatformDevice nub=board;
        nub.put(Domain::property,Domain::topology);
        nub.put("yoga-keyboard-pdc-ap",Domain::pdcWindow);
        nub.put("yoga-keyboard-pdc-owner",Domain::apOwner);
        YogaQup0KeyboardOwner owner;owner.parent=&nub;
        assert(owner.start(&nub));
        auto *wl=owner.getWorkLoop();
        auto tick=[&](unsigned usec){fixture_delay(usec);wl->timer->tick();};
        tick(0);tick(0);
        assert(wl->irq && tlmm.enabled() && !tlmm.masked && !keys);
        fixture_queue(1,0);tlmm.signal();
        if(test==AlreadyRead) tick(0); // timer wins, IRQ must not count the same latch twice
        wl->irq->deliver();
        assert(keys==1 && !yoga_key_sync_snapshot() && !tlmm.masked && tlmm.acks==1);
        fixture_snapshot(test==Held?1:test==Empty?2:0);
        if(test==TouchOnly || test==TouchDuringWake) {
            unbuttonedMoves=1;fixture_mouse_move(4);
        }
        if(test==TouchOnly) tick(0);
        else if(test!=AlreadyRead) {
            if(test==LostRearm) tlmm.armFailure=true;
            tlmm.signal(test!=NoLatch);
            wl->irq->deliver();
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
            if(test==RevokedAfterFirst) assert(tlmm.masked && !tlmm.client && !tlmm.clean);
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
               tlmm.clean==(test!=RevokedAfterFirst));
    }
    tlmm=Gpio67Registers{};
    printf("PASS owner GPIO67: %d routes, %u PDC type cases, %d release pulse cases, read-only TLMM, PDC88 bank2/alias, drain, revoke and stop\n",Count,triggerCases,2*PulseCount);
}
