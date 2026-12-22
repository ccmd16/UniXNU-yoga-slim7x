/* SPDX-License-Identifier: MIT */
#include "YogaQup0KeyboardNative.h"
#include "YogaKeyboardIrq.h"
#include "YogaLedPump.h"
#include "../yoga-usb/YogaInteraction.h"
#ifndef YOGA_QUP0_HOST_TEST
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" uint64_t yoga_halt_event(const char *,const char *,uint64_t,uint64_t);
extern "C" OSReturn OSKextRegisterBoardClasses(const char *,void (*)(void));
extern "C" void yoga_qup0_owner_static_init(void)
    __asm__("__GLOBAL__sub_I_YogaQup0KeyboardOwner.cpp");
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
// Defined only by the late pointer object. The ordinary compiler object
// keeps this symbol local, so it cannot satisfy this cross-file reference.
extern "C" void yoga_qup0_pointer_static_init(void)
    __asm__("__GLOBAL__sub_I_YogaNativeEventPointer.cpp");
#endif
#endif

static uint32_t gYogaKbdPhase=0;
static uint32_t gYogaKbdFrames=0;
static uint64_t gYogaKeyPoll;
static uint64_t gYogaKeyAttention;
static uint64_t gYogaKeySync;
static uint64_t keyHold;
static uint64_t keyIrq;
static uint64_t keyTlmm;
extern "C" uint64_t yoga_key_tlmm_snapshot() {
    return __atomic_load_n(&keyTlmm,__ATOMIC_ACQUIRE);
}
static uint64_t keyRecheck;
static uint64_t keyArm;
extern "C" uint64_t yoga_key_arm_snapshot() {
    return __atomic_load_n(&keyArm,__ATOMIC_ACQUIRE);
}
extern "C" uint64_t yoga_key_recheck_snapshot() {
    return __atomic_load_n(&keyRecheck,__ATOMIC_ACQUIRE);
}
extern "C" uint64_t yoga_key_irq_snapshot() {
    return __atomic_load_n(&keyIrq,__ATOMIC_ACQUIRE);
}
extern "C" uint64_t yoga_key_hold_snapshot() {
    return __atomic_load_n(&keyHold,__ATOMIC_ACQUIRE);
}
extern "C" uint64_t yoga_key_sync_snapshot() {
    return __atomic_load_n(&gYogaKeySync,__ATOMIC_ACQUIRE);
}
static uint32_t keyboardInit,openFrames;
static uint64_t pairTicks,ledStats;
static uint64_t pointerActivity,pollTiming;
static uint64_t keyLatency;
static uint32_t keyDetail[8];
extern "C" void yoga_key_detail(uint32_t *);
extern "C" void yoga_key_detail(uint32_t *out) {
    for(unsigned i=0;i<8;++i) out[i]=__atomic_load_n(keyDetail+i,__ATOMIC_RELAXED);
}
extern "C" uint64_t yoga_key_latency_snapshot() {
    return __atomic_load_n(&keyLatency,__ATOMIC_ACQUIRE);
}
extern "C" uint64_t yoga_gesture_snapshot() {
    return __atomic_load_n(&pointerActivity,__ATOMIC_ACQUIRE);
}
extern "C" uint64_t yoga_poll_timing() {
    return __atomic_load_n(&pollTiming,__ATOMIC_ACQUIRE);
}
extern "C" uint64_t yoga_led_snapshot() {
    return __atomic_load_n(&ledStats,__ATOMIC_ACQUIRE);
}
extern "C" uint64_t yoga_input_ticks() {
    return __atomic_load_n(&pairTicks,__ATOMIC_ACQUIRE);
}
static uint64_t inputStage[2],precisionStage;
extern "C" uint64_t yoga_ptp_stage_snapshot() {
    return __atomic_load_n(&precisionStage,__ATOMIC_ACQUIRE);
}
extern "C" uint64_t yoga_input_stage_snapshot(unsigned endpoint) {
    return endpoint<2 ? __atomic_load_n(&inputStage[endpoint],__ATOMIC_ACQUIRE) : 0;
}
extern "C" uint64_t yoga_keyboard_handshake() {
    return (uint64_t(__atomic_load_n(&openFrames,__ATOMIC_RELAXED))<<32) |
           __atomic_load_n(&keyboardInit,__ATOMIC_ACQUIRE);
}
extern "C" uint64_t yoga_key_attention_snapshot() {
    return __atomic_load_n(&gYogaKeyAttention,__ATOMIC_ACQUIRE);
}
extern "C" uint64_t yoga_key_poll_snapshot() {
    return __atomic_load_n(&gYogaKeyPoll,__ATOMIC_ACQUIRE);
}
extern "C" {
static uint32_t gYogaInputFirstDenial=0;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
static uint32_t gYogaPointerFrames=0;
static uint32_t gYogaRetiredEndpoint=0;
uint64_t yoga_input_pair_snapshot() {
    return (uint64_t(__atomic_load_n(&gYogaRetiredEndpoint,__ATOMIC_ACQUIRE))<<32) |
           __atomic_load_n(&gYogaPointerFrames,__ATOMIC_RELAXED);
}
#endif
uint32_t yoga_input_first_denial() {
    return __atomic_load_n(&gYogaInputFirstDenial,__ATOMIC_ACQUIRE);
}
}
static void yogaKbdPhase(uint32_t phase) {
    __atomic_store_n(&gYogaKbdPhase,phase,__ATOMIC_RELEASE);
}
extern "C" uint64_t yoga_kbd_snapshot() {
    return (uint64_t(__atomic_load_n(&gYogaKbdFrames,__ATOMIC_RELAXED))<<32) |
           __atomic_load_n(&gYogaKbdPhase,__ATOMIC_ACQUIRE);
}

