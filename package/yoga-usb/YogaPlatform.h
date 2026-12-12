// SPDX-License-Identifier: MIT
#pragma once
// Included in the deferred NativeUfs translation unit for IOKit registration.
#include "YogaAdreno.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>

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
extern "C" void yoga_start_services(IOService *, bool);
extern "C" void yoga_start_services(IOService *provider, bool events)
{
    if (events) yogaPublishPlatform(provider, yoga_keyevents_allocate(), "AKS notifications only");
    yogaPublishPlatform(provider, OSTypeAlloc(YogaAdrenoPlatform), "GPU resources only");
}
