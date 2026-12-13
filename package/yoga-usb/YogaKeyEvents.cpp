// SPDX-License-Identifier: BSD-2-Clause-Patent
// Loaded only if no AppleKeyStore provider class was registered.
// Development software-compatibility AppleKeyStore (no SEP / no hardware protection).
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOKitKeys.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>
#include <sys/proc.h>
#include "YogaKeySession.h"

extern "C" uint64_t xhci_now_us(void);

namespace {
YogaOpenPacer pacer;
unsigned paced;

size_t platformIdentity(uint8_t *out, size_t capacity) {
    IOPlatformExpert *platform = IOService::getPlatform();
    IORegistryEntry *device = platform ? static_cast<IORegistryEntry *>(platform->getProvider()) : nullptr;
    if (!device) return 0;
    OSObject *value = device->copyProperty(kIOPlatformUUIDKey);
    size_t n = 0;
    if (auto *str = OSDynamicCast(OSString, value)) {
        for (const char *p = str->getCStringNoCopy(); p && *p && n < capacity; ++p)
            out[n++] = static_cast<uint8_t>(*p);
    } else if (auto *data = OSDynamicCast(OSData, value)) {
        n = data->getLength() < capacity ? data->getLength() : capacity;
        memcpy(out, data->getBytesNoCopy(), n);
    }
    OSSafeReleaseNULL(value);
    return n;
}

bool softwareDeviceKey(uint8_t key[32]) {
    static uint8_t cached[32];
    static unsigned state; // 0 = uninit, 1 = computing, 2 = ready
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) != 2) {
        uint8_t id[64];
        const size_t n = platformIdentity(id, sizeof(id));
        if (!n) return false;
        uint8_t derived[32];
        YogaKeySession::deriveDeviceKey(id, n, derived);
        unsigned expected = 0;
        if (__atomic_compare_exchange_n(&state, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            memcpy(cached, derived, sizeof(cached));
            __atomic_store_n(&state, 2u, __ATOMIC_RELEASE);
        } else {
            memcpy(key, derived, sizeof(derived));
            return true;
        }
    }
    memcpy(key, cached, sizeof(cached));
    return true;
}

size_t readStructInput(IOExternalMethodArguments *a, uint8_t *dst, size_t cap) {
    if (a->structureInputDescriptor) {
        const size_t n = static_cast<size_t>(a->structureInputDescriptor->getLength());
        if (!n || n > cap) return 0;
        return a->structureInputDescriptor->readBytes(0, dst, n) == n ? n : 0;
    }
    if (!a->structureInput || !a->structureInputSize || a->structureInputSize > cap) return 0;
    memcpy(dst, a->structureInput, a->structureInputSize);
    return a->structureInputSize;
}

IOReturn writeStructOutput(IOExternalMethodArguments *a, const uint8_t *data, size_t n) {
    if (a->structureOutputDescriptor) {
        if (n > a->structureOutputDescriptor->getLength()) return kIOReturnNoSpace;
        if (a->structureOutputDescriptor->writeBytes(0, data, n) != n) return kIOReturnError;
        a->structureOutputDescriptorSize = static_cast<uint32_t>(n);
        return kIOReturnSuccess;
    }
    if (!a->structureOutput || n > a->structureOutputSize) return kIOReturnNoSpace;
    memcpy(a->structureOutput, data, n);
    a->structureOutputSize = static_cast<uint32_t>(n);
    return kIOReturnSuccess;
}
}

extern "C" unsigned yoga_paced_opens(void);
extern "C" unsigned yoga_paced_opens(void) {
    return __atomic_load_n(&paced, __ATOMIC_RELAXED);
}

