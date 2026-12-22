// SPDX-License-Identifier: MIT
// DP3 AUX FIFO and macOS property conventions adapted from sqlsec/Snapdragon-Hackintosh
// c0d3d987, X1EEdpAux.h and X1EBacklight.h. See LICENSE.sqlsec.
// Copyright (c) 2026 sqlsec and the Snapdragon Hackintosh contributors
#pragma once
#ifndef YOGA_BACKLIGHT_FIXTURE
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#endif

extern "C" IOService *yoga_backlight_service();

namespace yoga::dpu::hamoa {
namespace backlight {
enum Source : unsigned { Registered, Child, Parent, Gated, Swap, Rejected, Inputs };
enum State : uint32_t {
    Off, Probing, Ready, Stopped, NoGrant, Resources, Power, Fault, Busy, Timeout,
    AuxError, Unsupported, Mismatch, Publication, Schedule
};
constexpr uint32_t sliderMax=65536, low=5u<<16, mid=140u<<16, high=500u<<16;
constexpr uint32_t closed=1u<<31, empty=UINT32_MAX;
constexpr uint64_t windows[]={0xaea0020,4,0xaea0230,12};
constexpr uint32_t status=0x20, control=0x230, fifo=0x234, transaction=0x238;
constexpr uint32_t go=1u<<9, done=1u<<3, defer=1u<<12;
constexpr uint32_t errors=(1u<<6)|(1u<<9)|defer|(1u<<15)|(1u<<18)|(1u<<21)|(1u<<27);
constexpr uint32_t masks=0x24924924;

inline uint32_t load(const uint32_t &v) {return __atomic_load_n(&v,__ATOMIC_ACQUIRE);}
inline void store(uint32_t &v,uint32_t n) {__atomic_store_n(&v,n,__ATOMIC_RELEASE);}
inline uint32_t exchange(uint32_t &v,uint32_t n) {return __atomic_exchange_n(&v,n,__ATOMIC_ACQ_REL);}
inline uint32_t scale(uint32_t n,uint32_t to,uint32_t from) {
    return uint32_t((uint64_t(n)*to+from/2u)/from);
}
inline uint32_t level(uint32_t q,uint32_t maximum) {
    // Keep a visible ~1% floor. Panel power belongs to the display lifecycle.
    return scale(q<low?low:(q>high?high:q),maximum,high);
}
// Positive finite IEEE-754 binary64 nits to Q16.16. No FP/SIMD in kernel.
// Reject implausible records instead of treating unrelated fields as full scale.
inline bool swapNits(uint64_t bits,uint32_t &q) {
    if(bits==(1ULL<<63)) bits=0; // negative zero
    if(bits>0x407f400000000000ULL) return false; // 500 nits
    const int e=int(bits>>52)-1023;
    if(e < -17) {q=0;return true;}
    const unsigned shift=unsigned(36-e); // 28..53
    const uint64_t significand=(1ULL<<52)|(bits&((1ULL<<52)-1));
    q=uint32_t((significand+(1ULL<<(shift-1)))>>shift);
    return true;
}

struct Controller {
    IOService *display{}, *nub{}, *child{};
    IOWorkLoop *loop{};
    IOTimerEventSource *timer{};
    IOMemoryMap *irq{}, *aux{}, *disp{}, *gcc{};
    bool attached{};
    uint32_t input[Inputs]{};
    uint32_t users{closed}, pending{empty};
    uint32_t state{}, raw{}, maximum{}, applied{}, failed{};
    uint8_t width{};

