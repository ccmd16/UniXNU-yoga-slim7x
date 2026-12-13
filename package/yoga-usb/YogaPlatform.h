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

static IOMemoryMap *yogaMapMmio(uint32_t base, uint32_t size, IOOptionBits opts)
{
    auto *page = IODeviceMemory::withRange(base, size);
    auto *map = page ? page->map(kIOMapAnywhere | kIOMapInhibitCache | opts) : nullptr;
    if (page) page->release();
    if (!map || !map->getVirtualAddress() || map->getLength() != size ||
        map->getPhysicalAddress() != base) {
        if (map) map->release();
        return nullptr;
    }
    return map;
}

extern "C" void yoga_gpu_cx_probe(void);
extern "C" void yoga_gpu_cx_probe(void)
{
    unsigned enabled = 0;
    if (!__atomic_load_n(&yogaGpuReadyForProbe, __ATOMIC_ACQUIRE) ||
        !PE_parse_boot_argn("yoga-cx-probe", &enabled, sizeof(enabled)) || enabled != 1) return;
    auto *ccMap = yogaMapMmio(0x03d90000u, 0xa000u, 0);
    if (!ccMap) {
        IOLog("Yoga CX: no validated GPUCC mapping\n");
        return;
    }
    auto *gccMap = yogaMapMmio(0x00171000u, 4096u, kIOMapReadOnly);
    auto *voteMap = yogaMapMmio(0x00152000u, 4096u, kIOMapReadOnly);
    auto *smmuMap = yogaMapMmio(0x03da0000u, 4096u, kIOMapReadOnly);
    auto *cc = reinterpret_cast<volatile uint32_t *>(ccMap->getVirtualAddress());
    auto *gcc = gccMap ? reinterpret_cast<volatile const uint32_t *>(gccMap->getVirtualAddress()) : nullptr;
    auto *gccVote = voteMap ? reinterpret_cast<volatile const uint32_t *>(voteMap->getVirtualAddress()) : nullptr;
    auto *smmu = smmuMap ? reinterpret_cast<volatile const uint32_t *>(smmuMap->getVirtualAddress()) : nullptr;

    IOLog("Yoga CX: bounded X1E Stage-3 vote begin (gcc=%u vote=%u smmu=%u)\n",
          unsigned(gcc != nullptr), unsigned(gccVote != nullptr), unsigned(smmu != nullptr));
    YogaCxVote state = {};
    YogaGpuStage3 stage3 = {};
    bool ranStage3 = false;
    const char *phase = state.run(
        [cc]() { return cc[0x9108 / 4]; },
        [cc]() { return cc[0x953c / 4]; },
        [cc](uint32_t v) {
            cc[0x9108 / 4] = v;
            __asm__ volatile("dsb sy" ::: "memory");
        },
        [](unsigned us) { IODelay(us); },
        [&](uint32_t &busClk, uint32_t &gmuClk) {
            ranStage3 = true;
            stage3.run(
                [gcc](uint32_t off) { return (gcc && off < 4096u) ? gcc[off / 4] : ~0u; },
                [gccVote]() { return gccVote ? gccVote[0] : ~0u; },
                [cc](uint32_t off) { return off < 0xa000u ? cc[off / 4] : ~0u; },
                [cc](uint32_t off, uint32_t v) {
                    if (off == 0x911c || off == 0x7000) {
                        cc[off / 4] = v;
                        __asm__ volatile("dsb sy" ::: "memory");
                    }
                },
                [smmu](uint32_t off) { return (smmu && off < 4096u) ? smmu[off / 4] : ~0u; },
                [](unsigned us) { IODelay(us); });
            busClk = stage3.ahbAfter;
            gmuClk = stage3.cxGmu;
        });

    if (smmuMap) smmuMap->release();
    if (voteMap) voteMap->release();
    if (gccMap) gccMap->release();
    ccMap->release();

    IOLog("Yoga CX: %s before=%x/%x vote=%x hw=%x busclk=%x gmuclk=%x polls=%u restored=%x/%x owned=0\n",
          phase, state.before, state.initial, state.during, state.observed,
          state.busClock, state.gmuClock, state.polls,
          state.after, state.finalStatus);
    if (ranStage3) {
        IOLog("Yoga GPU3 GCC: cfg=%x qmip=%x memnoc=%x dvm=%x axi=%x pllvote=%x\n",
              stage3.gccCfgAhb, stage3.gccQmipAhb, stage3.gccMemnoc,
              stage3.gccDvm, stage3.gccDdrssAxi, stage3.gccPllVote);
        IOLog("Yoga GPU3 CC: gx=%x pll1=%x/%x/%x/%x gmu_rcg=%x/%x hub_rcg=%x/%x cxo_aon=%x demet=%x cxo=%x hub_int=%x\n",
              stage3.gxGdscr, stage3.pll1Mode, stage3.pll1Opmode, stage3.pll1L, stage3.pll1User,
              stage3.gmuCmd, stage3.gmuCfg, stage3.hubCmd, stage3.hubCfg,
              stage3.cxoAon, stage3.demet, stage3.cxo, stage3.hubCxInt);
        IOLog("Yoga GPU3 CLK: ahb=%x->%x->%x smmu=%x->%x->%x polls=%u ready=%u\n",
              stage3.ahbBefore, stage3.ahbAfter, stage3.ahbRestored,
              stage3.smmuClkBefore, stage3.smmuClkAfter, stage3.smmuClkRestored,
              stage3.smmuClkPolls, unsigned(stage3.clocksReady));
        IOLog("Yoga GPU3 SMMU: read=%u scr0=%x idr0=%x idr1=%x idr2=%x gfsr=%x num_smr=%u num_cb=%u valid=%u first=%x/%x/%x\n",
              unsigned(stage3.smmuRead), stage3.scr0, stage3.idr0, stage3.idr1, stage3.idr2, stage3.gfsr,
              stage3.idr0 & 0xffu, stage3.idr1 & 0xffu, stage3.smrValidCount,
              stage3.smrFirstIdx, stage3.smrFirstVal, stage3.s2crFirstVal);
    }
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
