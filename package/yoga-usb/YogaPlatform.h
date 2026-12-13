// SPDX-License-Identifier: MIT
#pragma once
// Included in the deferred NativeUfs translation unit for IOKit registration.
#include "YogaAdreno.h"
#include "YogaCxVote.h"
#include <pexpert/pexpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>

static bool yogaGpuReadyForProbe;
static bool yogaReadGpuStatus(uint32_t pa, uint32_t &value)
{
    uint32_t checked;
    uint32_t base = pa < 0x03d6a000 ? 0x03d00000 : 0x03d6a000;
    if (!YogaAdreno::registerAddress(base, pa - base, checked)) return false;
    auto *page = IODeviceMemory::withRange(checked & ~4095u, 4096);
    auto *map = page ? page->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly) : nullptr;
    if (page) page->release();
    if (!map) return false;
    bool valid = map->getVirtualAddress() && map->getLength() == 4096 &&
                 map->getPhysicalAddress() == (checked & ~4095u);
    if (valid) value = *reinterpret_cast<volatile const uint32_t *>(
        map->getVirtualAddress() + (checked & 4095));
    map->release();
    return valid;
}

// Observe only the CX power status during userspace startup. Do not touch
// a live GMU or CP when another owner may have changed the rail state.
extern "C" void yoga_gpu_power_report(void);
extern "C" void yoga_gpu_power_report(void)
{
    if (!__atomic_load_n(&yogaGpuReadyForProbe, __ATOMIC_ACQUIRE)) return;
    YogaAdreno::Power p = {};
    const char *phase = p.power(yogaReadGpuStatus);
    IOLog("Yoga GPU: userspace %s cx=%x hw=%x busclk=%x gmuclk=%x owned=0\n",
          phase ? phase : "cx-on", p.cx, p.hw, p.busClock, p.gmuClock);
}

extern "C" void yoga_gpu_cx_probe(void);
extern "C" void yoga_gpu_cx_probe(void)
{
    unsigned enabled = 0;
    if (!__atomic_load_n(&yogaGpuReadyForProbe, __ATOMIC_ACQUIRE) ||
        !PE_parse_boot_argn("yoga-cx-probe", &enabled, sizeof(enabled)) || enabled != 1) return;
    constexpr uint32_t base = 0x03d99000;
    auto *page = IODeviceMemory::withRange(base, 4096);
    auto *map = page ? page->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (page) page->release();
    if (!map || !map->getVirtualAddress() || map->getLength() != 4096 ||
        map->getPhysicalAddress() != base) {
        if (map) map->release();
        IOLog("Yoga CX: no validated mapping\n");
        return;
    }
    auto *reg = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    IOLog("Yoga CX: bounded X1E vote begin\n");
    YogaCxVote state = {};
    const char *phase = state.run(
        [reg]() { return reg[0x108 / 4]; },
        [reg]() { return reg[0x53c / 4]; },
        [reg](uint32_t v) {
            reg[0x108 / 4] = v;
            __asm__ volatile("dsb sy" ::: "memory");
        },
        [](unsigned us) { IODelay(us); },
        [reg](uint32_t &busClk, uint32_t &gmuClk) {
            busClk = reg[0x11c / 4];
            gmuClk = reg[0x13c / 4];
        });
    map->release();
    IOLog("Yoga CX: %s before=%x/%x vote=%x hw=%x busclk=%x gmuclk=%x polls=%u restored=%x/%x owned=0\n",
          phase, state.before, state.initial, state.during, state.observed,
          state.busClock, state.gmuClock, state.polls,
          state.after, state.finalStatus);
}

class YogaAdrenoPlatform final : public IOService {
    OSDeclareDefaultStructors(YogaAdrenoPlatform)
public:
    bool start(IOService *provider) override {
        auto *node = IORegistryEntry::fromPath("/chosen/yoga-gpu", gIODTPlane);
        if (!node) return false;
        const char *bad = YogaAdreno::probe([&](const char *key, uint32_t &value) {
            auto *p = OSDynamicCast(OSData, node->getProperty(key));
            if (!p || p->getLength() != sizeof(value)) return false;
            memcpy(&value, p->getBytesNoCopy(), sizeof(value));
            return true;
        });
        node->release();
        if (bad) {
            IOLog("Yoga GPU: rejected ADT field %s\n", bad);
            return false;
        }
        if (!IOService::start(provider)) return false;
        OSArray *regions = OSArray::withCapacity(3);
        bool ok = regions && setProperty("chip-id", 0x43050c01, 32) &&
                  setProperty("HardwareAcceleration", false);
        // Descriptors only. Power, firmware, IOMMU and interrupt routing
        // must be established before a GMU client can map these ranges.
        for (unsigned i = 0; ok && i < 3; ++i) {
            const uint32_t bases[] = {0x03d00000, 0x03d6a000, 0x03da0000};
            const uint32_t sizes[] = {0x40000, 0x35000, 0x40000};
            uint32_t end;
            if (!YogaAdreno::registerAddress(bases[i], sizes[i] - 4, end) ||
                end != bases[i] + sizes[i] - 4) {
                ok = false;
                break;
            }
            auto *mem = IODeviceMemory::withRange(bases[i], sizes[i]);
            ok = mem && regions->setObject(mem);
            if (mem) mem->release();
        }
        if (ok) setDeviceMemory(regions);
        if (regions) regions->release();
        if (!ok || getDeviceMemoryCount() != 3) {
            IOService::stop(provider);
            return false;
        }
        YogaAdreno::State state = {};
        const char *phase = state.sample(yogaReadGpuStatus);
        __atomic_store_n(&yogaGpuReadyForProbe, true, __ATOMIC_RELEASE);
        setProperty("PowerAndRingState", phase);
        IOLog("Yoga GPU: %s cx=%x hw=%x busclk=%x gmuclk=%x gx=%x ahb=%x rbbm=%x sqe=%x rb=%x r=%u w=%u words=%u owned=0\n",
              phase, state.cx, state.hw, state.busClock, state.gmuClock,
              state.gx, state.ahb, state.status, state.sqe,
              state.control, state.read, state.write, state.words);
        setName("Yoga Adreno X1-85 platform");
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(YogaAdrenoPlatform, IOService)

static void yogaPublishPlatform(IOService *provider, IOService *service, const char *kind)
{
    const bool attached = service && service->init(static_cast<OSDictionary *>(nullptr)) &&
                          service->attach(provider);
    const bool started = attached && service->start(provider);
    if (attached && !started) service->detach(provider);
    if (service) service->release();
    IOLog("Yoga %s: registered=%u\n", kind, (unsigned)started);
}
extern "C" IOService *yoga_keyevents_allocate(void);
extern "C" IOService *yoga_watchdog_allocate(void);
extern "C" void yoga_start_services(IOService *, bool, bool);
extern "C" void yoga_start_services(IOService *provider, bool events, bool watchdog)
{
    if (watchdog) yogaPublishPlatform(provider, yoga_watchdog_allocate(), "WD status");
    if (events) yogaPublishPlatform(provider, yoga_keyevents_allocate(), "AKS software dev client (no SEP)");
    yogaPublishPlatform(provider, OSTypeAlloc(YogaAdrenoPlatform), "GPU resources only");
}
