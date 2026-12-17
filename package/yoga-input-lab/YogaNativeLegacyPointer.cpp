/* SPDX-License-Identifier: MIT */
/* Inactive qualification source. No starter or timer is wired in the profile. */
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSString.h>
#include <mach/kmod.h>
#include "YogaNativeLegacyPointer.h"

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" OSReturn OSKextRegisterBoardClasses(const char *,void (*)(void));
extern "C" void yoga_native_pointer_static_init(void)
    __asm__("__GLOBAL__sub_I_YogaNativeLegacyPointer.cpp");

static const uint8_t pointer_report_descriptor[]={
    0x05,0x01, 0x09,0x02, 0xa1,0x01,       // Generic Desktop Mouse/application
    0x09,0x01, 0xa1,0x00,                 // Pointer/physical
    0x05,0x09, 0x19,0x01, 0x29,0x03,      // three buttons
    0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x03, 0x81,0x02,
    0x75,0x05, 0x95,0x01, 0x81,0x01,      // constant padding
    0x05,0x01, 0x09,0x30, 0x09,0x31, 0x09,0x38,  // X, Y, wheel
    0x15,0x81, 0x25,0x7f, 0x75,0x08, 0x95,0x03, 0x81,0x06,
    0xc0,0xc0,
};

class YogaNativeLegacyPointer final:public IOHIDDevice {
    OSDeclareDefaultStructors(YogaNativeLegacyPointer)
    bool online=false;
    OSString *newProductString() const override {return OSString::withCString("Yoga Slim 7x Touchpad (Mouse)");}
    OSString *newTransportString() const override {return OSString::withCString("I2C");}
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        *out=IOBufferMemoryDescriptor::withBytes(pointer_report_descriptor,sizeof(pointer_report_descriptor),kIODirectionNone);
        return *out?kIOReturnSuccess:kIOReturnNoMemory;
    }
public:
    bool start(IOService *provider) override {
        if (!IOHIDDevice::start(provider)) return false;
        online=true;return true;
    }
    void stop(IOService *provider) override {
        online=false;IOHIDDevice::stop(provider);
    }
    bool send(const struct yoga_legacy_pointer_report &r) {
        if (!online || isInactive() || (r.bytes[0]&0xf8) ||
            r.bytes[1]==0x80 || r.bytes[2]==0x80 || r.bytes[3]==0x80) return false;
        auto *bytes=IOBufferMemoryDescriptor::withBytes(r.bytes,sizeof(r.bytes),kIODirectionNone);
        if (!bytes) return false;
        const IOReturn status=handleReport(bytes,kIOHIDReportTypeInput,0);
        bytes->release();
        return status==kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(YogaNativeLegacyPointer,IOHIDDevice)

extern "C" IOService *yoga_native_pointer_start(IOService *provider,const struct yoga_input_session *s) {
    if (!provider || provider->isInactive() || !s || !s->prepared || s->online ||
        s->target!=YOGA_SNAP_TOUCHPAD || !s->route.pointer_ready ||
        s->route.keyboard_ready || !s->owner || !s->owner->exclusive ||
        !s->owner->exclusive(s->owner->owner)) return nullptr;
    static bool attempted=false;
    if (__atomic_exchange_n(&attempted,true,__ATOMIC_ACQ_REL)) return nullptr;
    if (OSKextRegisterBoardClasses(g_kernel_kmod_info.name,yoga_native_pointer_static_init)!=kOSReturnSuccess)
        return nullptr;
    auto *device=OSTypeAlloc(YogaNativeLegacyPointer);
    if (!device) return nullptr;
    const bool attached=device->init() && device->attach(provider);
    if (attached && device->start(provider)) return device;
    if (attached) device->detach(provider);
    device->release();
    return nullptr;
}
extern "C" bool yoga_native_pointer_deliver(IOService *d,const struct yoga_legacy_pointer_report *r) {
    auto *device=OSDynamicCast(YogaNativeLegacyPointer,d);
    return device && r && device->send(*r);
}
extern "C" void yoga_native_pointer_stop(IOService *d) {
    auto *device=OSDynamicCast(YogaNativeLegacyPointer,d);
    if (!device) return;
    const struct yoga_legacy_pointer_report released={{0}};
    (void)device->send(released);
    device->terminate(kIOServiceSynchronous);
    device->release();
}
