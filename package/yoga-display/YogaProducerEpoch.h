// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

#if defined(YOGA_IOSURFACE_PROVIDER)
extern "C" bool yoga_adreno_capture(const uint64_t *,uint32_t *,uint64_t *);
extern "C" bool yoga_gpu_live_is_active(void);
#endif

namespace yoga::producer {
#if defined(YOGA_IOSURFACE_PROVIDER)
// The runtime publishes this flag with release ordering only after the
// actual GPU service was registered. It selects the two-fence gate. It is
// never evidence that rendering is complete. A waiting head stays gated.
inline bool trackBgra(bool waiting,uint64_t registration) {
    return waiting || (registration && yoga_gpu_live_is_active());
}
#endif
// Captured under the submission lock. visible is the software prefix after
// CPU acquire. The hardware prefix for target.issued was checked separately.
struct Snapshot {
    uint32_t issued, visible, recovery, fault;
    uint64_t generation;
};
enum class Check : uint8_t { Stable, Retry, Reset };
enum class Movement : uint8_t { Writer, GlobalEpoch, UnidentifiedPrefix };

inline bool identified(const Snapshot &t) {
    return (t.generation>>32)!=0 && uint32_t(t.generation)!=0;
}

inline Check verify(const Snapshot &target,const Snapshot &sample,bool known) {
    if(!known) return Check::Retry;
    if(sample.recovery!=target.recovery || sample.fault!=target.fault) return Check::Reset;
    if(int32_t(sample.visible-target.issued)<0 || int32_t(sample.issued-target.issued)<0 ||
       int32_t(sample.issued-sample.visible)<0 || target.generation!=sample.generation)
        return Check::Retry;
    // A nonzero high half is the global alias/overflow epoch. A zero low
    // half means this specific allocation has no matching writer record.
    return identified(target) || sample.issued==target.issued ? Check::Stable : Check::Retry;
}

// Nonblocking. A failed check poisons only this capture. The owner discards
// its private destination and schedules a new producer fence asynchronously.
struct Guard {
    using Read = bool (*)(void *,Snapshot &);
    Snapshot target{};
    void *context=nullptr;
    Read read=nullptr;
    Check result=Check::Stable;
    bool unavailable=false, changed=false;
    Movement movement=Movement::Writer; // meaningful only for a changed snapshot

    bool ok() const {return result==Check::Stable;}
    bool validate() {
        if(!ok()) return false;
        if(!read) return true; // untracked boot-only presenter
        Snapshot sample{};
        const bool known=read(context,sample);
        result=verify(target,sample,known);
        unavailable=!known;
        changed=known && (target.generation!=sample.generation ||
                           (!identified(target) && target.issued!=sample.issued));
        if(changed) {
            // A global alias rollover can invalidate many unrelated targets.
            // Do not count this as a confirmed write to this frame.
            if((target.generation^sample.generation)>>32) movement=Movement::GlobalEpoch;
            else if(target.generation==sample.generation) movement=Movement::UnidentifiedPrefix;
            else movement=Movement::Writer;
        }
        return ok();
    }
};

// Same four-word identity as NativeAdrenoVm::extractWriteTarget. These
// numbers are compared only. They are never mapped, logged or sent to DPU.
// Unidentifiable buffers require an unchanged GLOBAL submission prefix.
struct Surface {
    uint64_t words[4]{};

    template<class Count,class Memory,class Options>
    void identify(Memory *memory,Options noMapper) {
        *this={};
        if(!memory) return;
        const uint64_t bytes=memory->getLength();
        if(!bytes || bytes>(64ull<<20) || (bytes&4095) || memory->prepare()!=0) return;
        const uint64_t offsets[]={0,(bytes/2)&~4095ull,bytes-4096};
        for(unsigned i=0;i<3;++i) {
            Count length=0;
            const uint64_t pa=memory->getPhysicalSegment(Count(offsets[i]),&length,noMapper);
            if(!pa || (pa&4095) || length<4096 || pa>UINT64_MAX-4095) {
                *this={};
                break;
            }
            words[i]=pa;
        }
        if(memory->complete()!=0) *this={};
        if(words[2]) words[3]=bytes;
    }

    bool same(const Surface &other) const {
        for(unsigned i=0;i<4;++i) if(words[i]!=other.words[i]) return false;
        return true;
    }
#if defined(YOGA_IOSURFACE_PROVIDER)
    static bool poll(void *context,Snapshot &out) {
        auto *surface=static_cast<Surface *>(context);
        uint32_t prefix[4]{};
        uint64_t generation=0;
        if(!surface || !yoga_adreno_capture(surface->words[3]?surface->words:nullptr,prefix,&generation))
            return false;
        out={prefix[0],prefix[1],prefix[2],prefix[3],generation};
        return true;
    }
#endif
};
} // namespace yoga::producer
