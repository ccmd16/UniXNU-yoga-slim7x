// SPDX-License-Identifier: MIT
// Host-only. The staged header reads a test-owned, relative file and clock.
#include "YogaGlass.h"
#include "air_to_nir/air_cache_cabi.h"
#include "native_metal/command_batch.h"
#include "pm4_a740/descriptors_a740.h"
#include "pm4_a740/mesa_a740_regs.hpp"
#include "pm4_a740/ubwc_a740.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <string>
#include <thread>

using namespace yoga_glass;
using BOOL = bool;
long glassClock;
extern "C" int yoga_mesa_ab(void);
static_assert(A6XX_TEX_MEMOBJ_3_TILE_ALL == 0x08000000u);
enum { MTLStorageModePrivate = 2, MTLTextureType2D = 2, MTLTextureUsageRenderTarget = 4 };
struct MTLTextureDescriptor {
    unsigned storageMode = 2, textureType = 2, usage = 4;
    unsigned mipmapLevelCount = 1, sampleCount = 1, width = 384, height = 96;
};
static bool nm_v2_is_depth_stencil_format(unsigned fmt) { return fmt == NM_FMT_DEPTH32_FLOAT; }
static bool nm_v2_is_bc_format(unsigned fmt) { return fmt == NM_FMT_BC6H_RGB_FLOAT; }
static bool nm_v2_has_16bit_tiled63_view_hazard(MTLTextureDescriptor *d, unsigned) {
    return (d->usage & 16u) != 0;
}
#include "private.inc"
#include "substitute.inc"

static uint64_t heap(MTLTextureDescriptor *desc, uint16_t fmt, uint64_t bytes, bool change) {
    bool hasUbwcMip = false;
    unsigned heapColorLayout = NM_LAYOUT_UBWC_4, layout = heapColorLayout;
    uint32_t pitch = 0, layerSizeBytes = 0;
    const auto totalBytes = bytes;
#include "heap.inc"
    assert(bool(yogaHeap) == change);
    assert(layout == (change ? NM_LAYOUT_TILED_6_3 : NM_LAYOUT_UBWC_4));
    if (change) {
        assert(pitch && layerSizeBytes && pitch == yogaTiled.pixel_pitch);
        assert(layerSizeBytes == yogaTiled.layer_size && yogaTiled.total_bo_bytes <= totalBytes);
    }
    return yogaHeap;
}

static uint64_t standalone(MTLTextureDescriptor *desc, uint16_t fmt, bool ubwcEligible) {
    constexpr unsigned sampleCount = 1, layers = 1;
    NmA740Ubwc4Layout ubwc{};
#include "owned.inc"
    return yogaOwned;
}

using Words = std::array<uint32_t, 16>;
struct NMV2Texture {
    MTLTextureDescriptor *_desc;
    uint16_t _nmPixelFormat;
    unsigned _layout = NM_LAYOUT_TILED_6_3;
    bool _parentTexture = false, _parentBuffer = false;
    bool _iosurface = false, _iosurfaceRoot = false, _iosurfaceShadowRoot = false;
    struct { unsigned token_id; } _rootRes{};
    bool _hasMipLayout = false;
    unsigned _hwDescMips = 0, _hwDescWidth = 0, _hwDescHeight = 0;
    Words copy(Words cached);
};
#include "tile.inc"
Words NMV2Texture::copy(Words cached) {
    yoga_tile_copy(this, cached.data());
    return cached;
}

static unsigned messages, resets;
static void send(unsigned port, unsigned step) {
    if (step == 0x68) {
        assert(port == 42 && !messages && !resets);
        ++resets;
        return;
    }
    assert(port == 42 && step >= 0x50 && step <= 0x5f);
    unsigned bit = 1u << (step - 0x50);
    assert(!(messages & bit));
    messages |= bit;
}
static bool hit(unsigned bit) { return observed.load() & (1u << bit); }

