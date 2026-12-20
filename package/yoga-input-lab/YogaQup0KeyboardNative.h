/* SPDX-License-Identifier: MIT */
#pragma once
#include "YogaQup0ResourceClaim.h"
#include "YogaNativeKeyboard.h"
extern "C" {
#include "YogaSharedPoll.h"
}
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
#include "YogaNativeEventPointer.h"
#endif
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <mach/mach_time.h>

extern "C" {
bool yoga_safe_mmio_wr32(volatile uint32_t *,uint32_t,uint64_t *);
void *armcpu_yoga_kbd_irq_domain();
bool armcpu_yoga_kbd_irq_reserve(void *,IOService *,uint32_t);
bool armcpu_yoga_kbd_irq_owned(void *,IOService *,uint32_t);
void armcpu_yoga_kbd_irq_release(void *,IOService *,uint32_t);
}

namespace yoga::keylease {
/* Same policy as SnapI2CHID::armNextStep: hold the active period by
 * elapsed time and account for service cost, without catch-up bursts.
 * Keep the already linked millisecond timer. A cancelled GPIO check
 * earns only a short follow-up, not a full contact-activity window. */
struct InputCadence {
    uint64_t activeAt=0;
    unsigned activeUs=0;
    unsigned delayMs(uint64_t start,uint64_t end,bool report,bool withdrawn) {
        if(end<start || end<activeAt || end-activeAt>=activeUs) activeUs=0;
        if(report || (withdrawn && (!activeUs || activeUs-(end-activeAt)<8000u))) {
            activeAt=end;
            activeUs=report?400000u:8000u;
        }
        // A single relative rearm, never an immediate second transfer.
        return activeUs || end<start || end-start>=1000u ? 1u:2u;
    }
};

/* One aggregate per controller tick. Continuous nonempty time can include
 * overlapping keys. No individual usages, timestamps or samples escape. */
struct KeyHold {
    uint64_t since=0;
    uint16_t peak=0;
    bool pressed=false;
    uint64_t observe(const hid_kbd_state &keys,uint64_t now,yoga_key_reply_error issue) {
        unsigned count=0;
        for(unsigned mask=keys.modifiers;mask;mask&=mask-1) ++count;
        for(unsigned i=0;i<6;++i) {
            if(!keys.keys[i]) continue;
            unsigned j=0;
            while(j<i && keys.keys[j]!=keys.keys[i]) ++j;
            if(j==i) ++count;
        }
        if(!pressed || now<since) since=now;
        const auto ms=(now-since)/1000;
        const uint16_t age=ms>65535?65535:uint16_t(ms);
        if(age>peak) peak=age;
        pressed=count!=0;
        return count|(uint64_t(pressed?age:0)<<16)|(uint64_t(peak)<<32)|(uint64_t(issue)<<48);
    }
};

/* Called only from one ResourceClaim-owning IOService work loop. No
 * constructors install a match, boot hook or timer. Both endpoints use
 * the same controller reservation, descriptor scratch space and I/O gate. */
struct NativeKeyboardTransport {
    ResourceClaim resource;
    IOMemoryMap *writeView=nullptr;
    yoga_keyboard_worker worker{};
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
    yoga_pointer_worker pointer{};
    bool usePointer=false;
    yoga_shared_poll pair{YOGA_SNAP_KEYBOARD, false, 0, 0, 0, 0, 0};
    // Preserve ytp_evt numbering. State 1 now waits for actual legacy
    // reports. State 4 was the old pre-SET GET_REPORT success.
    enum ModeStage : uint8_t { Legacy=0,AwaitMouse,Select,Check,Already,Verified,
                               Unsupported,Refused,Busy,Fault,Streaming,
                               BadRegisters,BadFeature,BadCollection,BadReply,UnknownMode,
                               ReservedCommand,ReservedData,AliasCommand,AliasData };
    ModeStage modeStage=Legacy;
    uint8_t modeDefers=0;
    bool modeAttention=false;
    uint64_t modeIdleSince=0;
    scoped_geni_mode_gate modeIO{};
    scoped_geni_key_query keyIO{};
    bool queryDisabled=false, quietProof=false, pulseProof=false;
    uint8_t queryAttempts=0, badReplies=0;
    uint64_t lastKeyAt=0, lastBadAt=0;
    yoga_key_reply_error lastBadReply=YOGA_QUERY_NONE;
    uint32_t beforeLost=0, queries=0, queryHeld=0, queryInvalid=0, queryReleased=0;
#endif
    struct yoga_snap_lease lease{};
    bool everWrote=false, retired=false;
    uint16_t resampled=0,reacquired=0;
    uint8_t maxCheckUs=0;
    uint32_t controlWord=0, initStep=0, resetAck=0;
    uint16_t ledRegister=0, ledTail=0;
    unsigned ledPhase=0;
    uint64_t deadline=0;
    bool sawEmpty=false, initPublished=false;
    Acquire lastClaim=Acquire::Disabled;
    uint32_t origTx=0, origRx=0, initialIrq=0;
    uint8_t descriptor[I2C_HID_MAX_RDESC]{}, wire[I2C_HID_MAX_INPUT]{};

