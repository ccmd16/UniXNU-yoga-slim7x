/* SPDX-License-Identifier: MIT
 * Event publication approach from Snapintosh contributors (Copyright (c) 2026),
 * as used by sqlsec/Snapdragon-Hackintosh b7eb8dd7, native-input/SnapI2CHID/pointer.cpp.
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
#include "YogaNativeEventPointer.h"

namespace {
bool admitted(IOService *provider,const yoga_input_session *s)
{
    return provider && !provider->isInactive() && provider->getWorkLoop() &&
           s && s->prepared && !s->online && s->target==YOGA_SNAP_TOUCHPAD &&
           s->route.pointer_ready && !s->route.keyboard_ready &&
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
    bool online=false;

protected:
    bool handleStart(IOService *p) override {
        return p==physicalOwner && IOHIDEventService::handleStart(p);
    }
    OSString *getTransport() override {return OSString::withCString("I2C");}
    OSString *getProduct() override {return OSString::withCString("Yoga Slim 7x Touchpad");}
    UInt32 getVendorID() override {return vendor;}
    UInt32 getProductID() override {return product;}
    UInt32 getVersion() override {return version;}
    UInt32 getPrimaryUsagePage() override {return 1;} /* Generic Desktop */
    UInt32 getPrimaryUsage() override {return 2;}     /* Mouse */
    UInt32 getReportInterval() override {return 8000;}

public:
    bool initialize(IOService *owner,const yoga_input_session &s) {
        auto *props=OSDictionary::withCapacity(1);
        if(!props) return false;
        props->setObject(kIOHIDBuiltInKey,kOSBooleanTrue);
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
        if(p!=physicalOwner || !p->getWorkLoop() || !IOHIDEventService::start(p))
            return false;
        online=true;return true;
    }
    void stop(IOService *p) override {
        clearButtons();
        online=false;
        IOHIDEventService::stop(p);
        physicalOwner=nullptr;
    }
    bool deliver(const yoga_legacy_pointer_report &packet) {
        const uint8_t *b=packet.bytes;
        if(!online || isInactive() || (b[0]&0xf8u) || b[1]==0x80 || b[2]==0x80 || b[3]==0x80)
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
    void clearButtons() {
        if(!online || !heldButtons) return;
        heldButtons=0;
        dispatchRelativePointerEvent(mach_absolute_time(),0,0,0,0);
    }
};
OSDefineMetaClassAndStructors(YogaNativeEventPointer,IOHIDEventService)

void *yoga_event_pointer_start(void *p,const yoga_input_session *s)
{
    auto *provider=static_cast<IOService *>(p);
    if(!admitted(provider,s)) return nullptr;
    auto *device=OSTypeAlloc(YogaNativeEventPointer);
    if(!device) return nullptr;
    const bool attached=device->initialize(provider,*s) && device->attach(provider);
    const bool started=attached && admitted(provider,s) && device->start(provider);
    if(started) {
        if(admitted(provider,s)) {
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
    device->clearButtons();
    (void)device->terminate(kIOServiceSynchronous);
    device->release();
}
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
