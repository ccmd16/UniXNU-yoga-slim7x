// SPDX-License-Identifier: MIT
#pragma once
#include "YogaQupBoardConfig.h"
#ifndef YOGA_IRQ_HOST_TEST
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOWorkLoop.h>
#endif
#include "YogaGpio67Domain.h"

namespace yoga::keylease {
struct KeyboardIrq {
    enum State : uint16_t { Polling,Active,Rejected,Revoked,Storm,Missed,Stopped,
                            Unrestored=13,PowerPending=15,MaskedWaitHigh=17 };
    State state=Polling;
    uint16_t reports=0,fallbacks=0,armAttempts=0,armSuccess=0,armDrain=0;
    uint8_t exitReason=0;
    bool draining=false,added=false;
    unsigned misses=0;
    uint32_t consumed=0,proofGeneration=0;
    uint64_t lastMiss=0;
    IOInterruptEventSource *source=nullptr;
    IOWorkLoop *loop=nullptr;
    Gpio67Domain domain;

    uint64_t snapshot() const {
        const uint32_t n=domain.core.countIrq(0);
        return uint64_t(draining ? MaskedWaitHigh : state) | (uint64_t(n>65535?65535:n)<<16) |
               (uint64_t(reports)<<32) | (uint64_t(fallbacks)<<48);
    }
    uint64_t tlmmSnapshot() const {
        return domain.core.countIrq(0)|(uint64_t(domain.core.countSpurious())<<32);
    }
    uint64_t armSnapshot() const {
        return uint64_t(domain.core.tripped())|(uint64_t(domain.core.faulted())<<1)|
               (uint64_t(armAttempts)<<16)|
               (uint64_t(armSuccess)<<32)|(uint64_t(armDrain)<<48);
    }
    uint64_t recheckSnapshot() const {
        return domain.core.countSpurious()|(uint64_t(misses&65535)<<32)|(uint64_t(exitReason)<<48);
    }
    bool fastDrain() const {return state==Active && draining;}
    bool pulseStillValid() const {
        return state==Active && domain.authorized() && domain.core.slots[0].active() &&
               proofGeneration==domain.core.countIrq(0);
    }
    void disable(State why) {
        if(state!=Active && !domain.reserved) return;
        state=why;
        draining=false;
        if(why!=Stopped) {exitReason=uint8_t(why);++fallbacks;}
        if(!domain.close()) state=Unrestored;
        if(source) source->disable();
    }
    void detach() {
        disable(Stopped);
        if(added) {loop->removeEventSource(source);added=false;}
        if(source) {source->release();source=nullptr;}
        loop=nullptr;
    }
    void offer(ResourceClaim &claim,IOService *owner,IOWorkLoop *wl,
               IOInterruptEventSource::Action action,uint64_t) {
        if(state!=Polling || !claim.provider || !claim.provider->getProperty(Gpio67Domain::property))
            return;
        state=Rejected;
        if(!owner || owner!=claim.client || !wl || !action || !Gpio67Domain::binding(claim)) return;
        loop=wl;
        source=IOInterruptEventSource::interruptEventSource(owner,action);
        if(!source || loop->addEventSource(source)!=kIOReturnSuccess) {detach();return;}
        added=true;
        source->enable();
        state=Active;
        if(!domain.open(claim,source)) {
            disable(domain.core.tripped()?Storm:Rejected);
            detach();
        }
        // The first gated poll handles any FIFO contents already waiting
        // before finish() enables the low-level child for the first time.
    }
    bool live() {
        if(state!=Active) return false;
        if(domain.authorized()) return true;
        disable(domain.core.tripped()?Storm:Revoked);
        return false;
    }
    bool begin(IOInterruptEventSource *sender) {
        return source==sender && live();
    }
    bool finish(bool fromIrq,unsigned frames,uint64_t now) {
        if(!live()) return false;
        auto &core=domain.core;
        auto &slot=core.slots[0];
        // The timer can drain a queued report before its IRQ action runs.
        // Attribute only frames actually published by the IRQ work item.
        if(fromIrq) reports=frames>65535u-reports ? 65535 : uint16_t(reports+frames);
        const uint32_t n=core.countIrq(0);
        const bool fresh=n!=consumed;
        if(fresh) {misses=0;consumed=n;}
        // A timer may win against a queued IRQ. Only count a routing
        // miss after separated successful reads with the pin still armed.
        if(!fresh && !fromIrq && !draining && frames && slot.active() &&
           now-lastMiss>=20000 && n==core.countIrq(0)) {
            lastMiss=now;
            if(++misses>=3) {disable(Missed);return false;}
        }
        if(slot.active() || slot.busy()) {draining=false;return false;}
        const int low=domain.claim->attentionLevel();
        if(low<0) {disable(Revoked);return false;}
        if(low) {
            draining=true;
            if(armDrain!=65535) ++armDrain;
            return false;
        }
        draining=false;
        if(armAttempts!=65535) ++armAttempts;
        if(!core.armSlot(0)) {disable(core.tripped()?Storm:Revoked);return false;}
        if(armSuccess!=65535) ++armSuccess;
        proofGeneration=n;
        return fromIrq && fresh && !frames && pulseStillValid();
    }
};
} // namespace yoga::keylease