    static NativeKeyboardTransport *self(void *p) {return static_cast<NativeKeyboardTransport *>(p);}
    // stillOwns checks both the live provider and stillMaskedOwner(GIC).
    static bool exclusive(void *p) {const auto *x=self(p);return x && x->writeView && !x->retired && x->resource.stillOwns();}
    static bool stableClock(void *p) {
        // liveTiming starts at cpuRead(GccDfs), whose first step is the
        // same stillOwns() that guards every other sample in the pair.
        const auto *x=self(p);
        return x && x->writeView && !x->retired && x->resource.liveTiming()==Timing::Good;
    }
    static int attention(void *p,enum yoga_snap_hid_target target) {
        // Each constituent GPIO read below calls stillOwns(). The former
        // extra precheck repeated the GIC scan before the very first read.
        if(!p || self(p)->retired || !self(p)->writeView) return -1;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if (target != self(p)->pair.selected) return -1;
        const int ready=target==YOGA_SNAP_TOUCHPAD && self(p)->usePointer ?
            self(p)->resource.pointerAttentionLevel() :
            target==YOGA_SNAP_KEYBOARD ? self(p)->resource.attentionLevel() : -1;
        // Filtered reports and activity that vanishes before the read
        // are still bus activity. Never count those cycles as quiet.
        if(ready==1) self(p)->modeAttention=true;
        return ready;
#else
        return target==YOGA_SNAP_KEYBOARD ? self(p)->resource.attentionLevel() : -1;
#endif
    }
    static uint64_t micros(void *) {
        uint64_t ns=0;
        absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
        return ns/1000;
    }
    static void pause(void *p,uint32_t us) {if(exclusive(p) && us<=100) IODelay(us);}

