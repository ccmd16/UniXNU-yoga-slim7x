// SPDX-License-Identifier: MIT
// Compiled in NativeLegacyDisplay.cpp so its existing late initializer
// registers both metaclasses inside the same preModLoad/postModLoad pair.
class YogaBacklightService : public IOService {
    OSDeclareDefaultStructors(YogaBacklightService)
public:
    IOReturn setProperties(OSObject *p) override {
        return yoga_backlight_properties(this,p);
    }
};
OSDefineMetaClassAndStructors(YogaBacklightService,IOService)
extern "C" IOService *yoga_backlight_service() {
    return OSTypeAlloc(YogaBacklightService);
}
