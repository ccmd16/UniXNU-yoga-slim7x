// SPDX-License-Identifier: MIT
#pragma once

// Hamoa, not SM8550. Resource and interrupt numbers are from Linux
// arch/arm64/boot/dts/qcom/hamoa.dtsi. SPI numbers omit the GIC offset.
struct YogaAdreno {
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

    // Reject incorrect apertures before any future ioremap or register access.
    static bool registerAddress(uint32_t base, uint32_t offset, uint32_t &address) {
        if ((offset & 3) || (base != 0x03d00000 && base != 0x03d6a000 && base != 0x03da0000) ||
            offset >= (base == 0x03d6a000 ? 0x35000u : 0x40000u)) return false;
        address = base + offset;
        return true;
    }
};
