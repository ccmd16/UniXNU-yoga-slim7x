/* SPDX-License-Identifier: MIT */
#pragma once
#include "YogaQup0ResourceClaim.h"
#include "YogaNativeKeyboard.h"
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
#include "YogaPointerWorker.h"
#include "YogaNativeEventPointer.h"
#endif
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <mach/mach_time.h>

extern "C" {
#include "YogaKeyboardWorker.h"
bool yoga_safe_mmio_wr32(volatile uint32_t *,uint32_t,uint64_t *);
void *armcpu_yoga_kbd_irq_domain();
bool armcpu_yoga_kbd_irq_reserve(void *,IOService *,uint32_t);
bool armcpu_yoga_kbd_irq_owned(void *,IOService *,uint32_t);
void armcpu_yoga_kbd_irq_release(void *,IOService *,uint32_t);
}

namespace yoga::keylease {
/* Called only from one ResourceClaim-owning IOService work loop. No
 * constructors install a match, boot hook or timer. The keyboard-only
 * prototype has no DMA, raw report logging, recovery reset or retry. */
struct NativeKeyboardTransport {
    ResourceClaim resource;
    IOMemoryMap *writeView=nullptr;
    yoga_keyboard_worker worker{};
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
    yoga_pointer_worker pointer{};
    bool usePointer=false; // exactly one endpoint commissioned per attachment
#endif
    struct yoga_snap_lease lease{};
    bool everWrote=false, retired=false;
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
        if(self(p)->usePointer)
            return target==YOGA_SNAP_TOUCHPAD ? self(p)->resource.pointerAttentionLevel() : -1;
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
        const uint32_t dev=(x->usePointer ? YOGA_BOARD_PTR_ADDRESS : YOGA_BOARD_KBD_ADDRESS)<<GENI_I2C_ADDR_SHIFT;
#else
        constexpr uint32_t dev=YOGA_BOARD_KBD_ADDRESS<<GENI_I2C_ADDR_SHIFT;
#endif
        switch(off) {
        case GENI_M_CMD0:
            if(!stableClock(p) ||
               (value!=((GENI_I2C_OP_READ<<GENI_OPCODE_SHIFT)|dev) &&
                value!=((GENI_I2C_OP_WRITE<<GENI_OPCODE_SHIFT)|dev|GENI_I2C_STOP_STRETCH)))
                return false;
            break;
        case GENI_M_IRQ_CLEAR:
            if(!value || (value & ~GENI_IRQ_EVENTS)) return false;
            break;
        case GENI_I2C_TX_TRANS_LEN:
            if(value!=2 && value!=x->origTx) return false;
            break;
        case GENI_I2C_RX_TRANS_LEN:
            if(!value && value!=x->origRx) return false;
            if(value>I2C_HID_MAX_RDESC && value!=x->origRx) return false;
            break;
        case GENI_TX_FIFO:
            if(value>UINT16_MAX) return false;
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
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(usePointer) {
            const yoga_pointer_publisher events{ioserviceOwner,yoga_event_pointer_start,
                                                 yoga_event_pointer_deliver,yoga_event_pointer_stop};
            const auto result=yoga_pointer_worker_start(&pointer,&lease,&events,descriptor,sizeof(descriptor));
            if(result!=YOGA_SNAP_OK) stopSerialized();
            return result;
        }
#endif
        const yoga_keyboard_publisher pub{ioserviceOwner,attachOutput,deliverOutput,detachOutput};
        const auto result=yoga_keyboard_worker_start(&worker,&lease,&pub,descriptor,sizeof(descriptor));
        if(result!=YOGA_SNAP_OK) stopSerialized();
        return result;
    }
    yoga_input_session &currentInput() {
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(usePointer) return pointer.input;
#endif
        return worker.input;
    }
    enum yoga_input_poll pollSerialized() {
        if(retired || !writeView) return YOGA_INPUT_RETIRED;
        const int pressed=attention(this,currentInput().target);
        if(pressed<0) {currentInput().retire_reason=YOGA_IR_GPIO;stopSerialized();return YOGA_INPUT_RETIRED;}
        if(!pressed) return YOGA_INPUT_IDLE;
        enum yoga_input_poll result;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(usePointer) result=yoga_pointer_worker_poll(&pointer,wire,sizeof(wire));
        else
#endif
            result=yoga_keyboard_worker_poll(&worker,wire,sizeof(wire));
        if(result==YOGA_INPUT_RETIRED) stopSerialized();
        return result;
    }
    void stopSerialized() {
        if(retired) return;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
        if(usePointer) yoga_pointer_worker_stop(&pointer);
        else
#endif
            yoga_keyboard_worker_stop(&worker);
        const bool clean=!everWrote || safelyIdle();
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
