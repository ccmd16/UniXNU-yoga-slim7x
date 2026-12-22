// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Read a single architectural clock in the bridge, independent of CPU OPP.
// No key codes, coordinates, frame identifiers, event log or cross-loop locks.
// Input -> next WS submit -> next fresh CB latch is a correlation. The next
// submit may contain unrelated work. Count replacement and expiry separately.
namespace yoga::ui {
enum Event : unsigned { Cpu, Gpu, Make, Scroll, Submit, Latch };
struct Response {
    uint64_t key,scroll,waiting,submitted;
    uint32_t counts[12];
    void add(unsigned i) { __atomic_fetch_add(counts+i,1u,__ATOMIC_RELAXED); }
    // Each peak has one writer (the publisher lock or the display gate).
    void peak(unsigned i,uint32_t v) {
        if(v>__atomic_load_n(counts+i,__ATOMIC_RELAXED))
            __atomic_store_n(counts+i,v,__ATOMIC_RELAXED);
    }
    static bool fresh(uint64_t now,uint64_t then,unsigned span) {
        return then && now>=then && now-then<span;
    }
    unsigned event(unsigned kind,uint64_t now) {
        if(!now) return 0;
        if(kind==Make) {
            __atomic_store_n(&key,now,__ATOMIC_RELEASE);
            add(0);
            if(__atomic_exchange_n(&waiting,now,__ATOMIC_ACQ_REL)) add(1);
        } else if(kind==Scroll) {
            __atomic_store_n(&scroll,now,__ATOMIC_RELEASE);
        } else if(kind==Submit || kind==Latch) {
            auto *p=kind==Submit?&waiting:&submitted;
            uint64_t start=__atomic_load_n(p,__ATOMIC_ACQUIRE);
            if(!start || now<start ||
               !__atomic_compare_exchange_n(p,&start,0,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED)) return 0;
            const unsigned idx=kind==Submit?2:6;
            if(now-start>500000) {add(idx+3);return 0;}
            add(idx);
            peak(idx+1,uint32_t(now-start));
            if(now-start>33333) add(idx+2);
            if(kind==Submit && __atomic_exchange_n(&submitted,now,__ATOMIC_ACQ_REL)) add(11);
        } else if(kind==Cpu || kind==Gpu) {
            const auto k=__atomic_load_n(&key,__ATOMIC_ACQUIRE);
            const auto s=__atomic_load_n(&scroll,__ATOMIC_ACQUIRE);
            const unsigned level=fresh(now,k,70000)?3:fresh(now,s,60000)?2:
                (fresh(now,k,155000)||fresh(now,s,110000))?1:0;
            if(level && kind==Gpu) add(10);
            return level;
        }
        return 0;
    }
    void read(uint32_t (&out)[12]) const {
        for(unsigned i=0;i<12;++i) out[i]=__atomic_load_n(counts+i,__ATOMIC_RELAXED);
    }
};
}
extern "C" unsigned yoga_ui_event(unsigned);
