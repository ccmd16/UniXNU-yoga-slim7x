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
    yoga_shared_poll pair{YOGA_SNAP_KEYBOARD, false, false, 0};
    enum ModeStage : uint8_t { Legacy=0,Query,Select,Check,Already,Verified,
                               Unsupported,Refused,Busy,Fault,Streaming };
    ModeStage modeStage=Legacy;
    uint8_t modeDefers=0;
    scoped_geni_mode_gate modeIO{};
#endif
    struct yoga_snap_lease lease{};
    bool everWrote=false, retired=false;
    uint32_t controlWord=0, initStep=0, resetAck=0;
    uint16_t ledRegister=0, ledTail=0;
    unsigned ledPhase=0;
    uint64_t deadline=0;
    bool sawEmpty=false, initPublished=false;
    Acquire lastClaim=Acquire::Disabled;
    uint32_t origTx=0, origRx=0, initialIrq=0;
    uint8_t descriptor[I2C_HID_MAX_RDESC]{}, wire[I2C_HID_MAX_INPUT]{};

    static NativeKeyboardTransport *self(void *p) {return static_cast<NativeKeyboardTransport *>(p);}
    static bool exclusive(void *p) {const auto *x=self(p);return x && x->writeView && !x->retired && x->resource.stillOwns();}
    static bool irqQuiet(void *p) {return exclusive(p);}
    static bool stableClock(void *p) {return exclusive(p) && self(p)->resource.liveTiming()==Timing::Good;}
    static int attention(void *p,enum yoga_snap_hid_target target) {
        if(!exclusive(p)) return -1;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if (target != self(p)->pair.selected) return -1;
        if (target == YOGA_SNAP_TOUCHPAD && self(p)->usePointer)
            return self(p)->resource.pointerAttentionLevel();
#endif
        return target==YOGA_SNAP_KEYBOARD ? self(p)->resource.attentionLevel() : -1;
    }
    static uint64_t micros(void *) {
        uint64_t ns=0;
        absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
        return ns/1000;
    }
    static void pause(void *p,uint32_t us) {if(exclusive(p) && us<=100) IODelay(us);}

    static bool read(void *p,uint32_t off,uint32_t *v) {
        if(!v || !exclusive(p)) return false;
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
        if(!exclusive(p)) return false;
        auto *x=self(p);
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
        if(x->modeIO.id) {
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
        case GENI_M_CMD0:
            // This final board check runs after the shared transport has
            // armed RX. Preserve its cause before the generic write callback
            // can only report false. Do not re-read hardware to diagnose it.
            if(!stableClock(p)) {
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
        if(!x->writeView->getVirtualAddress() || off>0xffc || (off&3u)) return false;
        auto *r=reinterpret_cast<volatile uint32_t *>(x->writeView->getVirtualAddress()+off);
        uint64_t esr=0;
        x->everWrote=true; // failed stores are also treated as unverified
        return yoga_safe_mmio_wr32(r,value,&esr);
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
    bool safelyIdle() {
        uint32_t activity=0, tx=0, rx=0, mask=0, ms=0, ios=0, savedTx=0,savedRx=0;
        return read(this,GENI_STATUS,&activity) && !(activity&(GENI_M_ACTIVE|GENI_S_ACTIVE)) &&
            read(this,GENI_TX_FIFO_STATUS,&tx) && !(tx&GENI_TX_FIFO_WC_MASK) &&
            read(this,GENI_RX_FIFO_STATUS,&rx) && !(rx&GENI_RX_FIFO_WC_MASK) &&
            read(this,GENI_M_IRQ_EN,&mask) && mask==initialIrq &&
            read(this,GENI_M_IRQ_STATUS,&ms) && !(ms&GENI_IRQ_EVENTS) &&
            read(this,GENI_IOS,&ios) && (ios&3u)==3u &&
            read(this,GENI_I2C_TX_TRANS_LEN,&savedTx) && savedTx==origTx &&
            read(this,GENI_I2C_RX_TRANS_LEN,&savedRx) && savedRx==origRx;
    }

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
        lease={this,ResourceClaim::QupAddress,exclusive,read,write,micros,pause,stableClock,irqQuiet,attention};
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
                modeStage=Query;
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
    // At most one standard feature transaction per owner callback. Both
    // physical endpoints get first use of the wire. Read-before-write and
    // readback are separate states. No retry after transfer failure.
    bool pumpMode() {
        if(modeStage!=Query && modeStage!=Select && modeStage!=Check) return true;
        auto &s=pointer.input;
        pair.selected=YOGA_SNAP_TOUCHPAD;
        if(pointer.in_precision && modeStage!=Check) {
            modeStage=Streaming;
            return true;
        }
        if(retired || !usePointer || pair.retired || !worker.input.online || !s.online ||
           s.owner!=&lease || !s.contacts || !exclusive(this) || modeIO.id || ledTail ||
           controlWord || initStep<4) {
            modeStage=Fault;
            s.retire_reason=YOGA_IR_LEASE;
            return false;
        }
        uint8_t mode=0xff;
        const bool set=modeStage==Select;
        const auto &d=s.report.descriptor;
        modeIO={d.command_register,d.data_register,4,0,set};
        auto rc=yoga_snap_input_mode(&lease,&s.report,&s.precision,set,&mode,&s.first_denial);
        if(rc==YOGA_SNAP_OK && modeIO.phase!=8) rc=YOGA_SNAP_FAILED_TRANSFER;
        modeIO={};
        if(rc==YOGA_SNAP_MODE_DEFERRED) {
            if(++modeDefers==32) modeStage=Busy;
            return true;
        }
        if(rc==YOGA_SNAP_INVALID_DESC) {modeStage=Unsupported;return true;}
        if(rc!=YOGA_SNAP_OK) {
            modeStage=Fault;
            s.retire_reason=uint32_t(YOGA_IR_TRANSPORT)+uint32_t(rc);
            return false;
        }
        if(set) modeStage=Check;
        else if(modeStage==Check) modeStage=mode==3?Verified:Refused;
        else modeStage=mode==3?Already:mode==0?Select:Unsupported;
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
    enum yoga_input_poll pollSerialized() {
        if(retired || !writeView) return YOGA_INPUT_RETIRED;
        enum yoga_input_poll result;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(usePointer) {
            result=yoga_poll_pair(&pair,&worker,&pointer,wire,sizeof(wire));
            if(result!=YOGA_INPUT_RETIRED && initStep>=4 && !pumpMode()) {
                pair.retired=true;
                result=YOGA_INPUT_RETIRED;
            }
        } else
#endif
        {
            const int ready=yoga_poll_attention(&worker.input);
            if(ready==0) return YOGA_INPUT_IDLE;
            result=ready<0 ? YOGA_INPUT_RETIRED :
                yoga_keyboard_worker_poll(&worker,wire,sizeof(wire));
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