void testGlass() {
    auto p = readPreference();
    assert(p.mode == Live);
    glassClock = p.stamp;
    assert(!active(Live));
    refresh({Uncompressed, p.stamp});
    auto old = active(Uncompressed);
    assert(old && !active(Tile));
    converted(old, Uncompressed);
    refresh({Tile, p.stamp});
    assert(active(Tile) && !active(Uncompressed));
    converted(active(Tile), Tile);
    assert(!hit(BothHit));
    refresh(p);
    auto one = active(Tile);
    converted(one, Tile);
    ++p.file;
    refresh(p);  // another ut in the same second
    auto two = active(Uncompressed);
    assert(one != two && old != two);
    converted(two, Uncompressed);
    converted(one, Tile);
    assert(!hit(BothHit));
    ++p.nanos;
    refresh(p);
    auto now = active(Live);
    assert(now && now != two);
    glassClock += 30;
    assert(!active(Live));
    glassClock = p.stamp - 1;
    assert(!active(Live));
    glassClock = p.stamp + 29;

    unsigned passed = 0;
    for (uint16_t fmt : {NM_FMT_R8_UNORM, NM_FMT_RG8_UNORM, NM_FMT_RGBA8_UNORM,
                         NM_FMT_BGRA8_UNORM, NM_FMT_BGR10A2_UNORM, NM_FMT_RGBA16_FLOAT}) {
        for (unsigned w : {16, 31, 46, 128, 211, 384, 1024, 2944}) {
            for (unsigned h : {16, 33, 64, 95, 512, 1840}) {
                NmA740Ubwc4Layout ubwc{};
                NmA740Tiled63Layout tiled{};
                if (nm_a740_compute_ubwc4_layout(w, h, fmt, 1, 1, 1, &ubwc) != NM_EMIT_OK) continue;
                assert(nm_a740_compute_tiled63_layout(w, h, fmt, 1, 1, &tiled) == NM_EMIT_OK);
                MTLTextureDescriptor d;
                d.width = w;
                d.height = h;
                bool fits = tiled.total_bo_bytes <= ubwc.total_bo_bytes;
                assert(heap(&d, fmt, ubwc.total_bo_bytes, fits) == (fits ? now : 0));
                assert(heap(&d, fmt, tiled.total_bo_bytes - 1, false) == 0);
                assert(standalone(&d, fmt, true) == (fits ? now : 0));
                assert(!standalone(&d, fmt, false));
                NmA740TextureDescParams params{};
                params.gpu_va = 0x2000000u;
                params.width = w;
                params.height = h;
                params.depth_or_layers = params.mip_levels = params.sample_count = 1u;
                params.pixel_format = fmt;
                params.layout = NM_LAYOUT_TILED_6_3;
                params.tex_type = NM_A740_TEX_2D;
                params.stride_bytes = tiled.pixel_pitch;
                params.array_pitch_bytes = tiled.layer_size;
                Words cached{};
                assert(nm_a740_pack_texture_descriptor(&params, cached.data()) == NM_EMIT_OK);
                assert(cached[3] & A6XX_TEX_MEMOBJ_3_TILE_ALL);
                NMV2Texture t{&d, fmt};
                Words alt = t.copy(cached);
                assert(!(alt[3] & A6XX_TEX_MEMOBJ_3_TILE_ALL));
                alt[3] |= A6XX_TEX_MEMOBJ_3_TILE_ALL;
                assert(cached == alt);
                for (bool *flag : {&t._parentTexture, &t._parentBuffer, &t._iosurface,
                                   &t._iosurfaceRoot, &t._iosurfaceShadowRoot, &t._hasMipLayout}) {
                    *flag = true;
                    assert(cached == t.copy(cached));
                    *flag = false;
                }
                for (auto value : {NM_LAYOUT_LINEAR, NM_LAYOUT_UBWC_4}) {
                    t._layout = value;
                    assert(cached == t.copy(cached));
                }
                t._layout = NM_LAYOUT_TILED_6_3;
                for (unsigned *field : {&d.storageMode, &d.textureType, &d.usage, &d.mipmapLevelCount,
                                        &d.sampleCount, &d.width, &d.height}) {
                    auto original = *field;
                    *field = 0;
                    assert(cached == t.copy(cached) && !heap(&d, fmt, ubwc.total_bo_bytes, false));
                    *field = original;
                }
                d.usage |= 16u;
                assert(!heap(&d, fmt, ubwc.total_bo_bytes, false));
                ++passed;
            }
        }
    }
    assert(passed >= 100 && !hit(BothHit));
    std::array<std::thread, 8> threads;
    for (auto &thread : threads) thread = std::thread([&] { converted(now, Uncompressed); });
    for (auto &thread : threads) thread.join();
    assert(hit(BothHit));
    publish(0, send);
    assert(!messages);
    publish(42, send);
    publish(42, send);
    assert(messages == 0x3fu);
    refresh({});
    assert(!active(Live));
    MTLTextureDescriptor d;
    assert(!standalone(&d, NM_FMT_BGRA8_UNORM, true));
    assert(!heap(&d, NM_FMT_BGRA8_UNORM, 1000000, false));
    printf("PASS %u UBWC/TILE6_3 layouts, heap reservation, single TILE_ALL bit, 30s expiry, generation isolation\n", passed);
}

