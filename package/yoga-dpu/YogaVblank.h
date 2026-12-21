// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace yoga::dpu::hamoa {
// MDSS SPI 83 is a summary. Only MDP INTF5 VSYNC belongs to this owner.
// A wake is a hint. VigScanout::poll still checks the real frame and both pipes.
struct Vblank {
    enum : uint32_t { Idle, Trial, Live, Foreign, NoSource, NoRoute, Access, Storm, Stopped };
    static constexpr uint32_t bit=1u<<23, enable=0x10, status=0x14, clear=0x18, spi=115;
    uint32_t stats[8]{}, readers{}, online{}, gapUs{}, strikes{};
    uint64_t edge{};
    void state(uint32_t v) { __atomic_store_n(&stats[0],v,__ATOMIC_RELEASE); }
    uint32_t state() const {return __atomic_load_n(&stats[0],__ATOMIC_ACQUIRE);}
    void add(unsigned i) {__atomic_add_fetch(&stats[i],1u,__ATOMIC_RELAXED);}
    void sample(uint32_t *out) const {
        for(unsigned i=0;i<8;i++) out[i]=__atomic_load_n(&stats[i],__ATOMIC_ACQUIRE);
    }
    bool begin(uint32_t summary,uint32_t milliHz) {
        if((summary&~1u) || milliHz<45000 || milliHz>125000) {state(Foreign);return false;}
        gapUs=1000000000u/milliHz;
        strikes=0;
        __atomic_store_n(&edge,0ull,__ATOMIC_RELEASE);
        state(Trial);
        return true;
    }
    bool enter() {
        __atomic_add_fetch(&readers,1u,__ATOMIC_SEQ_CST);
        return __atomic_load_n(&online,__ATOMIC_SEQ_CST);
    }
    void leave() {__atomic_sub_fetch(&readers,1u,__ATOMIC_SEQ_CST);}
    bool close() {
        __atomic_store_n(&online,0u,__ATOMIC_SEQ_CST);
        return !__atomic_load_n(&readers,__ATOMIC_SEQ_CST);
    }
    // Sole writer is the non-reentrant level interrupt, targeted at CPU0.
    template<class Bus> void handle(Bus &b,uint64_t now) {
        uint32_t flags=0;
        if(!b.read(status,flags)) {state(Access);b.mask();return;}
        if(!(flags&bit)) {
            add(2);
            if(++strikes>=4) {state(Storm);b.mask();}
            return;
        }
        if(!b.write(clear,bit)) {state(Access);b.mask();return;}
        const auto previous=__atomic_exchange_n(&edge,now,__ATOMIC_ACQ_REL);
        add(1);
        if(previous) {
            const auto elapsed=b.micros(now-previous);
            if(elapsed<gapUs/3) {
                if(++strikes>=4) {state(Storm);b.mask();}
                return;
            }
            if(elapsed>gapUs+gapUs/2) add(4);
            if(elapsed>__atomic_load_n(&stats[5],__ATOMIC_RELAXED))
                __atomic_store_n(&stats[5],elapsed>UINT32_MAX?UINT32_MAX:uint32_t(elapsed),__ATOMIC_RELAXED);
            if(elapsed>=gapUs*3/4 && elapsed<=gapUs*5/4) state(Live);
        }
        strikes=0;
        if(state()==Live) b.signal();
    }
    template<class Bus> uint32_t delay(const Bus &b,uint64_t now) const {
        const auto last=__atomic_load_n(&edge,__ATOMIC_ACQUIRE);
        if(state()!=Live || !last || now<last || b.micros(now-last)>gapUs*2) return 500;
        return gapUs+gapUs/2;
    }
};
}
