/* SPDX-License-Identifier: MIT */
#include "yoga-keyboard-iokit-model.h"
extern "C" {
#include "hid-pointer.h"
}
#include "../package/yoga-input-lab/YogaNativeLegacyPointer.h"
#include <stdio.h>
unsigned model_reports,model_stops,model_starts,model_registers,model_ctors,model_attached;
bool model_start_ok=true,model_registrar_ok=true;
uint8_t model_report[8];
extern "C" {
kmod_info_t g_kernel_kmod_info={"com.apple.kernel"};
void yoga_test_ctors(void) __asm__("__GLOBAL__sub_I_YogaNativeLegacyPointer.cpp");
void yoga_test_ctors() {++model_ctors;}
OSReturn OSKextRegisterBoardClasses(const char *name,void (*ctor)(void)) {
    assert(!strcmp(name,"com.apple.kernel") && ctor);
    ++model_registers;
    if(!model_registrar_ok) return -1;
    ctor();return kOSReturnSuccess;
}
}
static bool owns(void *owner) {return owner && *(bool *)owner;}
static bool selected(const uint8_t *bytes,size_t n) {
    struct hid_pointer_layout shape{};
    return hid_pointer_layout(bytes,n,&shape)==HID_POINTER_OK &&
        shape.report_id==0 && shape.report_bytes==4 && shape.buttons==3 &&
        shape.buttons_offset==0 && shape.x.offset==8 && shape.y.offset==16 &&
        shape.wheel.offset==24 && shape.x.size==8 && shape.y.size==8 &&
        shape.wheel.size==8 && shape.x.is_signed && shape.y.is_signed &&
        shape.wheel.is_signed && !shape.pan.size;
}
int main(int argc,char **argv) {
    assert(argc==2);
    model_report_bytes=4;
    model_descriptor_check=selected;
    IOService provider;
    struct yoga_input_session session{};
    struct yoga_snap_lease lease{};
    bool live=false;
    lease.owner=&live;lease.exclusive=owns;
    session.target=YOGA_SNAP_TOUCHPAD;
    session.route.pointer_ready=true; session.prepared=true;session.owner=&lease;
    assert(!yoga_native_pointer_start(&provider,&session) && !model_registers);
    live=true;session.target=YOGA_SNAP_KEYBOARD;
    assert(!yoga_native_pointer_start(&provider,&session) && !model_registers);
    session.target=YOGA_SNAP_TOUCHPAD;
    model_start_ok=strcmp(argv[1],"no-start")!=0;
    model_registrar_ok=strcmp(argv[1],"failed-registrar")!=0;
    auto *device=yoga_native_pointer_start(&provider,&session);
    if(!model_start_ok || !model_registrar_ok) {
        assert(!device && model_registers==1 && !model_attached && !model_reports && !model_starts);
        return 0;
    }
    assert(device && model_starts==1 && model_attached==1 && model_registers==1);
    struct yoga_legacy_pointer_report report={{5,12,0xfd,0xff}};
    assert(!yoga_native_pointer_deliver(&provider,&report) && !model_reports);
    assert(yoga_native_pointer_deliver(device,&report) && model_reports==1 &&
           !memcmp(report.bytes,model_report,4));
    for(unsigned i=0;i<4;i++) {
        const uint8_t old=report.bytes[i];
        report.bytes[i]=0x80;
        assert(!yoga_native_pointer_deliver(device,&report) && model_reports==1);
        report.bytes[i]=old;
    }
    yoga_native_pointer_stop(device);
    assert(model_reports==2 && model_stops==1 && !model_attached);
    for(const auto octet:model_report) assert(!octet);
    puts("PASS: real pointer publisher source exposes only generic relative mouse, outputs four bytes and releases before detaching");
}
