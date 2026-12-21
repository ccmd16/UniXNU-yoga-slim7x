/* SPDX-License-Identifier: MIT
 * Event publication approach from Snapintosh contributors (Copyright (c) 2026),
 * as used by sqlsec/Snapdragon-Hackintosh b7eb8dd7, native-input/SnapI2CHID/pointer.cpp and keyboard.cpp.
 *
 * Adapted to the existing one-owner Yoga worker and ordinary IOHIDEventService
 * lifecycle. No service catalogue injection, raw HID compatibility shim,
 * boot switch, bus access or Automatic/MultiTouch impersonation.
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
// Aggregate capability/route flags only. No LED state or key identities.
static uint32_t keyboardCaps;
extern "C" uint32_t yoga_keyboard_capabilities() {
    return __atomic_load_n(&keyboardCaps,__ATOMIC_ACQUIRE);
}
static void noteKeyboardCaps(uint32_t bits) {
    __atomic_fetch_or(&keyboardCaps,bits,__ATOMIC_RELEASE);
}
extern "C" uint64_t yoga_key_edges() {
    return uint64_t(__atomic_load_n(&keyUpCount,__ATOMIC_RELAXED))<<32 |
           __atomic_load_n(&keyDownCount,__ATOMIC_RELAXED);
}
namespace {
#if !defined(YOGA_RELATIVE_EVENT_HOST_MODEL)
static_assert(HID_PTP_SCROLL_PHASE_BEGAN==kHIDDispatchOptionPhaseBegan &&
              HID_PTP_SCROLL_PHASE_CHANGED==kHIDDispatchOptionPhaseChanged &&
              HID_PTP_SCROLL_PHASE_ENDED==kHIDDispatchOptionPhaseEnded &&
              HID_PTP_SCROLL_MOMENTUM_START==kHIDDispatchOptionScrollMomentumStart &&
              HID_PTP_SCROLL_MOMENTUM_CONTINUE==kHIDDispatchOptionScrollMomentumContinue &&
              HID_PTP_SCROLL_MOMENTUM_END==kHIDDispatchOptionScrollMomentumEnd,
              "scroll dispatch flags differ from the selected SDK");
#endif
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
    // Non-null only on an external mouse. IOHIDEventService retains its
    // selected loop in start and releases it in free, including async stop.
    IOWorkLoop *mouseLoop=nullptr;
    uint32_t heldButtons=0, vendor=0, product=0, version=0;
    int32_t subX=0,subY=0;
    uint32_t scrollEnd=0;
    // Separate event services share the audited class and its pinned ABI.
    bool online=false, keyboard=false, contactScroll=false;
    uint8_t held[8]{};

    // IOHIDKeyboard can issue LED updates from a callout thread. Keep the
    // five requested values and the pending bit in one per-service word.
    // The physical transport is owned and drained by QUP's work loop.
    enum : uint32_t { LedBits=0x1f, LedPending=0x20, LedOpen=0x40 };
    static_assert(__atomic_always_lock_free(sizeof(uint32_t),nullptr),
                  "HID LED updates must never wait for the QUP gate");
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
        if(p!=physicalOwner || !IOHIDEventService::handleStart(p)) return false;
        if(keyboard) {
            // This EventService publishes decoded events, so there are no
            // IOHIDElements for the base to enumerate. The physical bind
            // checked E0..E7 and a key array reaching (at least) usage 65h.
            // Match IOHIDFamily's IOHIDEventService::parseSupportedElements
            // and IOLLEvent.h. The keyboard filter gates host LED feedback
            // on NX_ALPHASHIFT_STATELESS_MASK. Never infer it from key edges.
            constexpr uint32_t mods=0x001e0000u | 0x0000207fu; // both sides
            constexpr uint32_t caps=0x01000000u | 0x00000080u;
            if(setProperty("HIDKeyboardSupportedModifiers",mods|caps,32))
                noteKeyboardCaps(4);
        } else if(contactScroll) {
            // SnapI2CHID/pointer.cpp reports Q16 scroll travel at the
            // engine's physical resolution. Leave acceleration to macOS.
            setProperty("HIDScrollResolution",HID_PTP_UNITS_PER_INCH<<16,32);
        }
        return true;
    }
    OSString *getTransport() override {return OSString::withCString(mouseLoop ? "USB" : "I2C");}
    OSString *getProduct() override {
        return OSString::withCString(mouseLoop ? "USB Mouse" :
            keyboard ? "Yoga Slim 7x Keyboard" : "Yoga Slim 7x Touchpad");
    }
    UInt32 getVendorID() override {return vendor;}
    UInt32 getProductID() override {return product;}
    UInt32 getVersion() override {return version;}
    UInt32 getPrimaryUsagePage() override {return 1;} /* Generic Desktop */
    UInt32 getPrimaryUsage() override {return keyboard ? 6 : 2;}
    // USB boot reports do not carry a polling interval. Use the public
    // EventService default for that role without adding a base symbol.
    UInt32 getReportInterval() override {return mouseLoop ? 8000 : 4000;}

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
        contactScroll=!keyboard && s.precision.report_id==1 &&
            s.precision.report_bytes==20 && s.precision.input_mode.report_id==4;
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
        if(keyboard) __atomic_store_n(&keyboardCaps,
            (vendor==0x048d && product==0x8987 ? 1u:0u) | (s.keyboard_leds ? 2u:0u),
            __ATOMIC_RELEASE);
        return true;
    }
    IOWorkLoop *getWorkLoop() const override {
        if(mouseLoop) return mouseLoop;
        return physicalOwner ? physicalOwner->getWorkLoop() : nullptr;
    }
    bool start(IOService *p) override {
        if(p!=physicalOwner || !getWorkLoop()) return false;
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
        if(mouseLoop || keyboard || !online || isInactive() || (b[0]&0xf8u) || b[1]==0x80 || b[2]==0x80 || b[3]==0x80)
            return false;
        const uint64_t timestamp=mach_absolute_time();
        subX=subY=0;
        const int32_t x=delta(b[1]), y=delta(b[2]), wheel=delta(b[3]);
        if(x || y || b[0]!=heldButtons) {
            heldButtons=b[0];
            dispatchRelativePointerEvent(timestamp,x,y,heldButtons,0);
        }
        if(wheel && online && !isInactive())
            dispatchScrollWheelEvent(timestamp,wheel,0,0,0);
        return online && !isInactive();
    }
    bool gesture(const yoga_precision_event &e) {
        if(mouseLoop || keyboard || !online || isInactive() || e.buttons>7) return false;
        const uint64_t now=mach_absolute_time();
        if(e.phase) {
            if(e.buttons) return false;
            switch(e.phase) {
            case HID_PTP_SCROLL_PHASE_BEGAN:
            case HID_PTP_SCROLL_PHASE_CHANGED: scrollEnd=HID_PTP_SCROLL_PHASE_ENDED;break;
            case HID_PTP_SCROLL_MOMENTUM_START:
            case HID_PTP_SCROLL_MOMENTUM_CONTINUE: scrollEnd=HID_PTP_SCROLL_MOMENTUM_END;break;
            case HID_PTP_SCROLL_PHASE_ENDED:
            case HID_PTP_SCROLL_MOMENTUM_END: scrollEnd=0;break;
            default: return false;
            }
            dispatchScrollWheelEventWithFixed(now,e.x,e.y,0,e.phase);
        } else {
            // Use the verified relative slot and carry signed fractions.
            // Saturation is not needed for physically plausible motion.
            const int64_t x=int64_t(e.x)+subX, y=int64_t(e.y)+subY;
            const int32_t dx=int32_t(x/65536),dy=int32_t(y/65536);
            if(dx>32767 || dx< -32767 || dy>32767 || dy< -32767) return false;
            subX=int32_t(x%65536);subY=int32_t(y%65536);
            if(dx || dy || heldButtons!=e.buttons) {
                heldButtons=e.buttons;
                dispatchRelativePointerEvent(now,dx,dy,heldButtons,0);
            }
        }
        return online && !isInactive();
    }
    bool isMouse() const {return mouseLoop!=nullptr;}
    bool initializeMouse(IOService *owner,IOWorkLoop *loop,uint32_t vid,uint32_t pid,uint32_t rev) {
        auto *props=OSDictionary::withCapacity(1);
        if(!props) return false;
        const bool ok=props->setObject(kIOHIDBuiltInKey,kOSBooleanFalse) &&
                      IOHIDEventService::init(props);
        props->release();
        if(!ok) return false;
        mouseLoop=loop;
        physicalOwner=owner;
        vendor=vid;
        product=pid;
        version=rev;
        return true;
    }
    bool sendMouse(uint32_t buttons,int32_t x,int32_t y) {
        if(!isMouse() || !online || isInactive() || !physicalOwner || physicalOwner->isInactive() ||
           buttons>7 || x< -127 || x>127 || y< -127 || y>127) return false;
        if(x || y || buttons!=heldButtons) {
            heldButtons=buttons;
            dispatchRelativePointerEvent(mach_absolute_time(),x,y,buttons,0);
        }
        return online && !isInactive();
    }
    void disconnectMouse() {
        clearState();
        online=false;
        // SS0 calls this while holding the service work loop gate. Waiting
        // for synchronous stop here could deadlock removal of event sources.
        if(!isInactive()) (void)terminate(0);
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
        if(online && scrollEnd) {
            const auto end=scrollEnd;
            scrollEnd=0;
            dispatchScrollWheelEventWithFixed(mach_absolute_time(),0,0,0,end);
        }
        if(!online || !heldButtons) return;
        heldButtons=0;
        dispatchRelativePointerEvent(mach_absolute_time(),0,0,0,0);
    }
};
OSDefineMetaClassAndStructors(YogaNativeEventPointer,IOHIDEventService)

