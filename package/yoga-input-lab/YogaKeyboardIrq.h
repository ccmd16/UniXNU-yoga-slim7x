/* SPDX-License-Identifier: MIT */
#pragma once
#include "YogaQupBoardConfig.h"
#ifndef YOGA_IRQ_HOST_TEST
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOInterrupts.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#endif

namespace yoga::keylease {
// As in sqlsec/Snapdragon-Hackintosh b7eb8dd7 SnapI2CHID, deliver a
// level assertion to the same work loop as polling. The interrupt owner
// must supply an ALREADY demultiplexed line. The client never attaches a
// raw GIC handler, claims the TLMM summary or configures any other GPIO.
//
// Live handoff, not an ADT property: the QUP owner holds the controller
// open, and an interrupt provider publishes an exclusive IOService object
// there only after its interrupt domain is live. Revoke by masking at the
// provider before withdrawing the object. No service means poll normally.
struct KeyboardIrq {
    enum State : uint16_t { Polling, Active, Rejected, Revoked, Storm, Missed, Stopped };
    static constexpr const char *link = "yoga-keyboard-irq-service";
    static constexpr uint32_t gpio = YOGA_BOARD_KBD_GPIO;
    static constexpr unsigned sourceIndex = 0;
    // GPIO67 is active low on 83ED. Linux hamoa.dtsi + pinctrl-x1e80100.c:
    // TLMM summary SPI 208; PDC input 88 -> SPI 522+(88-47). The third
    // cell is the GIC INTID. Neither path is the QUP0 controller SPI 373.
    static_assert(gpio == 67 && YOGA_BOARD_QUP_SPI == 373);
    static constexpr uint32_t pinSpec[] = {gpio, 8};
    static constexpr uint32_t pdc[] = {88,563,595};
    static constexpr uint32_t tlmm[] = {gpio,208,240};
    static constexpr char compatible[] = "lenovo,yoga-slim7x-kbd-irq";

    State state=Polling;
    uint16_t wakes=0, reports=0, fallbacks=0;
    unsigned empty=0, missed=0;
    uint64_t lastSignal=0;
    IOService *line=nullptr, *controller=nullptr, *client=nullptr;
    IOInterruptEventSource *source=nullptr;
    IOWorkLoop *loop=nullptr;
    bool direct=false, opened=false, added=false;

    uint64_t snapshot() const {
        return uint64_t(state)|(uint64_t(wakes)<<16)|(uint64_t(reports)<<32)|
               (uint64_t(fallbacks)<<48);
    }
    template<class T>
    static bool matches(OSObject *object,const T &value) {
        auto *data=OSDynamicCast(OSData,object);
        return data && data->getLength()==sizeof(value) &&
               !memcmp(data->getBytesNoCopy(),&value,sizeof(value));
    }
    bool identity() const {
        if(!line || !controller || !client || controller==line || client==line ||
           controller->isInactive() || !controller->isOpen(client) || line->isInactive() ||
           controller->getProperty(link)!=line ||
           !matches(line->getProperty("compatible"),compatible) ||
           !matches(line->getProperty("hid-attention-gpio"),gpio) ||
           !matches(line->getProperty("interrupts"),pinSpec)) return false;
        auto *route=line->getProperty("yoga-keyboard-irq-route");
        if(!(direct ? matches(route,pdc) : matches(route,tlmm))) return false;
        // The actual IOKit slot must describe the dedicated pin too. A
        // controller index, GIC tuple or second slot is not a line grant.
        auto *domains=OSDynamicCast(OSArray,line->getProperty("IOInterruptControllers"));
        auto *specs=OSDynamicCast(OSArray,line->getProperty("IOInterruptSpecifiers"));
        return domains && domains->getCount()==1 && OSDynamicCast(OSSymbol,domains->getObject(sourceIndex)) &&
               specs && specs->getCount()==1 && matches(specs->getObject(sourceIndex),pinSpec);
    }
    bool live() const { return opened && identity() && line->isOpen(client); }

    // Work-loop gate only. Do not remove or release the currently executing
    // IOInterruptEventSource: XNU checks autoDisable again after the action.
    void disable(State why) {
        if(state!=Active) return;
        state=why;
        if(why!=Stopped) ++fallbacks;
        source->disable();
    }
    void detach() {
        disable(Stopped);
        if(added) {loop->removeEventSource(source); added=false;}
        if(source) {source->release(); source=nullptr;}
        if(opened) {line->close(client); opened=false;}
        if(line) {line->release(); line=nullptr;}
        controller=client=nullptr;
        loop=nullptr;
    }

    void offer(IOService *qup,IOService *owner,IOWorkLoop *wl,
               IOInterruptEventSource::Action action,uint64_t now) {
        if(state!=Polling || !qup || !owner || !wl || !action ||
           qup->isInactive() || !qup->isOpen(owner)) return;
        auto *object=qup->copyProperty(link);
        if(!object) return;
        state=Rejected;
        line=OSDynamicCast(IOService,object);
        if(!line) {object->release(); return;}
        controller=qup;
        client=owner;
        loop=wl;
        direct=matches(line->getProperty("yoga-keyboard-irq-route"),pdc);
        if(!identity() || line->isOpen(nullptr) || !line->open(client,0,nullptr)) {
            detach(); return;
        }
        opened=true;
        int type=0;
        if(!live() || line->getInterruptType(sourceIndex,&type)!=kIOReturnSuccess ||
           type!=kIOInterruptTypeLevel) {detach(); return;}
        source=IOInterruptEventSource::interruptEventSource(owner,action,line,sourceIndex);
        if(!source || loop->addEventSource(source)!=kIOReturnSuccess) {detach(); return;}
        added=true;
        if(!live()) {detach(); return;}
        lastSignal=now;
        state=Active;
        source->enable();
    }

    bool begin(IOInterruptEventSource *sender) {
        if(state!=Active || sender!=source) return false;
        if(!live()) {disable(Revoked); return false;}
        if(wakes!=UINT16_MAX) ++wakes;
        return true;
    }

    // Counts come from accepted keyboard reports. An IRQ count, pointer
    // packet, LED write or timer expiry cannot itself generate a key event.
    void finish(bool signalled,unsigned frames,uint64_t now) {
        if(state!=Active) return;
        if(!live() || now<lastSignal) {disable(Revoked); return;}
        if(signalled) {
            lastSignal=now;
            missed=0;
            reports=frames>unsigned(UINT16_MAX-reports)?UINT16_MAX:uint16_t(reports+frames);
            if(frames) empty=0;
            else if(++empty>=8) disable(Storm);
        } else if(frames && now-lastSignal>=20000 && ++missed>=3) {
            // Three independent polls found data with no recent wake, as
            // in the X1E watchdog. Leave touchpad cadence unchanged.
            disable(Missed);
        }
    }
};
} // namespace yoga::keylease
