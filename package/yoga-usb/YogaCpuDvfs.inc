// SPDX-License-Identifier: MIT
// Included by YogaUsbTransport.cpp. The sole AP SCMI client owns the polling
// channel for the life of this worker. No mailbox work on the timer IRQ,
// USB bus lock, storage path, display gate or keyboard work loop.
#include "YogaCpuDvfs.h"
#include "YogaInteraction.h"
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *,uint32_t,uint64_t *);
extern "C" bool yoga_halting(void);

namespace {
namespace cpuPower {
using namespace yoga::cpu;
static uint32_t telemetry[10]={0,0,0,0,Unknown,Unknown,Unknown,Unknown,Unknown,Unknown};
static Governor governor;
static bool started;

struct Bus {
    IOMemoryMap *tx=nullptr,*shm=nullptr;
    static IOMemoryMap *map(IOPhysicalAddress base) {
        auto *device=IODeviceMemory::withRange(base,4096);
        if(!device) return nullptr;
        auto *m=device->map(kIOMapAnywhere|kIOMapInhibitCache);
        device->release();
        if(!m) return nullptr;
        IOByteCount span=0;
        if(!m->getVirtualAddress() || (m->getVirtualAddress()&4095u) || m->getLength()!=4096 ||
           m->getPhysicalSegment(0,&span,kIOMemoryMapperNone)!=base || span<4096 ||
           m->getAddressTask()!=kernel_task || (m->getMapOptions()&kIOMapReadOnly) ||
           (m->getMapOptions()&kIOMapCacheMask)!=kIOMapInhibitCache) {
            m->release();return nullptr;
        }
        return m;
    }
    static volatile uint32_t *reg(IOMemoryMap *m,unsigned offset) {
        return reinterpret_cast<volatile uint32_t *>(m->getVirtualAddress()+offset);
    }
    bool read(unsigned offset,uint32_t &value) const {
        uint64_t esr=0;
        return offset<512 && !(offset&3) &&
               yoga_safe_mmio_rd32(reg(shm,offset),&value,&esr) && !esr;
    }
    bool write(unsigned offset,uint32_t value) const {
        if(offset!=4 && offset!=16 && offset!=20 && offset!=24 && offset!=28 && offset!=32)
            return false;
        uint64_t esr=0;
        return yoga_safe_mmio_wr32(reg(shm,offset),value,&esr) && !esr;
    }
    bool ring() const {
        uint64_t esr=0;
        barrier();
        bool ok=yoga_safe_mmio_wr32(reg(tx,0x104),0,&esr) && !esr;
        barrier();
        return ok;
    }
    static void barrier() {
#if defined(YOGA_CPU_DVFS_MODEL)
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
#else
        __asm__ volatile("dsb sy" ::: "memory");
#endif
    }
    void acquire() const {barrier();}
    void wait() const {IODelay(10);}
    void settle() const {IOSleep(1);}
    bool halting() const {return yoga_halting();}
};

void publish(const Sample (&input)[Clusters]) {
    for(unsigned c=0;c<Clusters;++c) {
        const auto &d=governor.cluster[c];
        __atomic_store_n(&telemetry[1+c],input[c].packed(),__ATOMIC_RELEASE);
        __atomic_store_n(&telemetry[4+c],d.request,__ATOMIC_RELEASE);
        __atomic_store_n(&telemetry[7+c],d.observed,__ATOMIC_RELEASE);
    }
    __atomic_store_n(&telemetry[0],governor.status(),__ATOMIC_RELEASE);
}

bool sampleCluster(unsigned c,Sample &s) {
    s={};
    const auto now=xhci_now_us();
    for(auto &core:samples[c]) {
        unsigned duty=0;
        const auto freq=core.recent(now,&duty,150000);
        if(freq>s.mhz) s.mhz=freq;
        if(freq && duty>s.duty) s.duty=duty;
    }
    if(!sensors[c]) return false;
    unsigned valid=0;
    for(unsigned n=1;n<=10;++n) {
        uint32_t raw=0;
        uint64_t esr=0;
        if(!yoga_safe_mmio_rd32(Bus::reg(sensors[c],0xa0+4*n),&raw,&esr) ||
           esr || raw==UINT32_MAX) return false;
        int dc=0;
        if(!yogaTemperature(raw,dc) || dc<0) continue;
        ++valid;
        if(dc>s.peak) s.peak=dc;
    }
    s.valid=valid==10;
    return true;
}

void run(void *,wait_result_t) {
    Bus bus;
    Sample input[Clusters]{};
    if(!yoga_halting()) {
        bus.shm=Bus::map(0x18b4e000);
        if(bus.shm) bus.tx=Bus::map(0x18830000);
        if(!bus.tx) governor.fail(Mapping);
        else governor.probe(bus);
    }
    while(!yoga_halting()) {
        bool readable=true;
        for(unsigned c=0;c<Clusters;++c)
            if(!sampleCluster(c,input[c])) readable=false;
        if(!governor.failed()) {
            // An unreadable sensor can only lower existing votes. Stop
            // after that attempt rather than continuing to fault the page.
            if(governor.tick(bus,input,yoga_ui_event(yoga::ui::Cpu)) && !readable) governor.fail(SensorFault);
        }
        publish(input);
        if(governor.failed() || governor.state==Halted) break;
        IOSleep(50);
    }
    if(yoga_halting() && !governor.failed()) {
        governor.state=Halted;
        publish(input);
    }
    if(bus.tx) bus.tx->release();
    if(bus.shm) bus.shm->release();
    thread_terminate(current_thread());
}
} // namespace cpuPower

void startCpuGovernor() {
    if(yoga_halting() || __atomic_exchange_n(&cpuPower::started,true,__ATOMIC_ACQ_REL)) return;
    __atomic_store_n(&cpuPower::telemetry[0],uint32_t(yoga::cpu::Starting),__ATOMIC_RELEASE);
    thread_t thread;
    if(kernel_thread_start(cpuPower::run,nullptr,&thread)==KERN_SUCCESS) thread_deallocate(thread);
    else __atomic_store_n(&cpuPower::telemetry[0],uint32_t(yoga::cpu::ThreadError),__ATOMIC_RELEASE);
}
} // namespace

extern "C" uint32_t yoga_cpu_snapshot(unsigned i) {
    return i<10?__atomic_load_n(&cpuPower::telemetry[i],__ATOMIC_ACQUIRE):0u;
}
