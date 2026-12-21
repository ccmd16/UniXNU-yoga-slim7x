/* SPDX-License-Identifier: MIT */
#include "yoga-relative-event-iokit-model.h"
#include "YogaPointerWorker.h"
#include "YogaNativeEventPointer.h"
#include <cstdio>
#include <cstring>
#include <atomic>
#include <thread>

Model model;
extern "C" uint64_t yoga_key_edges();
extern "C" uint32_t yoga_keyboard_capabilities();
bool owns(void *p) {return p && *static_cast<bool *>(p);}

static IOHIDEventService *event(void *device) {
    return static_cast<IOHIDEventService *>(static_cast<IOService *>(device));
}

static void testMouse(IOService &qup,yoga_input_session &s) {
    model=Model{};
    IOService provider; // no inherited QUP work loop
    IOWorkLoop usb;
    const auto open=[&]() {return yoga_mouse_open(&provider,&usb,0x046d,0xc077,0x7200);};
    assert(!yoga_mouse_open(nullptr,&usb,1,2,3) && !yoga_mouse_open(&provider,nullptr,1,2,3));
    assert(!yoga_mouse_open(&provider,&usb,0,2,3) && !yoga_mouse_open(&provider,&usb,1,65536,3));
    assert(!yoga_mouse_open(&provider,&usb,1,2,65536));
    assert(!yoga_mouse_emit(nullptr,0,0,0));
    yoga_mouse_close(nullptr);
    model.rejectIdentity=true;
    assert(!open() && !model.attach && usb.refs==1);
    model.rejectIdentity=false;
    model.allowStart=false;
    assert(!open() && !model.attach && usb.refs==1);
    model.allowStart=true;
    auto *pad=yoga_event_pointer_start(&qup,&s);
    assert(pad && model.builtIn && !strcmp(model.transport,"I2C"));
    auto *mouse=open();
    assert(mouse && !model.builtIn && !strcmp(model.transport,"USB") &&
           !strcmp(model.productName,"USB Mouse"));
    assert(model.vid==0x046d && model.pid==0xc077 && model.version==0x7200);
    assert(model.attach==2 && model.reg==2 && usb.refs==2 && event(mouse)->getWorkLoop()==&usb);
    assert(!yoga_mouse_emit(pad,1,0,0));
    yoga_mouse_close(pad);
    yoga_event_pointer_stop(mouse);
    yoga_legacy_pointer_report report={{2,1,2,0}};
    yoga_precision_event gesture={65536,0,0,0};
    assert(!yoga_event_pointer_deliver(mouse,&report) && !yoga_event_gesture(mouse,&gesture));
    assert(!yoga_mouse_emit(mouse,8,0,0) && !yoga_mouse_emit(mouse,0,-128,0));
    assert(!yoga_mouse_emit(mouse,0,0,128) && !model.n);
    assert(yoga_mouse_emit(mouse,1,127,-127) && yoga_mouse_emit(mouse,1,0,0));
    assert(model.n==1 && model.events[0].buttons==1 && model.events[0].x==127 &&
           model.events[0].y==-127);
    assert(yoga_event_pointer_deliver(pad,&report) && model.events[1].buttons==2);
    assert(yoga_mouse_emit(mouse,5,0,0) && model.events[2].buttons==5);
    provider.removeProvider();
    assert(!yoga_mouse_emit(mouse,7,1,2));
    yoga_mouse_close(mouse);
    assert(model.deferredStop==mouse && usb.refs==2 && model.n==4 && !model.events[3].buttons &&
           !model.events[3].x && !model.events[3].y && !model.stops);
    assert(!yoga_mouse_emit(mouse,1,0,0));
    model.deferredStop->finishStop();
    assert(model.n==4 && usb.refs==1 && model.stops==1 && model.attach==1 && !open());
    assert(yoga_event_pointer_deliver(pad,&report) && model.n==5 && model.events[4].buttons==2);
    yoga_event_pointer_stop(pad);
    assert(model.n==6 && !model.events[5].buttons && !model.attach);
    IOService reconnect;
    mouse=yoga_mouse_open(&reconnect,&usb,1,2,3);
    assert(mouse && yoga_mouse_emit(mouse,0,0,0) && model.n==6);
    assert(yoga_mouse_emit(mouse,4,0,0) && yoga_mouse_emit(mouse,0,0,0));
    yoga_mouse_close(mouse);
    model.deferredStop->finishStop();
    assert(model.n==8 && !model.events[7].buttons && !model.attach && usb.refs==1);
    assert(qup.loop->refs==1 && !yoga_key_edges());
    std::puts("PASS independent external USB boot mouse, role isolation, release and deferred disconnect");
}

