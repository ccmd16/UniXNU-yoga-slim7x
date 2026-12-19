/* SPDX-License-Identifier: MIT
 * Event publication approach from Snapintosh contributors (Copyright (c) 2026),
 * as used by sqlsec/Snapdragon-Hackintosh b7eb8dd7, native-input/SnapI2CHID/pointer.cpp and keyboard.cpp.
 *
 * Adapted to the existing one-owner Yoga worker and ordinary IOHIDEventService
 * lifecycle. No service catalogue injection, raw HID compatibility shim,
 * boot switch, bus access, gestures, or Automatic/MultiTouch impersonation.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#if defined(YOGA_RELATIVE_EVENT_HOST_MODEL)
#include <IOKit/hidevent/IOHIDEventService.h>
#else
#include "YogaEventServiceDeclarations.h"
#endif
#include <IOKit/hid/IOHIDDeviceKeys.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <mach/mach_time.h>
#include "YogaPointerWorker.h"
#include "YogaKeyboardReport.h"
#include "YogaNativeEventPointer.h"

static uint32_t keyDownCount, keyUpCount;
extern "C" uint64_t yoga_key_edges() {
    return uint64_t(__atomic_load_n(&keyUpCount,__ATOMIC_RELAXED))<<32 |
           __atomic_load_n(&keyDownCount,__ATOMIC_RELAXED);
}
namespace {
bool admitted(IOService *provider,const yoga_input_session *s,bool keyboard)
{
    return provider && !provider->isInactive() && provider->getWorkLoop() &&
           s && s->prepared && !s->online && (
             keyboard ? (s->target==YOGA_SNAP_KEYBOARD && s->route.keyboard_ready && !s->route.pointer_ready)
                      : (s->target==YOGA_SNAP_TOUCHPAD && s->route.pointer_ready && !s->route.keyboard_ready)) &&
           s->owner && s->owner->owner && s->owner->exclusive &&
           s->owner->exclusive(s->owner->owner);
}
int32_t delta(uint8_t byte) { return byte < 128u ? byte : int32_t(byte)-256; }
}

// The SDK alternate declaration path deprecates the class without changing
// its ABI. Ordinary direct dispatch is the only facility used here.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
class YogaNativeEventPointer final : public IOHIDEventService {
    OSDeclareDefaultStructors(YogaNativeEventPointer)
    IOService *physicalOwner=nullptr;
    uint32_t heldButtons=0, vendor=0, product=0, version=0;
    // Separate event services share the audited class and its pinned ABI.
    bool online=false, keyboard=false;
    uint8_t held[8]{};

    // IOHIDKeyboard can issue LED updates from a callout thread. Keep the
    // five requested values and the pending bit in one per-service word.
    // The physical transport is owned and drained by QUP's work loop.
    enum : uint32_t { LedBits=0x1f, LedPending=0x20, LedOpen=0x40 };
    uint32_t ledMailbox=0;

    static bool contains(const uint8_t *a,unsigned end,uint8_t key) {
        for(unsigned i=2;i<end;++i) if(a[i]==key) return true;
        return false;
    }
    void transition(const uint8_t *next) {
        const auto now=mach_absolute_time();
        auto send=[&](unsigned usage,bool down) {
            dispatchKeyboardEvent(now,7,usage,down);
            __atomic_fetch_add(down?&keyDownCount:&keyUpCount,1u,__ATOMIC_RELAXED);
        };
        // Use the donor's HID edit order: all removed modifiers and keys
        // are up before the first new down. Never publish a transient chord.
        const unsigned released=held[0]&~next[0], pressed=next[0]&~held[0];
        for(unsigned i=0;i<8;++i) if(released&(1u<<i)) send(0xe0+i,false);
        for(unsigned i=2;i<8;++i)
            if(held[i] && !contains(held,i,held[i]) && !contains(next,8,held[i]))
                send(held[i],false);
        for(unsigned i=0;i<8;++i) if(pressed&(1u<<i)) send(0xe0+i,true);
        for(unsigned i=2;i<8;++i)
            if(next[i] && !contains(next,i,next[i]) && !contains(held,8,next[i]))
                send(next[i],true);
        for(unsigned i=0;i<8;++i) held[i]=next[i];
    }

protected:
    bool handleStart(IOService *p) override {
        return p==physicalOwner && IOHIDEventService::handleStart(p);
    }
    OSString *getTransport() override {return OSString::withCString("I2C");}
    OSString *getProduct() override {return OSString::withCString(keyboard ? "Yoga Slim 7x Keyboard" : "Yoga Slim 7x Touchpad");}
    UInt32 getVendorID() override {return vendor;}
    UInt32 getProductID() override {return product;}
    UInt32 getVersion() override {return version;}
    UInt32 getPrimaryUsagePage() override {return 1;} /* Generic Desktop */
    UInt32 getPrimaryUsage() override {return keyboard ? 6 : 2;}
    UInt32 getReportInterval() override {return 8000;}