class YogaQup0KeyboardOwner final : public IOService {
    OSDeclareDefaultStructors(YogaQup0KeyboardOwner)
    yoga::keylease::NativeKeyboardTransport device;
    IOWorkLoop *loop=nullptr;
    IOTimerEventSource *timer=nullptr;
    bool timerAdded=false,attempted=false,stopping=false;
    yoga::keylease::InputCadence cadence;
    yoga::keylease::KeyLatency latency;
    // One gated producer. Count only successful publications. A short
    // empty wake may precede a later frame, but need not be its interrupt.
    uint64_t firstEmpty=0;
    void recordWork(bool irqAction,unsigned frames,uint64_t wake,uint64_t entered) {
        const auto &w=device.worker;
        if(firstEmpty && (entered<firstEmpty || entered-firstEmpty>16000)) firstEmpty=0;
        if(!frames) {
            if(wake && !firstEmpty) firstEmpty=wake;
            return;
        }
        auto peak=[](unsigned i,uint64_t elapsed) {
            if(elapsed<=UINT32_MAX && elapsed>__atomic_load_n(keyDetail+i,__ATOMIC_RELAXED))
                __atomic_store_n(keyDetail+i,uint32_t(elapsed),__ATOMIC_RELAXED);
        };
        __atomic_fetch_add(keyDetail+(irqAction?0:1),frames,__ATOMIC_RELAXED);
        peak(2,w.max_read_us);
        peak(3,w.max_hid_us);
        if(w.published_us>=entered) {
            peak(irqAction?4:5,w.published_us-entered);
            if(firstEmpty && w.published_us>=firstEmpty && w.published_us-firstEmpty<=16000) {
                __atomic_fetch_add(keyDetail+6,1u,__ATOMIC_RELAXED);
                peak(7,w.published_us-firstEmpty);
            }
        }
        firstEmpty=0;
    }
    yoga::keylease::KeyHold held;
    yoga::keylease::KeyboardIrq irq;
    uint64_t nextOffer=0, releasedAt=0, wakeAt=0;
    IONotifier *shutdownNotice=nullptr;
    void recordIrq() {
        __atomic_store_n(&keyTlmm,irq.tlmmSnapshot(),__ATOMIC_RELEASE);
        __atomic_store_n(&keyRecheck,irq.recheckSnapshot(),__ATOMIC_RELEASE);
        __atomic_store_n(&keyArm,irq.armSnapshot(),__ATOMIC_RELEASE);
        __atomic_store_n(&keyIrq,irq.snapshot(),__ATOMIC_RELEASE);
    }
    void stopInterrupts() {
        irq.disable(yoga::keylease::KeyboardIrq::Stopped);
        recordIrq();
        if(timer) timer->cancelTimeout();
    }
    static IOReturn halt(OSObject *self,void *,void *,void *,void *) {
        auto *owner=static_cast<YogaQup0KeyboardOwner *>(self);
        owner->stopping=true;
        owner->stopInterrupts();
        return kIOReturnSuccess;
    }
    static IOReturn powerMessage(void *target,void *,UInt32 type,IOService *,void *,vm_size_t) {
        if(type!=kIOMessageSystemWillPowerOff && type!=kIOMessageSystemWillRestart)
            return kIOReturnSuccess;
        auto *owner=static_cast<YogaQup0KeyboardOwner *>(target);
        // A permanently commissioned board owner need not receive stop()
        // before poweroff. Quiesce synchronously, leave destruction to stop.
#ifndef YOGA_QUP0_HOST_TEST
        const auto begin=yoga_halt_event("client","TLMM",type,0);
#endif
        const auto result=owner->loop->runAction(halt,owner);
#ifndef YOGA_QUP0_HOST_TEST
        yoga_halt_event("client","TLMM",type,begin);
#endif
        return result;
    }
    bool mayArmInterrupts() {
        auto *nub=getProvider();
        if(!nub || nub->isInactive()) return false;
        if(!nub->getProperty(yoga::keylease::Gpio67Domain::property)) return true;
        if(!shutdownNotice && IOService::getPMRootDomain())
            shutdownNotice=registerPrioritySleepWakeInterest(powerMessage,this,nullptr);
        return shutdownNotice && !stopping;
    }
    uint64_t lastPoll=0, peakGap=0, peakWork=0;
    uint32_t latePolls=0;
    void measure(uint64_t start,uint64_t finish) {
        // Saturating high-water marks in microseconds, no per-event timeline.
        if(lastPoll && start>=lastPoll) {
            const uint64_t gap=start-lastPoll;
            if(gap>peakGap) peakGap=gap;
            if(gap>16000 && latePolls<65535) ++latePolls;
        }
        lastPoll=start;
        if(finish>=start && finish-start>peakWork) peakWork=finish-start;
        auto us=[](uint64_t t){return t>0xffffffu?0xffffffull:t;};
        __atomic_store_n(&pollTiming,us(peakGap)|(us(peakWork)<<24)|
                         (uint64_t(latePolls)<<48),__ATOMIC_RELEASE);
    }
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
    YogaLedPump leds;
    bool pumpLeds() {
        if(!device.usePointer || !device.worker.device || device.initStep!=6) return true;
        uint8_t bits=0;
        const bool change=yoga_take_pending_leds(device.worker.device,&bits);
        if(!change && !leds.attempts) return true;
        auto &key=device.worker.input;
        const unsigned result=leds.tick(change,bits,[&](uint8_t value) {
            return device.writeLeds(value,&key.first_denial);
        },YOGA_SNAP_OK,YOGA_SNAP_LED_DEFERRED,YOGA_SNAP_INVALID_DESC);
        __atomic_store_n(&ledStats,leds.counters(),__ATOMIC_RELEASE);
        if(result==YOGA_SNAP_OK) return true;
        device.pair.selected=YOGA_SNAP_KEYBOARD;
        device.pair.retired=true;
        key.retire_reason=uint32_t(YOGA_IR_TRANSPORT)+result;
        device.stopSerialized(false);
        return false;
    }
#endif

