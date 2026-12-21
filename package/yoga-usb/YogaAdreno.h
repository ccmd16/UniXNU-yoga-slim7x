// SPDX-License-Identifier: MIT
#pragma once

// Hamoa, not SM8550. Resource and interrupt numbers are from Linux
// arch/arm64/boot/dts/qcom/hamoa.dtsi. SPI numbers omit the GIC offset.
struct YogaAdreno {
    // Linux a6xx_gpu.c samples A7xx CP slot 0 as CP cycles, separate from
    // CP_ALWAYS_ON_COUNTER. Its rate includes clock gating and idle time.
    struct CpCycles {
        static constexpr uint32_t kSelect = 0x08d0u, kLow = 0x0300u;
        uint64_t pair = 0;

        // Only the fence IRQ samples hardware. No retry, write or wait.
        template<class Read> void capture(uint32_t nowUs, Read read) {
            const uint32_t last = uint32_t(__atomic_load_n(&pair, __ATOMIC_RELAXED) >> 32);
            if (!nowUs || (last && nowUs - last < 20000u)) return;
            uint32_t selector = 0, cycles = 0;
            const bool ok = read(kSelect, selector) && !selector && read(kLow, cycles);
            __atomic_store_n(&pair, ok ? (uint64_t(nowUs) << 32 | cycles) : 0u, __ATOMIC_RELEASE);
        }

        void clear() { __atomic_store_n(&pair, 0u, __ATOMIC_RELEASE); }
        void sample(uint32_t &cycles, uint32_t &us) const {
            const uint64_t v = __atomic_load_n(&pair, __ATOMIC_ACQUIRE);
            cycles = uint32_t(v);
            us = uint32_t(v >> 32);
        }
    };

    struct Property { const char *key; uint32_t value; };

    template<class Read> static const char *probe(Read read) {
        const Property expected[] = {
            {"chip-id", 0x43050c01},
            {"gpu-base", 0x03d00000},
            {"gpu-size", 0x40000},
            {"gmu-base", 0x03d6a000},
            {"gmu-size", 0x35000},
            {"smmu-base", 0x03da0000},
            {"smmu-size", 0x40000},
            {"gpucc-base", 0x03d90000},
            {"gpucc-size", 0xa000},
            {"gpu-spi", 300},
            {"hfi-spi", 304},
            {"gmu-spi", 305},
            {"gpu-sid", 0},
            {"lpac-sid", 1},
            {"gmu-sid", 5},
        };
        for (const auto &field : expected) {
            uint32_t value = 0;
            if (!read(field.key, value) || value != field.value) return field.key;
        }
        return nullptr;
    }

    // X1E80100 GPUCC: 0x9108 is our software vote. gdsc_check_status
    // polls the separate gds_hw_ctrl (0x953c) for this votable domain.
    // A rail held up by another client is not a lease to inspect the CP.
    struct Power {
        uint32_t cx, hw, busClock, gmuClock;
        template<class Read> const char *power(Read rd) {
            *this = {};
            constexpr uint32_t on = 1u << 31;
            if (!rd(0x03d99108, cx) || cx == ~0u ||
                !rd(0x03d9953c, hw) || hw == ~0u) return "cx-unavailable";
            if (!(hw & on)) return "cx-off";
            if ((cx & 1) || !(cx & on)) return "cx-external";
            if (!rd(0x03d9911c, busClock) || busClock == ~0u ||
                !rd(0x03d9913c, gmuClock) || gmuClock == ~0u) return "clocks-unavailable";
            if ((busClock | gmuClock) & on) return "clocks-halted";
            if (!(busClock & gmuClock & 1)) return "clocks-unvoted";
            uint32_t confirm;
            if (!rd(0x03d9953c, confirm) || confirm != hw) return "cx-changing";
            return nullptr;
        }
    };
    struct State : Power {
        uint32_t gx, ahb, status, sqe, control, read, write, words;
        template<class Read> const char *sample(Read rd) {
            *this = {};
            if (const char *phase = power(rd)) return phase;
            if (!rd(0x03d7e340, gx) || gx == ~0u) return "gx-unavailable";
            if (gx & 3) return "gx-clock-off";
            if (!rd(0x03d8ec4c, ahb) || (ahb & 1)) return "ahb-fenced";
            if (!rd(0x03d00840, status) || status == ~0u ||
                !rd(0x03d02020, sqe) || sqe == ~0u) return "cp-unavailable";
            if (!(sqe & 1)) return "sqe-stopped";
            if (!rd(0x03d02008, control) || (control & 63) > 19 ||
                !rd(0x03d02018, read) || !rd(0x03d0201c, write)) return "bad-ring";
            words = 2u << (control & 63);
            if (read >= words || write >= words) return "bad-pointer";
            return read == write ? "ring-idle-unowned" : "ring-in-use";
        }
    };

    // A7xx CP_MEM_WRITE fence, one word in the driver's own 4K mapping.
    // The command processor can consume a packet before its write is visible.
    struct Fence {
        uint32_t packet[4], target;
        bool encode(uint64_t page, uint32_t token, uint32_t wptr, uint32_t words) {
            *this = {};
            if (!page || page & 4095 || page >= (1ULL << 32) || !token ||
                words < 8 || (words & (words - 1)) || wptr > words - 4) return false;
            packet[0] = 0x703d8003; // UniXNU AdrenoPM4Type7(0x3d, 3)
            packet[1] = static_cast<uint32_t>(page);
            packet[2] = static_cast<uint32_t>(page >> 32);
            packet[3] = token;
            target = (wptr + 4) & (words - 1);
            return true;
        }
        bool complete(uint32_t observed, uint32_t rptr) const {
            return packet[3] && observed == packet[3] && rptr == target;
        }
    };

    // Reject incorrect apertures before any future ioremap or register access.
    static bool registerAddress(uint32_t base, uint32_t offset, uint32_t &address) {
        if ((offset & 3) || (base != 0x03d00000 && base != 0x03d6a000 && base != 0x03da0000) ||
            offset >= (base == 0x03d6a000 ? 0x35000u : 0x40000u)) return false;
        address = base + offset;
        return true;
    }
};
