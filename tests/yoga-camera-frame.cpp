// Synthetic memory only. Compile against the same-board public camera headers.
#include "YogaFrontFrame.h"
#include "X1ECameraABI.h"
#include "X1ECameraHw.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace x1e_cam;
static_assert(kOvI2cAddr == 0x36 && kOvChipId == 0x5602 && kCciMasterSensor == 1);
static_assert(kFrameWidth == 1928 && kFrameHeight == 1092 && kFrameStride == 2416);
static_assert(kCsiDtRaw10 == 0x2b && kFrameWidth * 5 / 4 == kFrameStride - 6);

int main()
{
    constexpr size_t bytes = sizeof(x1e_cam_live_header) + kFrameBytes;
    constexpr uint32_t pitch = YOGA_FRONT_ROW + 32;
    constexpr size_t span = pitch * YOGA_FRONT_HEIGHT;
    std::vector<uint8_t> src(bytes + 1, 0xff), out(span + 2, 0xa5);
    auto *packet = src.data() + 1;  // intentionally unaligned
    auto *dst = out.data() + 1;
    x1e_cam_live_header h{};
    h.magic = X1E_CAM_LIVE_MAGIC;
    h.version = X1E_CAM_LIVE_VERSION;
    h.header_bytes = sizeof(h);
    h.width = kFrameWidth; h.height = kFrameHeight;
    h.stride = kFrameStride; h.frame_bytes = kFrameBytes;
    h.black_level = 64; h.bayer = X1E_CAM_BAYER_GRBG;
    h.mode = YOGA_FRONT_TEST_PATTERN;
    h.shutter = X1E_CAM_SHUTTER_VALID;
    const auto good = h;

    // Upper half red, lower half blue. Right half has only low bits
    // above black. Keep all six padding bytes set to catch a short stride.
    for (unsigned y = 0; y < kFrameHeight; ++y) {
        auto *row = packet + sizeof(h) + y * kFrameStride;
        for (unsigned x = 0; x < kFrameWidth; x += 4) {
            auto *g = row + (x / 4) * 5;
            g[4] = 0;
            for (unsigned i = 0; i < 4; ++i) {
                const bool red = !(y & 1) && (i & 1);
                const bool blue = (y & 1) && !(i & 1);
                unsigned value = (y < 546 ? red : blue) ? 1023 : 64;
                if (x >= 964) value = 65;
                g[i] = uint8_t(value >> 2);
                g[4] |= uint8_t((value & 3) << (2 * i));
            }
        }
    }

    auto run = [&](yoga_front_mode expected, size_t size = bytes) {
        std::memcpy(packet, &h, sizeof(h));
        return yoga_front_bgra(packet, size, expected, dst, span, pitch);
    };
    auto pixel = [&](unsigned x, unsigned y) { return dst + y * pitch + 4 * x; };
    assert(run(YOGA_FRONT_TEST_PATTERN) == YOGA_FRONT_OK);
    for (unsigned y = 0; y < YOGA_FRONT_HEIGHT; ++y) {
        const auto *p = pixel(100, y);
        if (y < 539) assert(!p[0] && !p[1] && p[2] == 255);
        if (y > 540) assert(p[0] == 255 && !p[1] && !p[2]);
        assert(p[3] == 255);
        const auto *gray = pixel(961, y);
        assert(gray[0] && gray[0] < 12 && gray[0] == gray[1] && gray[1] == gray[2] && gray[3] == 255);
        // The two rows straddling the Bayer edge interpolate a half-strength
        // colour from their neighbours. The ISP then applies its colour LUT.
        const auto colour = pixel(958, y)[y < 540 ? 2 : 0];
        if (y == 539 || y == 540) assert(colour > 212 && colour < 239);
        else assert(colour == 255);
        for (unsigned x = YOGA_FRONT_ROW; x < pitch; ++x) assert(!dst[y * pitch + x]);
    }
    h.mode = YOGA_FRONT_IMAGE;
    assert(run(YOGA_FRONT_IMAGE) == YOGA_FRONT_OK);
    assert(pixel(12, 1040)[0] == 255 && pixel(12, 12)[2] == 255);

    auto reject = [&](yoga_front_result why, size_t n = bytes) {
        std::fill_n(dst, span, 0xa5);
        assert(run(YOGA_FRONT_TEST_PATTERN, n) == why);
        assert(std::all_of(dst, dst + span, [](uint8_t b){ return !b; }));
        h = good;
    };
    reject(YOGA_FRONT_BAD_FRAME);  // image delivered to a test-pattern consumer
    reject(YOGA_FRONT_BAD_FRAME, bytes - 1);
    reject(YOGA_FRONT_BAD_FRAME, 0);
    for (auto field : {&h.magic, &h.version, &h.header_bytes, &h.width, &h.height,
                       &h.stride, &h.frame_bytes, &h.bayer, &h.black_level, &h.reserved[4]}) {
        *field = UINT32_MAX;
        reject(YOGA_FRONT_BAD_FRAME);
    }
    for (uint32_t shutter : {0u, 2u, 3u, 5u, UINT32_MAX}) {
        h.shutter = shutter;
        reject(YOGA_FRONT_SHUTTER_BLOCKED);
    }
    std::fill_n(dst, span, 0x73);
    assert(yoga_front_bgra(packet, bytes, YOGA_FRONT_IMAGE, dst, span-1, pitch) == YOGA_FRONT_BAD_DESTINATION);
    assert(yoga_front_bgra(packet, bytes, YOGA_FRONT_IMAGE, dst, span, YOGA_FRONT_ROW-1) == YOGA_FRONT_BAD_DESTINATION);
    assert(yoga_front_bgra(dst + 1, bytes, YOGA_FRONT_IMAGE, dst, span, pitch) == YOGA_FRONT_BAD_DESTINATION);
    assert(std::all_of(dst, dst + span, [](uint8_t b){ return b == 0x73; }));
    assert(out.front() == 0xa5 && out.back() == 0xa5);
    std::puts("PASS real X1E ISP, GRBG RAW10 -> 1080p BGRA, geometry, shutter, truncation, overlap, padding");
}
