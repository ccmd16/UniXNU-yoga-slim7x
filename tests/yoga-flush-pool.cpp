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
int main() {
    pool.start();
    assert(!pool.run(4096,Pool::bytes,op));
    pool.workers=3;
    assert(!pool.run(4097,Pool::bytes,op));
    assert(!pool.run(4096,Pool::bytes+4096,op));
    std::thread workers[3];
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
    IOLockLock(&lock);
    done=true;
    IOLockWakeup(&lock,&pool.next,false);
    IOLockUnlock(&lock);
    for(auto &t:workers) t.join();
    std::puts("PASS 500 joined XR10 flushes, exact coverage, reentry and fallback");
}