    // The display gate owns lifetime. Property calls and the dedicated timer
    // may race with drain. Never wait on the AUX workloop while a user is live.
    bool enter() {
        uint32_t value=load(users);
        while(value<closed-1u)
            if(__atomic_compare_exchange_n(&users,&value,value+1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED))
                return true;
        return false;
    }
    void leave() {__atomic_sub_fetch(&users,1u,__ATOMIC_RELEASE);}
    bool closing() const {return (load(users)&closed)!=0;}
    void fail(State why) {
        __atomic_add_fetch(&failed,1u,__ATOMIC_RELAXED);
        store(state,why);
    }
    void count(Source source) {__atomic_add_fetch(&input[source],1u,__ATOMIC_RELAXED);}
    bool allowed() const {
        uint32_t branch=0;
        // Linux dispcc-x1e80100.c disp_cc_mdss_dptx3_aux_clk, 0x80a0.
        return !closing() && bootPanel.auxAllowed() && !display->isInactive() &&
            display->getPowerState()==1 && !nub->isInactive() && nub->isOpen(display) &&
            BootMode::running(disp,gcc).ready() && BootMode::word(disp,0xa0,branch) &&
            (!(branch>>31) || ((branch>>28)&7u)==2u);
    }
    bool read(uint32_t reg,uint32_t &value) {
        if(!bootPanel.auxAllowed()) return false;
        if(reg==status) return BootMode::word(irq,0,value);
        return (reg==control || reg==transaction || reg==fifo) && BootMode::word(aux,reg-control,value);
    }
    bool write(uint32_t reg,uint32_t value) {
        if(!bootPanel.auxAllowed()) return false;
        auto *map=reg==status?irq:aux;
        const uint32_t off=reg==status?0:reg-control;
        if((reg!=status && reg!=fifo && reg!=transaction && reg!=control) ||
           uint64_t(off)+4>map->getLength()) return false;
        uint64_t esr=0;
        auto *word=reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()+off);
        if(!yoga_safe_mmio_wr32(word,value,&esr) || esr) return false;
#ifndef YOGA_BACKLIGHT_FIXTURE
        __asm__ volatile("dsb sy" ::: "memory");
#endif
        return true;
    }
    bool acknowledge(uint32_t bits) {
        const uint32_t pendingBits=bits&(done|errors);
        return !pendingBits || write(status,(bits&masks)|(pendingBits<<1));
    }
    State packet(unsigned addr,uint8_t *bytes,unsigned count,bool put) {
        uint32_t intr=0;
        if(!read(status,intr) || !acknowledge(intr)) return Fault;
        if(intr&(done|errors)) {
            IODelay(10);
            if(!read(status,intr)) return Fault;
            if(intr&(done|errors)) return Busy;
        }
        if(!write(fifo,0x80000000u|((put?0x80u:0x90u)<<8)) ||
           !write(fifo,addr&0xff00u) || !write(fifo,(addr&255u)<<8) ||
           !write(fifo,(count-1u)<<8)) return Fault;
        if(put) for(unsigned i=0;i<count;++i)
            if(!write(fifo,uint32_t(bytes[i])<<8)) return Fault;
        if(!write(transaction,0)) return Fault;
        IODelay(5);
        if(closing()) return Stopped;
        if(!write(transaction,go)) return Fault;
        for(unsigned i=0;i<200;++i) {
            if(!read(status,intr)) return Fault;
            if(intr&(done|errors)) break;
            IODelay(20);
        }
        if(!write(transaction,0) || !acknowledge(intr)) return Fault;
        if(intr&errors) return AuxError;
        if(!(intr&done)) return Timeout;
        if(!put) {
            uint32_t word=0;
            if(!write(fifo,0x80000001u) || !read(fifo,word)) return Fault;
            for(unsigned i=0;i<count;++i) {
                if(!read(fifo,word)) return Fault;
                bytes[i]=uint8_t(word>>8);
            }
        }
        return Ready;
    }
    State transfer(unsigned addr,uint8_t *bytes,unsigned count,bool put=false) {
        if(!((addr==0x722 && count==width && (count==1 || count==2)) ||
             (!put && ((addr==0x701 && count==2) || (addr==0x720 && count==5))))) return Unsupported;
        if(!allowed()) return closing()?Stopped:Power;
        uint32_t ctrl=0, tx=0;
        if(!read(control,ctrl) || !read(transaction,tx)) return Fault;
        if((ctrl&2u) || tx) return Busy;
        if(!(ctrl&1u)) {
            if(!write(control,ctrl|1u)) return Fault;
            IODelay(50);
        }
        const State rc=packet(addr,bytes,count,put);
        // Never reset the shared block or re-probe a trapped register.
        if(rc!=Fault && !(ctrl&1u) && !write(control,ctrl)) return Fault;
        return rc;
    }
    uint32_t decode(const uint8_t *b) const {
        return width==1?b[0]:(uint32_t(b[0])<<8)|b[1];
    }
    State inspect(bool first) {
        uint8_t caps[2]{}, data[5]{};
        State rc=transfer(0x701,caps,2);
        if(rc!=Ready) return rc;
        if(!(caps[0]&1u) || !(caps[1]&2u)) return Unsupported;
        rc=transfer(0x720,data,5);
        if(rc!=Ready) return rc;
        // No change to enable, PWM/DPCD selection or panel timing. Pin-enable
        // panels may leave bit 0 clear even when the firmware display is lit.
        const unsigned bits=data[4]&31u, bytes=(caps[1]&4u)?2u:1u;
        if((data[1]&3u)!=2u || (data[0]&2u) || (!(caps[0]&2u) && !(data[0]&1u)) ||
           bits<8 || bits>8u*bytes) return Unsupported;
        const uint32_t top=(1u<<bits)-1u;
        if(!first && (width!=bytes || load(maximum)!=top)) return Unsupported;
        width=uint8_t(bytes);
        const uint32_t observed=decode(data+2);
        if(observed>top) return Unsupported;
        if(first) store(maximum,top);
        store(raw,observed);
        return Ready;
    }
    State apply(uint32_t target) {
        State rc=inspect(false);
        if(rc!=Ready || target==load(raw)) return rc;
        uint8_t data[]={uint8_t(width==1?target:target>>8),uint8_t(target)};
        rc=transfer(0x722,data,width,true);
        if(rc!=Ready) return rc;
        uint8_t verify[2]{};
        rc=transfer(0x722,verify,width);
        if(rc!=Ready) return rc;
        const uint32_t observed=decode(verify);
        if(observed<=load(maximum)) store(raw,observed);
        if(observed!=target) return Mismatch;
        __atomic_add_fetch(&applied,1u,__ATOMIC_RELAXED);
        return Ready;
    }
    static bool number(OSDictionary *d,const char *key,uint32_t value) {
        auto *n=OSNumber::withNumber(value,32);
        if(!n) return false;
        const bool ok=d->setObject(key,n);
        n->release();
        return ok;
    }
    static bool range(OSDictionary *d,const char *key,uint32_t lo,uint32_t hi,uint32_t value) {
        auto *r=OSDictionary::withCapacity(3);
        if(!r) return false;
        const bool ok=number(r,"min",lo) && number(r,"max",hi) && number(r,"value",value) &&
                      d->setObject(key,r);
        r->release();
        return ok;
    }
    bool publish() {
        auto *params=OSDictionary::withCapacity(2);
        if(!params) return false;
        const uint32_t q=scale(load(raw),high,load(maximum));
        const bool valid=range(params,"brightness",0,sliderMax,q<=low?0:scale(q-low,sliderMax,high-low)) &&
            range(params,"BrightnessMilliNits",5000,500000,q<=low?5000:scale(q,1000,sliderMax));
        auto *service=__atomic_load_n(&child,__ATOMIC_ACQUIRE);
        if(service || !valid) {
            const bool ok=valid && !service->isInactive() && service->setProperty("IODisplayParameters",params);
            params->release();
            return ok;
        }
        // Publish one control beneath the built-in framebuffer. The
        // framebuffer itself still accepts direct registry writes.
        service=yoga_backlight_service();
        bool ok=service && service->init() &&
            service->setProperty("IODisplayParameters",params) &&
            service->setProperty("LminProduct",low,32) &&
            service->setProperty("LmidProduct",mid,32) && service->setProperty("LmaxProduct",high,32) &&
            service->setProperty("backlight-control",kOSBooleanTrue) && service->attach(display);
        params->release();
        if(ok && !service->start(display)) { service->detach(display);ok=false; }
        if(!ok) {drop(service);return false;}
        __atomic_store_n(&child,service,__ATOMIC_RELEASE);
        store(state,Ready); // a matching client can call setProperties immediately
        service->registerService();
        store(input[Registered],1);
        return true;
    }
    bool unpublish() {
        auto *service=__atomic_load_n(&child,__ATOMIC_ACQUIRE);
        if(!service) return true;
        store(input[Registered],0);
        service->removeProperty("backlight-control");
        if(!service->isInactive() && !service->terminate()) return false;
        __atomic_store_n(&child,static_cast<IOService *>(nullptr),__ATOMIC_RELEASE);
        service->release();
        return true;
    }
    void work() {
        State rc=Stopped;
        if(load(state)==Probing) rc=inspect(true);
        else if(load(state)==Ready) {
            const uint32_t target=exchange(pending,empty);
            // CoreAnimation can repeat an unchanged target on every frame.
            // Compare on the serialized worker after any prior write/readback.
            if(target==empty || target==load(raw)) return;
            rc=apply(target);
        }
        if(closing() || rc==Stopped) return;
        if(rc==Ready && !publish()) rc=Publication;
        if(rc==Ready) store(state,Ready);
        else {fail(rc);if(!unpublish()) fail(Publication);}
    }
    static void fire(OSObject *,IOTimerEventSource *);
    IOReturn request(IOService *owner,uint32_t q,Source source,bool valid=true) {
        count(source);
        if(!valid) {count(Rejected);return kIOReturnBadArgument;}
        if(!enter()) {count(Rejected);return kIOReturnNotReady;}
        IOReturn rc=kIOReturnNotReady;
        if(load(state)==Ready && owner &&
           (source==Child ? owner==__atomic_load_n(&child,__ATOMIC_ACQUIRE) && !owner->isInactive() : owner==display)) {
            rc=kIOReturnSuccess;
            if(exchange(pending,level(q,load(maximum)))==empty) {
                rc=timer->setTimeoutMS(33);
                if(rc!=kIOReturnSuccess) {
                    exchange(pending,empty);
                    __atomic_add_fetch(&failed,1u,__ATOMIC_RELAXED);
                }
            }
        }
        if(rc!=kIOReturnSuccess) count(Rejected);
        leave();
        return rc;
    }
    void start(IOService *owner,IOService *board) {
        if(display || load(users)!=closed) return;
        store(raw,0);store(maximum,0);store(pending,empty);
        if(!owner || !BootMode::board(board) || !board->isOpen(owner) ||
           !BootMode::matches(board,"mdss-edp-aux",windows,sizeof(windows))) {
            fail(NoGrant);return;
        }
        display=owner;display->retain();
        nub=board;nub->retain();
        irq=BootMode::map(windows,true);
        aux=BootMode::map(windows+2,true);
        disp=BootMode::map(BootMode::clocks);
        gcc=BootMode::map(BootMode::clocks+2);
        if(irq && aux && disp && gcc) loop=IOWorkLoop::workLoop();
        if(loop) timer=IOTimerEventSource::timerEventSource(display,fire);
        if(!timer || loop->addEventSource(timer)!=kIOReturnSuccess) {fail(Resources);stop();return;}
        attached=true;
        store(state,Probing);
        store(users,0);
        if(timer->setTimeoutMS(1)!=kIOReturnSuccess) {fail(Schedule);stop();}
    }
    template<class T> static void drop(T *&v) {if(v) v->release();v=nullptr;}
    bool stop() {
        if((__atomic_fetch_or(&users,closed,__ATOMIC_ACQ_REL)&~closed)!=0) return false;
        if(attached) {
            timer->cancelTimeout();
            // Keep the owner, workloop and mappings live until detach succeeds.
            if(loop->removeEventSource(timer)!=kIOReturnSuccess) return false;
            attached=false;
        }
        if(!unpublish()) return false;
        drop(timer);drop(loop);drop(irq);drop(aux);drop(disp);drop(gcc);drop(nub);drop(display);
        if(load(state)==Ready || load(state)==Probing) store(state,Stopped);
        return true;
    }
};
inline Controller ctl{};
inline void Controller::fire(OSObject *,IOTimerEventSource *sender) {
    if(!ctl.enter()) return;
    if(sender==ctl.timer) ctl.work();
    ctl.leave();
}
} // namespace backlight

