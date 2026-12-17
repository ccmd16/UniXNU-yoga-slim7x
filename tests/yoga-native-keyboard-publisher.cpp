/* SPDX-License-Identifier: MIT */
#include "yoga-keyboard-iokit-model.h"
#include "../package/yoga-input-lab/YogaNativeKeyboard.h"
#include "../package/yoga-input-lab/YogaKeyboardReport.h"
#include <stdio.h>
unsigned model_reports,model_stops,model_starts,model_registers,model_ctors,model_attached;
bool model_start_ok=true,model_registrar_ok=true;
uint8_t model_report[8];
extern "C" {
kmod_info_t g_kernel_kmod_info={"com.apple.kernel"};
void yoga_test_ctors(void) __asm__("__GLOBAL__sub_I_YogaNativeKeyboard.cpp");
void yoga_test_ctors() {++model_ctors;}
OSReturn OSKextRegisterBoardClasses(const char *name,void (*ctor)(void)) {
    assert(!strcmp(name,"com.apple.kernel") && ctor);++model_registers;
    if(!model_registrar_ok) return -1;
    ctor();return 0;
}
}
static bool model_owns(void *cookie) { return *(bool *)cookie; }
int main(int argc,char **argv) {
    assert(argc==2);
    IOService provider;
    bool owner=false;
    struct yoga_snap_lease lease{};
    lease.owner=&owner;lease.exclusive=model_owns;
    struct yoga_input_session prepared{};
    assert(yoga_native_keyboard_start(nullptr,&prepared)==nullptr && !model_registers);
    assert(yoga_native_keyboard_start(&provider,&prepared)==nullptr && !model_registers);
    prepared.prepared=true; prepared.target=YOGA_SNAP_KEYBOARD;
    prepared.route.keyboard_ready=true;prepared.owner=&lease;
    assert(yoga_native_keyboard_start(&provider,&prepared)==nullptr && !model_registers); // owner required
    owner=true;
    model_start_ok=strcmp(argv[1],"no-start")!=0;
    model_registrar_ok=strcmp(argv[1],"failed-registrar")!=0;
    auto *device=yoga_native_keyboard_start(&provider,&prepared);
    if(!model_start_ok || !model_registrar_ok) {
        assert(!device && model_registers==1 && !model_attached && !model_starts && !model_reports);
        assert(!yoga_native_keyboard_start(&provider,&prepared) && model_registers==1);
        return 0;
    }
    assert(device && model_registers==1 && model_starts==1 && model_attached==1);
    assert(!yoga_native_keyboard_start(&provider,&prepared) && model_registers==1);
    struct yoga_input_session session{};
    assert(!yoga_native_keyboard_deliver(device,&session) && !model_reports);
    session.online=true;session.route.keyboard_ready=true;session.target=YOGA_SNAP_TOUCHPAD;
    assert(!yoga_native_keyboard_deliver(device,&session) && !model_reports);
    session.target=YOGA_SNAP_KEYBOARD;
    session.route.keys.consumer=1;
    assert(!yoga_native_keyboard_deliver(device,&session) && !model_reports);
    session.route.keys.consumer=0;
    session.route.keys.modifiers=2;
    session.route.keys.keys[0]=0x2b;
    assert(yoga_native_keyboard_deliver(device,&session));
    assert(model_reports==1 && model_report[0]==2 && model_report[1]==0 && model_report[2]==0x2b);
    yoga_native_keyboard_stop(device);
    assert(model_reports==2 && model_stops==1 && !model_attached);
    for(auto octet:model_report) assert(octet==0);
    puts("PASS: built-in native HID publisher source lifecycle (host model only, no target ABI)");
}
