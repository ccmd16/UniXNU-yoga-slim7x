// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS: minimal IOEthernetController (en0) of IONetworkingFamily, gated by ethernet=1.
// IOTimeSyncFamily derives its TimeSync clock identifier from the MAC address of an
// IOEthernetInterface or IO80211Interface; without one, clocksyncd never gets a clock
// and WindowServer (QuartzCore's TimeSync clock) stalls indefinitely.
// Adapted from UniXNU-sheng ShengEthernet.cpp (controller-only, no Wi-Fi radio).
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <string.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#define __PRIVATE_SPI__
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkMedium.h>
#pragma clang diagnostic pop

static_assert(sizeof(IOEthernetController) == YOGA_ETHERNET_CONTROLLER_SIZE,
              "IOEthernetController size matches the 26C5035r collection");

extern kmod_info_t g_kernel_kmod_info;
extern "C" void yoga_ethernet_static_init(void) __asm__("__GLOBAL__sub_I_YogaEthernet.cpp");
extern "C" volatile int yoga_ethernet_state = 0;

namespace {

bool deriveBoardMac(uint8_t m[6])
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
    uint64_t seed = 0;
    if (id && id->getLength() >= sizeof seed) memcpy(&seed, id->getBytesNoCopy(), sizeof seed);
    OSSafeReleaseNULL(chosen);
    if (!seed) return false;
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned i = 0; i < 8; ++i) h = (h ^ ((seed >> (8 * i)) & 0xff)) * 0x100000001b3ull;
    for (unsigned i = 0; i < 6; ++i) m[i] = static_cast<uint8_t>(h >> (8 * i));
    m[0] = static_cast<uint8_t>((m[0] & 0xfe) | 0x02);
    return true;
}

}  // namespace

class YogaEthernet : public IOEthernetController {
    OSDeclareDefaultStructors(YogaEthernet)
    IOEthernetInterface *interface = nullptr;
    const IONetworkMedium *medium = nullptr;
    uint8_t address[6] = {};
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    // Avoid waiting for IOBSD while attached to IOResources (prevents boot deadlock).
    UInt32 getFeatures() const override { return kIONetworkFeatureNoBSDWait; }
    IOReturn getHardwareAddress(IOEthernetAddress *out) override {
        if (!out) return kIOReturnBadArgument;
        memcpy(out->bytes, address, sizeof address);
        return kIOReturnSuccess;
    }
    IOReturn enable(IONetworkInterface *) override {
        setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, 1000ULL * 1000 * 1000);
        return kIOReturnSuccess;
    }
    IOReturn disable(IONetworkInterface *) override {
        setLinkStatus(kIONetworkLinkValid, nullptr);
        return kIOReturnSuccess;
    }
    UInt32 outputPacket(mbuf_t packet, void *) override {
        freePacket(packet);
        return ENOBUFS;
    }
    IOReturn setPromiscuousMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastList(IOEthernetAddress *, UInt32) override { return kIOReturnSuccess; }
};

OSDefineMetaClassAndStructors(YogaEthernet, IOEthernetController)

static YogaEthernet *volatile gController = nullptr;

bool YogaEthernet::start(IOService *provider)
{
    if (!deriveBoardMac(address) || !IOEthernetController::start(provider)) return false;
    OSDictionary *media = OSDictionary::withCapacity(1);
    IONetworkMedium *auto1g = IONetworkMedium::medium(IOMediumType(kIOMediumEthernetAuto), 1000ULL * 1000 * 1000);
    bool ok = media && auto1g && IONetworkMedium::addMedium(media, auto1g) && publishMediumDictionary(media);
    medium = ok ? IONetworkMedium::getMediumWithType(getMediumDictionary(), auto1g->getType()) : nullptr;
    OSSafeReleaseNULL(auto1g);
    OSSafeReleaseNULL(media);
    if (!ok || !medium || !setSelectedMedium(medium)) return false;
    setProperty("IOBuiltin", true);
    if (!attachInterface(reinterpret_cast<IONetworkInterface **>(&interface), true)) return false;
    return true;
}

void YogaEthernet::stop(IOService *provider)
{
    if (interface) { detachInterface(interface); OSSafeReleaseNULL(interface); }
    IOEthernetController::stop(provider);
}

namespace {

void worker(void *, wait_result_t)
{
    const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IONetworkingFamily");
    if (loaded != kOSReturnSuccess && loaded != kOSKextReturnStartStopError) {
        yoga_ethernet_state = -1;
        IOLog("Yoga Ethernet: not started (-1, load=%x)\n", unsigned(loaded));
        thread_terminate(current_thread());
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        yoga_ethernet_state = -2;
        IOLog("Yoga Ethernet: not started (-2)\n");
        thread_terminate(current_thread());
    }
    yoga_ethernet_static_init();
    if (OSMetaClass::postModLoad(handle)) {
        yoga_ethernet_state = -3;
        IOLog("Yoga Ethernet: not started (-3)\n");
        thread_terminate(current_thread());
    }
    YogaEthernet *controller = OSTypeAlloc(YogaEthernet);
    IOService *parent = IOService::getResourceService();
    bool attached = false;
    if (!controller || !controller->init(nullptr) || !parent) yoga_ethernet_state = -4;
    else if (!(attached = controller->attach(parent))) yoga_ethernet_state = -5;
    else if (!controller->start(parent)) yoga_ethernet_state = -6;
    else {
        controller->registerService();
        controller->retain();
        gController = controller;
        yoga_ethernet_state = 1;
        IOLog("Yoga Ethernet: en0 IOEthernetController registered\n");
    }
    if (yoga_ethernet_state != 1) {
        if (attached) controller->detach(parent);
        IOLog("Yoga Ethernet: not started (%d)\n", yoga_ethernet_state);
    }
    OSSafeReleaseNULL(controller);
    thread_terminate(current_thread());
}

}  // namespace

extern "C" void yoga_ethernet_probe(void)
{
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("ethernet", &enabled, sizeof enabled) || enabled != 1) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else yoga_ethernet_state = -7;
}
