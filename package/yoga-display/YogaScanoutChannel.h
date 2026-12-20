// SPDX-License-Identifier: MIT
#pragma once
#include "YogaScanoutRing.h"
#include "YogaProducerEpoch.h"

namespace yoga::dpu::hamoa {class Provider;}
namespace yoga::scanout {
// One bound internal panel. All operations run on its display work loop.
// Refuse racing platform detach or re-entry instead of spinning under PM.
// A real owner must drain and successfully detach before dropping its
// references. A lost latch requires recovery by the platform owner.
enum Metric : unsigned { Installed, Queued, Confirmed, Restored, Refused, Count };
// One producer (the internal display work loop). Counters advance together
// only for the original request after an observed latch. A log snapshot may
// skip a racing producer, but must never block it or combine two frames.
struct LatchTiming {
    enum { Xr, Bgra, Blank, PrepareUs, LatchUs, Over16667Us, Width };
    uint64_t version;
    uint64_t value[Width];

    void record(Input format, uint64_t start, uint64_t submit, uint64_t visible) {
        if(start>submit || submit>visible) return;
        const unsigned index=format==Input::Xr10?Xr:format==Input::Bgra?Bgra:Blank;
        __atomic_fetch_add(&version,1ull,__ATOMIC_SEQ_CST);
        __atomic_fetch_add(&value[index],1ull,__ATOMIC_RELAXED);
        __atomic_fetch_add(&value[PrepareUs],submit-start,__ATOMIC_RELAXED);
        __atomic_fetch_add(&value[LatchUs],visible-submit,__ATOMIC_RELAXED);
        if(visible-start>16667) __atomic_fetch_add(&value[Over16667Us],1ull,__ATOMIC_RELAXED);
        __atomic_fetch_add(&version,1ull,__ATOMIC_RELEASE);
    }

    bool snapshot(uint64_t (&out)[Width]) const {
        for(unsigned attempt=0;attempt<2;++attempt) {
            const auto before=__atomic_load_n(&version,__ATOMIC_ACQUIRE);
            if(before&1u) continue;
            for(unsigned i=0;i<Width;++i)
                out[i]=__atomic_load_n(&value[i],__ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if(before==__atomic_load_n(&version,__ATOMIC_RELAXED)) return true;
        }
        return false;
    }
};
#if defined(KERNEL) || defined(YOGA_DISPLAY_LINK)
extern uint32_t counters[Count];
extern LatchTiming timing;
#else
inline uint32_t counters[Count];
inline LatchTiming timing{};
#endif
inline void note(Metric m) { __atomic_fetch_add(&counters[m],1u,__ATOMIC_RELAXED); }
inline uint32_t read(Metric m) { return __atomic_load_n(&counters[m],__ATOMIC_RELAXED); }

template<class Controller> class Channel {
#if defined(KERNEL) || defined(YOGA_DISPLAY_LINK)
    static Ring<Controller> ring;
    static uint32_t busy;
    static uint64_t serial, registered;
    static bool awaiting;
#else
    static inline Ring<Controller> ring{};
    static inline uint32_t busy=0;
    static inline uint64_t serial=0, registered=0;
    static inline bool awaiting=false;
#endif
    struct Guard {
        const bool held=!__atomic_exchange_n(&busy,1u,__ATOMIC_ACQUIRE);
        ~Guard(){ if(held) __atomic_store_n(&busy,0u,__ATOMIC_RELEASE); }
    };
public:
    // Distinct even for different owners which reuse the same platform epoch.
    static uint64_t ticket() { return __atomic_load_n(&registered,__ATOMIC_ACQUIRE); }
    static bool attached() { return ticket()!=0; }
    static bool attach(Controller &device,const Backing &backing) {
        Guard lock;
        if(!lock.held || serial==UINT64_MAX || !ring.install(device,backing)) return false;
        awaiting=false;
        __atomic_store_n(&registered,++serial,__ATOMIC_RELEASE);
        note(Installed);
        return true;
    }
    static bool detach(Controller &device) {
        Guard lock;
        if(!lock.held || !ring.remove(device)) return false;
        __atomic_store_n(&registered,0u,__ATOMIC_RELEASE);
        return true;
    }
    static bool detachStopped(Controller &device,uint64_t epoch) {
        Guard lock;
        if(!lock.held || !ring.owns(device) || !device.detach(epoch) ||
           !ring.remove(device)) return false;
        __atomic_store_n(&registered,0u,__ATOMIC_RELEASE);
        return true;
    }
    static Step restore(uint64_t expected=0) {
        Guard lock;
        if(!lock.held || (expected && ticket()!=expected)) return Step::Blocked;
        awaiting=false;
        const bool before=ring.isFirmware();
        const auto state=ring.restore();
        if(!before && state==Step::Firmware) note(Restored);
        if(state==Step::Blocked) note(Refused);
        return state;
    }
    static Step poll(uint64_t expected=0) {
        Guard lock;
        if(!lock.held || (expected && (ticket()!=expected || !awaiting))) return Step::Blocked;
        const auto state=ring.poll();
        if(state==Step::Visible && awaiting) note(Confirmed);
        if(state!=Step::Submitted) awaiting=false;
        if(state==Step::Blocked) note(Refused);
        return state;
    }
    template<class Current>
    static Step queue(uint64_t console,const uint32_t *src,uint64_t bytes,
                      xr10::Dispatch dispatch,Current current,uint64_t expected=0,
                      Input input=Input::Xr10,bool *recapture=nullptr) {
        if(recapture) *recapture=false;
        Guard lock;
        if(!lock.held || (expected && ticket()!=expected)) return Step::Blocked;
        const auto state=ring.queue(console,src,bytes,dispatch,current,input,recapture);
        if(state==Step::Submitted) { awaiting=true; note(Queued); }
        if(state==Step::Blocked) note(Refused);
        return state;
    }
};
#if defined(KERNEL) || defined(YOGA_DISPLAY_LINK)
// Explicit specialization declarations only. Clang -fapple-kext makes
// inline variables TU-local, so a separate presenter would see no ticket.
template<> Ring<dpu::hamoa::Provider> Channel<dpu::hamoa::Provider>::ring;
template<> uint32_t Channel<dpu::hamoa::Provider>::busy;
template<> uint64_t Channel<dpu::hamoa::Provider>::serial;
template<> uint64_t Channel<dpu::hamoa::Provider>::registered;
template<> bool Channel<dpu::hamoa::Provider>::awaiting;
#endif
} // namespace yoga::scanout
