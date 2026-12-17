/* SPDX-License-Identifier: MIT */
/* Experimental built-in source only. Not compiled into the shipping Yoga
 * profile. Use matching IOHIDDevice headers and verify every relocatable
 * import/ABI with the selected exact build, as upstream Sheng does. */
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSString.h>
#include <mach/kmod.h>
#include "YogaNativeKeyboard.h"
#include "YogaKeyboardReport.h"

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" OSReturn OSKextRegisterBoardClasses(const char *, void (*)(void));
extern "C" void yoga_native_keyboard_static_init(void)
    __asm__("__GLOBAL__sub_I_YogaNativeKeyboard.cpp");

class YogaNativeKeyboard final : public IOHIDDevice {
    OSDeclareDefaultStructors(YogaNativeKeyboard)
    bool online = false;

    OSString *newProductString() const override { return OSString::withCString("Yoga Slim 7x Keyboard"); }
    OSString *newTransportString() const override { return OSString::withCString("I2C"); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if(!out) return kIOReturnBadArgument;
        *out=IOBufferMemoryDescriptor::withBytes(yoga_kbd_report_desc,sizeof(yoga_kbd_report_desc),kIODirectionNone);
        return *out?kIOReturnSuccess:kIOReturnNoMemory;
    }
public:
    bool start(IOService *provider) override {
        if(!IOHIDDevice::start(provider)) return false;
        online=true;
        return true;
    }
    void stop(IOService *provider) override {
        online=false;
        IOHIDDevice::stop(provider);
    }
    bool send(const uint8_t report[8]) {
        if(!online || isInactive()) return false;
        auto *bytes=IOBufferMemoryDescriptor::withBytes(report,8,kIODirectionNone);
        if(!bytes) return false;
        const IOReturn status=handleReport(bytes,kIOHIDReportTypeInput,0);
        bytes->release();
        return status==kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(YogaNativeKeyboard, IOHIDDevice)

extern "C" IOService *yoga_native_keyboard_start(IOService *provider,const struct yoga_input_session *input) {
    // Only the board owner calls start, after verifying the QTEC descriptor.
    // No built-in caller exists. No firmware/MMIO, source activation or UI
    // workaround is hidden inside this method.
    if(!provider || provider->isInactive() || !input || !input->prepared || input->online ||
       input->target!=YOGA_SNAP_KEYBOARD || !input->route.keyboard_ready ||
       !input->owner || !input->owner->exclusive || !input->owner->exclusive(input->owner->owner))
        return nullptr;
    static bool attempted=false;
    if(__atomic_exchange_n(&attempted,true,__ATOMIC_ACQ_REL)) return nullptr;
    if(OSKextRegisterBoardClasses(g_kernel_kmod_info.name,yoga_native_keyboard_static_init)!=kOSReturnSuccess)
        return nullptr;
    auto *device=OSTypeAlloc(YogaNativeKeyboard);
    if(!device) return nullptr;
    const bool attached=device->init() && device->attach(provider);
    if(attached && device->start(provider)) return device;
    if(attached) device->detach(provider);
    device->release();
    return nullptr;
}
extern "C" bool yoga_native_keyboard_deliver(IOService *device,const struct yoga_input_session *input) {
    auto *kbd=OSDynamicCast(YogaNativeKeyboard,device);
    uint8_t report[8];
    if(!kbd || !yoga_native_keyboard_report(input,report)) return false;
    const bool ok=kbd->send(report);
    volatile uint8_t *p=report;
    for(unsigned i=0;i<sizeof(report);++i) p[i]=0;
    return ok;
}
extern "C" void yoga_native_keyboard_stop(IOService *device) {
    auto *kbd=OSDynamicCast(YogaNativeKeyboard,device);
    if(!kbd) return;
    const uint8_t released[8]={};
    // A final release before synchronous termination avoids a stuck key.
    (void)kbd->send(released);
    kbd->terminate(kIOServiceSynchronous);
    kbd->release();
}
