# SPDX-License-Identifier: MIT
"""Opt-in X1-85 experiments. Keep layout choices local to each allocation."""
from pathlib import Path


def edit(path, pairs):
    source = text = path.read_text(encoding="utf-8")
    for anchor, after in pairs:
        if text.count(after) == 1:
            continue
        if text.count(anchor) != 1:
            raise ValueError(f"Review NativeMetal input {path.name}: {anchor[:80]}")
        text = text.replace(anchor, after)
    if text != source:
        path.write_bytes(text.encode())


# Exclude 3D/array, MSAA, child views, imports, depth and compressed formats.
# Use the actual descriptor instead of inferring privacy from its GPU VA.
PRIVATE = '''static inline bool yoga_private_rt(MTLTextureDescriptor *desc, uint16_t fmt) {
    return desc.storageMode == MTLStorageModePrivate &&
        desc.textureType == MTLTextureType2D && (desc.usage & MTLTextureUsageRenderTarget) &&
        desc.mipmapLevelCount == 1 && desc.sampleCount == 1 &&
        desc.width >= 16 && desc.height >= 16 &&
        !nm_v2_is_depth_stencil_format(fmt) && !nm_v2_is_bc_format(fmt);
}

'''

TILE_COPY = '''// Apply only to freshly written bindless table entries. Both the texture
// descriptor cache and the persistent Tier-2 gpuResourceID slot stay pristine.
static inline void yoga_tile_copy(__unsafe_unretained NMV2Texture *tex, uint32_t *word) {
    if (tex->_layout != NM_LAYOUT_TILED_6_3) return;
    const auto token = yoga_glass::active(yoga_glass::Tile);
    if (!token || !(word[3] & 0x08000000u) || tex->_parentTexture || tex->_parentBuffer ||
        tex->_iosurface || tex->_iosurfaceRoot || tex->_iosurfaceShadowRoot ||
        tex->_rootRes.token_id || tex->_hasMipLayout || tex->_hwDescMips ||
        tex->_hwDescWidth || tex->_hwDescHeight ||
        !yoga_private_rt(tex->_desc, tex->_nmPixelFormat)) return;
    word[3] &= ~0x08000000u; // A6XX_TEX_MEMOBJ_3_TILE_ALL
    yoga_glass::converted(token, yoga_glass::Tile);
}

'''

# Only proceed when the original allocation actually qualified for UBWC.
# The slot remains the same size and alignment even across a timed switch.
SUBSTITUTE = '''static inline uint64_t yoga_substitute_rt(MTLTextureDescriptor *desc, uint16_t fmt,
                                           uint64_t reserved, NmA740Tiled63Layout &tiled) {
    const auto token = yoga_glass::active(yoga_glass::Uncompressed);
    if (!token || !yoga_private_rt(desc, fmt) ||
        nm_v2_has_16bit_tiled63_view_hazard(desc, fmt)) return 0;
    if (nm_a740_compute_tiled63_layout((uint32_t)desc.width, (uint32_t)desc.height, fmt,
                                       1u, 1u, &tiled) != NM_EMIT_OK ||
        tiled.total_bo_bytes > reserved) return 0;
    return token;
}

'''

HEAP = '''    // Do not change the size query, placement, or alias reclaim range.
    NmA740Tiled63Layout yogaTiled{};
    const uint64_t yogaHeap = heapColorLayout == NM_LAYOUT_UBWC_4 && !hasUbwcMip
        ? yoga_substitute_rt(desc, fmt, totalBytes, yogaTiled) : 0u;
    if (yogaHeap) {
        layout = NM_LAYOUT_TILED_6_3;
        pitch = yogaTiled.pixel_pitch;
        layerSizeBytes = yogaTiled.layer_size;
    }
'''

OWNED_ORIGINAL = '''    if (ubwcEligible &&
        nm_a740_compute_ubwc4_layout((uint32_t)desc.width, (uint32_t)desc.height, fmt,
                                     (uint32_t)sampleCount, 1, (uint32_t)layers, &ubwc) == NM_EMIT_OK) {'''
