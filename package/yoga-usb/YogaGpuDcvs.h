// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// X1E80100, Adreno 0x43050c01. Linux v6.18 x1e80100.dtsi, a6xx_catalog.c,
// qcom,rpmhpd.h. Policy informed by sqlsec/Snapdragon-Hackintosh c0d3d987
// X1EAdrenoGmu.cpp and X1EGpuDcvsPolicy.h. No OC or forced OPP interface.
namespace yoga::dcvs {
enum Flags : uint32_t {
    Tables = 1, KnownBin = 2, Worker = 4, ThermalValid = 8, BusyValid = 16,
    Throttled = 32, Idle = 64, Uncertain = 128, Frozen = 256, Fault = 512,
    Unavailable = 1024, Discontinuity = 2048
};

struct Opp { uint32_t khz; uint16_t level, bw; };
constexpr Opp opp[] = {
    {0, 0, 0}, {300000, 56, 1}, {390000, 64, 2}, {550000, 128, 3},
    {687000, 192, 4}, {744000, 224, 5}, {800000, 256, 6}, {925000, 320, 7},
    {1000000, 384, 7}, {1100000, 416, 7}, {1175000, 432, 7}, {1250000, 448, 8}
};
constexpr uint32_t bandwidth[] = {
    0, 2136719, 3000000, 6074219, 8171875, 10687500, 12449219, 14398438, 16500000
};

struct Limits {
    uint32_t maxOpp = 1;
    // The two lowest speed grades require a different peak vote at Fmax.
    uint32_t bwIndex(uint32_t index) const {
        return (index == 4 || index == 9) && maxOpp == index ? 8 : opp[index].bw;
    }
    static Limits decode(uint32_t word) {
        // Read one aligned LE word at QFPROM +0x118. Cell @119 bits <7 8>.
        // Treat a blank/inaccessible page like an unrecognized bin. Only
        // OPPs 1..3 have identical power + bandwidth across all five bins.
        if (word && word != UINT32_MAX) {
            switch ((word >> 15) & 255u) {
            case 0: case 59: case 7: return {11};
            case 232: return {9};
            case 146: return {4};
            }
        }
        return {3};
    }
};

// A frozen TM controller can leave VALID asserted. Require at least one
// change across the eight readings every two seconds, even during idle.
struct ThermalHistory {
    uint16_t previous[8]{};
    uint64_t changed = 0;

    bool fresh(const uint16_t (&scan)[8], uint64_t now) {
        for (unsigned i = 0; i < 8; ++i) {
            if (previous[i] != scan[i]) changed = now;
            previous[i] = scan[i];
        }
        return changed && now - changed < 2000000;
    }
};

template<class Read> uint32_t temperature(Read read, ThermalHistory &history, uint64_t now) {
    uint16_t scan[8];
    uint32_t value = 0, peak = 0;
    if (!read(0xe4u, value) || value == UINT32_MAX || !(value & 1u)) return 0;
    // TM3 GPUSS 0..7. Reject partial scans and implausible values. A missing
    // hot channel must not increase our budget. Zero is reserved for invalid.
    for (unsigned i = 5; i <= 12; ++i) {
        if (!read(0xa0u + 4*i, value) || !(value & (1u << 21))) return 0;
        const uint32_t dc = value & 0xfffu;
        if (!dc || dc > 1400) return 0;
        scan[i-5] = uint16_t(dc);
        if (dc > peak) peak = dc;
    }
    return history.fresh(scan, now) ? peak : 0;
}

// GMU power counter 0, source GPU busy at 19.2 MHz. Keep other selectors
// and any existing owners intact. All offsets are relative to GPU in words.
constexpr uint32_t enable = 0x1f840, selector = 0x1f841, xoLow = 0x1f844;
constexpr uint32_t busyMask = 0x23b0e;
template<class Read, class Write> bool startCounter(Read read, Write write) {
    uint32_t en, sel, mask;
    if (!read(enable, en) || !read(selector, sel) || !read(busyMask, mask) ||
        en == UINT32_MAX || sel == UINT32_MAX || mask == UINT32_MAX) return false;
    if (en) return (en & 1u) && (sel & 255u) == 32 && mask == 0xff000000;
    return write(busyMask, 0xff000000) && write(selector, (sel & ~255u) | 32u)
        && write(enable, 1);
}

template<class Read> bool busyCounter(Read read, uint32_t &ticks) {
    uint32_t en, sel, mask;
    return read(enable, en) && en != UINT32_MAX && (en & 1u) &&
           read(selector, sel) && (sel & 255u) == 32 &&
           read(busyMask, mask) && mask == 0xff000000 &&
           read(xoLow, ticks) && ticks != UINT32_MAX;
}

struct Policy {
    uint64_t lastUs = 0, activeUs = 0, wakeUs = 0;
    uint32_t lastTicks = 0, down = 0, thermalCap = 11;
    bool asleep = true;

    // One worker owns all state. Inputs are current readings and the last
    // acknowledged level. 10 ms cadence for the 90 Hz panel.
    uint32_t choose(uint32_t current, uint32_t ceiling, uint64_t now, uint32_t ticks,
                    bool valid, uint32_t dc, uint32_t &flags, uint32_t &pct, uint32_t &cap) {
        const uint64_t elapsed = now - lastUs;
        const uint32_t delta = ticks - lastTicks; // wraps every ~224s at 100%
        const bool ok = valid && lastUs && elapsed >= 1000 && elapsed <= 50000 &&
                        delta <= elapsed * 20; // 19.2 ticks/us plus sample skew
        lastUs = valid ? now : 0;
        lastTicks = ticks;
        pct = ok ? uint32_t(uint64_t(delta) * 125 / (elapsed * 24)) : 0;
        if (pct > 100) pct = 100;
        if (ok) flags |= BusyValid;
        else flags |= Discontinuity;
        if (dc) flags |= ThermalValid;
        // Conservative software limits below the DTS 95 C passive trip.
        // Each tier has 5 C hysteresis. Invalid TM readings force the floor.
        if (dc >= 850 || (thermalCap == 1 && dc >= 800)) thermalCap = 1;
        else if (dc >= 780 || (thermalCap <= 3 && dc >= 730)) thermalCap = 3;
        else if (dc >= 700 || (thermalCap <= 6 && dc >= 650)) thermalCap = 6;
        else if (dc) thermalCap = 11;
        cap = thermalCap < ceiling ? thermalCap : ceiling;
        if (cap < ceiling) flags |= Throttled;
        if (!dc || !ok || (flags & Frozen)) cap = 1;
        if (cap == 1) {
            down = 0;
            asleep = true;
            return 1;
        }
        if (pct) {
            if (asleep) wakeUs = now;
            asleep = false;
            activeUs = now;
        } else if (asleep || now - activeUs >= 80000) {
            asleep = true;
            flags |= Idle;
            down = 0;
            return 1;
        }
        // 40% target with fast wake, saturation and four-window downshift.
        // Use XO activity only. A panel latch alone is not GPU work.
        uint32_t want = current;
        const uint64_t need = uint64_t(opp[current].khz) * pct / 40;
        if (pct > 85) want = cap;
        else if (need * 11 > uint64_t(opp[current].khz) * 10) {
            while (want < cap && uint64_t(opp[want].khz) * 10 < need * 11) ++want;
        } else if (current > 1 && need * 10 <= uint64_t(opp[current - 1].khz) * 8) {
            if (++down >= 4) --want;
        } else down = 0;
        if (now - wakeUs < 50000 && want < 6) want = 6;
        if (want > cap) want = cap;
        if (want != current) down = 0;
        return want;
    }
};
} // namespace yoga::dcvs
