// SPDX-License-Identifier: MIT
// Loaded only if no AppleKeyStore provider class was registered.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <sys/proc.h>
#include "YogaKeySession.h"

extern "C" uint64_t xhci_now_us(void);
static YogaOpenPacer pacer;
static unsigned paced;
extern "C" unsigned yoga_paced_opens(void);
extern "C" unsigned yoga_paced_opens(void) {
    return __atomic_load_n(&paced, __ATOMIC_RELAXED);
}

class YogaKeyClient final : public IOUserClient {
    OSDeclareDefaultStructors(YogaKeyClient)
    YogaKeySession session;
public:
    IOReturn clientClose() override {
        terminate();
        return kIOReturnSuccess;
    }

    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a,
                            IOExternalMethodDispatch *, OSObject *, void *) override {
        if (!a || isInactive()) return kIOReturnNotReady;
        auto decision = session.request(selector, a->scalarInputCount, a->scalarOutputCount,
            a->scalarInput != nullptr, a->scalarOutput != nullptr,
            a->structureInputSize || a->structureInputDescriptor ||
            a->structureOutputSize || a->structureOutputDescriptor);
        IOReturn rc = kIOReturnUnsupported;
        switch (decision) {
        case YogaKeySession::Connected: rc = kIOReturnSuccess; break;
        case YogaKeySession::Invalid: rc = kIOReturnBadArgument; break;
        case YogaKeySession::Missing: rc = kIOReturnNotFound; break;
        case YogaKeySession::NotReady: rc = kIOReturnNotReady; break;
        case YogaKeySession::Unsupported: break;
        }
        static unsigned reports;
        if (__atomic_fetch_add(&reports, 1u, __ATOMIC_RELAXED) < 20)
            IOLog("Yoga AKS: pid=%d selector=%u in=%u out=%u result=%x\n",
                  (int)proc_selfpid(), selector, a->scalarInputCount, a->scalarOutputCount, (unsigned)rc);
        a->scalarOutputCount = 0;
        a->structureOutputSize = 0;
        return rc;
    }
};
OSDefineMetaClassAndStructors(YogaKeyClient, IOUserClient)

class AppleKeyStore final : public IOService {
    OSDeclareDefaultStructors(AppleKeyStore)
    IOReturn connect(task_t task, void *security, UInt32 type, OSDictionary *props, IOUserClient **out) {
        if (!out) return kIOReturnBadArgument;
        *out = nullptr;
        if (!task || isInactive()) return kIOReturnNotReady;
        // This is the synchronous open path, before allocation/attach.
        // Yield on retry storms. Every attempt still reaches the normal
        // IOKit checks and returns its own error, including MACF denials.
        if (pacer.burst((uint32_t)proc_selfpid(), xhci_now_us())) {
            __atomic_fetch_add(&paced, 1u, __ATOMIC_RELAXED);
            IOSleep(100);
            if (isInactive()) return kIOReturnNotReady;
        }
        auto *client = OSTypeAlloc(YogaKeyClient);
        if (!client) return kIOReturnNoMemory;
        bool linked = client->initWithTask(task, security, type, props) && client->attach(this);
        if (!linked || !client->start(this)) {
            if (linked) client->detach(this);
            client->release();
            return kIOReturnError;
        }
        static unsigned opens;
        if (__atomic_fetch_add(&opens, 1u, __ATOMIC_RELAXED) < 6)
            IOLog("Yoga AKS: open pid=%d type=%u no bag provider\n", (int)proc_selfpid(), (unsigned)type);
        *out = client;
        return kIOReturnSuccess;
    }
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        setName("Yoga keystore availability");
        if (!setProperty("KeyOperationsAvailable", false) || !setProperty("KeybagProviderAvailable", false)) {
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
OSDefineMetaClassAndStructors(AppleKeyStore, IOService)
extern "C" IOService *yoga_keyevents_allocate(void);
extern "C" IOService *yoga_keyevents_allocate(void) { return OSTypeAlloc(AppleKeyStore); }
