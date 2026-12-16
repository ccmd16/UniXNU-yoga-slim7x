// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

namespace yoga {

// Independent monotonic counters, not an atomic transaction or panel FPS.
// First is xhci_now_us() at copy completion; ticks count raw 19.2 MHz cycles.
struct DisplaySample {
    uint64_t first, copies, lastTicks, lastBytes;
    uint64_t totalTicks, changed, slow, mapTicks, flushTicks, pathSlow, sparedBytes, rawCopies;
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

// The allocation is shared by the ordinary BGRA diff and the optional
// raw XR10 diff. Invalidate on representation/geometry changes; the caller
// still clears shadowValid on GOP rebind, blank, direct or GPU writes.
struct Xr10ShadowLayout {
    uint32_t width = 0, height = 0;
    uint64_t inputPitch = 0, outputPitch = 0;

    bool raw() const { return width != 0; }
    bool usable(bool valid, bool wantRaw, const Xr10ShadowLayout &requested) const {
        return valid && wantRaw == raw() &&
            (!wantRaw || (width == requested.width && height == requested.height &&
             inputPitch == requested.inputPitch && outputPitch == requested.outputPitch));
    }
    void forOrdinary(bool &valid) {
        if (raw()) { valid = false; *this = {}; }
    }
};

// Alternative shadow representation: store packed XR10, not the converted
// BGRA. The mask excludes component low bits and the unused top two bits,
// making a zero delta exactly equivalent to unchanged BGRA output.
inline uint64_t copyXr10RawShadow(volatile uint32_t *destination, uint64_t destinationBytes,
                                  uint64_t destinationStride, const uint32_t *source,
                                  uint64_t sourceBytes, uint64_t sourceStride,
                                  uint32_t width, uint32_t height, uint32_t *shadow, bool shadowValid)
{
    if (!shadow || !destination || !source || (reinterpret_cast<uintptr_t>(destination) & 3u) ||
        (reinterpret_cast<uintptr_t>(source) & 3u) ||
        !xr10RowLayout(destinationStride, destinationBytes, width, height) ||
        !xr10RowLayout(sourceStride, sourceBytes, width, height)) return UINT64_MAX;
    constexpr uint32_t mask = (0x3fcu << 20) | (0x3fcu << 10) | 0x3fcu;
    constexpr uint64_t maskPair = uint64_t(mask) * 0x100000001ull;
    uint64_t stored = 0;
    for (uint32_t y = 0; y < height; ++y) {
        const auto *in = source + sourceStride / 4 * y;
        auto *out = destination + destinationStride / 4 * y;
        auto *prior = shadow + uint64_t(width) * y;
        auto load = [](const uint32_t *p) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
            uint64_t v;
            __builtin_memcpy(&v,p,sizeof(v));
            return v;
#else
            return uint64_t(p[0]) | (uint64_t(p[1]) << 32);
#endif
        };
        auto write = [&](uint32_t x, uint32_t p) {
            out[x] = 0xff000000u | ((p >> 2) & 0xffu) |
                      ((p >> 4) & 0xff00u) | ((p >> 6) & 0xff0000u);
            prior[x] = p;
            ++stored;
        };
        auto writePair = [&](uint32_t x, uint64_t p) {
            const uint64_t c = 0xff000000ff000000ull |
                ((p >> 2) & 0x000000ff000000ffull) |
                ((p >> 4) & 0x0000ff000000ff00ull) |
                ((p >> 6) & 0x00ff000000ff0000ull);
            out[x]=uint32_t(c);
            out[x+1]=uint32_t(c>>32);
            prior[x]=uint32_t(p);
            prior[x+1]=uint32_t(p>>32);
            stored+=2;
        };
        auto diffPair = [&](uint32_t x, uint64_t p, uint64_t delta) {
            if (uint32_t(delta) && (delta >> 32)) writePair(x,p);
            else if (uint32_t(delta)) write(x,uint32_t(p));
            else if (delta >> 32) write(x+1,uint32_t(p >> 32));
        };
        uint32_t x = 0;
        if (shadowValid) {
            for (; width - x >= 4; x += 4) {
                const uint64_t p0=load(in+x), p1=load(in+x+2);
                const uint64_t d0=(p0^load(prior+x))&maskPair, d1=(p1^load(prior+x+2))&maskPair;
                if (!(d0|d1)) continue;
                diffPair(x,p0,d0);
                diffPair(x+2,p1,d1);
            }
        }
        for (; width - x >= 2; x += 2) {
            const auto p=load(in+x);
            if(shadowValid) diffPair(x,p,(p^load(prior+x))&maskPair);
            else writePair(x,p);
        }
        if (x < width) {
            const auto p=in[x];
            if (!shadowValid || ((p^prior[x])&mask)) write(x,p);
        }
    }
    return stored * sizeof(uint32_t);
}

}  // namespace yoga
