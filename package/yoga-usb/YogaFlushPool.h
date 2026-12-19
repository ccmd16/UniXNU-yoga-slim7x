// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// One board-lifetime pool. All fields are protected by lock. Only a claimed
// stripe pins the caller's mapping. Late wakeups never retain a job pointer.
namespace yoga {
struct FlushPool {
    using Flush = void (*)(uintptr_t,unsigned);
    static constexpr unsigned stripe=2944u*4*80, bytes=stripe*23;
    // Include the caller. Leave at least half the 12-core Yoga untouched
    // by this pool even when every stripe is dirty.
    static constexpr unsigned helpers=5;
    static_assert(stripe%4096==0 && bytes==2944u*4*1840);
    IOLock *lock;
    unsigned workers, next, busy;
    uintptr_t address;
    Flush flush;
    using Task = void (*)(void *,unsigned);
    Task task;
    void *context;

    void drain() {
        while((flush || task) && next<bytes) {
            const uintptr_t start=address+next;
            auto op=flush;
            auto fn=task;
            auto arg=context;
            const unsigned index=next/stripe;
            next+=stripe;
            ++busy;
            IOLockUnlock(lock);
            if(fn) fn(arg,index);
            else op(start,stripe);
            IOLockLock(lock);
            if(!--busy && next==bytes) IOLockWakeup(lock,&busy,false);
        }
    }

    static void worker(void *arg,wait_result_t) {
        auto &p=*static_cast<FlushPool *>(arg);
        IOLockLock(p.lock);
        for(;;) {
            p.drain();
            IOLockSleep(p.lock,&p.next,THREAD_UNINT);
        }
    }

    void start() {
        lock=IOLockAlloc();
        if(!lock) return;
        for(unsigned i=0;i<helpers;++i) {
            thread_t thread;
            if(kernel_thread_start(worker,this,&thread)!=KERN_SUCCESS) break;
            thread_deallocate(thread);
            ++workers;
        }
    }

    bool run(uintptr_t base,uint64_t size,Flush op,Task fn=nullptr,void *arg=nullptr) {
        if(!workers || (!!op==!!fn) || (fn && !arg) || !base || (base&4095) || size!=bytes ||
           base>UINTPTR_MAX-bytes) return false;
        IOLockLock(lock);
        if(flush || task) {IOLockUnlock(lock);return false;}
        address=base;
        next=0;
        flush=op;
        task=fn;
        context=arg;
        IOLockWakeup(lock,&next,false);
        drain();
        while(busy) IOLockSleep(lock,&busy,THREAD_UNINT);
        flush=nullptr;
        task=nullptr;
        context=nullptr;
        address=0;
        IOLockUnlock(lock);
        return true;
    }
};
}