static void testLeds(IOService &owner,yoga_input_session &s) {
    model=Model{};
    s.online=false;
    s.report.descriptor.vendor_id=0x048d;
    s.report.descriptor.product_id=0x8986;
    auto *other=yoga_event_keyboard_start(&owner,&s);
    uint8_t bits=0xee;
    assert(other && event(other)->setElementValue(8,2,1)==kIOReturnUnsupported);
    assert(!yoga_take_pending_leds(other,&bits) && bits==0xee);
    yoga_event_keyboard_stop(other);
    model.initialLED=true;
    s.report.descriptor.product_id=0x8987;
    s.keyboard_leds=true;
    model.modifiers=0;
    model.denyModifiers=true;
    auto *without=yoga_event_keyboard_start(&owner,&s);
    assert(without && yoga_keyboard_capabilities()==3 && !yoga_take_pending_leds(without,&bits));
    yoga_event_keyboard_stop(without);
    model.denyModifiers=false;
    auto *d=yoga_event_keyboard_start(&owner,&s);
    assert(model.modifiers==0x011e20ffu && yoga_keyboard_capabilities()==31);
    auto *kbd=event(d);
    assert(d && !yoga_take_pending_leds(nullptr,&bits) && !yoga_take_pending_leds(&owner,&bits));
    assert(!yoga_take_pending_leds(d,nullptr) && yoga_take_pending_leds(d,&bits) && bits==2);
    assert(!yoga_take_pending_leds(d,&bits));
    assert(kbd->setElementValue(7,2,1)==kIOReturnUnsupported && model.forwarded==1);
    assert(kbd->setElementValue(8,0,1)==kIOReturnBadArgument);
    assert(kbd->setElementValue(8,6,1)==kIOReturnBadArgument);
    assert(kbd->setElementValue(8,2,2)==kIOReturnBadArgument);
    assert(!yoga_take_pending_leds(d,&bits));
    // IOHIDKeyboard may send an initial resync followed by the true value.
    assert(kbd->setElementValue(8,1,1)==kIOReturnSuccess);
    assert(kbd->setElementValue(8,2,0)==kIOReturnSuccess);
    assert(kbd->setElementValue(8,2,1)==kIOReturnSuccess);
    assert(yoga_take_pending_leds(d,&bits) && bits==3 && !yoga_take_pending_leds(d,&bits));
    assert(kbd->setElementValue(8,2,0)==kIOReturnSuccess);
    assert(yoga_take_pending_leds(d,&bits) && bits==1);
    assert(kbd->setElementValue(8,1,0)==kIOReturnSuccess);
    assert(yoga_take_pending_leds(d,&bits) && bits==0);
    s.route.keys={};
    s.online=true;
    s.route.keys.keys[0]=0x39;
    model.capsFeedback=true;
    assert(yoga_event_keyboard_deliver(d,&s) && model.n==1);
    assert(yoga_take_pending_leds(d,&bits) && bits==2);
    s.route.keys.keys[0]=0;
    assert(yoga_event_keyboard_deliver(d,&s) && model.n==2);
    assert(!yoga_take_pending_leds(d,&bits)); // key-up alone is not LED-off
    model.n=0;
    model.capsFeedback=false;
    std::thread producers[5];
    for(unsigned i=0;i<5;++i) producers[i]=std::thread([kbd,i] {
        for(unsigned n=0;n<512;++n) assert(kbd->setElementValue(8,i+1,n&1)==kIOReturnSuccess);
    });
    for(auto &t:producers) t.join();
    assert(yoga_take_pending_leds(d,&bits) && bits==31);
    // The callout holds its own reference while owner teardown runs.
    kbd->retain();
    std::atomic<bool> ready{false};
    std::thread writer([&] {
        assert(kbd->setElementValue(8,2,0)==kIOReturnSuccess);
        ready.store(true);
        while(kbd->setElementValue(8,2,1)==kIOReturnSuccess) std::this_thread::yield();
    });
    while(!ready.load()) std::this_thread::yield();
    yoga_event_keyboard_stop(d);
    writer.join();
    assert(kbd->setElementValue(8,2,1)==kIOReturnNotReady && !yoga_take_pending_leds(d,&bits));
    kbd->release();
    assert(!model.n && !model.attach && model.stops==3);
}

