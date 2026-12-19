// SPDX-License-Identifier: MIT
// Exercise the exact private BGRA fallback with the pinned UniXNU CPU writer.
#include "NativeLegacyRequest.h"
#include "../package/yoga-display/YogaScanoutRing.h"
#include "../package/yoga-display/YogaProducerEpoch.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

namespace {
using namespace yoga::xr10;
using yoga::producer::Guard;
using yoga::producer::Snapshot;
using IOReturn=int;
using vm_size_t=uint64_t;
enum { kIOReturnSuccess, kIOReturnNotReady, kIOReturnNoMemory, kIOReturnBadArgument };
struct PanelQueue {static inline unsigned active=10; static unsigned ticket(){return active;}};
alignas(16384) uint32_t in[pixels], scratch[pixels], out[pixels];
struct Mapping {
    uint64_t getLength()const{return planeBytes;}
    uintptr_t getVirtualAddress()const{return uintptr_t(out);}
};
struct Display {
    unsigned query=0, fail=0, retries=0, finishes=0, release=0, reports=0;
    bool failAlloc=false, mutate=false, cancel=false;
    IOReturn last=-1;
    Snapshot stamp{5,5,4,2,0x100000001ull};
    Mapping mapping, *bootMapping=&mapping;
    bool primary=true,logicalPM=true,directOn=false,yogaPaused=false,yogaStopping=false;
    bool shadowValid=false,transferred=false;
    void *shadow=nullptr;
    uint64_t shadowBytes=0;
    const int *request=&last;
    struct {uint64_t v_rowBytes=pitch;} video;
    static constexpr auto width=yoga::xr10::width, height=yoga::xr10::height;
    void *IOMallocAligned(vm_size_t n,unsigned align) {
        assert(n==planeBytes && align==16384);
        return failAlloc?nullptr:scratch;
    }
    void IOFreeAligned(void *,vm_size_t){assert(false);}
    void OSSafeReleaseNULL(uint32_t *&source){assert(source==in);source=nullptr;++release;}
    const int *pendingSwapRequest(){return cancel?nullptr:request;}
    bool isValidated(const int *r){return r==request;}
    unsigned yoga_scanout_generation(){return 1;}
    bool native_legacy_prepare_scanout(){return true;}
    uint64_t yogaXrTicks(){return 4;}
    uint64_t mach_absolute_time(){return 5;}
    void native_legacy_copy_timing_observed(uint64_t t,uint64_t bytes){assert(!t && bytes==planeBytes);}
    void countFormat(unsigned format){assert(format==8);}
    void obsPath(unsigned path){assert(path==4);}
    void native_legacy_transfer_observed(int result,const int *r,uint64_t bytes){
        assert(r==request && bytes==(result?0:planeBytes));last=result;++reports;
    }
    void finishTransfer(const int *r,bool force,uint64_t when){
        assert(transferred && r==request && !force && when==5);
        ++finishes;transferred=false;
    }
    void transfer(){
        auto *source=in;
        constexpr uint64_t length=planeBytes,sourceStride=pitch,mappedBytes=planeBytes,skip=0;
        const auto frameTicket=PanelQueue::ticket();
        constexpr unsigned generation=1;
        const auto baseVA=uintptr_t(in);
        Guard yogaProducer{stamp,this,[](void *ctx,Snapshot &s) {
            auto &d=*static_cast<Display *>(ctx);
            if(++d.query==d.fail) return false;
            s=d.stamp;return true;
        }};
        const auto yogaRetryCapture=[&] {OSSafeReleaseNULL(source);++retries;};
        auto yoga_copy_stripes=+[](uintptr_t p,uint64_t len,void (*fn)(void *,unsigned),void *ctx) {
            assert(p==uintptr_t(in) && len==planeBytes);
            fn(ctx,0);
            auto &d=*active;
            if(d.mutate) {in[0]^=0x33;++d.stamp.generation;}
            if(d.flipRegistration) ++PanelQueue::active;
            for(unsigned i=1;i<stripes;++i) fn(ctx,i);
            return true;
        };
        active=this;
        query=0;
#include "../package/yoga-display/YogaBgraTransfer.inc"
    }
    static inline Display *active;
    bool flipRegistration=false;
};
}

int main(){
    for(unsigned t:{0u,10u}) {
        PanelQueue::active=t;
        in[0]=0x306070; out[0]=0x82775511;
        Display d;
        d.failAlloc=true; d.transfer();
        assert(d.last==kIOReturnNoMemory && !d.finishes && !d.retries && d.release==1);
        d.failAlloc=false; d.mutate=true; d.transfer();
        assert(d.retries==1 && d.release==2 && out[0]==0x82775511 && !d.finishes);
        d.mutate=false; d.fail=2; d.transfer();
        assert(d.retries==2 && d.release==3 && out[0]==0x82775511 && !d.finishes);
        d.fail=0; d.flipRegistration=true; d.transfer();
        assert(d.last==kIOReturnNotReady && d.release==4 && !d.finishes && out[0]==0x82775511);
        d.flipRegistration=false; d.transfer();
        assert(d.finishes==1 && d.release==5 && !d.last && d.reports==3 && !d.shadowValid);
        for(unsigned i=0;i<pixels;++i) assert(out[i]==(in[i]|0xff000000u));
    }
    std::puts("PASS BGRA GOP restore, no ticket, writer race, pressure, busy GPU, ticket change and recovery");
}
