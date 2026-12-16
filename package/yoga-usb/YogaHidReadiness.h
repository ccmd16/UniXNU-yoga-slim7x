// SPDX-License-Identifier: MIT
/* Portions derived from Snapintosh's GENI preflight.

MIT License

Copyright (c) 2026 The Snapintosh contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/
#pragma once
#include <stdint.h>

// Read-only subset of the start checks in Snapintosh-X1E a33e9de,
// Snapintosh/drivers/snap-i2c-hid/src/geni-i2c.{c,h} (MIT).
// Never drain a FIFO, acknowledge IRQ state, recover, or change the clock here.
namespace yoga {

// Hamoa GCC QUPv3 wrap 0: both AHB branch clocks, serial-engine clock,
// and the enable-vote register. Never turn a gated branch on for a probe.
struct GeniClockGate {
    uint32_t offset, mask, expected;
};
constexpr GeniClockGate kGeniClockGates[] = {
    {0x52020, (1u<<6) | (1u<<7) | (1u<<10), (1u<<6) | (1u<<7) | (1u<<10)},
    {0x23000, 1u<<31, 0}, {0x23004, 1u<<31, 0}, {0x42004, 1u<<31, 0},
};
constexpr uint64_t kGeniGccBase = 0x00100000u;
template <typename Read>
uint32_t stoppedGeniClock(Read read) {
    for (const auto &clock : kGeniClockGates) {
        uint32_t v;
        if (!read(clock.offset,v) || v == UINT32_MAX || (v & clock.mask) != clock.expected)
            return clock.offset;
    }
    return 0;
}

struct GeniReadiness {
    const char *check = "idle";
    uint32_t offset = 0, value = 0;
};

template <typename Read>
GeniReadiness geniReadiness(uint32_t fw, uint32_t clock, uint32_t fifoDisabled, Read read) {
    if (((fw >> 8) & 0xffu) != 3u) return {"protocol", 0x068, fw};
    if (fifoDisabled & 1u) return {"fifo_disabled", 0x064, fifoDisabled};
    if (!(clock & 1u) || !((clock >> 4) & 0xfffu)) return {"clock", 0x048, clock};
    const struct Test {
         uint32_t offset, mask, value, minWords;
         const char *name;
    } tests[] = {
        Test{0x258, 1u, 0, 0, "dma"},
        Test{0x254, ~0u, 0, 0, "packing"},
        Test{0x260, ~0u, 0x7f8fe, 0, "packing"},
        Test{0x264, ~0u, 0xffefe, 0, "packing"},
        Test{0x284, ~0u, 0x7f8fe, 0, "packing"},
        Test{0x288, ~0u, 0xffefe, 0, "packing"},
        Test{0xe24, 63u << 24, 32u << 24, 8, "tx_fifo"},
        Test{0xe28, 63u << 24, 32u << 24, 8, "rx_fifo"},
        Test{0x040, 0x1001, 0, 0, "active"},
        Test{0x800, 0x0fffffffu, 0, 0, "tx_pending"},
        Test{0x804, 0x01ffffffu, 0, 0, "rx_pending"},
        Test{0x610, 0x3300360eu, 0, 0, "irq_errors"},
    };
    for (const Test &t : tests) {
        uint32_t value = 0;
        if (!read(t.offset, value)) return {"access", t.offset, 0};
        if ((value & t.mask) != t.value || ((value >> 16) & 63u) < t.minWords)
            return {t.name, t.offset, value};
    }
    return {};
}

// Extra, explicitly opted-in reads only after the stock clock and FIFO
// readiness checks. These controller facts never establish ownership, and
// this probe has no callback capable of writing or consuming a FIFO.
struct GeniTrialPrerequisites {
    const char *reason = nullptr;
    uint32_t mask = 0, scl = 0, lines = 0, failed = 0;
    bool observed = false;
};
template <typename Read>
GeniTrialPrerequisites geniTrialPrerequisites(uint32_t firmware, uint32_t clock,
                                             const GeniReadiness &basic, Read read) {
    if (basic.offset) return {"base_gate"};
    if (firmware != 0x303u || clock != 0x21u) return {"profile_changed"};
    GeniTrialPrerequisites p{};
    const struct Register { uint32_t offset; uint32_t *value; } registers[] = {
        {0x614u, &p.mask},  // M_IRQ_EN, not the clear or event register
        {0x278u, &p.scl},   // I2C SCL high/low/cycle counter fields
        {0x908u, &p.lines}, // GENI IO line state, not a FIFO data address
    };
    for (const auto &reg : registers) {
        if (!read(reg.offset, *reg.value) || *reg.value == UINT32_MAX)
            return {"read_fault", 0, 0, 0, reg.offset, false};
    }
    p.observed = true;
    p.reason = p.mask ? "irq_enabled" :
        ((p.scl >> 30) || !((p.scl >> 20) & 1023u) ||
         !((p.scl >> 10) & 1023u) || !(p.scl & 1023u)) ? "scl_unset" :
        (p.lines & 3u) != 3u ? "line_low" : "owner_unproven";
    return p;
}

// Zero code means unavailable/incomplete traversal; code 1 means observed
// zero services. Five counts, including hubs, share one atomic sample.
constexpr unsigned kUsbCensusFields = 5, kUsbCountBits = 9, kUsbReportShift = 48;
constexpr uint64_t kUsbCountMask = (1u << kUsbCountBits) - 1u;
inline uint64_t usbInputCensus(uint64_t report, const int (&counts)[kUsbCensusFields]) {
    uint64_t packed = (report > 65535 ? 65535 : report) << kUsbReportShift;
    for (unsigned i = 0; i < kUsbCensusFields; ++i) {
        const int count = counts[i];
        const uint64_t code = count < 0 ? 0 : count >= 510 ? kUsbCountMask : uint64_t(count) + 1;
        packed |= code << (i * kUsbCountBits);
    }
    return packed;
}
}