public:
    IOReturn setElementValue(UInt32 page,UInt32 usage,UInt32 value) override;
    bool takeLeds(uint8_t *bits) {
        if(!bits || isInactive()) return false;
        // Retain the other LEDs' requested values across single-usage changes.
        const uint32_t old=__atomic_fetch_and(&ledMailbox,~LedPending,__ATOMIC_ACQ_REL);
        if(!(old&LedPending)) return false;
        *bits=uint8_t(old&LedBits);
        return true;
    }
    void closeLeds() {
        __atomic_store_n(&ledMailbox,0u,__ATOMIC_RELEASE);
    }
    bool initialize(IOService *owner,const yoga_input_session &s) {
        keyboard=s.target==YOGA_SNAP_KEYBOARD;
        auto *props=OSDictionary::withCapacity(keyboard ? 2 : 1);
        if(!props) return false;
        props->setObject(kIOHIDBuiltInKey,kOSBooleanTrue);
        if(keyboard) {
            auto *behavior=OSString::withCString("");
            const bool set=behavior && props->setObject("HIDDefaultBehavior",behavior);
            if(behavior) behavior->release();
            if(!set) {props->release();return false;}
        }
        const bool ok=IOHIDEventService::init(props);
        props->release();
        if(!ok) return false;
        physicalOwner=owner;
        vendor=s.report.descriptor.vendor_id;
        product=s.report.descriptor.product_id;
        version=s.report.descriptor.device_version;
        return true;
    }
    IOWorkLoop *getWorkLoop() const override {
        return physicalOwner ? physicalOwner->getWorkLoop() : nullptr;
    }
    bool start(IOService *p) override {
        if(p!=physicalOwner || !p->getWorkLoop()) return false;
        // Registration inside start can synchronously report initial LED state.
        if(keyboard) __atomic_store_n(&ledMailbox,LedOpen,__ATOMIC_RELEASE);
        if(!IOHIDEventService::start(p)) {
            closeLeds();
            return false;
        }
        online=true;return true;
    }
    void stop(IOService *p) override {
        closeLeds();
        clearState();
        online=false;
        IOHIDEventService::stop(p);
        physicalOwner=nullptr;
    }
    bool deliver(const yoga_legacy_pointer_report &packet) {
        const uint8_t *b=packet.bytes;
        if(keyboard || !online || isInactive() || (b[0]&0xf8u) || b[1]==0x80 || b[2]==0x80 || b[3]==0x80)
            return false;
        const uint64_t timestamp=mach_absolute_time();
        const int32_t x=delta(b[1]), y=delta(b[2]), wheel=delta(b[3]);
        if(x || y || b[0]!=heldButtons) {
            heldButtons=b[0];
            dispatchRelativePointerEvent(timestamp,x,y,heldButtons,0);
        }
        if(wheel && online && !isInactive())
            dispatchScrollWheelEvent(timestamp,wheel,0,0,0);
        return online && !isInactive();
    }
    bool sendKeys(const yoga_input_session *s) {
        uint8_t next[8];
        if(!keyboard || !online || isInactive() || !yoga_native_keyboard_report(s,next))
            return false;
        for(unsigned i=2;i<8;++i)
            if(next[i] && (next[i]<4 || next[i]>=0xe0)) return false;
        transition(next);
        return online && !isInactive();
    }
    void clearState() {
        if(online && keyboard) {
            const uint8_t empty[8]{};
            transition(empty);
            return;
        }
        if(!online || !heldButtons) return;
        heldButtons=0;
        dispatchRelativePointerEvent(mach_absolute_time(),0,0,0,0);
    }
};
OSDefineMetaClassAndStructors(YogaNativeEventPointer,IOHIDEventService)

