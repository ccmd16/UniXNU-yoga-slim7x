// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

// Included by NativeMetal after the IOSurface declarations. A view of either
// b3a8 plane needs both bounds before the upstream root/view or shadow paths.
namespace yoga::b3a8 {
constexpr uint32_t fourCC = 0x62336138u;

struct Plane {
    void *base;
    size_t pitch;
    size_t height;
    uint64_t limit;  // Exclusive end, relative to the surface, including slice storage.
};

// Shared with the kernel consumer. Room ends at the next plane or at
// the end of the allocation. The final row may lack trailing padding.
inline bool fitsRows(uint64_t room, uint64_t pitch, uint64_t rows, uint64_t visible) {
    return visible && visible <= pitch && pitch <= UINT32_MAX &&
           rows && rows <= UINT32_MAX && room >= visible &&
           (rows - 1u) <= (room - visible) / pitch;
}

#ifndef YOGA_B3A8_LAYOUT_ONLY
// Query while holding the same read lock that protects the upstream import.
// For a missing pitch only, use NativeMetal's aligned linear fallback. A
// supplied base may include front padding or a gap between the two planes.
inline bool select(IOSurfaceRef surface, void *base, size_t size, size_t count,
                   size_t plane, size_t requestWidth, size_t requestHeight,
                   Plane &out) {
    if (!base || !size || count != 2 || plane >= count ||
        uintptr_t(base) > UINTPTR_MAX - size) return false;
    const size_t width = IOSurfaceGetWidth(surface);
    const size_t height = IOSurfaceGetHeight(surface);
    if (!requestWidth || !requestHeight || requestWidth > width || requestHeight > height ||
        width > (UINT32_MAX - 63u) / 4u || height > UINT32_MAX) return false;
    Plane p[2]{};
    size_t at[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        const auto element = IOSurfaceGetBytesPerElementOfPlane(surface, i);
        const size_t expected = i == 0 ? 4u : 1u;
        if (element && element != expected) return false;
        const size_t row = width * expected;
        auto &v = p[i];
        v.base = IOSurfaceGetBaseAddressOfPlane(surface, i);
        v.pitch = IOSurfaceGetBytesPerRowOfPlane(surface, i);
        v.height = IOSurfaceGetHeightOfPlane(surface, i);
        if (!v.pitch) v.pitch = (row + 63u) & ~size_t(63u);
        if (!v.height) v.height = height;
        if (v.pitch < row || v.pitch > UINT32_MAX || v.height < height || v.height > UINT32_MAX)
            return false;
        if (v.base) {
            if (uintptr_t(v.base) < uintptr_t(base)) return false;
            at[i] = uintptr_t(v.base) - uintptr_t(base);
        } else {
            if (i == 1) {
                if (p[0].height > (size - at[0]) / p[0].pitch) return false;
                at[i] = at[0] + p[0].pitch * p[0].height;
            }
            v.base = static_cast<uint8_t *>(base) + at[i];
        }
        if (at[i] >= size) return false;
    }
    if (at[0] == at[1]) return false;
    for (unsigned i = 0; i < 2; ++i) {
        auto &v = p[i];
        v.limit = at[1 - i] > at[i] ? at[1 - i] : size;
        const size_t room = v.limit - at[i];
        const size_t last = width * (i == 0 ? 4u : 1u);
        if (!fitsRows(room, v.pitch, v.height, last)) return false;
    }
    out = p[plane];
    return true;
}

#endif

// Only the paired b3a8 color + alpha shape has this plane-1 compatibility
// view. Public BGRA10_XR is an eight-byte fixed-point pixel, never FP16 in
// the four-byte b3a8 plane, even when a subrectangle fits a padded pitch.
inline uint64_t viewFormat(uint32_t code, size_t plane, uint64_t requested) {
    if (code != fourCC) return requested;
    if (requested >= 552u && requested <= 555u) return 0;
    if (plane == 1 && (requested == 550u || requested == 551u)) return 10u; // R8Unorm
    return requested;
}

inline bool fits(uint32_t code, size_t plane, uint32_t bpp) {
    return code != fourCC || bpp == (plane == 0 ? 4u : 1u);
}
} // namespace yoga::b3a8