    void recordInputStages() {
        __atomic_store_n(&inputStage[0],yoga_input_counts_snapshot(&device.worker.input),__ATOMIC_RELEASE);
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(device.usePointer) {
            __atomic_store_n(&inputStage[1],yoga_input_counts_snapshot(&device.pointer.input),__ATOMIC_RELEASE);
            const auto &w=device.pointer;
            // Presence only. Do not expose report IDs or enable other features.
            const auto &layout=w.input.precision;
            const auto ptp=yoga_ptp_snapshot(&w.input) |
                (uint64_t(layout.surface_switch.report_id!=0)<<61) |
                (uint64_t(layout.button_switch.report_id!=0)<<62) |
                (uint64_t(w.in_precision)<<63);
            __atomic_store_n(&precisionStage,ptp,__ATOMIC_RELEASE);
            auto sat=[](uint32_t v)->uint64_t{return v>0xffff?0xffff:v;};
            const uint64_t activity=uint64_t(device.modeStage) |
                (uint64_t(w.max_contacts&255u)<<8) | (sat(w.dispatched)<<16) |
                (sat(w.wheel_events)<<32) | (sat(w.secondary_taps)<<48);
            __atomic_store_n(&pointerActivity,activity,__ATOMIC_RELEASE);
        }
#endif
    }
    void recordKeyFrames(unsigned frames) {
        if(!frames) return;
        __atomic_add_fetch(&gYogaKbdFrames,frames,__ATOMIC_RELAXED);
        // An open client is not evidence that userspace consumed an event.
        if(device.worker.device && static_cast<IOService *>(device.worker.device)->isOpen(nullptr))
            __atomic_add_fetch(&openFrames,frames,__ATOMIC_RELAXED);
    }
    static void fired(OSObject *self,IOTimerEventSource *) {
        service(self,nullptr);
    }
    static void interrupted(OSObject *self,IOInterruptEventSource *sender,int) {
        // Only the GPIO67 child is masked before this gated action. Drain
        // a bounded burst and continue promptly while the line stays low.
        if(sender) service(self,sender);
    }
    static void service(OSObject *self,IOInterruptEventSource *sender) {
        auto *owner=OSDynamicCast(YogaQup0KeyboardOwner,self);
        if(!owner || !owner->timer) return;
        if(owner->stopping || owner->device.retired) {
            owner->stopInterrupts();
            return;
        }
        auto &irq=owner->irq;
        // The timer may win against a queued interrupt. Measure once, at
        // the first gate entry following a real child notification.
        const uint64_t wake=irq.domain.takeWake();
        const uint64_t entered=owner->device.micros(nullptr);
        if(sender && !irq.begin(sender)) {owner->recordIrq(); return;}
        unsigned delay=2000;
        if(!owner->attempted) {
            owner->attempted=true;
            const auto status=owner->device.startSerialized(owner->getProvider(),owner);
            owner->recordInputStages();
            owner->setProperty("yoga-kbd-start-result",uint32_t(status),32);
            if(status!=YOGA_SNAP_OK) {
                const auto &input=owner->device.currentInput();
                __atomic_store_n(&gYogaInputFirstDenial,input.first_denial,__ATOMIC_RELEASE);
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
                if(owner->device.usePointer && input.attempted)
                    __atomic_store_n(&gYogaRetiredEndpoint,uint32_t(input.target),__ATOMIC_RELEASE);
#endif
            }
            yogaKbdPhase(status==YOGA_SNAP_OK ? 32u :
                        0x100u | (uint32_t(owner->device.lastClaim)<<4) | uint32_t(status));
            if(status!=YOGA_SNAP_OK) return;
            // Timestamp the real make immediately after dispatch. Do not
            // charge any queued touchpad or LED work to the input path.
            owner->device.worker.published_make=[](){(void)yoga_ui_event(yoga::ui::Make);};
        } else {
            unsigned wait=0;
            auto &dev=owner->device;
            const auto init=dev.initializeKeys(wait,true);
            owner->recordKeyFrames(dev.initPublished?1u:0u);
            owner->recordInputStages();
            __atomic_store_n(&keyboardInit,dev.initStep|(dev.resetAck<<8)|(uint32_t(init)<<16),__ATOMIC_RELEASE);
            if(init!=YOGA_SNAP_OK) {
                owner->stopInterrupts();
                __atomic_store_n(&gYogaInputFirstDenial,dev.worker.input.first_denial,__ATOMIC_RELEASE);
                dev.stopSerialized(false);
                owner->recordInputStages();
                yogaKbdPhase(33u|((uint32_t(YOGA_IR_TRANSPORT)+uint32_t(init))<<16));
                return;
            }
            if(wait) {
                if(owner->timer->setTimeoutMS(wait)!=kIOReturnSuccess) {
                    owner->stopInterrupts();
                    dev.stopSerialized();
                    owner->recordInputStages();
                    yogaKbdPhase(33u|(uint32_t(YOGA_IR_TIMER)<<16));
                }
                return;
            }
            const auto priorWithdrawn=dev.worker.input.withdrawn;
            const auto start=dev.micros(&dev);
            if(!sender) {
                using Irq=yoga::keylease::KeyboardIrq;
                if((irq.state==Irq::Polling || irq.state==Irq::PowerPending) &&
                   start>=owner->nextOffer &&
                   dev.worker.input.report.descriptor.vendor_id==0x048d &&
                   dev.worker.input.route.keyboard_ready) {
                    owner->nextOffer=start+1000000;
                    if(owner->mayArmInterrupts()) {
                        irq.state=Irq::Polling;
                        irq.offer(dev.resource,owner,owner->loop,interrupted,start);
                    } else irq.state=Irq::PowerPending;
                    owner->recordIrq();
                }
                // Unregister outside of the interrupt callback itself.
                if(irq.source && irq.state!=Irq::Active) irq.detach();
            }
            // Keep the next make in a typing burst on the prepared path
            // even on firmware without an interrupt domain. Budget this by
            // elapsed time: an idle poll, IRQ or touch must not extend it.
            const bool recent=owner->releasedAt && start>=owner->releasedAt &&
                              start-owner->releasedAt<128000;
            if(!recent) owner->releasedAt=0;
            // A narrow low may already be gone at the interrupt action.
            // Keep the admission checks ahead of the first GPIO sample
            // on the next few ticks, including a timer winning this race.
            if(wake) owner->wakeAt=entered;
            const bool warm=owner->wakeAt && start>=owner->wakeAt &&
                            start-owner->wakeAt<8000;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
            // A new event, loss of the domain, or backlog supersedes any
            // earlier credit. A queued notification alone never grants it.
            if(sender || !irq.domain.reserved || irq.draining) dev.cancelPulseProof();
#endif
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
            const auto scrollBefore=dev.pointer.wheel_events;
#endif
            auto result=dev.pollSerialized(sender!=nullptr || warm || recent || irq.fastDrain(),
                                            [&irq](){return irq.pulseStillValid();});
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
            if(result!=YOGA_INPUT_RETIRED && dev.usePointer && dev.pointer.wheel_events!=scrollBefore)
                (void)yoga_ui_event(yoga::ui::Scroll);
            if(result!=YOGA_INPUT_RETIRED && !owner->pumpLeds()) result=YOGA_INPUT_RETIRED;
#endif
            const auto finish=dev.micros(&dev);
            owner->measure(start,finish);
            __atomic_add_fetch(&pairTicks,1,__ATOMIC_RELEASE);
            owner->recordInputStages();
            const auto &k=owner->device.worker.input;
            auto sat=[](uint32_t n)->uint64_t {return n>65535?65535:n;};
            __atomic_store_n(&gYogaKeyPoll,sat(k.withdrawn)|(sat(k.empty)<<16)|
                (sat(k.malformed)<<32)|(sat(k.ignored)<<48),__ATOMIC_RELEASE);
            uint64_t attention=sat(k.withdrawn_at_start)|
                (sat(k.withdrawn_before_length)<<16)|(sat(k.withdrawn_restored_length)<<32);
            unsigned frames=result==YOGA_INPUT_FRAME?1u:0u;
            bool pointerReport=false;
            auto issue=YOGA_QUERY_NONE;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
            if(owner->device.usePointer) {
                const auto &pair=owner->device.pair;
                attention|=uint64_t(pair.key_tail_frames)<<48;
                issue=dev.lastBadReply;
                __atomic_store_n(&gYogaKeySync,sat(dev.queries)|(sat(dev.queryHeld)<<16)|
                    (sat(dev.queryInvalid)<<32)|(sat(dev.queryReleased)<<48),__ATOMIC_RELEASE);
                // Pointer-only activity needs the same short burst as keys.
                pointerReport=pair.pointer_frames!=__atomic_load_n(&gYogaPointerFrames,__ATOMIC_RELAXED) ||
                              owner->device.pointer.precision_packet;
                __atomic_store_n(&gYogaPointerFrames,pair.pointer_frames,__ATOMIC_RELAXED);
                frames=pair.key_published;
                if(pair.retired)
                    __atomic_store_n(&gYogaRetiredEndpoint,uint32_t(pair.selected),__ATOMIC_RELEASE);
            }
#endif
            __atomic_store_n(&gYogaKeyAttention,attention,__ATOMIC_RELEASE);
            owner->recordKeyFrames(frames);
            owner->recordWork(sender!=nullptr,frames,wake,entered);
            const auto timing=owner->latency.observe(wake,entered,frames?dev.worker.published_us:0);
            __atomic_store_n(&keyLatency,timing,__ATOMIC_RELEASE);
            __atomic_store_n(&keyHold,owner->held.observe(k.route.keys,finish,issue),__ATOMIC_RELEASE);
            if(result==YOGA_INPUT_RETIRED) {
                owner->stopInterrupts();
                owner->setProperty("yoga-kbd-retired",kOSBooleanTrue);
                const auto &input=owner->device.currentInput();
                const uint32_t why=input.retire_reason;
                __atomic_store_n(&gYogaInputFirstDenial,input.first_denial,__ATOMIC_RELEASE);
                yogaKbdPhase(33u | ((why ? why : uint32_t(YOGA_IR_INACTIVE))<<16));
                return;
            }
            if(frames) owner->releasedAt=yoga_key_held(&k.route.keys)?0:finish;
            if(irq.source) {
                const bool pulse=irq.finish(sender!=nullptr,frames,finish);
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
                if(pulse && !pointerReport) dev.qualifyPulseProof();
#else
                (void)pulse;
#endif
            }
            // Polling continues to service the same device after a
            // domain withdrawal and can see new pulses on its own.
            owner->recordIrq();
            const bool withdrawn=priorWithdrawn!=k.withdrawn;
            delay=owner->cadence.delayUs(start,finish,frames || pointerReport || dev.initPublished,
                                         withdrawn || wake);
            // One early, fully guarded check per empty wake or withdrawn
            // low. No extra transactions or unbounded retries on a quiet pin.
            if(!frames && (withdrawn || wake)) delay=250;
            // Keep the next few gated checks close to a genuine IRQ. Do
            // not buy a long fast-poll interval with an empty interrupt.
            else if(warm && !frames && delay>500) delay=500;
        }
        if(owner->stopping) return;
        const auto scheduled=owner->timer->setTimeoutUS(irq.fastDrain()?100:delay);
        if(scheduled!=kIOReturnSuccess) {
            owner->stopInterrupts();
            owner->device.stopSerialized();
            owner->recordInputStages();
            yogaKbdPhase(33u | (uint32_t(YOGA_IR_TIMER)<<16));
        }
    }
    static IOReturn quiet(OSObject *self,void *,void *,void *,void *) {
        auto *owner=static_cast<YogaQup0KeyboardOwner *>(self);
        owner->stopping=true;
        owner->stopInterrupts();
        owner->irq.detach();
        owner->device.stopSerialized();
        owner->recordInputStages();
        return kIOReturnSuccess;
    }
    void disposeSources() {
        // Notifier removal may wait for an outstanding power callback.
        // Run it outside the work-loop gate, before releasing loop or timer.
        if(shutdownNotice) {shutdownNotice->remove();shutdownNotice=nullptr;}
        irq.detach();
        if(timer) {
            timer->cancelTimeout();
            if(timerAdded) loop->removeEventSource(timer);
            timerAdded=false;
            timer->release();timer=nullptr;
        }
        if(loop) {loop->release();loop=nullptr;}
    }

public:
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
    IOWorkLoop *getWorkLoop() const override {return loop;}
#endif
    bool start(IOService *nub) override {
        // The qualified UI/event driver comes from the stock verified OS.
        // A later boot caller supplies this real IOPlatformDevice, and the
        // lab profile must explicitly select the compact ykb flag.
        if(!yoga::keylease::ResourceClaim::match(nub) || !IOService::start(nub)) return false;
        loop=IOWorkLoop::workLoop();
        if(loop) timer=IOTimerEventSource::timerEventSource(this,fired);
        timerAdded=timer && loop->addEventSource(timer)==kIOReturnSuccess;
        if(!timerAdded) {disposeSources();IOService::stop(nub);return false;}
        // This work loop runs no bus I/O until the explicit guarded start.
        // No waits, registration work or I2C logic run on the boot thread.
        if(timer->setTimeoutMS(250)!=kIOReturnSuccess) {
            disposeSources();IOService::stop(nub);return false;
        }
        return true;
    }
    void stop(IOService *nub) override {
        // IOWorkLoop::runAction takes the same gate as the timer and
        // IRQ. Do not tear down an event source from an ungated fallback.
        if(loop) (void)loop->runAction(quiet,this);
        disposeSources();
        IOService::stop(nub);
    }
    void free() override {
        disposeSources();
        IOService::free();
    }
};
OSDefineMetaClassAndStructors(YogaQup0KeyboardOwner,IOService)

