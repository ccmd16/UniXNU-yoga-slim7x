// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

namespace yoga {

// Independent monotonic counters, not an atomic transaction or panel FPS.
// First is xhci_now_us() at copy completion; ticks count raw 19.2 MHz cycles.
struct DisplaySample {
    uint64_t first, copies, lastTicks, lastBytes;
    uint64_t totalTicks, changed, slow, mapTicks, flushTicks, pathSlow, sparedBytes;
    unsigned validated, retired, rejected, faults, vsyncs, late;
};

inline bool xr10RowLayout(uint64_t stride, uint64_t bytes, uint32_t width, uint32_t height)
{
    const uint64_t rowBytes = uint64_t(width) * sizeof(uint32_t);
    return width && height && stride >= rowBytes && !(stride & 3u) &&
           bytes >= rowBytes && uint64_t(height - 1) <= (bytes - rowBytes) / stride;
}

// The b3a8 path only consumes the packed colour plane at offset zero.
// Narrow cache maintenance only for this panel's page-aligned, tightly packed
// view. Retain the original full flush on all unrecognised layouts.
inline uint64_t xr10FlushBytes(uintptr_t address, uint64_t mapped, uint64_t allocation,
                              uint64_t stride, uint32_t width, uint32_t height)
{
    constexpr uint64_t colour = 2944ull * 1840 * 4;
    static_assert((colour & 4095u) == 0, "colour must end on a Yoga page boundary");
    if (address && !(address & 4095u) && width == 2944 && height == 1840 &&
        stride == 2944 * 4 && allocation >= colour + colour / 4 &&
        mapped >= allocation && mapped <= UINT32_MAX &&
        address <= UINTPTR_MAX - mapped) return colour;
    return mapped;
}

// The shadow stores the last pixels written to the same GOP surface.
// Keep the volatile, 32-bit stores used by the original scanout mapping.
inline uint64_t copyXr10Rows(volatile uint32_t *destination, uint64_t destinationBytes,
                             uint64_t destinationStride, const uint32_t *source,
                             uint64_t sourceBytes, uint64_t sourceStride, uint32_t width,
                             uint32_t height, uint32_t *shadow, bool shadowValid)
{
    if (!destination || !source || (reinterpret_cast<uintptr_t>(destination) & 3u) ||
        (reinterpret_cast<uintptr_t>(source) & 3u) ||
        !xr10RowLayout(destinationStride, destinationBytes, width, height) ||
        !xr10RowLayout(sourceStride, sourceBytes, width, height)) return UINT64_MAX;

    shadowValid = shadow && shadowValid;
    uint64_t stored = 0;
    for (uint32_t y = 0; y < height; ++y) {
        const auto *in = source + sourceStride / 4 * y;
        auto *out = destination + destinationStride / 4 * y;
        auto *prior = shadow ? shadow + uint64_t(width) * y : nullptr;
        uint32_t x = 0;
        // Convert two pixels in one integer register. The CPU source and
        // shadow are normal memory. Keep ordered, 32-bit volatile GOP writes.
        if (shadowValid) {
            for (; width - x >= 2; x += 2) {
                const uint64_t p = uint64_t(in[x]) | (uint64_t(in[x + 1]) << 32);
                const uint64_t colors = 0xff000000ff000000ull |
                    ((p >> 2) & 0x000000ff000000ffull) |
                    ((p >> 4) & 0x0000ff000000ff00ull) |
                    ((p >> 6) & 0x00ff000000ff0000ull);
                const uint64_t old = uint64_t(prior[x]) | (uint64_t(prior[x + 1]) << 32);
                const uint64_t delta = old ^ colors;
                if (!delta) continue;
                if (uint32_t(delta)) {
                    out[x] = uint32_t(colors);
                    prior[x] = uint32_t(colors);
                    ++stored;
                }
                if (delta >> 32) {
                    out[x + 1] = uint32_t(colors >> 32);
                    prior[x + 1] = uint32_t(colors >> 32);
                    ++stored;
                }
            }
        }
        for (; x < width; ++x) {
            const uint32_t p = in[x];
            const uint32_t color = 0xff000000u | ((p >> 2) & 0xffu) |
                                   ((p >> 4) & 0xff00u) | ((p >> 6) & 0xff0000u);
            if (shadowValid && prior[x] == color) continue;
            out[x] = color;
            if (prior) prior[x] = color;
            ++stored;
        }
    }
    return stored * sizeof(uint32_t);
}

}  // namespace yoga