inline void backlightStart(IOService *display,IOService *nub) {backlight::ctl.start(display,nub);}
inline bool backlightStop() {return backlight::ctl.stop();}
inline void backlightSample(uint32_t *five) {
    using namespace backlight;
    five[0]=load(ctl.state);five[1]=load(ctl.raw);five[2]=load(ctl.maximum);
    five[3]=load(ctl.applied);five[4]=load(ctl.failed);
}
inline void backlightInputSample(uint32_t *six) {
    using namespace backlight;
    for(unsigned i=0;i<Inputs;++i) six[i]=load(ctl.input[i]);
}
} // namespace yoga::dpu::hamoa

extern "C" IOReturn yoga_backlight_properties(IOService *owner,OSObject *properties) {
    using namespace yoga::dpu::hamoa::backlight;
    auto *d=OSDynamicCast(OSDictionary,properties);
    if(!d) return kIOReturnUnsupported;
    auto *nits=d->getObject("brightness-nits");
    auto *slider=d->getObject("brightness");
    if(!nits && !slider) return kIOReturnUnsupported;
    auto *num=OSDynamicCast(OSNumber,nits?nits:slider);
    const auto source=owner==__atomic_load_n(&ctl.child,__ATOMIC_ACQUIRE)?Child:Parent;
    // FadePeriod is an optional timing hint. The AUX worker retains its own
    // write rate limit. Never claim unrelated or ambiguous property batches.
    auto *fade=OSDynamicCast(OSNumber,d->getObject("FadePeriod"));
    const uint64_t value=num?num->unsigned64BitValue():UINT64_MAX;
    if((nits && slider) || d->getCount()!=(fade?2u:1u) || value>(nits?high:sliderMax))
        return ctl.request(owner,0,source,false);
    return ctl.request(owner,nits?uint32_t(value):low+scale(uint32_t(value),high-low,sliderMax),source);
}
extern "C" IOReturn yoga_backlight_gated(IOService *owner,int value) {
    using namespace yoga::dpu::hamoa::backlight;
    return ctl.request(owner,uint32_t(value),Gated,uint32_t(value)<=high);
}
extern "C" void yoga_backlight_swap(IOService *owner,uint64_t bits) {
    using namespace yoga::dpu::hamoa::backlight;
    uint32_t q=0;
    const bool valid=swapNits(bits,q);
    ctl.request(owner,q,Swap,valid);
}
