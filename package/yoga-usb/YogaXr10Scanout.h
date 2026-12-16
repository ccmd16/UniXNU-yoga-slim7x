// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

namespace yoga {

inline bool xr10RowLayout(uint64_t stride, uint64_t bytes, uint32_t width, uint32_t height)
{
    const uint64_t rowBytes = uint64_t(width) * sizeof(uint32_t);
    return width && height && stride >= rowBytes && !(stride & 3u) &&
           bytes >= rowBytes && uint64_t(height - 1) <= (bytes - rowBytes) / stride;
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
        for (uint32_t x = 0; x < width; ++x) {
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
