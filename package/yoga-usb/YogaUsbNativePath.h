// SPDX-License-Identifier: MIT
#pragma once
#include "YogaInputWire.h"

namespace yoga::input {

// Route helpers for a separate owned non-root xHCI instance. Never reuse the
// external-root transport's rings, DMA arena, controller, or slot state.
enum class UsbSpeed : uint8_t { Full = 1, Low = 2, High = 3, Super = 4, SuperPlus = 5 };
struct UsbRoute {
    uint32_t route = 0;
    uint8_t rootPort = 0, depth = 0, ttSlot = 0, ttPort = 0;
    UsbSpeed speed = UsbSpeed::Full;
    bool multiTt = false;
};
inline bool validSpeed(UsbSpeed speed) {
    return unsigned(speed)>=1 && unsigned(speed)<=5;
}
inline bool rootRoute(unsigned port,UsbSpeed speed,UsbRoute &out) {
    if (!port || port>255 || !validSpeed(speed)) return false;
    out={0,uint8_t(port),0,0,0,speed,false};
    return true;
}
inline bool downstreamRoute(const UsbRoute &hub,unsigned hubSlot,unsigned port,UsbSpeed speed,
                             bool hubMultiTt,UsbRoute &out) {
    if (!hubSlot || hubSlot>255 || !port || port>15 || !hub.rootPort || hub.depth>=5 ||
        !validSpeed(hub.speed) || !validSpeed(speed) || hub.speed==UsbSpeed::Low ||
        (hub.route>>(hub.depth*4))) return false;
    const bool hubSs=hub.speed==UsbSpeed::Super || hub.speed==UsbSpeed::SuperPlus;
    const bool childSs=speed==UsbSpeed::Super || speed==UsbSpeed::SuperPlus;
    // USB2 and USB3 companion hubs have different addressed paths, even
    // when they share the same external dock enclosure and Type-C jack.
    if (hubSs!=childSs || (hub.speed==UsbSpeed::Full && speed==UsbSpeed::High)) return false;
    out={hub.route | (port<<(hub.depth*4)),hub.rootPort,uint8_t(hub.depth+1),0,0,speed,false};
    if (speed==UsbSpeed::Low || speed==UsbSpeed::Full) {
        if (hub.speed==UsbSpeed::High) {
            out.ttSlot=uint8_t(hubSlot);
            out.ttPort=uint8_t(port);
            out.multiTt=hubMultiTt;
        } else {
            out.ttSlot=hub.ttSlot;
            out.ttPort=hub.ttPort;
            out.multiTt=hub.multiTt;
        }
    }
    return true;
}
struct XhciSlotWords {uint32_t dw0,dw1,dw2;};
inline XhciSlotWords slotWords(const UsbRoute &r) {
    return {(r.route & 0xfffff) | (unsigned(r.speed)<<20) | (r.multiTt ? 1u<<25 : 0u) | (1u<<27),
            unsigned(r.rootPort)<<16, unsigned(r.ttSlot) | (unsigned(r.ttPort)<<8)};
}

struct InterruptContext {
    uint8_t dci,interval;
    uint32_t info0,info1, averageAndMaxPayload;
};
inline bool bootInterrupt(const BootInput &hid,UsbSpeed speed,InterruptContext &out) {
    if (!validSpeed(speed) || !(hid.endpoint&0x80) || (hid.endpoint&0x70) ||
        !(hid.endpoint&0xf) || !hid.interval || !hid.packetBytes || hid.packetBytes>64 ||
        (speed==UsbSpeed::Low && hid.packetBytes>8)) return false;
    unsigned interval=0;
    if (speed==UsbSpeed::Low || speed==UsbSpeed::Full) {
        // Whole millisecond USB2 frames -> xHCI power-of-two microframes.
        unsigned mf=unsigned(hid.interval)*8;
        while (mf>1) {mf>>=1;++interval;}
    } else {
        // bInterval is an exponent, not a millisecond period.
        if (hid.interval>16) return false;
        interval=hid.interval-1;
    }
    out={uint8_t(((hid.endpoint&0xf)*2)+1),uint8_t(interval),interval<<16,
         (3u<<1)|(7u<<3)|(unsigned(hid.packetBytes)<<16),
         unsigned(hid.packetBytes) | (unsigned(hid.packetBytes)<<16)};
    return true;
}

enum class HidBootStart { Unsupported, Unowned, ConfigureFailed, ProtocolFailed, EndpointFailed, Ready };
// Runs only against an owner-supplied independent host + addressed HID
// slot. There is no probing, vendor command, role switch, or root-port write
// here. Owner must retire the selected slot if a standard request fails.
template <typename Owner>
HidBootStart configureBootHid(Owner &host,const BootInput &hid,UsbSpeed speed) {
    InterruptContext context{};
    if (!hid.configuration || (hid.protocol!=BootInput::Keyboard && hid.protocol!=BootInput::Mouse) ||
        hid.packetBytes<(hid.protocol==BootInput::Keyboard ? 8u : 3u) || !bootInterrupt(hid,speed,context))
        return HidBootStart::Unsupported;
    if (!host.exclusivePeripheralSlot()) return HidBootStart::Unowned;
    if (!host.control(0x00,0x09,hid.configuration,0)) return HidBootStart::ConfigureFailed;
    if (!host.exclusivePeripheralSlot()) return HidBootStart::Unowned;
    if (!host.control(0x21,0x0b,0,hid.interfaceNumber)) return HidBootStart::ProtocolFailed;
    if (!host.exclusivePeripheralSlot()) return HidBootStart::Unowned;
    return host.configureInterrupt(context) ? HidBootStart::Ready : HidBootStart::EndpointFailed;
}
}
