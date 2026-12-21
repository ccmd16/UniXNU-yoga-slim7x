// SPDX-License-Identifier: MIT
// IOPMPowerSource publication adapted from the MIT X1EBattery.h (LICENSE.sqlsec).
#include "YogaPmicLink.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>

extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *,uint32_t *,uint64_t *);
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *,uint32_t,uint64_t *);
extern "C" bool yoga_halting(void);

class YogaBattery final : public IOPMPowerSource {
    OSDeclareDefaultStructors(YogaBattery)
public:
    bool publish(const yoga_batt::Sample &s) {
        setBatteryInstalled(true);
        setExternalConnected(s.external);
        // An attached but idle supply does not establish charge capability.
        if (!s.external || s.charging) setExternalChargeCapable(s.charging);
        else clearReading(externalChargeCapableKey);
        setIsCharging(s.charging);
        setAtCriticalLevel(s.critical);
        setMaxCapacity(100);
        setCurrentCapacity(s.percent);
        if (s.mv) setVoltage(s.mv);
        else clearReading(voltageKey);
        setTimeRemaining(65535); // no time estimate queried
        if (s.currentKnown) setAmperage(s.ma);
        else clearReading(amperageKey);
        if (s.cycles!=UINT32_MAX) setCycleCount(s.cycles);
        else clearReading(cycleCountKey);
        if (!number("AppleRawCurrentCapacity",s.remainingMah,s.maxMah!=0) ||
            !number("AppleRawMaxCapacity",s.maxMah,s.maxMah!=0) ||
            !number("DesignCapacity",s.designMah,s.designMah!=0) ||
            !number("Temperature",s.deciK*10,s.deciK>2000 && s.deciK<4000) ||
            !setProperty("FullyCharged",s.full ? kOSBooleanTrue : kOSBooleanFalse)) return false;
        if (currentCapacity()!=s.percent || maxCapacity()!=100 || !batteryInstalled() ||
            externalConnected()!=s.external || isCharging()!=s.charging) return false;
        updateStatus();
        // updateStatus clears its dirty flag even if an IORegistry write
        // failed. Confirm what clients can actually read before reporting.
        return !settingsChangedSinceUpdate && visible(batteryInstalledKey) &&
               visible(currentCapacityKey) && visible(maxCapacityKey) &&
               visible(externalConnectedKey) && visible(chargingKey);
    }
private:
    bool visible(const OSSymbol *key) {
        auto *expected=properties->getObject(key);
        auto *actual=copyProperty(key);
        const bool ok=actual && expected && actual->isEqualTo(expected);
        if (actual) actual->release();
        return ok;
    }
    bool number(const char *name, uint32_t value, bool valid) {
        auto *key=OSSymbol::withCString(name);
        if (!key) return false;
        bool ok=true;
        if (valid) {
            auto *n=OSNumber::withNumber(value,32);
            if (n) {
                setPSProperty(key,n);
                ok=properties->getObject(key)==n;
                n->release();
            } else ok=false;
        } else clearReading(key);
        key->release();
        return ok;
    }
    void clearReading(const OSSymbol *key) {
        if (key && properties->getObject(key)) {
            properties->removeObject(key);
            removeProperty(key);
            settingsChangedSinceUpdate=true;
        }
    }
};
OSDefineMetaClassAndStructors(YogaBattery, IOPMPowerSource)

