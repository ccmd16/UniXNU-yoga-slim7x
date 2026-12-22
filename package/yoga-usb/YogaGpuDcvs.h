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

// Linux v6.18 x1e80100.dtsi: TSENS3, GPUSS0..7 = hardware channels 5..12.
// Only read the two pages. Calibration, enable and trips belong to firmware.
constexpr uint32_t tmBase = 0x0c274000u, srotBase = 0x0c225000u;
constexpr uint32_t gpuChannels = 0x1fe0u;
enum ThermalFlags : uint32_t {
    Trdy0 = 1, ReadError = 2, InvalidChannel = 4, OutOfRange = 8,
    StaleScan = 16, Retried = 32, Disabled = 64, Trdy3 = 128
};

struct ThermalHistory {
    uint16_t previous[8]{};
    uint64_t changed = 0;
    uint32_t flags = 0, mask = 0, peak = 0, ageMs = 0, accepted = 0, rejected = 0;

    uint32_t finish(const uint16_t (&scan)[8], uint64_t now) {
        // A frozen TM can leave VALID asserted. Only a complete, healthy
        // scan can renew the two-second window. A retry alone never does.
        const bool complete = mask == gpuChannels && !(flags & (ReadError | Disabled));
        if (complete) {
            for (unsigned i = 0; i < 8; ++i) {
                if (previous[i] != scan[i]) changed = now;
                previous[i] = scan[i];
            }
        }
        const uint64_t age = changed ? (now - changed) / 1000 : UINT32_MAX;
        ageMs = age > UINT32_MAX ? UINT32_MAX : uint32_t(age);
        if (complete && ageMs >= 2000) flags |= StaleScan;
        if (!complete || (flags & StaleScan)) {
            ++rejected;
            return 0;
        }
        ++accepted;
        return peak;
    }
};

template<class Read, class Delay>
uint32_t temperature(Read read, Delay delay, ThermalHistory &history, uint64_t now) {
    uint16_t scan[8]{};
    uint32_t value = 0;
    history.flags = history.mask = history.peak = 0;
    if (!read(srotBase + 4, value) || value == UINT32_MAX) {
        history.flags = ReadError;
        return history.finish(scan, now);
    }
    // Linux tsens-v2.c: SROT_CTRL[0] enable, [1] reset, [18:3] channel enables.
    // On failure preserve just bits 1:0 and 15:8 in flags[9:8] and [23:16].
    constexpr uint32_t ctrlMask = (gpuChannels << 3) | 3u;
    if ((value & ctrlMask) != ((gpuChannels << 3) | 1u))
        history.flags |= Disabled | ((value & ctrlMask) << 8);
    // TRDY bit 0 isn't a sample-valid flag on v2. Record it and bit 3
    // (first round on some downstream parts) for comparison with #144.
    if (!read(tmBase + 0xe4u, value) || value == UINT32_MAX) {
        history.flags |= ReadError;
        return history.finish(scan, now);
    }
    if (value & 1u) history.flags |= Trdy0;
    if (value & 8u) history.flags |= Trdy3;
    // Linux get_temp_tsens_valid(): VALID drops for six AHB cycles.
    // Retry twice at 1 us instead of blocking the 10 ms voter for 20 ms.
    for (unsigned i = 5; i <= 12; ++i) {
        unsigned attempt = 0;
        for (;;) {
            if (!read(tmBase + 0xa0u + 4*i, value) || value == UINT32_MAX) {
                history.flags |= ReadError;
                return history.finish(scan, now);
            }
            if ((value & (1u << 21)) || attempt == 2) break;
            ++attempt;
            delay(1);
        }
        if (!(value & (1u << 21))) {
            history.flags |= InvalidChannel;
            continue;
        }
        // Signed 12-bit dC. Reject zero, negatives and >140 C.
        const uint32_t dc = value & 0xfffu;
        if (!dc || dc > 1400) {
            history.flags |= OutOfRange;
            continue;
        }
        history.mask |= 1u << i;
        scan[i-5] = uint16_t(dc);
        if (dc > history.peak) history.peak = dc;
        if (attempt) history.flags |= Retried;
    }
    return history.finish(scan, now);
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
    uint32_t lastTicks = 0, down = 0, thermalCap = 11, filteredKhz = 0;
    bool asleep = true;

    // One worker owns all state. Inputs are current readings and the last
    // acknowledged level. 10 ms cadence for the 90 Hz panel.
    uint32_t choose(uint32_t current, uint32_t ceiling, uint64_t now, uint32_t ticks,
                    bool valid, uint32_t dc, uint32_t &flags, uint32_t &pct, uint32_t &cap, unsigned hint=0) {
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
            filteredKhz = 0;
            asleep = true;
            return 1;
        }
        // A short burst can be real activity even if its integer % is 0.
        if (delta) {
            if (asleep) wakeUs = now;
            asleep = false;
            activeUs = now;
        } else if (!hint && (asleep || now - activeUs >= 80000)) {
            asleep = true;
            flags |= Idle;
            filteredKhz = 0;
            down = 0;
            return 1;
        }
        // A 90 Hz producer crosses the boundaries of the 10 ms windows.
        // Track work in kHz to avoid interpreting a frequency increase as
        // a drop in demand. React immediately to bursts and decay slowly.
        uint32_t want = current;
        // Burst headroom for an interactive frame. Keep the steady-state
        // target for noninteractive loads. All hints expire in wall time.
        const uint32_t nowKhz = opp[current].khz * pct / (hint>=2 ? 35u : 40u);
        filteredKhz = (3 * filteredKhz + nowKhz) / 4;
        const uint64_t need = nowKhz > filteredKhz ? nowKhz : filteredKhz;
        if (pct > 85) want = cap;
        else if (need * 11 > uint64_t(opp[current].khz) * 10) {
            while (want < cap && uint64_t(opp[want].khz) * 10 < need * 11) ++want;
        } else if (current > 1 && need * 10 <= uint64_t(opp[current - 1].khz) * 8) {
            if (++down >= 6) --want;
        } else down = 0;
        // One quiet window must not immediately undo a raise. A brief
        // wake gets the mid tier. Sustained heavy frames can still saturate.
        if (need * 10 > uint64_t(opp[current].khz) * 8) down = 0;
        if (!asleep && now - wakeUs < 70000 && want < 6) want = 6;
        // A press can precede GPU work. Pre-vote before the first nonzero
        // XO sample, but do not turn a hint into 80 ms of fake busy time.
        const unsigned floor = hint==3 ? 8 : hint==2 ? 7 : hint ? 5 : 1;
        if (want < floor) want = floor;
        if (want > cap) want = cap;
        if (want != current) down = 0;
        return want;
    }
};
} // namespace yoga::dcvs
