// SPDX-License-Identifier: MIT
#pragma once
#include "YogaXr10Frame.h"

// The X1E implementation in sqlsec/Snapdragon-Hackintosh b7eb8dd7
// (X1EGopDisplay.cpp, dpuDirectFlip) excludes both current and previous
// buffers. Here the platform already owns the mappings. No page table or
// physical address is recovered from the compositor's memory descriptor.
namespace yoga::scanout {
enum class Step : uint8_t { Firmware, Submitted, Restoring, Visible, Blocked };
enum class Input : uint8_t { Xr10, Bgra, Blank };
// Only a fully described, zero-offset, ordinary BGRA panel image may
// bypass the generic presenter. No assumptions about &BGA or FP16.
inline bool plainBgra(uint32_t format,uint32_t planes,uint64_t base,uint64_t width,
                      uint64_t height,uint64_t stride,uint64_t allocation) {
    return format==0x42475241u && !planes && !base && width==xr10::width &&
        height==xr10::height && stride==xr10::pitch &&
        allocation>=xr10::planeBytes && allocation<=UINT32_MAX;
}
struct Target {
    uint32_t *cpu;
    uint32_t iova;
    uint64_t bytes;
};
struct Backing {
    uint64_t consolePa;  // handoff identity only, not a display IOVA
    Target slots[3];
    void *owner;
    // Acquires the CPU writer only for an idle, private, normal RAM slot.
    // End always drops the writer and synchronizes the full plane for
    // scanout on commit. Lifetime of all mappings spans the registration.
    bool (*begin)(void *,uint64_t epoch,unsigned slot);
    bool (*end)(void *,uint64_t epoch,unsigned slot,bool commit);
};
struct Prepare {
    const uint32_t *in;
    uint32_t *out;
    static_assert(xr10::stripes>0 && xr10::stripes<32);
    uint32_t completed;
    Input input;
    bool pixelsChanged=false;

