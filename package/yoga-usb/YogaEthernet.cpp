// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS: built-in en0 of IONetworkingFamily, gated by ethernet=1.
// IOTimeSyncFamily derives its TimeSync clock identifier from the MAC address of an
// IOEthernetInterface or IO80211Interface; without one, clocksyncd never gets a clock
// and WindowServer (QuartzCore's TimeSync clock) stalls indefinitely.
// Adapted from UniXNU-sheng ShengEthernet.cpp. The WCN7850 transport
// attaches to this same interface after IOTimeSync can already find it.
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
#ifdef YOGA_EN0_WIFI
#include <IOKit/network/IOOutputQueue.h>
#endif
#pragma clang diagnostic pop
#ifdef YOGA_EN0_WIFI
#include <kern/task.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOMemoryDescriptor.h>
#include "X1EWifiEthernet.h"
static_assert(sizeof(IOEthernetInterface) == YOGA_ETHERNET_INTERFACE_SIZE,
              "IOEthernetInterface size matches the 26C5035r collection");
#endif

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

#ifdef YOGA_EN0_WIFI
#include "YogaWifiEthernet.inc"
using YogaEthernet = X1EEthernet;

bool X1EEthernet::start(IOService *provider)
{
    if (!deriveBoardMac(fAddress.bytes) || !IOEthernetController::start(provider)) return false;
    OSDictionary *media = OSDictionary::withCapacity(1);
    fMedium = IONetworkMedium::medium(IOMediumType(kIOMediumIEEE80211Auto), kLinkSpeed);
    const bool ok = media && fMedium && IONetworkMedium::addMedium(media, fMedium) &&
        publishMediumDictionary(media) && setSelectedMedium(fMedium);
    OSSafeReleaseNULL(media);
    if (!ok || !setProperty("IOBuiltin", true) ||
        !attachInterface(reinterpret_cast<IONetworkInterface **>(&fInterface), false)) {
        stop(provider);
        return false;
    }
    setProperty("IOModel", "Qualcomm WCN7850 Wi-Fi");
    setProperty("IOClassNameOverride", "IO80211Controller");
    // 26C5035r reads the child's class and the BSD attachment flags during
    // discovery (PianoWifi80211::configureInterface / applyInterfaceBinding).
    // Keep the en0 client on the interface, never shadow it with the parent.
    // IFF_UP is the initial admin preference only. Do not set IFF_RUNNING,
    // force association or override a subsequent user OFF.
    fInterface->setProperty("IOClassNameOverride", "IO80211Interface");
    fInterface->setProperty("IOPrimaryInterface", true);
    fInterface->setProperty("IOInterfaceNamePrefix", "en");
    fInterface->setProperty("IOUserClientClass", "X1EWifiUserClient");
    if (!yoga_netif_flags(fInterface, IFF_UP, 0))
        IOLog("Yoga Wi-Fi: en0 initial IFF_UP not accepted\n");
    // UniXNU arm64e series, zzw-native-adreno-sandbox-grant.patch.
    // No wildcard and no grant on the controller or the generic stub.
    if (!fInterface->setProperty("NativeSandboxGrantProcess", kYogaWifiClients) ||
        !fInterface->setProperty("IOBuiltin", true) ||
        !fInterface->setProperty("IO80211InterfaceRole", "Infrastructure")) {
        stop(provider);
        return false;
    }
    fInterface->setProperty("IOModel", "Qualcomm WCN7850 Wi-Fi");
    // Publish once, even if no radio is available. X1EWifi matches the
    // interface role then calls the provider, not a controller user client.
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, fMedium, kLinkSpeed);
    gEth = this;
    fInterface->registerService(kIOServiceSynchronous);
    return true;
}

void X1EEthernet::stop(IOService *provider)
{
    if (gEth == this) {
        gEth = nullptr;
        gWifiOutput = nullptr;
        __atomic_store_n(&gWifiRequest,nullptr,__ATOMIC_RELEASE);
        __atomic_store_n(&gWifiKernelRequest,nullptr,__ATOMIC_RELEASE);
        gWifiAttached = false;
        gWifiLink = false;
    }
    if (fInterface) { detachInterface(fInterface); OSSafeReleaseNULL(fInterface); }
    OSSafeReleaseNULL(fMedium);
    IOEthernetController::stop(provider);
}
#else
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
#endif

static YogaEthernet *volatile gController = nullptr;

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
#ifndef YOGA_EN0_WIFI
        controller->registerService();
#endif
        controller->retain();
        gController = controller;
        yoga_ethernet_state = 1;
        IOLog("Yoga Ethernet: built-in interface registered\n");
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