#ifndef YOGA_QUP0_HOST_TEST
/* Verified prepare/attach function; no eager caller in this translation
 * unit. The lab build strips the owner's automatic static init. */
extern "C" IOService *yoga_qup0_attach_keyboard_owner(IOService *nub) {
    unsigned armed=0;
    if(!PE_parse_boot_argn("ykb",&armed,sizeof(armed)) || armed!=1 ||
       !yoga::keylease::ResourceClaim::match(nub))
        return nullptr;
    static bool attempted=false;
    if(__atomic_exchange_n(&attempted,true,__ATOMIC_ACQ_REL) ||
       OSKextRegisterBoardClasses(g_kernel_kmod_info.name,yoga_qup0_owner_static_init)!=kOSReturnSuccess)
        return nullptr;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
    // Use the same one-shot board registration path as the keyboard. Do
    // this before opening the controller or scheduling the first timer.
    unsigned pointerMode=0;
    if(PE_parse_boot_argn("ytp",&pointerMode,sizeof(pointerMode))) {
        if(pointerMode!=1 || !yoga::keylease::ResourceClaim::pointerBinding(nub))
            return nullptr;
        if(OSKextRegisterBoardClasses(g_kernel_kmod_info.name,
                                      yoga_qup0_pointer_static_init)!=kOSReturnSuccess)
            return nullptr;
    }
#endif
    auto *owner=OSTypeAlloc(YogaQup0KeyboardOwner);
    if(!owner) return nullptr;
    const bool attached=owner->init() && owner->attach(nub);
    if(attached && owner->start(nub)) return owner;
    if(attached) owner->detach(nub);
    owner->release();
    return nullptr;
}