OWNED = '''    const BOOL yogaUbwcFits = ubwcEligible &&
        nm_a740_compute_ubwc4_layout((uint32_t)desc.width, (uint32_t)desc.height, fmt,
                                     (uint32_t)sampleCount, 1, (uint32_t)layers, &ubwc) == NM_EMIT_OK;
    NmA740Tiled63Layout yogaTiled{};
    const uint64_t yogaOwned = yogaUbwcFits
        ? yoga_substitute_rt(desc, fmt, ubwc.total_bo_bytes, yogaTiled) : 0u;
    if (yogaUbwcFits && !yogaOwned) {'''

FAMILY = '''            if (yoga_glass::app() & yoga_glass::Caps) {
                if (!(yoga_glass::app() & yoga_glass::Window)) {
                    yoga_glass::mark(yoga_glass::FamilySuppressed);
                    auto *st = nm_v2_state(self);
                    if (st) yoga_glass::publish(st->_acceleratorPort, yoga_plugin_progress);
                }
                return NO;
            }
'''


APPLE4 = '''            if ((yoga_glass::app() & (yoga_glass::Window | yoga_glass::Caps)) ==
                (yoga_glass::Window | yoga_glass::Caps)) {
                yoga_glass::mark(yoga_glass::FamilySuppressed);
                auto *st = nm_v2_state(self);
                if (st) yoga_glass::publish(st->_acceleratorPort, yoga_plugin_progress);
                return NO;
            }
'''