namespace {
using namespace yoga_batt;
uint64_t statusWord;
uint32_t rawSequence, rawWords[16];
bool started;
int registration;

struct Bus {
    IOMemoryMap *smem, *ipcc;
    uint64_t esr;
    static IOMemoryMap *map(uint64_t address, uint32_t length) {
        auto *m=IODeviceMemory::withRange(address,length);
        if (!m) return nullptr;
        auto *v=m->map(kIOMapAnywhere|kIOMapInhibitCache);
        m->release();
        if (v && (!v->getVirtualAddress() || v->getLength()!=length ||
                  v->getPhysicalAddress()!=address)) {
            v->release();
            return nullptr;
        }
        return v;
    }
    static void barrier() { __asm__ volatile("dmb osh" ::: "memory"); }
    bool read(uint32_t offset, uint32_t &value) {
        if ((offset&3) || offset>=smemSize) return false;
        auto *p=reinterpret_cast<const volatile uint32_t *>(smem->getVirtualAddress()+offset);
        return yoga_safe_mmio_rd32(p,&value,&esr) && !esr;
    }
    bool write(uint32_t offset, uint32_t value) {
        if ((offset&3) || offset>=smemSize || yoga_halting()) return false;
        auto *p=reinterpret_cast<volatile uint32_t *>(smem->getVirtualAddress()+offset);
        return yoga_safe_mmio_wr32(p,value,&esr) && !esr;
    }
    bool kick() {
        barrier();
        auto *p=reinterpret_cast<volatile uint32_t *>(ipcc->getVirtualAddress()+0x0c);
        return !yoga_halting() && yoga_safe_mmio_wr32(p,3u<<16,&esr) && !esr;
    }
};

bool memorySafe() {
    auto *chosen=IORegistryEntry::fromPath("/chosen",gIODTPlane);
    if (!chosen) return false;
    auto *object=chosen->copyProperty("darwinboot-memory-outside");
    auto *data=OSDynamicCast(OSData,object);
    const auto *bytes=data ? static_cast<const uint8_t *>(data->getBytesNoCopy()) : nullptr;
    bool ok=bytes && data->getLength()==64*16;
    for (unsigned i=0; ok && i<64; ++i) {
        uint64_t pair[2];
        __builtin_memcpy(pair,bytes+i*16,16);
        ok=excludesSmem(pair[0],pair[1]);
    }
    if (object) object->release();
    chosen->release();
    return ok;
}

void record(Stage stage, Error error, uint32_t count, const Sample &sample) {
    __atomic_store_n(&statusWord,report(stage,error,count,sample),__ATOMIC_RELEASE);
}

// One writer. Readers may run during shutdown and must never wait for it.
void recordRaw(const Raw &raw) {
    uint32_t words[16];
    __builtin_memcpy(words,&raw,sizeof(words));
    __atomic_add_fetch(&rawSequence,1u,__ATOMIC_ACQ_REL);
    for (unsigned i=0; i<16; ++i) __atomic_store_n(rawWords+i,words[i],__ATOMIC_RELAXED);
    __atomic_add_fetch(&rawSequence,1u,__ATOMIC_RELEASE);
}

Error run(Bus &bus, YogaBattery *&source, uint32_t &published) {
    for (unsigned n=0; n<100 && !__atomic_load_n(&registration,__ATOMIC_ACQUIRE) &&
         !yoga_halting(); ++n) IOSleep(100);
    if (yoga_halting()) return Halt;
    if (__atomic_load_n(&registration,__ATOMIC_ACQUIRE)!=1) return Registration;
    record(Survey,Good,0,{});
    if (!memorySafe()) return Memory;
    bus.smem=Bus::map(smemBase,smemSize);
    if (!bus.smem) return Mapping;
    Link link{};
    Error err=survey(bus,link.layout);
    if (err) return err;
    bus.ipcc=Bus::map(ipccBase,4096);
    if (!bus.ipcc) return Mapping;
    record(AwaitVersion,Good,0,{});
    while (!yoga_halting()) {
        const auto replies=link.replies;
        err=link.step(bus);
        if (replies!=link.replies) recordRaw(link.raw);
        if (err) return err;
        if (link.completed!=published) {
            if (!source) {
                record(Decoded,Good,0,{});
                auto *provider=IOService::getResourceService();
                if (!provider || provider->isInactive()) return Publisher;
                auto *battery=OSTypeAlloc(YogaBattery);
                if (!battery) return Publisher;
                if (!battery->init() || !battery->attach(provider)) {
                    battery->release();
                    return Publisher;
                }
                source=battery;
            }
            if (source->isInactive()) return Publisher;
            if (!source->publish(link.sample)) return Publisher;
            if (!published) source->registerService();
            ++published;
            record(Published,Good,published,link.sample);
        } else if (link.failures) {
            record(AwaitInfo,Measurement,published,{});
        } else if (!published && link.ready) {
            record(link.expected==statusOp ? AwaitStatus : link.expected==infoOp ? AwaitInfo :
                   Opening,Good,0,{});
        }
        IOSleep(100);
    }
    return Halt;
}

void worker(void *, wait_result_t) {
    Bus bus{};
    YogaBattery *source=nullptr;
    uint32_t count=0;
    const Error result=run(bus,source,count);
    record(Stopped,yoga_halting()?Halt:result,count,{});
    if (source) {
        if (!yoga_halting() && !source->isInactive()) source->terminate();
        source->release();
    }
    if (bus.ipcc) bus.ipcc->release();
    if (bus.smem) bus.smem->release();
    if (!yoga_halting())
        IOLog("Yoga battery: stopped error=%u esr=0x%llx count=%u\n",unsigned(result),
               static_cast<unsigned long long>(bus.esr),count);
    thread_terminate(current_thread());
}
} // namespace

// The storage initializer registers this optional metaclass separately.
extern "C" void yoga_battery_registered(bool ok) {
    __atomic_store_n(&registration,ok?1:-1,__ATOMIC_RELEASE);
}
extern "C" uint64_t yoga_battery_status(void) {
    return __atomic_load_n(&statusWord,__ATOMIC_ACQUIRE);
}
extern "C" void yoga_battery_raw(uint32_t *out) {
    for (unsigned attempt=0; attempt<3; ++attempt) {
        const auto seq=__atomic_load_n(&rawSequence,__ATOMIC_ACQUIRE);
        if (seq&1) continue;
        for (unsigned i=0; i<16; ++i) out[i]=__atomic_load_n(rawWords+i,__ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&rawSequence,__ATOMIC_RELAXED)==seq) return;
    }
    __builtin_memset(out,0,sizeof(rawWords));
}
extern "C" void yoga_battery_start(void) {
    if (yoga_halting() || __atomic_exchange_n(&started,true,__ATOMIC_ACQ_REL)) return;
    record(yoga_batt::Starting,yoga_batt::Good,0,{});
    thread_t t;
    if (kernel_thread_start(worker,nullptr,&t)==KERN_SUCCESS) thread_deallocate(t);
    else record(yoga_batt::Stopped,yoga_batt::Thread,0,{});
}
