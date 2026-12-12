// SPDX-License-Identifier: MIT
// Match/termination notifications only. No key material, state replies or user clients.
// SourceStorage only initializes this translation unit on boards without an AKS class.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>

class AppleKeyStore final : public IOService {
    OSDeclareDefaultStructors(AppleKeyStore)
    static IOReturn unavailable(IOUserClient **client) {
        if (client) *client = nullptr;
        static unsigned reports;
        if (__atomic_fetch_add(&reports, 1, __ATOMIC_RELAXED) < 4)
            IOLog("Yoga AKS: user client unavailable, no key backend\n");
        return kIOReturnNotReady;
    }
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        setName("Yoga keystore availability notifications");
        if (!setProperty("KeyOperationsAvailable", false) ||
            !setProperty("YogaNotificationsOnly", true)) {
            IOService::stop(provider);
            return false;
        }
        registerService();
        return true;
    }
    IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **out) override {
        return unavailable(out);
    }
    IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **out) override {
        return unavailable(out);
    }
};
OSDefineMetaClassAndStructors(AppleKeyStore, IOService)
extern "C" IOService *yoga_keyevents_allocate(void);
extern "C" IOService *yoga_keyevents_allocate(void) { return OSTypeAlloc(AppleKeyStore); }
