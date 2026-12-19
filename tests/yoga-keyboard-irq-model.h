/* SPDX-License-Identifier: MIT */
#pragma once
// Linux test declarations for the production owner. Keep the same native
// transport, wire model, lease and publishers as the release fault sweep.
#define YOGA_IRQ_HOST_TEST 1
#define OSDeclareDefaultStructors(x)
#define OSDefineMetaClassAndStructors(x,y)
using IOReturn=int;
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
    int setTimeoutMS(unsigned ms){delay=ms;return fail ? -1 : 0;}
    void cancelTimeout(){delay=0;}
    void tick(){assert(delay);fixture_delay(delay*1000);delay=0;action(client,this);}
    void release(){assert(!delay);delete this;}
};
class IOInterruptEventSource {
public:
    using Action=void(*)(OSObject*,IOInterruptEventSource*,int);
    bool enabled=false, inAction=false;
    OSObject *owner=nullptr;
    Action fn=nullptr;
    static auto *interruptEventSource(OSObject *o, Action action,IOService *line,int index) {
        assert(index==0 && line->isOpen(static_cast<IOService*>(o)) && line->trigger==1);
        auto *s=new IOInterruptEventSource;
        s->owner=o;s->fn=action;return s;
    }
    void enable(){enabled=true;}
    void disable(){enabled=false;}
    void wake(int count=1){
        assert(enabled && !inAction);
        inAction=true;fn(owner,this,count);inAction=false;
    }
    void release(){assert(!enabled && !inAction);delete this;}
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
