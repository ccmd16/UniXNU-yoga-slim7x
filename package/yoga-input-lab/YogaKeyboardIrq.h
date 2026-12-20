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
#include "YogaGpio67Domain.h"

namespace yoga::keylease {
// As in sqlsec/Snapdragon-Hackintosh b7eb8dd7 SnapI2CHID, deliver a
// level assertion to the same work loop as polling. A board domain or
// previously registered dedicated interrupt service owns demultiplexing.
//
// Live handoff, not an ADT property: the QUP owner holds the controller
// open, and an interrupt provider publishes an exclusive IOService object
// there only after its interrupt domain is live. Revoke by masking at the
// provider before withdrawing the object. No service means poll normally.
struct KeyboardIrq {
    enum State : uint16_t { Polling, Active, Rejected, Revoked, Storm, Missed, Stopped,
        DomainDenied=Gpio67Domain::Denied, ParentArmFailed=Gpio67Domain::ArmFailed,
        PowerPending=15, MaskedWaitHigh=17, EmptyCooldown=18 };
    static constexpr unsigned maxFastDrains=8, maxEmptyWakes=8;
    static constexpr uint64_t cooldownUs=250000;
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
    uint16_t relatches=0;
    uint16_t armFailure=0, armAttempts=0, armSuccess=0, armDrain=0;
    uint8_t exitReason=0;
    unsigned empty=0, missed=0, drains=0;
    uint64_t lastSignal=0, lastPinCheck=0;
    IOService *line=nullptr, *controller=nullptr, *client=nullptr;
    IOInterruptEventSource *source=nullptr;
    IOWorkLoop *loop=nullptr;
    bool direct=false, opened=false, added=false, draining=false, cooling=false;
    Gpio67Domain domain;