// Exercise the actual generated family decisions, including the distinction
// between the WS Apple4 marker and the ordinary app Metal3 marker.
struct State { unsigned _acceleratorPort = 42; };
static State *nm_v2_state(State *self) { return self; }
static void yoga_plugin_progress(unsigned port, unsigned step) { send(port, step); }
enum { NO = 0, MTLArgumentBuffersTier1 = 1, MTLArgumentBuffersTier2 = 2 };
static unsigned tier(State *self) {
#include "tier.inc"
}
static bool metal3(State *self) {
#include "metal3.inc"
    return true;
}
static bool apple4(State *self, bool upstream) {
#include "wsapple4.inc"
    return upstream;
}

void testLaunch(unsigned expected) {
    auto p = readPreference();
    const bool ws = expected & Window;
    const char *owner = ws ? "WindowServer" : "System Settings";
    glassClock = p.stamp + 299;
    assert(p.mode == expected);
    for (auto name : {"WindowServer Helper", "Dock", "Finder", "airportd", "Terminal", "System Settings Helper"})
        assert(!select(name).mode);
    assert(!select(ws ? "System Settings" : "WindowServer").mode);
    assert(!observed.load());
    for (auto name : {"System Settings", "KeyboardSetupAssistant", "TextEdit", "Calculator"})
        assert(select(name).mode == (ws ? 0u : expected));
    start(owner, 42, send);
    assert(resets == unsigned(ws));
    assert(app() == expected);
    assert(!waiting(p));
    if (ws) {
        auto replacement = p;
        ++replacement.file;
        assert(waiting(replacement));
        replacement = p;
        ++replacement.nanos;
        assert(waiting(replacement));
    }
    refresh(p);
    assert(!active(Live));
    glassClock++;
    assert(!select(owner).mode);
    start(owner, 42, send);
    assert(resets == unsigned(ws));
    assert(app() == expected);
    // A later live request cannot reconfigure the compiler or caps.
    refresh({Live, glassClock});
    assert(active(Live) && app() == expected);
    refresh({});
    State device;
    assert(tier(&device) == (expected & Caps ? MTLArgumentBuffersTier1 : MTLArgumentBuffersTier2));
    assert(hit(Tier1Reported) == bool(expected & Caps));
    assert(metal3(&device) == !(expected & Caps));
    assert(hit(FamilySuppressed) == (!ws && bool(expected & Caps)));
    assert(apple4(&device, ws) == (ws && !(expected & Caps)));
    assert(hit(FamilySuppressed) == bool(expected & Caps));
    assert(hit(CapsSelected) == bool(expected & Caps));
    assert(hit(EarlySelected) == bool(expected & Early));
    assert(hit(FineSelected) == bool(expected & Fine));
    assert(hit(MesaSelected) == bool(expected & Mesa));
    assert(!hit(MesaEntered));
    assert(yoga_mesa_ab() == int(bool(expected & Mesa)));
    assert(hit(MesaEntered) == bool(expected & Mesa));
    assert(!active(Live));
    auto rev = std::string(nm_air_compiler_revision());
    assert(rev.ends_with("-yib9"));
    assert((rev.find("-ab161-" + std::to_string(expected)) != std::string::npos) == bool(expected));
    assert((rev.find("-a740ep") != std::string::npos) == bool(expected & Early));
    uint8_t sample[16] = {42};
    NmAirCompileRequest request{};
    request.function_name = "rounded";
    request.bitcode_bytes = sample;
    request.bitcode_size = sizeof(sample);
    NmAirCacheKey key{};
    assert(nm_air_cache_compute_key(NM_AIR_CHIP_ADRENO_X185, &request, &key) == NM_AIR_OK);
    publish(42, send);
    assert(messages == observed.load());
    printf("profile %u key=%s\n", expected, key.hex);
}
