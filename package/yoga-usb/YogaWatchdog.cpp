// SPDX-License-Identifier: MIT
// Development status endpoint. No changes to the firmware timer or XNU crash policy.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <sys/proc.h>
#include "YogaWatchdogStatus.h"

class YogaWatchdogClient final : public IOUserClient {
    OSDeclareDefaultStructors(YogaWatchdogClient)
public:
    IOReturn clientClose() override {
        terminate();
        return kIOReturnSuccess;
    }

    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a,
                            IOExternalMethodDispatch *, OSObject *, void *) override {
        if (!a || isInactive()) return kIOReturnNotReady;
        using Status = YogaWatchdogStatus;
        const uint32_t out = a->scalarOutputCount, bytes = a->structureOutputSize;
        const auto request = Status::query(selector, a->scalarInputCount, out,
            a->scalarOutput != nullptr, a->structureInputSize || a->structureInputDescriptor,
            a->structureOutputDescriptor != nullptr, bytes, a->structureOutput != nullptr);
        a->scalarOutputCount = 0;
        a->structureOutputSize = 0;
        IOReturn rc = kIOReturnUnsupported;
        if (request == Status::Scalar) {
            a->scalarOutput[0] = 0;
            a->scalarOutputCount = 1;
            rc = kIOReturnSuccess;
        } else if (request == Status::Pair) {
            auto *data = static_cast<uint8_t *>(a->structureOutput);
            data[0] = data[1] = 0;
            a->structureOutputSize = 2;
            rc = kIOReturnSuccess;
        } else if (request == Status::BadShape) {
            rc = kIOReturnBadArgument;
        }
        static unsigned calls;
        if (__atomic_fetch_add(&calls, 1u, __ATOMIC_RELAXED) < 24)
            IOLog("Yoga WD: pid=%d selector=%u in=%u out=%u bytes=%u rc=%x\n",
                  (int)proc_selfpid(), selector, a->scalarInputCount, out, bytes, (unsigned)rc);
        return rc;
    }
};
OSDefineMetaClassAndStructors(YogaWatchdogClient, IOUserClient)

class IOWatchdog final : public IOService {
    OSDeclareDefaultStructors(IOWatchdog)
    IOReturn connect(task_t task, void *security, UInt32 type, OSDictionary *props,
                     IOUserClient **out) {
        if (!out) return kIOReturnBadArgument;
        *out = nullptr;
        if (!task || isInactive()) return kIOReturnNotReady;
        auto noteOpen = [&](IOReturn rc) {
            static unsigned opens;
            if (__atomic_fetch_add(&opens, 1u, __ATOMIC_RELAXED) < 16)
                IOLog("Yoga WD: open pid=%d type=%u rc=%x\n",
                      (int)proc_selfpid(), (unsigned)type, (unsigned)rc);
            return rc;
        };
        if (!YogaWatchdogStatus::allowType(type)) return noteOpen(kIOReturnUnsupported);
        auto *client = OSTypeAlloc(YogaWatchdogClient);
        if (!client) return noteOpen(kIOReturnNoMemory);
        const bool attached = client->initWithTask(task, security, type, props) && client->attach(this);
        if (!attached || !client->start(this)) {
            if (attached) client->detach(this);
            client->release();
            return noteOpen(kIOReturnError);
        }
        *out = client;
        return noteOpen(kIOReturnSuccess);
    }
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        setName("IOWatchdog");
        // The boot-stage lookup expects a number. This endpoint is the
        // primary boot status publisher only, with no hardware PMU backend.
        if (!setProperty("IOPMUPrimary", 1ULL, 32) ||
            !setProperty("HardwareWatchdogAvailable", false) ||
            !setProperty("UserspaceMonitoringEnabled", false)) {
            IOService::stop(provider);
            return false;
        }
        registerService();
        return true;
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override {
        return connect(t, s, type, p, out);
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override {
        return connect(t, s, type, nullptr, out);
    }
};
OSDefineMetaClassAndStructors(IOWatchdog, IOService)
extern "C" IOService *yoga_watchdog_allocate(void);
extern "C" IOService *yoga_watchdog_allocate(void) { return OSTypeAlloc(IOWatchdog); }
