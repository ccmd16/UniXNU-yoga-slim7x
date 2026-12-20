// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Snapintosh contributors
// Adapted from sqlsec/Snapdragon-Hackintosh f3b09b6423285ada8f43e8861f366564e156e82c
// tools/stage1-kc/native-input/{X1ETlmmHidIrq.h,SnapI2CHID/bus.cpp}.
// See LICENSE.snapintosh-input. One parent ISR, revocable per-pin mappings.
#pragma once

namespace x1e {
template<class Access> struct TlmmIrqCore {
    static constexpr unsigned Capacity=4;
    static constexpr uint32_t Config=8, Status=12, Enable=1, AppsLevelLow=(3u<<5)|(1u<<4);
    static constexpr bool validPin(unsigned n) {
        return n<238 && !(34<=n && n<=35) && !(44<=n && n<=47) && n!=65;
    }
    struct Slot {
        unsigned pin;
        uintptr_t page;
        void (*wake)(void *);
        void *context;
        uint32_t original, masked, armed, irqs;
        bool read(uint32_t offset,uint32_t &value) const {
            return Access::read(page+offset,value);
        }
        bool write(uint32_t offset,uint32_t value) const {
            return Access::write(page+offset,value);
        }
        bool active() const {return __atomic_load_n(&armed,__ATOMIC_ACQUIRE)==1;}
        bool busy() const {return __atomic_load_n(&armed,__ATOMIC_ACQUIRE)==2;}
        bool maskAck() const {return write(Config,masked) && write(Status,0);}
    } slots[Capacity]{};
    uint32_t count=0, faults=0, storm=0, spurious=0;
    // Parent dispatch is non-reentrant. These fields are ISR-private.
    uint32_t consecutive=0, inWindow=0;
    uint64_t epoch=0;
    bool tripped() const {return __atomic_load_n(&storm,__ATOMIC_ACQUIRE)!=0;}
    bool faulted() const {return __atomic_load_n(&faults,__ATOMIC_ACQUIRE)!=0;}
    void fault() {__atomic_store_n(&faults,1u,__ATOMIC_RELEASE);}
    uint32_t countSpurious() const {return __atomic_load_n(&spurious,__ATOMIC_RELAXED);}
    uint32_t countIrq(unsigned i) const {
        return i<count ? __atomic_load_n(&slots[i].irqs,__ATOMIC_RELAXED) : 0;
    }
    // Register and restore ONLY with the parent callback quiesced. Each page
    // is checked against the exact pin PA by the board-specific mapper.
    int registerSlot(unsigned pin,uintptr_t page,void (*wake)(void *),void *ctx) {
        if(!validPin(pin) || !page || (page&4095) || !wake || !ctx || count>=Capacity) return -1;
        for(unsigned i=0;i<count;++i)
            if(slots[i].pin==pin || slots[i].page==page) return -1;
        auto &s=slots[count];
        s={pin,page,wake,ctx,0,0,0,0};
        // Firmware may leave INTR_ENABLE set. Save the entire word, then
        // mask and acknowledge this pin before the parent starts dispatch.
        if(!s.read(Config,s.original)) return -1;
        s.masked=(s.original&~0xffu)|AppsLevelLow;
        const unsigned index=count++;
        uint32_t check=0;
        if(!s.maskAck() || !s.read(Config,check) || check!=s.masked) {
            fault(); // retain this slot for restore after a partial store
            return -1;
        }
        return int(index);
    }
    bool armSlot(unsigned i) {
        if(i>=count || tripped() || faulted()) return false;
        auto &s=slots[i];
        if(s.active()) return true;
        uint32_t cfg=0;
        if(!s.read(Config,cfg) || cfg!=s.masked || !s.write(Status,0)) return false;
        // Publish before enabling since delivery can be synchronous. An
        // unrelated summary may observe a low between publish and write.
        // Close this race without losing the already signalled wake.
        __atomic_store_n(&s.armed,1u,__ATOMIC_RELEASE);
        if(!s.write(Config,s.masked|Enable) ||
           (s.active() && (!s.read(Config,cfg) || (s.active() && cfg!=(s.masked|Enable)))) ||
           (!s.active() && !s.maskAck())) {
            fault();
            return false;
        }
        return !tripped() && !faulted();
    }
    bool restore() {
        bool ok=true;
        for(unsigned i=0;i<count;++i) {
            auto &s=slots[i];
            uint32_t cfg=0;
            if(!s.read(Config,cfg) || ((cfg&~Enable)!=s.masked && cfg!=s.original)) {
                ok=false; // ownership changed; do not overwrite another config
            } else if(cfg!=s.original || s.active()) {
                if(!s.maskAck() || !s.write(Config,s.original) ||
                   !s.read(Config,cfg) || cfg!=s.original) ok=false;
            }
            __atomic_store_n(&s.armed,0u,__ATOMIC_RELEASE);
        }
        return ok;
    }
    bool dispatch(uint64_t nowUs) {
        if(tripped()) return true;
        bool handled=false;
        for(unsigned i=0;i<count;++i) {
            auto &s=slots[i];
            if(!s.active()) continue;
            uint32_t status=0;
            const bool readOk=s.read(Status,status) && status!=UINT32_MAX;
            if(readOk && !(status&1u)) continue;
            if(__atomic_exchange_n(&s.armed,2u,__ATOMIC_ACQ_REL)!=1) continue;
            const bool ack=s.maskAck();
            if(!readOk || !ack) fault();
            else {
                __atomic_add_fetch(&s.irqs,1u,__ATOMIC_RELAXED);
                handled=true;
            }
            __atomic_store_n(&s.armed,0u,__ATOMIC_RELEASE);
            s.wake(s.context);
        }
        if(handled) {consecutive=0;return false;}
        __atomic_add_fetch(&spurious,1u,__ATOMIC_RELAXED);
        if(!inWindow || nowUs-epoch>=100000u) {epoch=nowUs;inWindow=0;}
        ++inWindow;
        if(++consecutive<256 && inWindow<2000) return false;
        __atomic_store_n(&storm,1u,__ATOMIC_RELEASE);
        return true; // only ArmCpu can disable the distributor on a storm
    }
};
} // namespace x1e
