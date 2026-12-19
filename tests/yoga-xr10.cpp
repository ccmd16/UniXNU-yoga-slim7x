// SPDX-License-Identifier: MIT
#include "YogaXr10Scanout.h"
#include <assert.h>

// Exercise the actual 2944x1840 plane, including the last pixel and a
// neighboring alpha plane. The low two bits of each channel are discarded.
static void panelMode()
{
    constexpr uint32_t width = 2944, height = 1840, pixels = width * height;
    assert(yoga::yogaGopRaster(0xe4800000,11776,width,height));
    assert(!yoga::yogaGopRaster(0,11776,width,height));
    assert(!yoga::yogaGopRaster(0xe4800004,11776,width,height));
    assert(!yoga::yogaGopRaster(0xe4800000,12288,width,height));
    assert(!yoga::yogaGopRaster(0xe4800000,11776,width,1839));
    assert(!yoga::yogaGopRaster(UINT64_MAX-4095,11776,width,height));
    static uint32_t source[pixels + pixels / 4], dest[pixels + 1], shadow[pixels];
    auto draw = [&](bool valid) {
        return yoga::copyXr10Rows(dest, pixels * 4, width * 4, source, sizeof(source),
                                  width * 4, width, height, shadow, valid);
    };
    source[pixels] = 0xffffffffu;
    dest[pixels] = 0x12345678u;
    assert(draw(false) == 21667840);
    assert(draw(true) == 0);
    source[width] = (3u << 20) | (3u << 10) | 3u;
    source[pixels - 1] = 0x3ffu << 20;
    assert(draw(true) == 4);
    assert(dest[width] == 0xff000000u && dest[pixels - 1] == 0xffff0000u);
    assert(dest[pixels] == 0x12345678u && source[pixels] == 0xffffffffu);
    assert(draw(false) == pixels * 4);
}

// Compare odd/even widths and 4-byte-but-not-8-byte aligned starts with
// scalar conversion, including odd tails, mixed differences and row padding.
static void parity()
{
    constexpr uint32_t pitch = 69, height = 3;
    uint32_t src[pitch * height + 1] = {}, out[pitch * height + 1] = {};
    uint32_t prev[pitch * height + 1] = {}, ref[pitch * height + 1] = {};
    uint32_t state = 123456789;
    for (unsigned w = 1; w <= 67; ++w) {
        for (unsigned pass = 0; pass < 7; ++pass) {
            unsigned stores = 0;
            for (unsigned y = 0; y < height; ++y) {
                for (unsigned x = 0; x < w; ++x) {
                    const unsigned i = y * pitch + x + 1;
                    state = state * 1664525u + 1013904223u;
                    if (!pass || ((state >> 16) % 7) < pass) src[i] = state;
                    const uint32_t pixel = src[i];
                    const auto ref8=[](unsigned v) {
                        int c=int((v&1023u)/2)-192;
                        return unsigned(c<0 ? 0 : c>255 ? 255 : c);
                    };
                    const uint32_t color=0xff000000u|ref8(pixel)|
                        (ref8(pixel>>10)<<8)|(ref8(pixel>>20)<<16);
                    if (!pass || ref[i] != color) ++stores;
                    ref[i] = color;
                }
            }
            assert(yoga::copyXr10Rows(out + 1, sizeof(out) - 4, pitch * 4,
                src + 1, sizeof(src) - 4, pitch * 4, w, height, prev + 1, pass != 0) == stores * 4);
            for (unsigned i = 0; i < pitch * height + 1; ++i) assert(out[i] == ref[i]);
            for (unsigned y = 0; y < height; ++y)
                for (unsigned x = 0; x < w; ++x)
                    assert(prev[1 + y * w + x] == ref[1 + y * pitch + x]);
        }
    }
}

int main()
{
    constexpr uint64_t plane = 21667840, allocation = 27086848;
    auto flush = [](uintptr_t va, uint64_t map, uint64_t alloc, uint64_t stride,
                    uint32_t w, uint32_t h) {
        return yoga::xr10FlushBytes(va, map, alloc, stride, w, h);
    };
    assert(flush(4096, allocation, allocation, 11776, 2944, 1840) == plane);
    assert(flush(4096, allocation, allocation, 11780, 2944, 1840) == allocation);
    assert(flush(4096, allocation, allocation, 11776, 2943, 1840) == allocation);
    assert(flush(4096, allocation, allocation, 11776, 2944, 1841) == allocation);
    assert(flush(4100, allocation, allocation, 11776, 2944, 1840) == allocation);
    assert(flush(0, allocation, allocation, 11776, 2944, 1840) == allocation);
    assert(flush(4096, allocation, plane, 11776, 2944, 1840) == allocation);
    assert(flush(4096, plane - 4, allocation, 11776, 2944, 1840) == plane - 4);
    assert(flush(4096, UINT64_MAX, allocation, 11776, 2944, 1840) == UINT64_MAX);
    assert(flush(UINTPTR_MAX - 4095, allocation, allocation, 11776, 2944, 1840) == allocation);
    parity();
    panelMode();
    uint32_t src[] = {0x3ffu, 0x3ffu << 10, 0x3ffu << 20, 0,
                      0xffffffffu, 0, (386u<<20)|(388u<<10)|386u, 0};
    uint32_t dst[] = {0, 0, 0, 1, 1, 0, 0, 0, 1, 1};
    uint32_t shadow[6] = {};
    auto copy = [&](bool valid) {
        return yoga::copyXr10Rows(dst, sizeof(dst), 20, src, sizeof(src), 16, 3, 2, shadow, valid);
    };
    assert(copy(false) == 24);
    assert(dst[0] == 0xff0000ff && dst[1] == 0xff00ff00 && dst[2] == 0xffff0000);
    assert(dst[5] == 0xffffffff && dst[6] == 0xff000000 && dst[7] == 0xff010201);
    assert(dst[3] == 1 && dst[4] == 1 && dst[8] == 1 && dst[9] == 1);
    assert(copy(true) == 0);
    src[6] = 0;
    assert(copy(true) == 4 && dst[7] == 0xff000000);
    assert(yoga::copyXr10Rows(dst, 31, 20, src, sizeof(src), 16, 3, 2, shadow, true) == UINT64_MAX);
    assert(yoga::copyXr10Rows(dst, sizeof(dst), 20, src, 27, 16, 3, 2, shadow, true) == UINT64_MAX);
    assert(yoga::copyXr10Rows(dst, sizeof(dst), UINT64_MAX - 3, src, sizeof(src), 16, 3, 2,
                             shadow, true) == UINT64_MAX);
    assert(yoga::copyXr10Rows(dst, sizeof(dst), 20, src, sizeof(src), 16, 3, 2, nullptr, true) == 24);
}
