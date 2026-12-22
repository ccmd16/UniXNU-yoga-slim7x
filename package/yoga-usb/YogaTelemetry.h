// SPDX-License-Identifier: MIT
#pragma once

// Use active core cycles / constant AMU cycles, not scheduler ticks or SCMI
// performance levels. X1E's reference clock runs at 19.2 MHz.
struct YogaCoreSample {
    uint64_t previous = 0, cycles = 0, reference = 0;
    uint64_t packed = 0;
    // Atomic pair of sample count and sum of MHz for high duty intervals.
    uint64_t highLoad = 0;
    uint64_t takeHighLoad() {
        return __atomic_exchange_n(&highLoad, 0, __ATOMIC_RELAXED);
    }

    void update(uint64_t us, uint64_t core, uint64_t constant) {
        unsigned mhz = 0, duty = 0;
        if (previous && us > previous && us - previous <= 2000000 &&
            core > cycles && constant > reference) {
            const uint64_t dc = core - cycles, dr = constant - reference;
            if (dc <= 12000000000ULL && dr >= 19200 && dr <= 40000000) {
                const uint64_t value = (dc * 96 + dr * 2) / (dr * 5);
                const uint64_t pct = (dr * 125 + 12 * (us - previous)) / (24 * (us - previous));
                if (value <= 5000 && pct <= 101) {
                    mhz = static_cast<unsigned>(value);
                    duty = pct > 100 ? 100 : static_cast<unsigned>(pct);
                }
            }
        }
        if (mhz && duty >= 85)
            __atomic_fetch_add(&highLoad, (1ULL << 32) + mhz, __ATOMIC_RELAXED);
        previous = us;
        cycles = core;
        reference = constant;
        __atomic_store_n(&packed, (us << 20) | (duty << 13) | mhz, __ATOMIC_RELEASE);
    }

    unsigned recent(uint64_t us, unsigned *duty = nullptr, unsigned maxAgeUs=2000000) const {
        const uint64_t sample = __atomic_load_n(&packed, __ATOMIC_ACQUIRE);
        const uint64_t stamp = sample >> 20;
        const bool fresh = us >= stamp && us - stamp <= maxAgeUs;
        if (duty) *duty = fresh ? (sample >> 13) & 127 : 0;
        return fresh ? sample & 8191 : 0;
    }
};

// Shadow policy only. "demand" is a direction, never a firmware level.
// Require two hot-load samples for up and three quiet samples for down.
struct YogaDemand {
    unsigned hot = 0, quiet = 0;
    int update(unsigned duty, unsigned cores, unsigned sensors, int peak) {
        if (sensors < 10 || !cores || peak >= 750) {
            hot = quiet = 0;
            return peak >= 800 ? -1 : 0;
        }
        hot = duty >= 85 ? hot + 1 : 0;
        quiet = cores == 4 && duty < 25 ? quiet + 1 : 0;
        return hot >= 2 ? 1 : quiet >= 3 ? -1 : 0;
    }
};

inline bool yogaTemperature(uint32_t raw, int &deciC) {
    if (!(raw & (1u << 21))) return false;
    deciC = static_cast<int>((raw & 4095) ^ 2048) - 2048;
    return deciC >= -400 && deciC <= 1500;
}