    // Capture the first rejection before close() resets the domain. Count
    // only calls to arm(), excluding admission, cooldown and low-line waits.
    uint64_t armSnapshot() const {
        return uint64_t(armFailure)|(uint64_t(armAttempts)<<16)|
               (uint64_t(armSuccess)<<32)|(uint64_t(armDrain)<<48);
    }
    bool closeDomain() {
        if(!armFailure) armFailure=domain.armFailure();
        return domain.close();
    }
    bool fastDrain() const {return draining && !cooling && drains<maxFastDrains;}
    uint64_t snapshot() const {
        // Both temporary modes still own a masked parent and run the
        // regular shared poll. Neither is a permanent fallback.
        const State mode=cooling?EmptyCooldown:draining && !fastDrain()?MaskedWaitHigh:state;
        return uint64_t(mode)|(uint64_t(wakes)<<16)|(uint64_t(reports)<<32)|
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
    bool live() {
        if(!domain.reserved) return opened && identity() && line->isOpen(client);
        if(domain.authorized()) return true;
        // Do not let close() retry child MMIO after a transient denial.
        domain.stage=Gpio67Domain::Stage::FinishCheck;
        domain.reject(Gpio67Domain::Cause::Lease);
        domain.uncertain=true;
        return false;
    }

    // Work-loop gate only. Do not remove or release the currently executing
    // IOInterruptEventSource: XNU checks autoDisable again after the action.
    void disable(State why) {
        if(state!=Active) return;
        state=why;
        exitReason=uint8_t(why);
        draining=cooling=false;
        if(why!=Stopped) ++fallbacks;
        if(!closeDomain()) state=State(Gpio67Domain::Unrestored);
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

    void offer(ResourceClaim &claim,IOService *owner,IOWorkLoop *wl,
               IOInterruptEventSource::Action action,uint64_t now) {
        auto *qup=claim.provider;
        if(state!=Polling || !qup || !owner || !wl || !action ||
           qup->isInactive() || !qup->isOpen(owner)) return;
        if(qup->getProperty(Gpio67Domain::property)) {
            state=DomainDenied;
            if(qup->getProperty(link) || !Gpio67Domain::matches(claim)) return;
            // Poll the existing FIFO before first admission. We may start
            // with an actual key waiting. Do not clear any historical PDC
            // or TLMM latch and never retry a failed MMIO transaction.
            const int low=claim.attentionLevel();
            if(low<0) return;
            if(low) {state=Polling;return;}
            loop=wl;
            source=IOInterruptEventSource::interruptEventSource(owner,action);
            if(!source || loop->addEventSource(source)!=kIOReturnSuccess) {detach();return;}
            added=true;
            source->enable();
            const auto result=domain.open(claim,source);
            if(result!=Gpio67Domain::Ok) {
                exitReason=uint8_t(result);
                state=State(closeDomain()?result:Gpio67Domain::Unrestored);
                source->disable();
                detach();
                return;
            }
            lastSignal=lastPinCheck=now;
            state=Active;
            return;
        }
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
        if(state!=Active || sender!=source || draining) return false;
        if(domain.reserved) {
            // begin() checks both owners before each access, and marks
            // failures uncertain before disable() can enter restoration.
            const auto result=domain.begin();
            if(result!=Gpio67Domain::Ok) {disable(State(result));return false;}
        } else if(!live()) {disable(Revoked); return false;}
        if(wakes!=UINT16_MAX) ++wakes;
        return true;
    }

    // Recheck the exact domain only when an outstanding latch credit
    // would issue a GET or accept its answer, not on every timer tick.
    bool pulseStillValid() {
        if(state!=Active || draining || !domain.reserved) return false;
        bool pending=false;
        if(!domain.checkArmed(&pending)) {disable(Revoked);return false;}
        return !pending;
    }

    // Counts come from accepted keyboard reports. An IRQ count, pointer
    // packet, LED write or timer expiry cannot itself generate a key event.
    // True is a one-shot opportunity for a state query, never a report.
    bool finish(bool signalled,unsigned frames,uint64_t now) {
        if(state!=Active) return false;
        if(!live() || now<lastSignal) {disable(Revoked); return false;}
        // Detect a silent remux or PDC handoff without waiting for another
        // key. Each write and delivered IRQ still verifies it independently.
        if(domain.reserved && !signalled && !fastDrain() && (frames || now-lastPinCheck>=16000)) {
            bool pending=false;
            if(!domain.checkArmed(&pending)) {disable(Revoked);return false;}
            if(frames && pending) domain.consumedLatch=true;
            lastPinCheck=now;
        }
        if(signalled || draining) {
            const bool fast=fastDrain();
            if(signalled) {lastSignal=now;drains=0;}
            else if(fast) ++drains;
            missed=0;
            if(signalled || fast)
                reports=frames>unsigned(UINT16_MAX-reports)?UINT16_MAX:uint16_t(reports+frames);
            if(frames) empty=0;
            else if(signalled && ++empty>=maxEmptyWakes) {
                // Only the board domain guarantees the parent stays
                // masked across this action. Generic level providers can
                // auto-enable on return, so keep their hard storm stop.
                if(!domain.reserved) {disable(Storm);return false;}
                draining=cooling=true;
            }
            if(domain.reserved) {
                // Do not disable a working domain for timer retries. A
                // storm gets at most one new trial per quiet interval
                // until a real keyboard frame resets the wake budget.
                if(cooling) {
                    if(now-lastSignal<cooldownUs) return false;
                    cooling=false;
                    drains=maxFastDrains;
                    if(empty>=maxEmptyWakes) empty=maxEmptyWakes-1;
                }
                // SnapI2CHIDBus::step leaves the level masked until FIFO
                // attention has dropped. Let the shared owner run another
                // bounded pass instead of immediately taking the same IRQ.
                const int low=domain.claim->attentionLevel();
                if(low<0) {
                    domain.stage=Gpio67Domain::Stage::FinishCheck;
                    domain.reject(Gpio67Domain::Cause::Attention);
                    domain.uncertain=true;
                    disable(Revoked);
                    return false;
                }
                draining=low!=0;
                if(draining) return false;
                bool verified=false;
                const auto result=domain.arm(verified,&relatches);
                if(armAttempts!=UINT16_MAX) ++armAttempts;
                if(result==Gpio67Domain::Drain) {
                    if(armDrain!=UINT16_MAX) ++armDrain;
                    draining=true;
                    return false;
                }
                if(result!=Gpio67Domain::Ok) {disable(State(result));return false;}
                if(armSuccess!=UINT16_MAX) ++armSuccess;
                lastPinCheck=now;
                return signalled && !frames && verified;
            }
        } else if(frames) {
            // The timer may drain a real packet just before the queued
            // level callback. Do not mistake that wake pair for a storm.
            empty=0;
            if(now-lastSignal>=20000 && ++missed>=3) disable(Missed);
        }
        return false;
    }
};
} // namespace yoga::keylease