    static bool read(void *p,uint32_t off,uint32_t *v) {
        return readChecked(p,off,v)==1;
    }
    static int readLive(const struct yoga_snap_lease *l,uint32_t off,uint32_t *v) {
        if(!l || !l->owner || l!=&self(l->owner)->lease || l->read!=read ||
           l->exclusive!=exclusive || l->irq_quiesced!=exclusive) return -1;
        return readChecked(l->owner,off,v);
    }
    static int readChecked(void *p,uint32_t off,uint32_t *v) {
        if(!v || !exclusive(p)) return -1;
        switch(off) {
        case GENI_STATUS: case GENI_SER_M_CLK_CFG: case GENI_IF_DISABLE_RO:
        case GENI_FW_REVISION_RO: case GENI_BYTE_GRAN: case GENI_DMA_MODE_EN:
        case GENI_TX_PACKING_CFG0: case GENI_TX_PACKING_CFG1:
        case GENI_RX_PACKING_CFG0: case GENI_RX_PACKING_CFG1:
        case GENI_I2C_TX_TRANS_LEN: case GENI_I2C_RX_TRANS_LEN: case GENI_I2C_SCL_COUNTERS:
        case GENI_M_IRQ_STATUS: case GENI_M_IRQ_EN:
        case GENI_RX_FIFO: case GENI_TX_FIFO_STATUS: case GENI_RX_FIFO_STATUS:
        case GENI_RX_WATERMARK: case GENI_RX_RFR_WATERMARK:
        case GENI_IOS: case GENI_HW_PARAM_0: case GENI_HW_PARAM_1:
            return ResourceClaim::guardedRead(self(p)->resource.geni,off,*v);
        default:return false;
        }
    }
    static bool write(void *p,uint32_t off,uint32_t value) {
        return writeChecked(p,off,value,nullptr,0);
    }
    static int commitKeyboardRead(void *p,uint32_t cmd,uint32_t mask) {
        bool withdrawn=false;
        if(writeChecked(p,GENI_M_CMD0,cmd,&withdrawn,mask)) return 1;
        return withdrawn ? 0 : -1;
    }
    // As in SnapI2CHID step_running, require fresh attention to admit
    // each read. Keep our additional independent pre-CMD0 check.
    // Neither a previous tick nor a pulse which already ended can launch.
    static scoped_geni_key_launch launchKeyboardRead(const yoga_snap_lease *l,
            uint32_t cmd,uint32_t mask,uint32_t length) {
        if(!l || !l->owner || l!=&self(l->owner)->lease || l->read!=read ||
           l->write!=write || l->exclusive!=exclusive || l->irq_quiesced!=exclusive ||
           l->clocks!=stableClock || l->attention!=attention)
            return SCOPED_KEY_LAUNCH_FAULT;
        auto *x=self(l->owner);
        auto &s=x->worker.input;
        auto fail=[&s](uint32_t cause) {
            if(!s.first_denial) s.first_denial=cause;
            return SCOPED_KEY_LAUNCH_FAULT;
        };
        if(!exclusive(x)) return fail(SCOPED_GENI_DENY_LEASE);
        constexpr uint32_t readCmd=(GENI_I2C_OP_READ<<GENI_OPCODE_SHIFT)|
                                   (YOGA_BOARD_KBD_ADDRESS<<GENI_I2C_ADDR_SHIFT);
        if(!s.online || s.owner!=l || s.target!=YOGA_SNAP_KEYBOARD || !s.route.keyboard_ready ||
           x->ledTail || x->controlWord || cmd!=readCmd || mask!=x->initialIrq ||
           length!=s.report.descriptor.max_input || length<3 || length>I2C_HID_MAX_INPUT)
            return fail(SCOPED_GENI_DENY_WRITE_POLICY);
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(x->pair.selected!=YOGA_SNAP_KEYBOARD || x->keyIO.id || x->modeIO.id)
            return fail(SCOPED_GENI_DENY_WRITE_POLICY);
#endif
        ClockSnapshot before{};
        if(!x->resource.sampleKeyboardClock(before,true))
            return fail(SCOPED_GENI_DENY_CLOCK_SOURCE);
        uint32_t irq=0;
        if(!read(x,GENI_M_IRQ_EN,&irq) || irq!=mask) return fail(SCOPED_GENI_DENY_IRQ_CHANGED);
        const auto firstLow=micros(x);
        const int ready=attention(x,YOGA_SNAP_KEYBOARD);
        if(!ready) return exclusive(x) ? SCOPED_KEY_QUIET : fail(SCOPED_GENI_DENY_LEASE);
        if(ready!=1) return fail(SCOPED_GENI_DENY_INITIAL_GPIO);
        // write() starts with exclusive(). A second, adjacent GIC scan
        // would consume part of the pulse without guarding another access.
        if(!write(x,GENI_I2C_RX_TRANS_LEN,length)) return fail(SCOPED_GENI_DENY_ARM_READ_LENGTH);
        const int status=readChecked(x,GENI_M_IRQ_EN,&irq);
        if(status!=1) return fail(status<0 ? SCOPED_GENI_DENY_LEASE : SCOPED_GENI_DENY_READ_CALLBACK);
        if(irq!=mask) return fail(SCOPED_GENI_DENY_IRQ_CHANGED);
        bool withdrawn=false;
        if(writeChecked(x,GENI_M_CMD0,cmd,&withdrawn,mask,&before,firstLow)) return SCOPED_KEY_LAUNCHED;
        return withdrawn ? SCOPED_KEY_WITHDRAWN : SCOPED_KEY_LAUNCH_FAULT;
    }
    static bool writeChecked(void *p,uint32_t off,uint32_t value,bool *withdrawn,uint32_t mask,
                             const ClockSnapshot *before=nullptr,uint64_t firstLow=0) {
        auto *x=self(p);
        if(before) {
            // Only launchKeyboardRead supplies the bracket. In this path
            // sampleKeyboardClock checks both owners on its first read
            // and every subsequent one. No device access precedes it.
            if(!withdrawn || !x || !x->writeView || x->retired) return false;
        } else if(!exclusive(p)) return false;
        if(withdrawn) {
            constexpr uint32_t cmd=(GENI_I2C_OP_READ<<GENI_OPCODE_SHIFT)|
                                   (YOGA_BOARD_KBD_ADDRESS<<GENI_I2C_ADDR_SHIFT);
            if(off!=GENI_M_CMD0 || value!=cmd || x->ledTail || x->controlWord ||
               !x->worker.input.online || x->worker.input.owner!=&x->lease) return false;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
            if(x->pair.selected!=YOGA_SNAP_KEYBOARD || x->keyIO.id || x->modeIO.id) return false;
#endif
        }
        // Second hardware-boundary envelope. The audited donor also
        // checks lengths, descriptor pointer and command phase before it
        // calls here, and virtualizes its IRQ mask requests.
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        const bool touch=x->usePointer && x->pair.selected==YOGA_SNAP_TOUCHPAD;
        const uint32_t dev=(touch ? YOGA_BOARD_PTR_ADDRESS : YOGA_BOARD_KBD_ADDRESS)
                           <<GENI_I2C_ADDR_SHIFT;
#else
        constexpr uint32_t dev=YOGA_BOARD_KBD_ADDRESS<<GENI_I2C_ADDR_SHIFT;
#endif
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(x->keyIO.id) {
            if(touch || x->modeIO.id || x->ledTail || x->controlWord ||
               x->keyIO.id!=YOGA_QTEC_LED_ID || !x->worker.input.online) return false;
            if(off==GENI_M_IRQ_CLEAR) {
                if(!value || (value & ~GENI_IRQ_EVENTS) || x->keyIO.phase<2 ||
                   x->keyIO.phase>6) return false;
            } else {
                if(off==GENI_M_CMD0 && !stableClock(p)) {
                    x->worker.input.first_denial=SCOPED_GENI_DENY_CLOCK_SOURCE;
                    return false;
                }
                if(!scoped_geni_key_step(&x->keyIO,off,value,dev,x->origTx,x->origRx))
                    return false;
            }
        } else if(x->modeIO.id) {
            if(!touch || x->ledTail || x->controlWord || x->modeIO.id!=4 ||
               !x->pointer.input.online) return false;
            if(off==GENI_M_IRQ_CLEAR) {
                if(!value || (value & ~GENI_IRQ_EVENTS) || x->modeIO.phase<2 ||
                   x->modeIO.phase>6) return false;
            } else {
                if(off==GENI_M_CMD0 && !stableClock(p)) {
                    x->pointer.input.first_denial=SCOPED_GENI_DENY_CLOCK_SOURCE;
                    return false;
                }
                if(!scoped_geni_mode_step(&x->modeIO,off,value,dev,x->origTx,x->origRx))
                    return false;
            }
        } else
#endif
        switch(off) {
        case GENI_M_CMD0: {
            // This final board check runs after the shared transport has
            // armed RX. Preserve its cause before the generic write callback
            // can only report false. Do not re-read hardware to diagnose it.
            ClockSnapshot after{};
            if(before ? (!withdrawn || !x->resource.sampleKeyboardClock(after,false) ||
                          !same(*before,after)) : !stableClock(p)) {
                auto &input=x->currentInput();
                if(input.attempted && !input.first_denial)
                    input.first_denial=SCOPED_GENI_DENY_CLOCK_SOURCE;
                return false;
            }
            if(x->ledTail) {
                if(x->ledPhase!=1 || x->controlWord ||
                   dev!=(YOGA_BOARD_KBD_ADDRESS<<GENI_I2C_ADDR_SHIFT) ||
                   value!=((GENI_I2C_OP_WRITE<<GENI_OPCODE_SHIFT)|dev)) return false;
                x->ledPhase=2;
                break;
            }
            if(x->controlWord) {
                if(dev!=(YOGA_BOARD_KBD_ADDRESS<<GENI_I2C_ADDR_SHIFT) ||
                   value!=((GENI_I2C_OP_WRITE<<GENI_OPCODE_SHIFT)|dev)) return false;
                break;
            }
            if((value!=((GENI_I2C_OP_READ<<GENI_OPCODE_SHIFT)|dev) &&
                value!=((GENI_I2C_OP_WRITE<<GENI_OPCODE_SHIFT)|dev|GENI_I2C_STOP_STRETCH)))
                return false;
            break;
        }
        case GENI_M_IRQ_CLEAR:
            if(!value || (value & ~GENI_IRQ_EVENTS)) return false;
            break;
        case GENI_I2C_TX_TRANS_LEN:
            if(x->ledTail) {
                if(x->ledPhase==0 && value==6) x->ledPhase=1;
                else if(x->ledPhase!=4 || value!=x->origTx) return false;
                break;
            }
            if(value!=(x->controlWord?4u:2u) && value!=x->origTx) return false;
            break;
        case GENI_I2C_RX_TRANS_LEN:
            if(x->ledTail && (x->ledPhase!=4 || value!=x->origRx)) return false;
            if(!value && value!=x->origRx) return false;
            if(value>I2C_HID_MAX_RDESC && value!=x->origRx) return false;
            break;
        case GENI_TX_FIFO:
            if(x->ledTail) {
                if(x->ledPhase==2 && value==((4u<<16)|x->ledRegister)) x->ledPhase=3;
                else if(x->ledPhase==3 && value==x->ledTail) x->ledPhase=4;
                else return false;
                break;
            }
            if(x->controlWord ? value!=x->controlWord : value>UINT16_MAX) return false;
            break;
        default:return false;
        }
        // Resolve the already-owned map before the final GPIO sample.
        // No virtual calls into the map after a fresh low. The workloop
        // gate pins this mapping; the live owner check still gates CMD0.
        if(off>0xffc || (off&3u)) return false;
        const auto address=x->writeView->getVirtualAddress();
        if(!address) return false;
        auto *r=reinterpret_cast<volatile uint32_t *>(address+off);
        bool reacquire=false;
        if(withdrawn) {
            // RX length is staged, but there has been no bus command. A
            // QTEC pulse can end during the second clock sample. Look for
            // a new low only inside this same gated operation. Revalidate
            // the staged, idle engine and clocks every time. A high line
            // alone can only lead to rollback. Never reissue a transfer.
            auto &input=x->worker.input;
            const auto fail=[&input](uint32_t denial) {
                if(!input.first_denial) input.first_denial=denial;
                return false;
            };
            // At most three read-only passes, no waits. Allow at most
            // the wire time of 16 bytes at 400 kHz for a fresh low.
            constexpr uint64_t budgetUs=16u*9u*1000000u/YOGA_BOARD_BUS_HZ;
            uint64_t start=0;
            for(unsigned pass=0;;++pass) {
                if(pass) {
                    const auto now=micros(p);
                    if(now<start) return fail(SCOPED_GENI_DENY_TIMEOUT_GUARD);
                    if(now-start>=budgetUs) {*withdrawn=true;return false;}
                    if(!x->idleWithRx(input.report.descriptor.max_input))
                        return fail(SCOPED_GENI_DENY_REVALIDATION);
                    ClockSnapshot current{};
                    if(!x->resource.sampleKeyboardClock(current,false) || !same(*before,current))
                        return fail(SCOPED_GENI_DENY_CLOCK_SOURCE);
                }
                uint32_t irq=0;
                if(!read(p,GENI_M_IRQ_EN,&irq) || irq!=mask)
                    return fail(SCOPED_GENI_DENY_IRQ_CHANGED);
                if(before && !pass) {
                    const auto elapsed=micros(p)-firstLow;
                    if(elapsed>x->maxCheckUs) x->maxCheckUs=uint8_t(elapsed>255 ? 255:elapsed);
                }
                const int ready=attention(p,YOGA_SNAP_KEYBOARD);
                const auto sampled=pass ? micros(p) : 0;
                if(!exclusive(p)) return fail(SCOPED_GENI_DENY_LEASE);
                if(ready==1) {
                    if(pass) {
                        if(sampled<start) return fail(SCOPED_GENI_DENY_TIMEOUT_GUARD);
                        if(sampled-start>=budgetUs) {*withdrawn=true;return false;}
                        reacquire=true;
                    }
                    break;
                }
                if(ready!=0) return fail(SCOPED_GENI_DENY_POST_ARM_GPIO);
                // The separate, legacy commit callback has no paired
                // clock snapshot. Preserve immediate rollback there.
                if(!before || pass==3) {*withdrawn=true;return false;}
                if(!pass) {
                    if(x->resampled!=UINT16_MAX) ++x->resampled;
                    start=micros(p);
                }
            }
        }
        if(!withdrawn && off==GENI_M_CMD0 && !exclusive(p)) return false;
        uint64_t esr=0;
        x->everWrote=true; // failed stores are also treated as unverified
        const bool ok=yoga_safe_mmio_wr32(r,value,&esr);
        if(ok && reacquire && x->reacquired!=UINT16_MAX) ++x->reacquired;
        return ok;
    }