IOReturn YogaNativeEventPointer::setElementValue(UInt32 page,UInt32 usage,UInt32 value) {
    if(page!=8) return IOHIDEventService::setElementValue(page,usage,value);
    // Caps Lock feedback may run with HID locks held, including during
    // dispatchKeyboardEvent on the QUP loop. Never enter that gate, wait
    // for the pump or touch the bus here. Closing clears LedOpen atomically.
    if(keyboard) noteKeyboardCaps(8);
    if(!keyboard || vendor!=0x048d || product!=0x8987) return kIOReturnUnsupported;
    if(usage<1 || usage>5 || value>1) return kIOReturnBadArgument;
    if(isInactive()) return kIOReturnNotReady;
    const uint32_t mask=1u<<(usage-1);
    uint32_t old=__atomic_load_n(&ledMailbox,__ATOMIC_ACQUIRE);
    while(old&LedOpen) {
        const uint32_t next=(old&~mask) | (value?mask:0u) | LedPending;
        if(__atomic_compare_exchange_n(&ledMailbox,&old,next,false,
                                        __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {
            noteKeyboardCaps(16);
            return kIOReturnSuccess; // queued, not confirmation from the EC
        }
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
bool yoga_event_gesture(void *d,const yoga_precision_event *e) {
    auto *device=OSDynamicCast(YogaNativeEventPointer,static_cast<IOService *>(d));
    return device && e && device->gesture(*e);
}
bool yoga_event_pointer_deliver(void *d,const yoga_legacy_pointer_report *r)
{
    auto *device=OSDynamicCast(YogaNativeEventPointer,static_cast<IOService *>(d));
    return device && r && device->deliver(*r);
}
void yoga_event_pointer_stop(void *d)
{
    auto *device=OSDynamicCast(YogaNativeEventPointer,static_cast<IOService *>(d));
    if(!device || device->isMouse()) return;
    /* Release the host button state before base teardown, no physical I/O. */
    device->closeLeds();
    device->clearState();
    (void)device->terminate(kIOServiceSynchronous);
    device->release();
}
extern "C" void *yoga_mouse_open(void *p,void *l,uint32_t vid,uint32_t pid,uint32_t rev) {
    auto *provider=static_cast<IOService *>(p);
    auto *loop=static_cast<IOWorkLoop *>(l);
    if(!provider || provider->isInactive() || !loop || !vid || vid>=0xffff ||
       pid>0xffff || rev>0xffff) return nullptr;
    auto *device=OSTypeAlloc(YogaNativeEventPointer);
    if(!device) return nullptr;
    if(device->initializeMouse(provider,loop,vid,pid,rev) && device->attach(provider)) {
        if(!provider->isInactive() && device->start(provider)) {
            if(!provider->isInactive() && !device->isInactive()) return static_cast<IOService *>(device);
            device->disconnectMouse();
        } else device->detach(provider);
    }
    device->release();
    return nullptr;
}
extern "C" bool yoga_mouse_emit(void *d,uint32_t buttons,int32_t x,int32_t y) {
    auto *device=OSDynamicCast(YogaNativeEventPointer,static_cast<IOService *>(d));
    return device && device->sendMouse(buttons,x,y);
}
extern "C" void yoga_mouse_close(void *d) {
    auto *device=OSDynamicCast(YogaNativeEventPointer,static_cast<IOService *>(d));
    if(!device || !device->isMouse()) return;
    device->disconnectMouse();
    device->release();
}
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