class AppleKeyStoreUserClient final : public IOUserClient {
    OSDeclareDefaultStructors(AppleKeyStoreUserClient)
    YogaKeySession session;
public:
    IOReturn clientClose() override {
        terminate();
        return kIOReturnSuccess;
    }

    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a,
                            IOExternalMethodDispatch *, OSObject *, void *) override {
        if (!a || isInactive()) return kIOReturnNotReady;
        const uint32_t inCount = a->scalarInputCount, outCount = a->scalarOutputCount;
        const auto decision = session.request(selector, inCount, outCount,
            a->scalarInput != nullptr, a->scalarOutput != nullptr,
            a->structureInputSize || a->structureInputDescriptor ||
            a->structureOutputSize || a->structureOutputDescriptor);
        IOReturn rc = kIOReturnUnsupported;
        switch (decision) {
        case YogaKeySession::Success:
            a->scalarOutputCount = 0;
            a->structureOutputSize = 0;
            rc = kIOReturnSuccess;
            break;
        case YogaKeySession::System:
            a->scalarOutput[0] = YogaKeySession::kSystemHandle;
            a->scalarOutputCount = 1;
            a->structureOutputSize = 0;
            rc = kIOReturnSuccess;
            break;
        case YogaKeySession::LockState:
            a->scalarOutput[0] = YogaKeySession::kUnlockedSinceBoot;
            a->scalarOutputCount = 1;
            a->structureOutputSize = 0;
            rc = kIOReturnSuccess;
            break;
        case YogaKeySession::DeviceState: {
            a->scalarOutputCount = 0;
            if (inCount == 1 && a->scalarInput &&
                YogaKeySession::isPerUserHandle(inCount, a->scalarInput[0])) {
                a->structureOutputSize = 0;
                rc = kIOReturnNotFound;
                break;
            }
            uint8_t der[192];
            const size_t n = YogaKeySession::encodeDeviceState(der, sizeof(der));
            rc = n ? writeStructOutput(a, der, n) : kIOReturnNoSpace;
            break;
        }
        case YogaKeySession::Generation:
            a->scalarOutput[0] = 0;
            a->scalarOutputCount = 1;
            a->structureOutputSize = 0;
            rc = kIOReturnSuccess;
            break;
        case YogaKeySession::Wrap: {
            uint8_t plain[YogaKeySession::kMaxKeyBytes];
            const size_t n = readStructInput(a, plain, sizeof(plain));
            uint8_t key[32], blob[YogaKeySession::kTagBytes + YogaKeySession::kMaxKeyBytes];
            if (!n) {
                a->scalarOutputCount = 0;
                a->structureOutputSize = 0;
                rc = kIOReturnBadArgument;
            } else if (!softwareDeviceKey(key)) {
                a->scalarOutputCount = 0;
                a->structureOutputSize = 0;
                rc = kIOReturnError;
            } else {
                YogaKeySession::wrapKey(key, plain, n, blob);
                rc = writeStructOutput(a, blob, YogaKeySession::kTagBytes + n);
                if (rc == kIOReturnSuccess) {
                    a->scalarOutput[0] = a->scalarInput[1];
                    a->scalarOutputCount = 1;
                } else {
                    a->scalarOutputCount = 0;
                }
            }
            break;
        }
        case YogaKeySession::Unwrap: {
            uint8_t blob[YogaKeySession::kTagBytes + YogaKeySession::kMaxKeyBytes];
            const size_t n = readStructInput(a, blob, sizeof(blob));
            uint8_t key[32], plain[YogaKeySession::kMaxKeyBytes];
            a->scalarOutputCount = 0;
            if (n <= YogaKeySession::kTagBytes) {
                a->structureOutputSize = 0;
                rc = kIOReturnBadArgument;
            } else if (!softwareDeviceKey(key) || !YogaKeySession::unwrapKey(key, blob, n, plain)) {
                a->structureOutputSize = 0;
                rc = kIOReturnError;
            } else {
                rc = writeStructOutput(a, plain, n - YogaKeySession::kTagBytes);
            }
            break;
        }
        case YogaKeySession::BagUuid: {
            uint8_t key[32], uuid[16];
            a->scalarOutputCount = 0;
            if (!softwareDeviceKey(key)) {
                a->structureOutputSize = 0;
                rc = kIOReturnError;
            } else {
                YogaKeySession::bagUuid(key, uuid);
                rc = writeStructOutput(a, uuid, sizeof(uuid));
            }
            break;
        }
        case YogaKeySession::Invalid:
            a->scalarOutputCount = 0;
            a->structureOutputSize = 0;
            rc = kIOReturnBadArgument;
            break;
        case YogaKeySession::NotReady:
            a->scalarOutputCount = 0;
            a->structureOutputSize = 0;
            rc = kIOReturnNotReady;
            break;
        case YogaKeySession::Unsupported:
            a->scalarOutputCount = 0;
            a->structureOutputSize = 0;
            break;
        }
        static unsigned reports;
        if (__atomic_fetch_add(&reports, 1u, __ATOMIC_RELAXED) < 24)
            IOLog("Yoga AKS: pid=%d selector=%u in=%u out=%u result=%x\n",
                  (int)proc_selfpid(), selector, inCount, outCount, (unsigned)rc);
        return rc;
    }
};
OSDefineMetaClassAndStructors(AppleKeyStoreUserClient, IOUserClient)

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
        auto *client = OSTypeAlloc(AppleKeyStoreUserClient);
        if (!client) return kIOReturnNoMemory;
        bool linked = client->initWithTask(task, security, type, props) && client->attach(this);
        if (!linked || !client->start(this)) {
            if (linked) client->detach(this);
            client->release();
            return kIOReturnError;
        }
        static unsigned opens;
        if (__atomic_fetch_add(&opens, 1u, __ATOMIC_RELAXED) < 8)
            IOLog("Yoga AKS: open pid=%d type=%u sw-dev=1 hw-sep=0\n",
                  (int)proc_selfpid(), (unsigned)type);
        *out = client;
        return kIOReturnSuccess;
    }
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        setName("AppleKeyStore");
        // Honest capability flags: software-only development key wrap keyed from
        // IOPlatformUUID; no Secure Enclave or hardware key protection exists.
        if (!setProperty("SoftwareDevelopmentKeyStore", true) ||
            !setProperty("KeyOperationsAvailable", true) ||
            !setProperty("HardwareProtectionAvailable", false) ||
            !setProperty("SecureEnclaveAvailable", false)) {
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
