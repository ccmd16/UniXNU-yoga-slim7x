// SPDX-License-Identifier: MIT
#pragma once
#include "YogaPanelClock.h"

namespace yoga::dpu::dp3 {
// The Hamoa MDP resource index is 0. DP3 resource indices 0 and 2 are
// distinct grants. In particular index 1 (AUX) is unavailable through this API.
enum class Region : uint8_t { Mdp0, Dp3Ahb0, Dp3Link2 };
struct Word {
    Region region;
    uint32_t byte;
};

// Translate only the words consumed by the board. No physical addresses,
// raw pointers, range-based fallthrough or write backend.
inline bool decode(Window window, uint32_t off, Word &word) {
    if (window == Window::Mdp) {
        switch (off) {
        case 0x3926c: case 0x39008: case 0x3900c:
        case 0x3901c: case 0x39024: case 0x390a8: case 0x390ac: case 0x390b0:
            word = {Region::Mdp0, off};
            return true;
        default: return false;
        }
    }
    if (window != Window::Edp) return false;
    switch (off) {
    case 0:
        word = {Region::Dp3Ahb0, 0};
        return true;
    case 0x41c: case 0x420: case 0x428:
        word = {Region::Dp3Link2, off - 0x400};
        return true;
    default: return false;
    }
}

// Opaque identities are owned by the platform driver. They cannot be
// deserialized from DT properties or inferred from GOP geometry.
// A successful pin keeps power, clocks, route, apertures and console binding
// valid together. The driver enforces token + generation under its own lock
// at every read and once more during unpin. Failure must unpin regardless.
struct Lease {
    uint64_t displayId, token, generation;
    uint32_t mdpBytes, ahbBytes, linkBytes;
    uint32_t width, height, stride, pixelHz;
    uint32_t intf, controller;
    bool len8ac2, linkActive, clocksHeld, powerHeld;
    bool countersMoving=false, firmwareMode=false;
    uint32_t measuredHz=0;
};
struct Service {
    void *ctx;
    bool (*pin)(void *, uint64_t displayId, Lease *);
    bool (*readPinned)(void *, uint64_t token, uint64_t generation, Word, uint32_t *);
    uint64_t (*nowNs)(void *);
    bool (*unpin)(void *, uint64_t token, uint64_t generation);
};

// Single synchronous scope on the owner workloop, no retained callback slots.
// Callers cannot issue an address read. Only the board sampler can invoke it.
class ReadPort final {
    const Service service;
    const uint64_t displayId;
    Lease lease{};
    bool pinned = false, failed = false;

    static bool acquire(void *opaque, Grant *g) {
        auto &port = *static_cast<ReadPort *>(opaque);
        if (port.pinned) return false;
        const auto &s = port.service;
        auto &l = port.lease;
        l = {};
        if (!s.pin(s.ctx, port.displayId, &l)) return false;
        port.pinned = true;
        port.failed = false;
        *g = {};
        g->generation = l.generation;
        // Returning a zero-size grant ensures the sampler runs release
        // exactly once even when the pinned descriptor was malformed.
        if (l.displayId != port.displayId || !l.token || !l.generation ||
            l.controller != 3 || l.intf != 5 || !l.powerHeld ||
            l.mdpBytes < panel::kMdpSpan || l.mdpBytes > 0x8f000 ||
            l.ahbBytes < 4 || l.ahbBytes > 0x200 ||
            l.linkBytes < 0x2c || l.linkBytes > 0xc00 ||
            (l.mdpBytes | l.ahbBytes | l.linkBytes) % 4u) return true;
        // The eDP length is an upper limit in the sampler's logical namespace.
        // No contiguous eDP memory object is created. decode rejects all holes.
        *g = {l.generation, panel::kMdpSpan, panel::kEdpSpan, l.width, l.height, l.stride, l.pixelHz,
              l.intf, l.len8ac2, l.linkActive, l.clocksHeld, l.countersMoving, l.firmwareMode, l.measuredHz};
        return true;
    }
    static bool read(void *opaque, uint64_t epoch, Window window, uint32_t off, uint32_t *out) {
        auto &port = *static_cast<ReadPort *>(opaque);
        if (!port.pinned || port.failed) return false;
        const auto &l = port.lease;
        const auto &s = port.service;
        Word word{};
        uint32_t data = 0;
        if (epoch != l.generation || !decode(window, off, word) ||
            !s.readPinned(s.ctx, l.token, epoch, word, &data)) {
            port.failed = true;
            return false;
        }
        *out = data;
        return true;
    }
    static uint64_t now(void *opaque) {
        const auto &s = static_cast<ReadPort *>(opaque)->service;
        return s.nowNs(s.ctx);
    }
    static bool release(void *opaque, uint64_t epoch) {
        auto &port = *static_cast<ReadPort *>(opaque);
        if (!port.pinned) return false;
        const auto l = port.lease;
        port.lease = {};
        port.pinned = false;
        const auto &s = port.service;
        return s.unpin(s.ctx, l.token, l.generation) && epoch == l.generation;
    }
    Owner owner() {
        if (!displayId || !service.pin || !service.readPinned ||
            !service.nowNs || !service.unpin) return {};
        return {this, acquire, read, now, release};
    }
public:
    ReadPort(const Service &s, uint64_t id) : service(s), displayId(id) {}
    ReadPort(const ReadPort &) = delete;
    ReadPort &operator=(const ReadPort &) = delete;
    Measurement sample() { return sampleForStart(owner()); }
    Status beam(Beam &out) { return readBeam(owner(), out); }
};
} // namespace yoga::dpu::dp3
