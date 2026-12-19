// SPDX-License-Identifier: MIT
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <cstdio>
struct IOLock {
    std::mutex m;
    std::condition_variable cv;
};
using wait_result_t=int;
using thread_t=int;
constexpr int THREAD_UNINT=0,KERN_SUCCESS=0;
static IOLock lock;
static IOLock *IOLockAlloc() {return &lock;}
static void IOLockLock(IOLock *l) {l->m.lock();}
static void IOLockUnlock(IOLock *l) {l->m.unlock();}
static void IOLockSleep(IOLock *l,void *,int) {
    std::unique_lock<std::mutex> hold(l->m,std::adopt_lock);
    l->cv.wait(hold);
    (void)hold.release();
}
static void IOLockWakeup(IOLock *l,void *,bool) {l->cv.notify_all();}
static int kernel_thread_start(void (*)(void *,int),void *,int *) {return 1;}
static void thread_deallocate(int) {}
#include "YogaFlushPool.h"
#include "../yoga-display/YogaXr10Frame.h"
#include <vector>
using Pool=yoga::FlushPool;
static Pool pool{};
static std::atomic<unsigned> hits[23]{};
static bool done;
static void op(uintptr_t a,unsigned size) {
    assert(a>=4096 && a<4096+Pool::bytes && (a-4096)%Pool::stripe==0 && size==Pool::stripe);
    assert(!pool.run(4096,Pool::bytes,op));
    ++hits[(a-4096)/size];
    std::this_thread::yield();
}
static unsigned dispatched;
static bool dispatch(uintptr_t base,uint64_t bytes,Pool::Task task,void *ctx) {
    if(!pool.run(base,bytes,nullptr,task,ctx)) return false;
    ++dispatched;
    return true;
}
static void dense() {
    constexpr auto n=Pool::bytes/4, stride=2944u*4;
    alignas(4096) static uint32_t src[n];
    using namespace yoga::xr10;
    std::vector<uint32_t> out(n), ref(n);
    std::vector<uint64_t> mem(workspace/8);
    Frame candidate{src,Pool::bytes,out.data(),Pool::bytes,
                    reinterpret_cast<uint32_t *>(mem.data()),workspace};
    for(unsigned i=0;i<n;++i) src[i]=i*2654435761u;
    auto current=[] {return true;};
    uint64_t bytes;
    int band;
    for(unsigned frame=0;frame<5;++frame) {
        if(frame==2) for(unsigned i=0;i<n;i+=Pool::stripe/4) src[i]^=0x3fffffffu;
        if(frame==3) for(auto &p:src) p=~p;
        if(frame==4) out[1]=0;
        bool valid=frame!=0 && frame!=4;
        yoga::copyXr10Rows(ref.data(),Pool::bytes,stride,src,Pool::bytes,
                           stride,2944,1840,nullptr,false);
        assert(candidate.present(valid,dispatch,current,bytes,band)==Frame::Result::Presented);
        const uint64_t want=frame==1?0u:frame==2?stripes*block*4:Pool::bytes;
        assert(bytes==want && out==ref && dispatched==frame+1);
    }
    --candidate.dstBytes;
    assert(candidate.present(true,dispatch,current,bytes,band)==Frame::Result::Invalid);
    ++candidate.dstBytes;
    assert(candidate.present(true,nullptr,current,bytes,band)==Frame::Result::Presented);
    assert(bytes==0 && dispatched==5);
}
#ifdef YOGA_COMPARE_130
#include <chrono>
#include <algorithm>
#include <array>
// This header is a git show of the complete #130 scanout header, see docs.
// Isolate the old implementation from the active production namespace.
namespace baseline {
#include "yoga-130.h"
}
static void benchmark() {
    using namespace yoga::xr10;
    alignas(4096) static uint32_t img[pixels],prev[pixels],oldscreen[pixels],screen[pixels];
    alignas(4096) static unsigned char stage[workspace];
    const auto raw=reinterpret_cast<uint32_t *>(stage);
    Frame next{img,planeBytes,screen,planeBytes,raw,workspace};
    bool denseHint=false;
    for (auto rows:{0u,1u,120u,920u,1840u}) {
        std::array<long long,61> times[2]{};
        for(int j=-3;j<61;++j){
            for(unsigned i=0;i<rows*width;++i) img[i]^=0x3fcff3fcu;
            auto current=[] { return true; };
            uint64_t bytes=0;
            int band;
            for(int p=0;p<2;++p) {
                const int id=(p+j+4)&1;
                auto a=std::chrono::steady_clock::now();
                if(id) {
                    assert(next.present(j!=-3,dispatch,current,bytes,band)==Frame::Result::Presented);
                } else {
                    bool fast=(j==-3 || denseHint || baseline::yoga::xr10LooksDense(img,prev));
                    auto fn=fast?baseline::yoga::copyDenseXr10<true>:baseline::yoga::copyDenseXr10<false>;
                    auto size=fn(oldscreen,planeBytes,pitch,img,planeBytes,pitch,width,height,prev,j!=-3,dispatch);
                    assert(size<UINT64_MAX && yoga::xr10SamplesMatch(img,pitch,prev,&band));
                    denseHint=size>pixels;
                }
                auto b=std::chrono::steady_clock::now();
                if(j>=0) times[id][j]=std::chrono::duration_cast<std::chrono::microseconds>(b-a).count();
            }
            if(j%10==0) assert(!__builtin_memcmp(oldscreen,screen,planeBytes));
        }
        for(auto &series:times) std::sort(series.begin(),series.end());
        std::printf("rows=%u 130=%lld/%lld ordered=%lld/%lld us\n",rows,times[0][30],times[0][57],times[1][30],times[1][57]);
    }
}
#endif

int main() {
    pool.start();
    assert(!pool.run(4096,Pool::bytes,op));
    pool.workers=Pool::helpers;
    assert(!pool.run(4097,Pool::bytes,op));
    assert(!pool.run(4096,Pool::bytes+4096,op));
    std::thread workers[Pool::helpers];
    for(auto &t:workers) t=std::thread([] {
        IOLockLock(&lock);
        while(!done) {
            pool.drain();
            if(!done) IOLockSleep(&lock,&pool.next,0);
        }
        IOLockUnlock(&lock);
    });
    for(unsigned n=1;n<=500;++n) {
        assert(pool.run(4096,Pool::bytes,op));
        for(auto &h:hits) assert(h==n);
    }
    dense();
#ifdef YOGA_COMPARE_130
    benchmark();
#endif
    IOLockLock(&lock);
    done=true;
    IOLockWakeup(&lock,&pool.next,false);
    IOLockUnlock(&lock);
    for(auto &t:workers) t.join();
    std::puts("PASS 500 joined XR10 flushes, exact coverage, reentry and fallback");
}