    static inline uint32_t bgra(uint32_t x) {
        // NativeMetal's X1-85 emitter writes UNORM, NOT extended XR.
        return 0xff000000u | ((x>>2)&255u) | ((x>>4)&0xff00u) | ((x>>6)&0xff0000u);
    }
    static void stripe(void *ctx,unsigned index) {
        if(index>=xr10::stripes) return;
        auto &s=*static_cast<Prepare *>(ctx);
        constexpr unsigned count=xr10::pixels/xr10::stripes;
        if(s.input==Input::Bgra) {
            // The boot pipe consumes opaque BGRA. Preserve the source's
            // three colour bytes without applying a second XR conversion.
            for(unsigned i=count*index;i<count*(index+1);++i) s.out[i]=0xff000000u|s.in[i];
        } else {
            for(unsigned i=count*index;i<count*(index+1);++i) s.out[i]=bgra(s.in[i]);
        }
        __atomic_fetch_or(&s.completed,1u<<index,__ATOMIC_RELEASE);
    }
    bool run(xr10::Dispatch dispatch) {
        if(input==Input::Blank) {
            for(unsigned i=0;i<xr10::pixels;++i) out[i]=0xff000000u;
            return true;
        }
        if(!dispatch || !dispatch(uintptr_t(in),xr10::planeBytes,stripe,this))
            for(unsigned i=0;i<xr10::stripes;++i) stripe(this,i);
        if(__atomic_load_n(&completed,__ATOMIC_ACQUIRE)!=(1u<<xr10::stripes)-1) return false;
        // This check supplements the real producer fence. It cannot replace it.
        const volatile uint32_t *r=in;
        const auto stable=[&](unsigned k) {
            if((input==Input::Bgra ? (0xff000000u|r[k]) : bgra(r[k]))==out[k]) return true;
            pixelsChanged=true;
            return false;
        };
        for(unsigned k=0;k<xr10::leadingPixels;++k) if(!stable(k)) return false;
        for(unsigned i=1;i<xr10::stripes;++i) for(unsigned j=1;j<=7;++j) {
            const unsigned k=(80*i+40)*xr10::width+j*368;
            if(!stable(k)) return false;
        }
        return true;
    }
};

// Called only under the board gate. The controller verifies the grant,
// current routing and both VIGs. A timeout is not a completion.
template<class Controller> class Ring {
    static constexpr int idle=-1, firmware=3;
    Controller *device=nullptr;
    Backing maps{};
    uint64_t epoch=0;
    int previous=idle, active=idle, pending=idle;
    bool unknown=false;
    unsigned cursor=0;
    uint32_t address(int slot) const {
        return slot==firmware ? device->bootIova() : maps.slots[slot].iova;
    }
    Step lost() { unknown=true; return Step::Blocked; }
public:
    bool owns(Controller &c) const { return device==&c; }
    bool online() const { return device!=nullptr; }
    bool isFirmware() const { return !unknown && pending==idle && active==idle; }
    bool install(Controller &controller,const Backing &b) {
        using namespace xr10;
        if(online() || !controller.epoch() || !b.owner || !b.begin || !b.end ||
           !b.consolePa || b.consolePa%4096 || !controller.bootIova() ||
           controller.bootIova()%4096 || uint64_t(controller.bootIova())+planeBytes>(1ull<<32))
            return false;
        for(unsigned i=0;i<3;++i) {
            auto &a=b.slots[i];
            if(!Frame::region(uintptr_t(a.cpu),a.bytes,planeBytes,4096) ||
               !a.iova || a.iova%4096 || a.iova!=controller.slotIova(i) ||
               uint64_t(a.iova)+planeBytes>(1ull<<32) ||
               !Frame::distinct(a.iova,planeBytes,controller.bootIova(),planeBytes))
                return false;
            for(unsigned j=0;j<i;++j) {
                auto &p=b.slots[j];
                if(!Frame::distinct(uintptr_t(a.cpu),planeBytes,uintptr_t(p.cpu),planeBytes) ||
                   !Frame::distinct(a.iova,planeBytes,p.iova,planeBytes)) return false;
            }
        }
        epoch=controller.epoch();
        maps=b;
        device=&controller;
        return true;
    }
    bool remove(Controller &controller) {
        // Provider::detach only zeros the epoch after a successful
        // registration teardown and (if needed) a proved fetch stop.
        if(device!=&controller || (!isFirmware() && device->epoch())) return false;
        *this=Ring{};
        return true;
    }
    Step poll() {
        if(!device) return Step::Firmware;
        if(unknown || device->epoch()!=epoch) return lost();
        if(pending==idle) return active==idle ? Step::Firmware : Step::Visible;
        const auto f=device->latch(epoch,address(pending));
        using F=decltype(f);
        if(f==F::Pending) return pending==firmware?Step::Restoring:Step::Submitted;
        if(f!=F::Latched) return lost();
        previous=active;
        active=pending==firmware?idle:pending;
        pending=idle;
        return active==idle ? Step::Firmware : Step::Visible;
    }
    Step restore() {
        const auto status=poll();
        if(status==Step::Submitted) return Step::Restoring; // drain before restore
        if(status!=Step::Visible) return status;
        const auto f=device->restore(epoch);
        using F=decltype(f);
        if(f==F::Latched) {
            previous=active;
            active=idle;
            return Step::Firmware;
        }
        if(f==F::Refused) return Step::Restoring;
        if(f!=F::Pending) return lost();
        pending=firmware;
        return Step::Restoring;
    }
    template<class Current>
    Step queue(uint64_t console,const uint32_t *source,uint64_t bytes,
               xr10::Dispatch dispatch,Current current,Input input=Input::Xr10,bool *recapture=nullptr) {
        using namespace xr10;
        if(recapture) *recapture=false;
        if(!device) return Step::Firmware;
        if(unknown || pending!=idle || console!=maps.consolePa || device->epoch()!=epoch)
            return Step::Blocked;
        if(!current()) return Step::Blocked;
        if(input==Input::Blank) {
            if(source || bytes || dispatch) return Step::Blocked;
        } else {
            if((input!=Input::Xr10 && input!=Input::Bgra) ||
               !Frame::region(uintptr_t(source),bytes,planeBytes,4)) return Step::Blocked;
            for(auto &s:maps.slots)
                if(!Frame::distinct(uintptr_t(source),planeBytes,uintptr_t(s.cpu),planeBytes))
                    return Step::Blocked;
        }
        unsigned slot=cursor;
        while(int(slot)==previous || int(slot)==active) slot=(slot+1)%3;
        if(!maps.begin(maps.owner,epoch,slot)) return restore();
        Prepare job{source,maps.slots[slot].cpu,{},input};
        const bool ready=job.run(dispatch) && current();
        if(!maps.end(maps.owner,epoch,slot,ready)) return Step::Blocked;
        if(!ready) {
            // Report an observed source race only after the private writer
            // has been released. A failed end() is not a writer race.
            if(recapture) *recapture=job.pixelsChanged;
            return Step::Blocked;
        }
        if(!current()) return Step::Blocked;
        const auto f=device->submit(epoch,address(int(slot)),pitch);
        using F=decltype(f);
        if(f==F::Refused) return restore();
        if(f!=F::Pending) return lost();
        pending=int(slot);
        cursor=(slot+1)%3;
        return Step::Submitted;
    }
};
} // namespace yoga::scanout
