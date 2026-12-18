// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace yoga {

// Exact board resources: Linux hamoa.dtsi and gcc-x1e80100.c, also
// confirmed by URS0 / URS1 ACPI resources on the Yoga. SS2 is not listed:
// it owns live root/log/Data. SS1 is conditional on CDC not being requested.
struct UsbProbeResource { uint64_t controller, gccPage; };
constexpr UsbProbeResource kUsbProbeResources[] = {
    {0x0a600000, 0x00139000}, {0x0a800000, 0x001a1000},
};
inline bool permitUsbProbe(unsigned index, bool requested, bool cdcRequested, bool cdcActive) {
    return index < 2 && requested && (index == 0 || (!cdcRequested && !cdcActive));
}
template <typename Read>
bool usbClocksReady(Read read) {
    uint32_t power, master, cfg;
    if (!read(0x08, power) || (power & ((1u<<16) | (1u<<15))) != (1u<<16)) return false;
    const auto enabled = [](uint32_t v) {return (v & ((1u<<31) | 1u)) == 1u;};
    return read(0x18, master) && enabled(master) && read(0x8c, cfg) && enabled(cfg);
}
// One-time, read-only sample. The writer may repeat it after this report.
constexpr uint64_t kUsbPreflightReport = 3;
constexpr uint32_t kDwc3Gsts = 0xc118, kDwc3Id = 0xc120;
enum class UsbPortState : uint8_t { Unavailable, OwnedByCdc, ClocksNotReady, BadCore, NotHost, BadXhci, Halted, Running };
struct UsbPortProbe {
    UsbPortState state = UsbPortState::Unavailable;
    uint8_t ports = 0, powered = 0, attached = 0;
    uint16_t failedAt = 0;
    uint8_t enabled = 0;
};
inline const char *usbPortStateName(UsbPortState state) {
    switch (state) {
        case UsbPortState::OwnedByCdc: return "cdc_reserved";
        case UsbPortState::ClocksNotReady: return "clocks_unsafe";
        case UsbPortState::BadCore: return "no_dwc3";
        case UsbPortState::NotHost: return "not_host";
        case UsbPortState::BadXhci: return "invalid_xhci";
        case UsbPortState::Halted: return "halted";
        case UsbPortState::Running: return "running";
        default: return "unavailable";
    }
}

template <typename Read>
UsbPortProbe readPeripheralUsb(Read read) {
    uint32_t id, mode, cap, params, status;
    if (!read(kDwc3Id, id)) return {UsbPortState::Unavailable, 0, 0, 0, kDwc3Id};
    const uint32_t signature = id >> 16;
    if (signature != 0x5533 && signature != 0x3331 && signature != 0x3332)
        return {UsbPortState::BadCore};
    if (!read(kDwc3Gsts, mode)) return {UsbPortState::Unavailable, 0, 0, 0, kDwc3Gsts};
    if ((mode & 3u) != 1u || mode == UINT32_MAX) return {UsbPortState::NotHost};
    if (!read(0, cap)) return {UsbPortState::Unavailable};
    const unsigned op = cap & 255u;
    const unsigned version = cap >> 16;
    if (op < 0x20u || op > 0xfcu || (op & 3u) || version < 0x0096u || version > 0x0120u)
        return {UsbPortState::BadXhci};
    if (!read(4, params)) return {UsbPortState::Unavailable, 0, 0, 0, 4};
    const unsigned ports = params >> 24;
    if (ports == 0 || ports > 16 || !(params & 255u)) return {UsbPortState::BadXhci};
    if (!read(op + 4, status)) return {UsbPortState::Unavailable, 0, 0, 0, uint16_t(op + 4)};
    // HSE or HCE is not a workable host, even if HCHalted is clear.
    if (status == UINT32_MAX || (status & ((1u << 2) | (1u << 12)))) return {UsbPortState::BadXhci};
    UsbPortProbe out{status & 1u ? UsbPortState::Halted : UsbPortState::Running,
                     uint8_t(ports)};
    for (unsigned i = 0; i < ports; ++i) {
        const unsigned off = op + 0x400 + i * 16;
        uint32_t port;
        if (!read(off, port) || port == UINT32_MAX)
            return {UsbPortState::Unavailable, 0, 0, 0, uint16_t(off)};
        if (port & (1u << 9)) ++out.powered;  // Logical PORTSC.PP, not measured VBUS.
        if (port & (1u << 1)) ++out.enabled; // PORTSC.PED, independent of PP/CCS.
        if (port & 1u) ++out.attached;       // PORTSC.CCS.
    }
    return out;
}
}
