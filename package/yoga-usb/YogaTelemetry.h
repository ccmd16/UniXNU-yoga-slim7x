// SPDX-License-Identifier: MIT
#pragma once

// Use active core cycles / constant AMU cycles, not scheduler ticks or SCMI
// performance levels. X1E's reference clock runs at 19.2 MHz.
struct YogaCoreSample {
    uint64_t previous = 0, cycles = 0, reference = 0;
    uint64_t packed = 0;

    void update(uint64_t us, uint64_t core, uint64_t constant) {
        unsigned mhz = 0;
        if (previous && us > previous && us - previous <= 2000000 &&
            core > cycles && constant > reference) {
            const uint64_t dc = core - cycles, dr = constant - reference;
            if (dc <= 12000000000ULL && dr >= 19200 && dr <= 40000000) {
                const uint64_t value = (dc * 96 + dr * 2) / (dr * 5);
                if (value <= 5000) mhz = static_cast<unsigned>(value);
            }
        }
        previous = us;
        cycles = core;
        reference = constant;
        __atomic_store_n(&packed, (us << 16) | mhz, __ATOMIC_RELEASE);
    }

    unsigned recent(uint64_t us) const {
        const uint64_t sample = __atomic_load_n(&packed, __ATOMIC_ACQUIRE);
        const uint64_t stamp = sample >> 16;
        return us >= stamp && us - stamp <= 2000000 ? sample & 0xffff : 0;
    }
};

inline bool yogaTemperature(uint32_t raw, int &deciC) {
    if (!(raw & (1u << 21))) return false;
    deciC = static_cast<int>((raw & 4095) ^ 2048) - 2048;
    return deciC >= -400 && deciC <= 1500;
}