def patch(nm: Path):
    objc = nm / "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm"
    device = "    nm_v2_device_get_info(_dev, &_devInfo);"
    pack = "- (BOOL)_packA740Descriptor:(uint32_t[16])outDwords {"
    compute = '            }\n            if (_pipeline->_mipWriteSlotCount > 0u && _pipeline->_mipWriteTexIndex == t) {'
    graphics = '                if (packedOk) {\n                    markWritten(tdSlot);'
    mip = '                            lastValidSlot = dstSlot;'
    hazard = "static inline BOOL nm_v2_small_cs_tile63_enabled(uint32_t chipId) {"
    placement = "    uint64_t off = 0;\n    if (![self _allocateOffset:&off size:totalBytes align:align"
    allocated = '    nm_v2_log_tex_layout("heap", desc, fmt, layout, totalBytes);'
    owned = "    if (nm_v2_tiled63_mips_enabled(chipId) && sampleCount == 1 && !is3D && mips == 1 && layers == 1 &&"
    done = '                nm_v2_log_tex_layout("st_t63", desc, fmt, NM_LAYOUT_TILED_6_3, tiled.total_bo_bytes);\n                return tex;\n            }\n        }\n    }\n    const uint32_t alignedW = isBc'
    tier = "static inline BOOL nm_v2_tier2_argbuf_enabled(id<MTLDevice> airDev) {"
    metal = "        case MTLGPUFamilyMetal3: {\n#if TARGET_OS_OSX\n"
    apple4 = "        case MTLGPUFamilyApple4: {\n"
    complete = "        if (ast == NM_AIR_ERR_MISSING_LINKED_FUNCTION && allowDeferOnMissingLinked &&"
    edit(objc, [
        ("#include <atomic>", '#include <atomic>\n#include "../../YogaGlass.h"'),
        (device, device + '''
#if TARGET_OS_OSX && !defined(NM_V2_HOST_TEST)
    if (_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID) {
        yoga_glass::start(getprogname());
        yoga_glass::publish(_acceleratorPort, yoga_plugin_progress);
    }
#endif'''),
        (pack, PRIVATE + TILE_COPY + pack),
        (compute, '''            } else {
                yoga_tile_copy(tex, slotPtr(tdSlot));
''' + compute),
        (mip, '                            if (!m) yoga_tile_copy(tex, slotPtr(dstSlot));\n' + mip),
        (graphics, graphics.replace('markWritten(tdSlot);', 'yoga_tile_copy(tex, dstDesc);\n                    markWritten(tdSlot);')),
        (hazard, SUBSTITUTE + hazard),
        (placement, HEAP + placement),
        (allocated, allocated + "\n    if (yogaHeap) yoga_glass::converted(yogaHeap, yoga_glass::Uncompressed);"),
        (OWNED_ORIGINAL, OWNED),
        (owned, owned.replace("nm_v2_tiled63_mips_enabled(chipId)", "(yogaOwned || nm_v2_tiled63_mips_enabled(chipId))")),
        (done, '                if (yogaOwned) yoga_glass::converted(yogaOwned, yoga_glass::Uncompressed);\n' + done),
        (tier, tier + "\n    if (yoga_glass::app() & yoga_glass::Caps) return NO;"),
        ("- (MTLArgumentBuffersTier)argumentBuffersSupport { return MTLArgumentBuffersTier2; }",
         '''- (MTLArgumentBuffersTier)argumentBuffersSupport {
    if (yoga_glass::app() & yoga_glass::Caps) {
        yoga_glass::mark(yoga_glass::Tier1Reported);
        auto *st = nm_v2_state(self);
        if (st) yoga_glass::publish(st->_acceleratorPort, yoga_plugin_progress);
        return MTLArgumentBuffersTier1;
    }
    return MTLArgumentBuffersTier2;
}'''),
        # Keep Apple3's suppression of the periodic QuartzCore finish.
        # Bit 12 records the Apple4 blur query in WS, Metal3 in apps.
        (metal, metal + FAMILY),
        (apple4, apple4 + APPLE4),
        (complete, '''        if (ast == NM_AIR_OK && yoga_glass::app()) {
            if ((yoga_glass::app() & yoga_glass::Fine) &&
                (compiled.reflection.flags & NM_AIR_REFL_YOGA_FINE_FS))
                yoga_glass::mark(yoga_glass::FineEmitted);
            yoga_glass::publish(st->_acceleratorPort, yoga_plugin_progress);
        }
''' + complete),
    ])

    src = nm / "cpp/air-to-nir/src"
    header = '#include "air_to_nir_internal.hpp"'
    for name in ("air_to_nir.cpp", "air_to_nir_cabi.cpp", "ir3_pipeline.cpp"):
        edit(src / name, [(header, header + '\n#include "../../../YogaGlass.h"')])
    early = '        const char *e = std::getenv("NM_AIR_A740_EARLY_PREAMBLE");'
    fine = 'const char *e = std::getenv("NM_AIR_FORCE_FINE_DERIV");'
    # The upstream shfl path already tests s_force_fine. Drive both it and
    # AIR lowering from exactly the same immutable process setting.
    for name, indent in (("air_to_nir.cpp", 16), ("ir3_pipeline.cpp", 8)):
        edit(src / name, [(fine, 'if (yoga_glass::app() & yoga_glass::Fine) return true;\n' + ' ' * indent + fine)])
    context = "    ctx->dev_info_gfx = ctx->dev_info;"
    tag = '        if (force_fine_deriv) tag += "-finederiv";'
    edit(src / "air_to_nir_cabi.cpp", [
        ('#include "../../../YogaGlass.h"', '''#include "../../../YogaGlass.h"

extern "C" int yoga_mesa_ab(void) {
    if (!(yoga_glass::app() & yoga_glass::Mesa)) return 0;
    yoga_glass::mark(yoga_glass::MesaEntered);
    return 1;
}'''),
        ('if (legacy_v34_revision()) {', 'if (!yoga_glass::app() && legacy_v34_revision()) {'),
        (early, '        if (yoga_glass::app() & yoga_glass::Early) return true;\n' + early),
        (context, '''    if (is_x185 && (yoga_glass::app() & yoga_glass::Early) && ctx->dev_info.props.has_early_preamble)
        yoga_glass::mark(yoga_glass::EarlyEnabled);
''' + context),
        (tag, '''        if (const auto profile = yoga_glass::app()) tag += "-ab161-" + std::to_string(profile);
''' + tag),
    ])