IOReturn YogaNativeEventPointer::setElementValue(UInt32 page,UInt32 usage,UInt32 value) {
    if(page!=8) return IOHIDEventService::setElementValue(page,usage,value);
    if(!keyboard || vendor!=0x048d || product!=0x8987) return kIOReturnUnsupported;
    if(usage<1 || usage>5 || value>1) return kIOReturnBadArgument;
    if(isInactive()) return kIOReturnNotReady;
    const uint32_t mask=1u<<(usage-1);
    uint32_t old=__atomic_load_n(&ledMailbox,__ATOMIC_ACQUIRE);
    while(old&LedOpen) {
        const uint32_t next=(old&~mask) | (value?mask:0u) | LedPending;
        if(__atomic_compare_exchange_n(&ledMailbox,&old,next,false,
                                        __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
            return kIOReturnSuccess; // queued, not confirmation from the EC
    }
    return kIOReturnNotReady;
}

static void *eventStart(void *p,const yoga_input_session *s,bool keyboard)
{
    auto *provider=static_cast<IOService *>(p);
    if(!admitted(provider,s,keyboard)) return nullptr;
    auto *device=OSTypeAlloc(YogaNativeEventPointer);
    if(!device) return nullptr;
    const bool attached=device->initialize(provider,*s) && device->attach(provider);
    const bool started=attached && admitted(provider,s,keyboard) && device->start(provider);
    if(started) {
        if(admitted(provider,s,keyboard)) {
            // Pinned IOHIDEventService::start requests asynchronous matching
            // unless the base explicitly suppresses registration. A clear
            // registered bit here does not mean a second request is needed.
            return static_cast<IOService *>(device);
        }
        (void)device->terminate(kIOServiceSynchronous);
    } else if(attached) device->detach(provider);
    device->release();
    return nullptr;
}
void *yoga_event_pointer_start(void *p,const yoga_input_session *s) {
    return eventStart(p,s,false);
}
void *yoga_event_keyboard_start(void *p,const yoga_input_session *s) {
    return eventStart(p,s,true);
}
bool yoga_event_keyboard_deliver(void *d,const yoga_input_session *s) {
    auto *device=OSDynamicCast(YogaNativeEventPointer,static_cast<IOService *>(d));
    return device && device->sendKeys(s);
}
bool yoga_take_pending_leds(void *d,uint8_t *bits) {
    auto *device=OSDynamicCast(YogaNativeEventPointer,static_cast<IOService *>(d));
    return device && device->takeLeds(bits);
}
void yoga_event_keyboard_stop(void *d) {yoga_event_pointer_stop(d);}
bool yoga_event_pointer_deliver(void *d,const yoga_legacy_pointer_report *r)
{
    auto *device=OSDynamicCast(YogaNativeEventPointer,static_cast<IOService *>(d));
    return device && r && device->deliver(*r);
}
void yoga_event_pointer_stop(void *d)
{
    auto *device=OSDynamicCast(YogaNativeEventPointer,static_cast<IOService *>(d));
    if(!device) return;
    /* Release the host button state before base teardown, no physical I/O. */
    device->closeLeds();
    device->clearState();
    (void)device->terminate(kIOServiceSynchronous);
    device->release();
}
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