/* Called from the board's existing asynchronous post-start worker, after
 * the platform has published its ADT nubs. Default boots return before
 * registry lookup and never instantiate this class. Match exactly one
 * resource; polling the IOKit registry is not retrying a bus operation. */
extern "C" void yoga_qup0_bootstrap(void) {
    unsigned armed=0;
    if(!PE_parse_boot_argn("ykb",&armed,sizeof(armed)) || armed!=1) return;
    static bool chosen=false;
    static IOService *lifetime=nullptr;
    if(__atomic_load_n(&chosen,__ATOMIC_ACQUIRE)) return;
    yogaKbdPhase(1);
    auto *matching=IOService::nameMatching("yoga-kbd-qup0");
    if(!matching) return;
    auto *iter=IOService::getMatchingServices(matching);
    matching->release();
    if(!iter) return;
    IOService *want=nullptr;
    unsigned found=0;
    while(auto *item=iter->getNextObject()) {
        auto *candidate=OSDynamicCast(IOService,item);
        if(!yoga::keylease::ResourceClaim::match(candidate)) continue;
        if(!want) {want=candidate;want->retain();}
        ++found;
    }
    iter->release();
    if(found>1) yogaKbdPhase(2);
    if(found==1 && !__atomic_exchange_n(&chosen,true,__ATOMIC_ACQ_REL)) {
        yogaKbdPhase(3);
        lifetime=yoga_qup0_attach_keyboard_owner(want);
        if(!lifetime) yogaKbdPhase(4);
    }
    if(want) want->release();
    /* Hold the commissioning reference until shutdown. No ownership or
     * device record leaves the kernel. */
    (void)lifetime;
}
#endif