    static void *attachOutput(void *provider,const yoga_input_session *s) {
        return yoga_native_keyboard_start(static_cast<IOService *>(provider),s);
    }
    static bool deliverOutput(void *device,const yoga_input_session *s) {
        return yoga_native_keyboard_deliver(static_cast<IOService *>(device),s);
    }
    static void detachOutput(void *device) {
        yoga_native_keyboard_stop(static_cast<IOService *>(device));
    }
    bool originals() {
        return read(this,GENI_I2C_TX_TRANS_LEN,&origTx) && origTx<=I2C_HID_MAX_INPUT &&
               read(this,GENI_I2C_RX_TRANS_LEN,&origRx) && origRx<=I2C_HID_MAX_RDESC &&
               read(this,GENI_M_IRQ_EN,&initialIrq) && (initialIrq==0 || initialIrq==YOGA_BOARD_COMMON_IRQ_MASK);
    }
    bool idleWithRx(uint32_t expectedRx) {
        uint32_t activity=0, tx=0, rx=0, mask=0, ms=0, ios=0, savedTx=0,savedRx=0;
        return read(this,GENI_STATUS,&activity) && !(activity&(GENI_M_ACTIVE|GENI_S_ACTIVE)) &&
            read(this,GENI_TX_FIFO_STATUS,&tx) && !(tx&GENI_TX_FIFO_WC_MASK) &&
            read(this,GENI_RX_FIFO_STATUS,&rx) && !(rx&GENI_RX_FIFO_WC_MASK) &&
            read(this,GENI_M_IRQ_EN,&mask) && mask==initialIrq &&
            read(this,GENI_M_IRQ_STATUS,&ms) && !(ms&GENI_IRQ_EVENTS) &&
            read(this,GENI_IOS,&ios) && (ios&3u)==3u &&
            read(this,GENI_I2C_TX_TRANS_LEN,&savedTx) && savedTx==origTx &&
            read(this,GENI_I2C_RX_TRANS_LEN,&savedRx) && savedRx==expectedRx;
    }
    bool safelyIdle() {return idleWithRx(origRx);}