int main()
{
    IOWorkLoop loop;
    IOService owner;
    owner.loop=&loop;
    bool held=false;
    struct yoga_snap_lease lease{};
    lease.owner=&held;
    lease.exclusive=owns;
    struct yoga_input_session s{};
    s.prepared=true;
    s.target=YOGA_SNAP_TOUCHPAD;
    s.route.pointer_ready=true;
    s.owner=&lease;
    assert(!yoga_event_pointer_start(&owner,&s));
    held=true;
    testMouse(owner,s);
    model=Model{};
    s.target=YOGA_SNAP_KEYBOARD;
    assert(!yoga_event_pointer_start(&owner,&s));
    s.target=YOGA_SNAP_TOUCHPAD;
    owner.loop=nullptr;
    assert(!yoga_event_pointer_start(&owner,&s));
    owner.loop=&loop;
    assert(!model.attach && !model.reg && !model.n);
    model.allowStart=false;
    assert(!yoga_event_pointer_start(&owner,&s));
    assert(!model.reg && !model.n && !model.attach && !model.stops);
    model.allowStart=true;
    model.delayed=false;
    auto *immediate=yoga_event_pointer_start(&owner,&s);
    assert(immediate && model.reg==1 && model.attach==1);
    yoga_event_pointer_stop(immediate);
    assert(model.stops==1 && !model.attach && !model.n);
    model=Model{};
    model.revokeOnStart=&held;
    assert(!yoga_event_pointer_start(&owner,&s));
    assert(!held && model.reg==1 && model.stops==1 && !model.attach && !model.n);
    held=true;
    model=Model{};
    s.report.descriptor.vendor_id=0x1234;
    s.report.descriptor.product_id=0x5678;
    auto *dev=yoga_event_pointer_start(&owner,&s);
    assert(dev && model.attach && model.starts==1 && model.reg==1);
    auto *service=static_cast<IOService *>(dev);
    uint8_t bits=0xee;
    assert(event(dev)->setElementValue(8,2,1)==kIOReturnUnsupported);
    assert(!yoga_take_pending_leds(dev,&bits) && bits==0xee);
    assert(!(service->getState()&kIOServiceRegisteredState));
    service->finishMatching();
    assert((service->getState()&kIOServiceRegisteredState) && model.reg==1);
    assert(!yoga_event_pointer_deliver(&owner,nullptr) && !model.n);
    yoga_legacy_pointer_report r={{1,7,0xfd,0}};
    assert(yoga_event_pointer_deliver(dev,&r));
    assert(model.n==1);
    ModelEvent first=model.events[0];
    assert(first.kind==0 && first.x==7 && first.y==-3 && first.buttons==1);
    // Scroll-only must not replay movement or emit a fake pressed frame.
    r={{1,0,0,0xff}};
    assert(yoga_event_pointer_deliver(dev,&r));
    assert(model.n==2 && model.events[1].kind==1 && model.events[1].x==-1);
    r={{0,0,0,0}};
    assert(yoga_event_pointer_deliver(dev,&r));
    assert(model.n==3 && model.events[2].kind==0 && !model.events[2].buttons);
    assert(yoga_event_pointer_deliver(dev,&r) && model.n==3);
    for(unsigned i=0;i<4;++i) {
        r.bytes[i]=0x80;
        assert(!yoga_event_pointer_deliver(dev,&r) && model.n==3);
        r.bytes[i]=0;
    }
    r={{4,0,0,0}};
    assert(yoga_event_pointer_deliver(dev,&r) && model.n==4);
    yoga_event_pointer_stop(dev);
    assert(!model.attach && model.stops==1 && model.n==5 && model.events[4].kind==0 &&
           !model.events[4].buttons && !model.events[4].x && !model.events[4].y);
    model=Model{};
    s.precision.report_id=1;
    s.precision.report_bytes=20;
    s.precision.input_mode.report_id=4;
    auto *pad=yoga_event_pointer_start(&owner,&s);
    assert(model.scrollResolution==(400u<<16));
    s.precision={};
    yoga_precision_event motion={32768,-32768,0,0};
    assert(pad && !model.modifiers && yoga_event_gesture(pad,&motion) && !model.n);
    assert(yoga_event_gesture(pad,&motion) && model.n==1);
    assert(model.events[0].x==1 && model.events[0].y==-1);
    motion={0,0,2,0};
    assert(yoga_event_gesture(pad,&motion) && model.events[1].buttons==2);
    motion={0,0,0,0};
    assert(yoga_event_gesture(pad,&motion) && model.events[2].buttons==0);
    motion={12345,-56789,0,HID_PTP_SCROLL_PHASE_BEGAN};
    assert(yoga_event_gesture(pad,&motion) && model.n==4 && model.events[3].kind==2);
    assert(model.events[3].x==12345 && model.events[3].y==-56789);
    motion.phase=3;
    assert(!yoga_event_gesture(pad,&motion) && model.n==4);
    yoga_event_pointer_stop(pad);
    assert(model.n==5 && model.events[4].buttons==HID_PTP_SCROLL_PHASE_ENDED);
    model=Model{};
    model.suppress=true;
    auto *suppressed=yoga_event_pointer_start(&owner,&s);
    assert(suppressed && !model.reg);
    yoga_event_pointer_stop(suppressed);
    assert(model.stops==1 && !model.attach && !model.n);
    model=Model{};
    assert(!yoga_event_keyboard_start(&owner,&s));
    s.target=YOGA_SNAP_KEYBOARD;
    s.route.pointer_ready=false;
    s.route.keyboard_ready=true;
    auto *keyboard=yoga_event_keyboard_start(&owner,&s);
    assert(keyboard && model.reg==1 && !model.n);
    assert(!yoga_event_gesture(keyboard,&motion));
    assert(!yoga_event_pointer_deliver(keyboard,&r));
    s.online=true;
    auto &keys=s.route.keys;
    for(unsigned i=0;i<4;++i) {
        keys.keys[0]=0x2b;
        assert(yoga_event_keyboard_deliver(keyboard,&s));
        assert(yoga_event_keyboard_deliver(keyboard,&s));
        keys.keys[0]=0;
        assert(yoga_event_keyboard_deliver(keyboard,&s));
        assert(model.n==2*(i+1) && model.events[2*i].x==0x2b &&
               model.events[2*i].y && !model.events[2*i+1].y);
    }
    assert(yoga_key_edges()==((4ull<<32)|4));
    model.n=0;
    keys.modifiers=1u<<5; // Right Shift, higher usage than Left Ctrl.
    keys.keys[0]=4;
    keys.keys[1]=4;
    assert(yoga_event_keyboard_deliver(keyboard,&s) && model.n==2);
    assert(model.events[0].x==0xe5 && model.events[0].y && model.events[1].x==4);
    keys.keys[0]=0;
    assert(yoga_event_keyboard_deliver(keyboard,&s) && model.n==2);
    keys.keys[1]=1;
    assert(!yoga_event_keyboard_deliver(keyboard,&s) && model.n==2);
    keys.keys[1]=5;
    keys.modifiers=1u;
    assert(yoga_event_keyboard_deliver(keyboard,&s) && model.n==6);
    assert(model.events[2].x==0xe5 && !model.events[2].y);
    assert(model.events[3].x==4 && !model.events[3].y);
    assert(model.events[4].x==0xe0 && model.events[4].y);
    assert(model.events[5].x==5 && model.events[5].y);
    assert(yoga_event_keyboard_deliver(keyboard,&s) && model.n==6);
    yoga_event_keyboard_stop(keyboard);
    assert(yoga_key_edges()==((8ull<<32)|8));
    assert(model.n==8 && model.events[6].x==0xe0 && !model.events[6].y &&
           model.events[7].x==5 && !model.events[7].y && !model.attach);
    testLeds(owner,s);
    std::puts("PASS QTEC Caps Lock reentrant LED feedback, usage validation, coalescing, concurrent producers and stop");
    std::puts("PASS physical keyboard transitions, role separation and stop");
    std::puts("PASS single base registration (immediate, pending, suppressed), lease loss during start, move/click, scroll-only, rejected frames, release before stop (host model)");
}
