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
#include "YogaXr10Scanout.h"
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
    std::vector<uint32_t> out(n), prior(n), ref(n), prev(n);
    for(unsigned i=0;i<n;++i) src[i]=i*2654435761u;
    for(unsigned frame=0;frame<5;++frame) {
        if(frame==2) for(unsigned i=0;i<n;i+=Pool::stripe/4) src[i]^=0x3fffffffu;
        if(frame==3) for(auto &p:src) p=~p;
        if(frame==1 || frame==2) assert(!yoga::xr10LooksDense(src,prior.data()));
        if(frame==3) assert(yoga::xr10LooksDense(src,prior.data()));
        if(frame==4) out[1]=0;
        bool valid=frame!=0 && frame!=4;
        auto want=yoga::copyXr10RawShadow(ref.data(),Pool::bytes,stride,src,Pool::bytes,
                                           stride,2944,1840,prev.data(),valid);
        auto got=yoga::copyDenseXr10(out.data(),Pool::bytes,stride,src,Pool::bytes,
                                     stride,2944,1840,prior.data(),valid,dispatch);
        assert(want==got && out==ref && prior==prev && dispatched==frame+1);
    }
    assert(yoga::copyDenseXr10(out.data(),Pool::bytes-1,stride,src,Pool::bytes,stride,
                              2944,1840,prior.data(),true,dispatch)==UINT64_MAX);
    assert(yoga::copyDenseXr10(out.data(),Pool::bytes,stride,src,Pool::bytes,stride,
                              2944,1840,prior.data(),true,nullptr)==0 && dispatched==5);
}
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
    IOLockLock(&lock);
    done=true;
    IOLockWakeup(&lock,&pool.next,false);
    IOLockUnlock(&lock);
    for(auto &t:workers) t.join();
    std::puts("PASS 500 joined XR10 flushes, exact coverage, reentry and fallback");
}