    /* An exact packaging profile verifies stock keyboard-event matching
     * before ever selecting the lab flag. No automatic match or launch
     * by the current build. Never interpret a clock or IOS value as a lease. */
    enum yoga_snap_result startSerialized(IOService *nub,IOService *ioserviceOwner) {
        unsigned run=0;
        if(retired || writeView || !PE_parse_boot_argn("ykb",&run,sizeof(run)) || run!=1)
            return YOGA_SNAP_UNOWNED;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        unsigned ptrMode=0;
        const bool requested=PE_parse_boot_argn("ytp",&ptrMode,sizeof(ptrMode));
        if(requested && (ptrMode!=1 || !ResourceClaim::pointerBinding(nub)))
            return YOGA_SNAP_UNREADY;
        usePointer=requested;
#endif
        const IrqDomain irq{armcpu_yoga_kbd_irq_domain(),armcpu_yoga_kbd_irq_reserve,
                            armcpu_yoga_kbd_irq_owned,armcpu_yoga_kbd_irq_release};
        lastClaim=resource.acquireReadOnly(nub,ioserviceOwner,irq);
        if(lastClaim!=Acquire::ReadyReadOnly) return YOGA_SNAP_UNOWNED;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(usePointer && !resource.mapLegacyPointerAttention()) {
            stopSerialized();return YOGA_SNAP_UNREADY;
        }
#endif
        writeView=resource.mapEngineForWrite();
        if(!writeView || writeView->getLength()!=ResourceClaim::QupSize || !originals() || !safelyIdle()) {
            stopSerialized();return YOGA_SNAP_UNREADY;
        }
        lease={this,ResourceClaim::QupAddress,exclusive,read,write,micros,pause,stableClock,
               exclusive,attention,commitKeyboardRead,launchKeyboardRead,readLive};
        yoga_keyboard_publisher pub{ioserviceOwner,attachOutput,deliverOutput,detachOutput};
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(usePointer) pub={ioserviceOwner,yoga_event_keyboard_start,
                            yoga_event_keyboard_deliver,yoga_event_keyboard_stop};
#endif
        auto result=yoga_keyboard_worker_start(&worker,&lease,&pub,descriptor,sizeof(descriptor));
        if(result==YOGA_SNAP_OK) ledRegister=worker.input.report.descriptor.output_register;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(result==YOGA_SNAP_OK && usePointer) {
            pair.selected=YOGA_SNAP_TOUCHPAD;
            const yoga_pointer_publisher events{ioserviceOwner,yoga_event_pointer_start,
                                                 yoga_event_pointer_deliver,yoga_event_pointer_stop};
            result=yoga_pointer_worker_start(&pointer,&lease,&events,descriptor,sizeof(descriptor));
            if(result==YOGA_SNAP_OK && yoga_pointer_arm(&pointer,yoga_event_gesture))
                modeStage=AwaitMouse;
        }
#endif
        if(result!=YOGA_SNAP_OK) stopSerialized(false);
        return result;
    }
    // Only the existing serialized bus owner may call this. Keep the LED
    // envelope separate from firmware handoff and keyboard control commands.
    enum yoga_snap_result writeLeds(uint8_t bits,uint32_t *firstDenial) {
        if(firstDenial) *firstDenial=0;
        auto &input=worker.input;
        if(retired || !input.online || !input.route.keyboard_ready || input.owner!=&lease ||
           input.target!=YOGA_SNAP_KEYBOARD || controlWord || ledTail || !exclusive(this))
            return YOGA_SNAP_UNOWNED;
        if(!input.keyboard_leds || ledRegister!=input.report.descriptor.output_register ||
           (bits&~0x1fu))
            return YOGA_SNAP_INVALID_DESC;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(usePointer && (!pointer.input.online || pair.retired || initStep<4))
            return YOGA_SNAP_UNOWNED;
        const auto prior=pair.selected;
        pair.selected=YOGA_SNAP_KEYBOARD;
#endif
        ledPhase=0;
        ledTail=uint16_t(YOGA_QTEC_LED_ID | (uint16_t(bits)<<8));
        auto result=yoga_snap_write_leds(&lease,&input.report,bits,firstDenial);
        if(result==YOGA_SNAP_OK && ledPhase!=4) result=YOGA_SNAP_FAILED_TRANSFER;
        ledTail=0;
        ledPhase=0;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(result==YOGA_SNAP_OK || result==YOGA_SNAP_INVALID_DESC ||
           result==YOGA_SNAP_LED_DEFERRED) pair.selected=prior;
#endif
        return result;
    }
    yoga_input_session &currentInput() {
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(usePointer && pair.selected==YOGA_SNAP_TOUCHPAD) return pointer.input;
#endif
        return worker.input;
    }
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
    // PDC may have retained a short low before the first live sample.
    // Never convert that latch into a bus read of the input register,
    // a withdrawal count or a key report. It can qualify one idle GET
    // and, only for an all-up reply, the existing confirmation GET.
    void cancelPulseProof() {
        if(pulseProof) quietProof=false;
        pulseProof=false;
    }
    void qualifyPulseProof() {
        const auto &keys=worker.input.route.keys;
        if(!usePointer || initStep!=6 || queryDisabled || pair.key_published ||
           !yoga_key_held(&keys) || keys.modifiers || keys.consumer ||
           modeAttention || pointer.buttons || pointer.input.route.pointer.buttons) return;
        quietProof=false;
        pulseProof=true;
    }
    // A vanished IRQ may have been a release. A timer can schedule a
    // query, but neither silence nor a timeout can release a key.
    template<class PulseCheck> bool checkHeld(PulseCheck pulseLive) {
        auto &k=worker.input;
        if(queryDisabled || initStep!=6) return true;
        bool any=false;
        for(auto usage:k.route.keys.keys) any|=usage!=0;
        const uint64_t now=micros(this);
        if(!any || k.route.keys.modifiers || k.route.keys.consumer || pair.key_published) {
            lastKeyAt=now;
            beforeLost=pair.key_published?pair.withdrawn_at_frame:k.withdrawn;
            queryAttempts=0;
            pulseProof=quietProof=false;
            return true;
        }
        if(modeAttention || pointer.buttons || pointer.input.route.pointer.buttons) {
            pulseProof=quietProof=false;
            return true;
        }
        // Keep the confirmation credit even if the first all-up is on
        // the last attempt. A new withdrawal after a long physical hold
        // earns at most one extra check every five seconds.
        if(badReplies && (now<lastBadAt || now-lastBadAt<1000000u)) return true;
        const unsigned delay=quietProof?40000u:queryAttempts>=6?5000000u:
                             queryAttempts?750000u:250000u;
        if((!quietProof && !pulseProof && k.withdrawn==beforeLost) || now<lastKeyAt ||
           now-lastKeyAt<delay) return true;
        if(pulseProof && !pulseLive()) {cancelPulseProof();return true;}
        pair.selected=YOGA_SNAP_KEYBOARD;
        if(!k.online || k.owner!=&lease || pointer.input.owner!=&lease || !exclusive(this) ||
           modeIO.id || keyIO.id || ledTail || controlWord) {
            k.retire_reason=YOGA_IR_LEASE;
            return false;
        }
        bool up=false;
        const auto &d=k.report.descriptor;
        keyIO={d.command_register,d.data_register,YOGA_QTEC_LED_ID,0};
        yoga_key_reply_error issue=YOGA_QUERY_NONE;
        auto rc=yoga_snap_keyboard_idle_state(&lease,&k.report,&up,&k.first_denial,&issue);
        if((rc==YOGA_SNAP_OK || rc==SCOPED_GENI_QUERY_BAD_REPLY) && keyIO.phase!=8)
            rc=YOGA_SNAP_FAILED_TRANSFER;
        keyIO={};
        if(rc==SCOPED_GENI_QUERY_DEFERRED) {
            if(pair.ready_polls<8) pair.ready_polls=8;
            pulseProof=quietProof=false;
            return true;
        }
        const bool fromPulse=pulseProof;
        pulseProof=false;
        if(queryAttempts<6) ++queryAttempts;
        if(queryAttempts==6) beforeLost=k.withdrawn;
        ++queries;
        lastKeyAt=micros(this);
        if(rc==SCOPED_GENI_QUERY_BAD_REPLY || rc==YOGA_SNAP_INVALID_DESC) {
            ++queryInvalid;
            // A single unsupported/empty GET must not silence verification
            // for this boot. Only a completed, quiescent transaction with
            // an invalid body can be reconsidered, after a *new* withdrawal
            // and a one-second cooldown. It invalidates any prior all-up.
            lastBadReply=issue;
            quietProof=false;
            beforeLost=k.withdrawn;
            lastBadAt=lastKeyAt;
            ++badReplies;
            queryDisabled=rc==YOGA_SNAP_INVALID_DESC || badReplies>=3;
            return true;
        }
        if(rc!=YOGA_SNAP_OK) {
            k.retire_reason=uint32_t(YOGA_IR_TRANSPORT)+uint32_t(rc);
            return false;
        }
        badReplies=0;
        const int ready=yoga_poll_attention(&k);
        if(ready<0) return false;
        if(!up || ready || (fromPulse && !pulseLive())) {
            if(!up) ++queryHeld;
            quietProof=false;
            return true;
        }
        if(!quietProof) { quietProof=true; pulseProof=fromPulse; return true; }
        if(!exclusive(this)) { k.retire_reason=YOGA_IR_LEASE;return false; }
        k.route.keys={};
        quietProof=false;
        if(!worker.publisher.send(worker.device,&k)) {
            k.retire_reason=YOGA_IR_PUBLISH;
            return false;
        }
        ++queryReleased;
        return true;
    }
    // Like Linux hid-multitouch::mt_set_modes without FORCE_GET_FEATURE,
    // write only an isolated Input Mode byte. A pre-SET GET is not a
    // prerequisite. Require the actual mouse stream as evidence of mode 0.
    // A verified contact stream wins, including after a missing readback.
    bool pumpMode() {
        if(pointer.in_precision && modeStage!=Verified && modeStage!=Fault) {
            modeStage=Streaming;
            return true;
        }
        if(modeStage!=AwaitMouse && modeStage!=Select && modeStage!=Check) return true;
        auto &s=pointer.input;
        auto &k=worker.input;
        pair.selected=YOGA_SNAP_TOUCHPAD;
        if(retired || !usePointer || pair.retired || !k.online || !s.online ||
           k.owner!=&lease || s.owner!=&lease || !s.contacts || !exclusive(this) ||
           modeIO.id || ledTail || controlWord || initStep<4) {
            modeStage=Fault;
            s.retire_reason=YOGA_IR_LEASE;
            return false;
        }
        if(initStep!=6 || !k.route.keyboard_ready || !s.route.pointer_ready) {
            modeStage=Unsupported;
            return true;
        }
        // The owner counts one frame per successfully published report.
        // Before any contacts, the only eligible report is the validated
        // 0x06 mouse. Require at least two and never switch during a drag.
        if(modeStage==AwaitMouse) {
            if(pair.pointer_frames<2) return true;
            modeStage=Select;
        }
        const bool set=modeStage==Select;
        const bool held=yoga_key_held(&k.route.keys);
        if(modeAttention || pair.key_published || s.route.pointer.buttons ||
           pointer.buttons || held) {
            modeIdleSince=0;
            return true;
        }
        if(set) {
            // Let both endpoints drain, without blocking the polling timer.
            const auto now=micros(this);
            if(!modeIdleSince || now<modeIdleSince) modeIdleSince=now;
            if(now-modeIdleSince<120000u) return true;
        }
        // Reserve a separate idle callback for each of SET and readback.
        // The transaction guard checks the touchpad GPIO again before TX.
        pair.selected=YOGA_SNAP_KEYBOARD;
        const int keyReady=yoga_poll_attention(&k);
        if(keyReady<0) { modeStage=Fault;return false; }
        pair.selected=YOGA_SNAP_TOUCHPAD;
        if(keyReady) { modeIdleSince=0; return true; }
        uint8_t mode=0xff;
        const auto &d=s.report.descriptor;
        modeIO={d.command_register,d.data_register,4,0,set};
        auto rc=yoga_snap_input_mode(&lease,&s.report,&s.precision,set,&mode,&s.first_denial);
        if((rc==YOGA_SNAP_OK || rc==SCOPED_GENI_MODE_BAD_REPLY) && modeIO.phase!=8)
            rc=YOGA_SNAP_FAILED_TRANSFER;
        modeIO={};
        if(rc==YOGA_SNAP_MODE_DEFERRED) {
            modeIdleSince=0;
            if(++modeDefers==32) modeStage=Busy;
            return true;
        }
        switch(rc) {
        case YOGA_SNAP_OK: break;
        case YOGA_SNAP_INVALID_DESC: modeStage=Unsupported;return true;
        case SCOPED_GENI_MODE_REGISTER: modeStage=BadRegisters;return true;
        case SCOPED_GENI_MODE_COMMAND_RESERVED: modeStage=ReservedCommand;return true;
        case SCOPED_GENI_MODE_DATA_RESERVED: modeStage=ReservedData;return true;
        case SCOPED_GENI_MODE_COMMAND_ALIAS: modeStage=AliasCommand;return true;
        case SCOPED_GENI_MODE_DATA_ALIAS: modeStage=AliasData;return true;
        case SCOPED_GENI_MODE_SHAPE: modeStage=BadFeature;return true;
        case SCOPED_GENI_MODE_COLLECTION: modeStage=BadCollection;return true;
        case SCOPED_GENI_MODE_BAD_REPLY: modeStage=BadReply;return true;
        default:
            modeStage=Fault;
            s.retire_reason=uint32_t(YOGA_IR_TRANSPORT)+uint32_t(rc);
            return false;
        }
        if(set) modeStage=Check;
        else modeStage=mode==3?Verified:mode==0?Refused:UnknownMode;
        return true;
    }
#endif
    // Paired startup only. Both endpoints already passed descriptor
    // checks. This function only handles keyboard initialization.
    enum yoga_snap_result initializeKeys(unsigned &delayMs, bool preserveFirmware=false) {
        (void)preserveFirmware;
        delayMs=0;initPublished=false;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(!usePointer || initStep>=4) return YOGA_SNAP_OK;
        if(retired || !exclusive(this) || !worker.input.online || !pointer.input.online)
            return YOGA_SNAP_UNOWNED;
        pair.selected=YOGA_SNAP_KEYBOARD;
        auto &s=worker.input;
        const auto &d=s.report.descriptor;
        // Windows QTEC0001 COL01 is VID 048D. Do not use the unrelated
        // vendor 6243 extra wakeup, or issue controls to an unknown device.
        if(d.vendor_id!=0x048d || !s.route.keyboard_ready) {
            initStep=5;
            return YOGA_SNAP_OK;
        }
        // This Yoga handed over a running keyboard before the reset trial.
        // No unsolicited control writes in the paired desktop configuration.
        if(preserveFirmware && initStep==0) {
            initStep=6;
            return YOGA_SNAP_OK;
        }
        if(initStep==2) {
            const int ready=yoga_poll_attention(&s);
            if(ready<0) return YOGA_SNAP_REFUSED_IO;
            if(ready) {
                // A single owned read feeds both the control state machine and
                // the existing input publisher. Never consume a real key as an ack.
                enum yoga_input_marker marker=YOGA_MARK_NONE;
                const auto rc=yoga_keyboard_worker_poll_marker(&worker,wire,sizeof(wire),&marker);
                if(rc==YOGA_INPUT_RETIRED)
                    return s.retire_reason>=YOGA_IR_TRANSPORT ?
                        static_cast<yoga_snap_result>(s.retire_reason-YOGA_IR_TRANSPORT) :
                        YOGA_SNAP_REFUSED_IO;
                initPublished=(rc==YOGA_INPUT_FRAME);
                if(marker==YOGA_MARK_RESET) resetAck=1;
                else if(marker==YOGA_MARK_EMPTY) sawEmpty=true;
            }
            if(!resetAck && micros(this)<deadline) {delayMs=10;return YOGA_SNAP_OK;}
            if(!resetAck) resetAck=sawEmpty?2:3; // timed out, with/without empty reports
        }
        if(initStep==3) {initStep=4;return YOGA_SNAP_OK;}
        const bool reset=initStep==1;
        controlWord=uint32_t(d.command_register) |
            (uint32_t(reset?I2C_HID_OP_RESET:I2C_HID_OP_SET_POWER)<<24);
        auto result=scoped_geni_keyboard_control(&yoga_qup_board_config,&lease,&d,reset,&s.first_denial);
        controlWord=0;
        if(result!=YOGA_SNAP_OK) return result;
        ++initStep;
        if(reset) deadline=micros(this)+1000000;
        delayMs=reset?100:60;
#endif
        return YOGA_SNAP_OK;
    }
    enum yoga_input_poll pollSerialized(bool prepareKeyboard=false) {
        return pollSerialized(prepareKeyboard,[]{return false;});
    }
    template<class PulseCheck>
    enum yoga_input_poll pollSerialized(bool prepareKeyboard,PulseCheck pulseLive) {
        (void)pulseLive;
        if(retired || !writeView) return YOGA_INPUT_RETIRED;
        enum yoga_input_poll result;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(usePointer) {
            modeAttention=false;
            // Wake is a scheduling hint, never an authorization to issue a
            // read. Prepare before sampling the short pulse and still check
            // the real GPIO before RX length and again before CMD0.
            if(prepareKeyboard && !pair.ready_polls) pair.ready_polls=1;
            result=yoga_poll_pair(&pair,&worker,&pointer,wire,sizeof(wire));
            if(result!=YOGA_INPUT_RETIRED && initStep>=4 && (!pumpMode() || !checkHeld(pulseLive))) {
                pair.retired=true;
                result=YOGA_INPUT_RETIRED;
            }
        } else
#endif
        {
            const bool prepare=prepareKeyboard || yoga_key_held(&worker.input.route.keys);
            const int ready=prepare?1:yoga_poll_attention(&worker.input);
            if(ready==0) return YOGA_INPUT_IDLE;
            worker.input.keyboard_ready_poll=prepare;
            result=ready<0 ? YOGA_INPUT_RETIRED :
                yoga_keyboard_worker_poll(&worker,wire,sizeof(wire));
            worker.input.keyboard_ready_poll=false;
        }
        if(result==YOGA_INPUT_RETIRED) stopSerialized(false);
        return result;
    }
    void stopSerialized(bool canInspect=true) {
        if(retired) return;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(usePointer) yoga_pointer_worker_stop(&pointer);
#endif
        yoga_keyboard_worker_stop(&worker);
        // A refused transaction cannot authorize another MMIO read.
        const bool clean=!everWrote || (canInspect && safelyIdle());
        retired=true;lease={};
        if(writeView) {writeView->release();writeView=nullptr;}
        if(clean) resource.releaseReadOnly();
        else {
            // No further access or retry after an unverified transaction.
            // Keep the normal software reservations here until reboot;
            // a different kernel client cannot inherit an in-flight engine.
            resource.detachMapsButQuarantine();
        }
    }
};
} // namespace yoga::keylease
