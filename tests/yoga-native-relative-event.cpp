/* SPDX-License-Identifier: MIT */
#include "yoga-relative-event-iokit-model.h"
#include "YogaPointerWorker.h"
#include "YogaNativeEventPointer.h"
#include <cstdio>
#include <cstring>

Model model;
bool owns(void *p) {return p && *static_cast<bool *>(p);}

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
    model.suppress=true;
    auto *suppressed=yoga_event_pointer_start(&owner,&s);
    assert(suppressed && !model.reg);
    yoga_event_pointer_stop(suppressed);
    assert(model.stops==1 && !model.attach && !model.n);
    model=Model{};
    std::puts("PASS single base registration (immediate, pending, suppressed), lease loss during start, move/click, scroll-only, rejected frames, release before stop (host model)");
}
