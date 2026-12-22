#!/usr/bin/env python3
"""Build standalone macOS 27.3 UniXNU/NativeMetal (NativeAdrenoMetalV2: AIR->NIR->IR3 + PM4, zero Vulkan/Turnip)
for Adreno X1-85 (0x43050c01) + NGPUADD2 gpuaddon + 4-module TrustCache."""
import argparse
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

# Exact, unchanged Static + System + App 3-module TrustCache bundle from 26C5035r Erase identity.
BASE_TRUST_SHA256 = '002db2e6ee9000c891bad43247bfa9c55ad6d3b2ee62e6c0b9e1965e78926da6'

# Pinned standalone UniXNU/NativeMetal (zero metal2vulkan, zero Vulkan/Turnip runtime, zero libLLVM).
NATIVEMETAL_PIN = {
    'repository': 'https://github.com/UniXNU/NativeMetal.git',
    'commit': '24d15979cf470f90b312c2c5db42f41a80638e0b',
}
# Includes the A740 overlap flush, descriptor restore after an IB split, and
# matching CPU/PM4 UBWC 4.0 metadata initialization for eight-byte formats.
PM4_SOURCES = (
    'src/ib_writer.cpp',
    'src/emitter.cpp',
    'src/sysmem_3d.cpp',
    'src/gmem_a740.cpp',
    'src/ubwc_a740.cpp',
    'src/descriptors_a740.cpp',
)

AIR_SOURCES = (
    'mtlb_parser.cpp',
    'bitcode_reader.cpp',
    'air_metadata.cpp',
    'air_to_nir.cpp',
    'ir3_pipeline.cpp',
    'air_to_nir_cabi.cpp',
    'air_cache.cpp',
)

# Static Mesa NIR + freedreno IR3 compiler archives ONLY (no Vulkan/Turnip runtime).
MESA_COMPILER_LIBS = (
    'src/freedreno/ir3/libfreedreno_ir3.a',
    'src/freedreno/isa/libir3encode.a',
    'src/freedreno/isa/libir3decode.a',
    'src/freedreno/common/libfreedreno_common.a',
    'src/compiler/nir/libnir.a',
    'src/compiler/isaspec/libisaspec.a',
    'src/compiler/libcompiler.a',
    'src/util/libmesa_util.a',
    'src/c11/impl/libmesa_util_c11.a',
    'src/util/libmesa_util_simd.a',
    'src/util/blake3/libblake3.a',
)

PAC_RENAMES = {
    '_pthread_create': '_nmb_pac_pthread_create',
    '__tlv_atexit': '_nmb_pac_tlv_atexit',
    '_atexit': '_nmb_pac_atexit',
    '___cxa_atexit': '_nmb_pac_cxa_atexit',
    '__dyld_register_func_for_add_image': '_nmb_pac_dyld_register_func_for_add_image',
    '__Unwind_Backtrace': '_nmb_pac_Unwind_Backtrace',
    '_dlsym': '_nmb_pac_dlsym',
}


def run(*cmd, **kwargs):
    print('+', ' '.join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], check=True, **kwargs)


def checkout(path: Path, pin: dict) -> bool:
    if not path.exists():
        path.mkdir(parents=True, exist_ok=True)
        run('git', 'init', '-q', path)
        run('git', '-C', path, 'fetch', '--depth=1', pin.get('mirror', pin['repository']), pin['commit'])
        run('git', '-C', path, 'checkout', '--detach', 'FETCH_HEAD')
        return True
    rev = subprocess.check_output(['git', '-C', str(path), 'rev-parse', 'HEAD'], text=True).strip()
    if rev != pin['commit']:
        raise SystemExit(f'{path}: revision {rev} differs from pin {pin["commit"]}')
    return False


def replace_once(path: Path, old: str, new: str) -> None:
    text = path.read_text()
    if new in text:
        return
    if text.count(old) != 1:
        raise SystemExit(f'Expected 1 match in {path} for:\n{old}')
    path.write_text(text.replace(old, new, 1))


def patch_yoga_presentation(objc: Path) -> None:
    """Keep the Yoga linear DPU/GOP path independent of mobile CA and UBWC tags."""
    # No CAWindowServerDisplay method replacements. With both hook flags false,
    # upstream commit waits for scheduling of direct external IOSurface writes.
    replace_once(objc, '__attribute__((constructor)) static void nm_v2_init_ca_pacing_from_bootargs(void) {',
                 '[[maybe_unused]] static void nm_v2_init_ca_pacing_from_bootargs(void) {')
    # Yoga VIG and GOP both require linear storage. Never negotiate the mobile
    # board's companion UBWC surfaces.
    start = 'static inline int nm_v2_dpu_ubwc_scanout_mode(void) {'
    text = objc.read_text()
    if text.count(start) != 1:
        raise SystemExit('Unexpected NativeMetal DPU negotiation function')
    begin = text.index(start)
    end = text.index('\n}', begin) + 2
    replace_once(objc, text[begin:end], start + '''
    return 0; // Yoga GOP and linear VIG scanout
}

static inline bool yoga_has_mobile_dpu_layout(IOSurfaceRef surface) {
    CFTypeRef tag = IOSurfaceCopyValue(surface, CFSTR("Opd2404UbwcSurfId"));
    if (!tag) tag = IOSurfaceCopyValue(surface, CFSTR("Opd2404Ubwc4"));
    if (!tag) return false;
    CFRelease(tag);
    nm_v2_oslog_err("iosurface_unsupported_mobile_dpu_layout");
    return true;
}''')
    # Mode 0 still allows readers to follow old mobile DPU tags and writers
    # to discard them. Reject such surfaces before either import or mapping.
    for anchor in ('    if (!st || !st->_dev || !iosurface) return nil;',
                   '    const OSType surfFourCC = IOSurfaceGetPixelFormat(iosurface);',
                   '    if ((planeCount == 0 && plane != 0) || (planeCount > 0 && plane >= planeCount)) return nil;'):
        replace_once(objc, anchor, anchor + '\n    if (yoga_has_mobile_dpu_layout(iosurface)) return nil;')
    replace_once(objc, '        if (geomUbwcScanoutEligible &&\n',
                 '        if (geomUbwcScanoutEligible && nm_v2_dpu_ubwc_scanout_mode() != 0 &&\n')


def patch_yoga_sampler(objc: Path) -> None:
    """Match AIR's linear fallback for cubic and honor clampToZero."""
    # The packer exposes nearest and linear. Do not enable a hardware cubic
    # mode without a weights table, or let linear turn into aniso in the packer.
    anchor = '''    sp.lod_max_clamp = 1000.0f;
    if (descriptor) {'''
    replace_once(objc, anchor, '''    sp.lod_max_clamp = 1000.0f;
    NMV2DeviceState *yogaCubic = nullptr;
    if (descriptor) {''')
    replace_once(objc, '''        if ((NSUInteger)descriptor.minFilter == 2u || (NSUInteger)descriptor.magFilter == 2u) {
            NM_V2_NOTE_UNSUPPORTED("cubic filtering approximated by nearest");
        }
        sp.min_filter = (descriptor.minFilter == MTLSamplerMinMagFilterLinear)
            ? NM_A740_FILTER_LINEAR : NM_A740_FILTER_NEAREST;
        sp.mag_filter = (descriptor.magFilter == MTLSamplerMinMagFilterLinear)
            ? NM_A740_FILTER_LINEAR : NM_A740_FILTER_NEAREST;''', '''        const auto yogaMin = (NSUInteger)descriptor.minFilter;
        const auto yogaMag = (NSUInteger)descriptor.magFilter;
        if (yogaMin == 2u || yogaMag == 2u) {
            if (TARGET_OS_OSX && descriptor.maxAnisotropy <= 1u) {
                NMV2DeviceState *st = nm_v2_state(self);
                const char *prog = getprogname();
                if (st && nm_v2_state_chip_id(st) == NM_ADRENO_X185_CHIP_ID &&
                    prog && strcmp(prog, "WindowServer") == 0) yogaCubic = st;
            }
            NM_V2_NOTE_UNSUPPORTED(yogaCubic ? "cubic filtering approximated by linear" :
                                               "cubic filtering approximated by nearest");
        }
        sp.min_filter = (yogaMin == MTLSamplerMinMagFilterLinear || (yogaCubic && yogaMin == 2u))
            ? NM_A740_FILTER_LINEAR : NM_A740_FILTER_NEAREST;
        sp.mag_filter = (yogaMag == MTLSamplerMinMagFilterLinear || (yogaCubic && yogaMag == 2u))
            ? NM_A740_FILTER_LINEAR : NM_A740_FILTER_NEAREST;''')
    anchor = '''    s->_params = sp;
    s->_hasParams = YES;'''
    replace_once(objc, anchor, '''    if (yogaCubic) yoga_ws_once(yogaCubic->_acceleratorPort, 20u);
''' + anchor)
    replace_once(objc, '''        sp.addr_s = nm_v2_map_sampler_addr(descriptor.sAddressMode);
        sp.addr_t = nm_v2_map_sampler_addr(descriptor.tAddressMode);
        sp.addr_r = nm_v2_map_sampler_addr(descriptor.rAddressMode);''', '''
        const auto yogaS = descriptor.sAddressMode;
        const auto yogaT = descriptor.tAddressMode;
        const auto yogaR = descriptor.rAddressMode;
        sp.addr_s = nm_v2_map_sampler_addr(yogaS);
        sp.addr_t = nm_v2_map_sampler_addr(yogaT);
        sp.addr_r = nm_v2_map_sampler_addr(yogaR);''')
    replace_once(objc, '        sp.border_color = nm_v2_map_sampler_border(descriptor.borderColor);', '''
        // A7xx has one fast border color shared by S/T/R. Preserve it
        // whenever an axis explicitly uses clampToBorderColor, including
        // mixed-axis descriptors. Missing alpha is supplied by the view.
        const bool yogaZero = yogaS == MTLSamplerAddressModeClampToZero ||
                              yogaT == MTLSamplerAddressModeClampToZero ||
                              yogaR == MTLSamplerAddressModeClampToZero;
        const bool yogaBorder = yogaS == MTLSamplerAddressModeClampToBorderColor ||
                                yogaT == MTLSamplerAddressModeClampToBorderColor ||
                                yogaR == MTLSamplerAddressModeClampToBorderColor;
        sp.border_color = yogaZero && !yogaBorder
            ? static_cast<uint32_t>(NM_A740_BORDER_TRANSPARENT_BLACK)
            : nm_v2_map_sampler_border(descriptor.borderColor);''')


def patch_yoga_imageblock(nm: Path) -> None:
    """Limit WindowServer Apple4 and fix partial-group slice copies on X1-85."""
    air = nm / 'cpp/air-to-nir/src'
    ir = air / 'ir3_pipeline.cpp'
    replace_once(ir, 'bool parallelize_single_lane_imageblock_writes(nir_shader *nir) {',
                 'bool parallelize_single_lane_imageblock_writes(nir_shader *nir, uint32_t chip_id) {')
    # Carry one reflection bit to the dispatch observer, including on an AIR
    # cache hit. It never becomes a PM4 flag or changes the reflection size.
    header = air.parent / 'include/air_to_nir/air_to_nir_cabi.h'
    anchor = '    NM_AIR_REFL_CS_WGS_LOOP        = 1u << 28,'
    replace_once(header, anchor, '    NM_AIR_REFL_YOGA_SLICE         = 1u << 29,\n' + anchor)
    replace_once(ir, 'bool *out_used_shfl_deriv = nullptr) {',
                 'bool *out_used_shfl_deriv = nullptr, bool *yoga_slice = nullptr) {')
    replace_once(ir, 'if (parallelize_single_lane_imageblock_writes(nir)) {',
                 '''if (parallelize_single_lane_imageblock_writes(nir, chip_id)) {
            if (yoga_slice && chip_id == NM_AIR_CHIP_ADRENO_X185) *yoga_slice = true;''')
    replace_once(ir, '    bool used_shfl_deriv = false;',
                 '    bool yoga_slice = false;\n    bool used_shfl_deriv = false;')
    replace_once(ir, 'chip_id, &used_shfl_deriv)) {', 'chip_id, &used_shfl_deriv, &yoga_slice)) {')
    replace_once(ir, '    refl.idiv_ubo_count = ubo_div_refl.idiv_ubo_count;',
                 '''    if (yoga_slice) refl.flags |= NM_AIR_REFL_YOGA_SLICE;
    refl.idiv_ubo_count = ubo_div_refl.idiv_ubo_count;''')
    # dpWords[4:7] carries the exact dispatchThreads grid. ThreadPosInGrid
    # and all other shaders must keep the nominal group size. Only the
    # two cooperative copy loops distribute work among the active lanes.
    anchor = '''            nir_def *wgs = nir_load_workgroup_size(&b);
            nir_def *lid_x = nir_channel(&b, lid, 0);'''
    replace_once(ir, anchor, '''            nir_def *wgs = nir_load_workgroup_size(&b);
            if (chip_id == NM_AIR_CHIP_ADRENO_X185) {
                nir_def *grid = nir_load_base_workgroup_id(&b, 32);
                nir_def *start = nir_imul(&b, nir_load_workgroup_id(&b), wgs);
                nir_def *remain = nir_isub(&b, grid, start);
                // Uniform and indirect dispatches supply zero grid dimensions.
                wgs = nir_bcsel(&b, nir_ult(&b, start, grid), nir_umin(&b, wgs, remain), wgs);
            }
            nir_def *lid_x = nir_channel(&b, lid, 0);''')
    # Both the disk cache and the seed-pack lookup use this revision. A local
    # checkout at the same pin can already contain the #141 adapter.
    cabi = air / 'air_to_nir_cabi.cpp'
    old_rev = '    static const std::string yogaRev = sRev + "-yib1";\n    return yogaRev.c_str();'
    versions = tuple(old_rev.replace('-yib1', f'-yib{i}') for i in (1, 2, 3))
    prior = next((rev for rev in versions if rev in cabi.read_text()), '    return sRev.c_str();')
    replace_once(cabi, prior, old_rev.replace('-yib1', '-yib4'))

    objc = nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm'
    anchor = '        if (r.flags & NM_AIR_REFL_CS_WGS_LOOP) fn->_shaderFlags |= 1u << 8;'
    replace_once(objc, anchor, anchor + '''
        if (r.flags & NM_AIR_REFL_YOGA_SLICE) fn->_shaderFlags |= 1u << 9;''')
    # Report each condition just once per process using the existing
    # diagnostic open. Never record shader names, pixels or GPU addresses.
    anchor = 'static inline BOOL nm_v2_is_window_server_proc(void) {'
    replace_once(objc, anchor, '''static void yoga_plugin_progress(io_service_t, uint32_t);
static void yoga_ws_once(io_service_t port, uint32_t milestone) {
    static uint32_t seen = 0;
    const uint32_t bit = 1u << (milestone - 1u);
    if (!port || (__atomic_load_n(&seen, __ATOMIC_RELAXED) & bit)) return;
    if (!(__atomic_fetch_or(&seen, bit, __ATOMIC_RELAXED) & bit))
        yoga_plugin_progress(port, milestone);
}

''' + anchor)
    begin = '''            if (sWsApple4) {
                NMV2DeviceState *st = nm_v2_state(self);
'''
    end = '''                if (st) yoga_ws_once(st->_acceleratorPort, 5u);
            }
            return sWsApple4;'''
    gate = '''#if TARGET_OS_OSX
                // sWsApple4 also includes backboardd. Select the multipass
                // backdrop path only in WindowServer on this specific device.
                const char *prog = getprogname();
                if (st && nm_v2_state_chip_id(st) == NM_ADRENO_X185_CHIP_ID &&
                    prog && strcmp(prog, "WindowServer") == 0) {
                    yoga_ws_once(st->_acceleratorPort, 13u);
                    return NO;
                }
#endif
'''
    anchor = begin + end if 'if (sWsApple4)' in objc.read_text() else '            return sWsApple4;'
    replace_once(objc, anchor, begin + gate + end)
    anchor = '''        if (needCsBindless) {
            _csBindlessDirty = NO;
            _csDirtyBufMask &= ~(uint32_t)((uint64_t)csReflBufMask << openClShift);'''
    replace_once(objc, anchor, '''        if (_pipeline->_imageblockSampleBytes && nm_v2_is_window_server_proc()) {
            NMV2DeviceState *st = _cmdBuf->_deviceState;
            if (st) {
                const auto port = st->_acceleratorPort;
                yoga_ws_once(port, 6u);
                const bool tailX = llx && llx < threadsPerThreadgroup.width && llx < _blockWidth;
                const bool tailY = lly && lly < threadsPerThreadgroup.height && lly < _blockHeight;
                if (tailX) yoga_ws_once(port, 7u);
                if (tailY) yoga_ws_once(port, 8u);
                if (_pipeline->_function && (_pipeline->_function->_shaderFlags & (1u << 9))) {
                    yoga_ws_once(port, 9u);
                    if (tailX) yoga_ws_once(port, 10u);
                    if (tailY) {
                        yoga_ws_once(port, 11u);
                        const char *name = _pipeline->_function->_name.UTF8String;
                        if (name && (strstr(name, "blur") || strstr(name, "Blur") || strstr(name, "backdrop")))
                            yoga_ws_once(port, 12u);
                    }
                }
            }
        }
''' + anchor)


def patch_yoga_air_progress(objc: Path) -> None:
    """Observe verified AIR cache results after lookup and outside the compiler lock."""
    anchor = '        if (!cacheHit && haveKey && seedPack) {'
    replace_once(objc, anchor, '''        const bool yogaDiskHit = cacheHit;
        uint32_t yogaStoreMarker = 0u;
''' + anchor)
    replace_once(objc, '                    (void)nm_air_cache_store(cacheDir, &cacheKey, &compiled);',
                 '''                    const auto result = nm_air_cache_store(cacheDir, &cacheKey, &compiled);
                    // HIT on store means a competing temp-file writer, not a validated load.
                    if (result == NM_AIR_CACHE_STORED) yogaStoreMarker = 17u;
                    else if (result < 0) yogaStoreMarker = 18u;''')
    anchor = '''#else
        const char *cacheOnlyEnv = getenv("NATIVE_METAL_AIR_CACHE_ONLY");'''
    legacy = '''        if (TARGET_OS_OSX && cacheChipId == NM_ADRENO_X185_CHIP_ID) {
            const char *prog = getprogname();
            if (prog && strcmp(prog, "WindowServer") == 0) {
                const auto port = st->_acceleratorPort;
                if (!cacheDir) yoga_ws_once(port, 19u);
                if (cacheHit) yoga_ws_once(port, yogaDiskHit ? 14u : 15u);
                else if (ast == NM_AIR_OK) yoga_ws_once(port, 16u);
                if (yogaStoreMarker) yoga_ws_once(port, yogaStoreMarker);
            }
        }
''' + anchor
    marker = '                if (yogaStoreMarker) yoga_ws_once(port, yogaStoreMarker);'
    extended = legacy.replace(marker, marker + '''
                if (ast == NM_AIR_OK && (compiled.reflection.flags & NM_AIR_REFL_YOGA_TXF))
                    yoga_ws_once(port, 26u);''')
    replace_once(objc, legacy if legacy in objc.read_text() else anchor, extended)


def remove_yoga_144_blit(nm: Path) -> None:
    """Undo only the #144 adapter in a reused NativeMetal 24d15979 cache."""
    pm = nm / 'cpp/pm4-a740'
    header = pm / 'include/pm4_a740/ib_writer.hpp'
    writer = pm / 'src/ib_writer.cpp'
    objc = nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm'
    # IbWriter is pristine at #143. Require byte-identical recovery before
    # writing either file, including for scratch trees without a Git index.
    restored = {}
    for path, digest, old in (
        (header, '638eb9481b15fc858eee61da32e928e8fc39356d3de54eb9d5d8bb06385fba5f',
                 '398142abba12554862aa25815c4372156d1a7bebd2362f138c45b2a84232691a'),
        (writer, 'd2d33c38da28db7cb1b2e740b1f8a7fe84a31d61b5b975f179b17f2d15773b52',
                 '86eea979e4a3acd1c232b50856bc82157e56cfc68519d1f53691b25015a6b379'),
    ):
        text = path.read_text()
        actual = hashlib.sha256(text.encode()).hexdigest()
        if actual == digest:
            continue
        if actual != old:
            raise SystemExit(f'Unexpected IbWriter changes in {path}, use pristine NativeMetal 24d15979')
        if path == writer:
            text = re.sub(r'if \(limits_\.chip_id == NM_ADRENO_X185_CHIP_ID && yoga_segment_cp_blit_ &&\n'
                          r'.*?} else (?=if \(is_final_segment &&)', '', text, flags=re.S)
            text = re.sub(r'static std::atomic<bool> yoga_blit_published\{false\};\n'
                          r'.*?(?=NmEmitStatus IbWriter::finish\()', '', text, flags=re.S)
            text = text.replace(', bool yoga_blit_tail)', ')').replace(' !yoga_blit_tail &&', '')
            text = text.replace('(sSplitAllBarriers || yoga_blit_tail)', 'sSplitAllBarriers')
        else:
            text = text.replace(',\n                                      bool yoga_blit_tail = false);', ');')
        text = ''.join(line for line in text.splitlines(keepends=True)
                       if not any(key in line for key in ('yoga_segment_cp_blit_', 'yoga_batch_published_',
                                                          'yoga_blit_published.store')))
        if hashlib.sha256(text.encode()).hexdigest() != digest:
            raise SystemExit(f'Could not restore #143 IbWriter in {path}')
        restored[path] = text
    text = objc.read_text()
    if 'yoga_pm4_blit_published' in text:
        text = text.replace('extern "C" bool yoga_pm4_blit_published(void);\n', '')
        text = text.replace('                    if (yoga_pm4_blit_published()) yoga_ws_once(self->_acceleratorPort, 23u);\n', '')
        if 'yoga_pm4_blit_published' in text:
            raise SystemExit(f'Unexpected #144 blit marker in {objc}')
        restored[objc] = text
    for path, text in restored.items():
        path.write_text(text)


def patch_yoga_plugin_progress(objc: Path) -> None:
    """Record what ran in the actual NativeMetal accelerator initializer."""
    # Reuse periodic snapshots after successful commits. These counts only
    # advance on writer.finish() success. fb.sysmem_demoted is speculative.
    anchor = '''            nm_pm4_a740_get_pass_emit_stats(&ps);
            nm_pm4_a740_get_fb_guard_stats(&fb);'''
    legacy = anchor + '''
            if (TARGET_OS_OSX && self->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID) {
                const char *prog = getprogname();
                if (prog && strcmp(prog, "WindowServer") == 0) {
                    if (ps.gmem_emitted) yoga_ws_once(self->_acceleratorPort, 21u);
                    if (ps.sysmem_emitted) yoga_ws_once(self->_acceleratorPort, 22u);
                }
            }'''
    marker = '                    if (ps.sysmem_emitted) yoga_ws_once(self->_acceleratorPort, 22u);'
    extended = legacy.replace(marker, marker + '''
                    if (yoga_pm4_heap_alias_seen()) yoga_ws_once(self->_acceleratorPort, 24u);
                    if (yoga_deferred_lod_seen()) yoga_ws_once(self->_acceleratorPort, 25u);''')
    replace_once(objc, legacy if legacy in objc.read_text() else anchor, extended)
    include = '#include "YogaMetalOrder.h"'
    replace_once(objc, include, include + '''
extern "C" bool yoga_pm4_heap_alias_seen(void);
static bool yoga_deferred_lod_seen(void);''')
    header = '@implementation NativeAdrenoMetalDevice\n\n'
    method = '- (instancetype)initWithAcceleratorPort:(io_service_t)port {'
    helper = '''static void yoga_plugin_progress(io_service_t port, uint32_t milestone) {
#if TARGET_OS_OSX && !defined(NM_V2_HOST_TEST)
    if (!port) return;
    io_connect_t connection = 0;
    // Adreno consumes this diagnostic in newUserClient. No connection is
    // expected, and neither the result nor the diagnostics gate Metal.
    (void)IOServiceOpen(port, mach_task_self(), 0x41475900u | milestone, &connection);
    if (connection) (void)IOServiceClose(connection);
#else
    (void)port;
    (void)milestone;
#endif
}

'''
    # Each other initWithAcceleratorPort implementation remains untouched.
    text = objc.read_text()
    begin = text.index(header + method)
    end = text.index('\n@end', begin)
    original = text[begin:end]
    patched = helper + original
    for anchor, replacement in (
        (method, method + '\n    yoga_plugin_progress(port, 1u);'),
        ('    NMV2DeviceState *state = [[NMV2DeviceState alloc] initWithAcceleratorPort:port];',
         '    yoga_plugin_progress(port, 2u);\n'
         '    NMV2DeviceState *state = [[NMV2DeviceState alloc] initWithAcceleratorPort:port];'),
        ('    Class cls = nm_v2_metal_device_class();',
         '    yoga_plugin_progress(port, 3u);\n    Class cls = nm_v2_metal_device_class();'),
        ('    return (NativeAdrenoMetalDevice *)deviceObj;',
         '    yoga_plugin_progress(port, 4u);\n    return (NativeAdrenoMetalDevice *)deviceObj;'),
    ):
        if patched.count(anchor) != 1:
            raise SystemExit('Unexpected NativeMetal accelerator initializer near ' + anchor)
        patched = patched.replace(anchor, replacement, 1)
    if '    yoga_plugin_progress(port, 1u);' not in original:
        replace_once(objc, original, patched)


def patch_yoga_handoff(objc: Path) -> None:
    """Order direct producers before WindowServer/CA can hand off the surface."""
    # Adjacent callback logic adapted from sqlsec/Snapdragon-Hackintosh
    # f22a67cb653c86ba1e45dcdea689a32fc0e01817, prepare-frontend.py (MIT).
    # Copyright (c) 2026 sqlsec and the Snapdragon Hackintosh contributors.
    # Full notice in package/yoga-metal/LICENSE.sqlsec.
    header = Path(__file__).resolve().parents[1] / 'package/yoga-metal/YogaMetalOrder.h'
    shutil.copyfile(header, objc.with_name(header.name))
    anchor = '#include "NativeMetalXR10.h"'
    replace_once(objc, anchor, anchor + '\n#include "YogaMetalOrder.h"')
    anchor = '    uint64_t _issuedSubmitSeq;'
    replace_once(objc, anchor, '    yoga::metal::AdjacentWriter _yogaWriter;\n' + anchor)
    anchor = '    BOOL _hasShadowAtCommit;'
    replace_once(objc, anchor, '    BOOL _yogaDirectAtCommit;\n' + anchor)
    anchor = '            cb->_hasShadowAtCommit = hasShadow;'
    replace_once(objc, anchor, anchor + '''
            cb->_yogaDirectAtCommit = cb->_hasExternalIosurfaceWrite &&
                yoga::metal::writesSurface(cb->_curBatchDirectAccesses);''')

    # In 24d15979 the worker can submit several CBs together. Ignore these
    # groups and use the captured tail before its accesses are released.
    anchor = '''    BOOL needSchedDrainer = NO;
    NMV2_LOCK(self) {
        _resolvedCallbackQueue = cbQ;'''
    replace_once(objc, anchor, '    uint64_t yogaCallbackFence = 0;\n' + anchor + '''
        if (_queue) {
            const bool eligible = cbQ && cbQ == _queue->_callbackQueue &&
                !_queue->_rtCallbackExecutor && !coalescedFollowers.count &&
                !hasAnyPresent && !hasExistingError && !_error &&
                commitRc == NM_V2_OK && st && st->_dev && !tailReservationsHeld &&
                !tailExplicitShadowSyncs.count && !segs.count && !_hasEventWaits &&
                !_pendingEventSignals.count && !waits.count;
            const bool empty = !_hasGpuCommands && tailDirectAccesses.empty() &&
                !tailDeferredUboCopies.count && !_diagDrawCount && !_diagDispatchCount;
            yogaCallbackFence = _queue->_yogaWriter.advance(_submitSeq, submittedFence,
                eligible, _yogaDirectAtCommit, _scheduledHandlers.count != 0, empty);
        }''')
    anchor = '''        [self _markSubmitDoneWithQueue:cbQ];
        [self _runScheduledDrainerOnQueue:cbQ];'''
    replace_once(objc, anchor, anchor.replace('DrainerOnQueue:cbQ]', 'DrainerOnQueue:cbQ afterFence:yogaCallbackFence]'))
    anchor = '''    if (launchDrainer) {
        [self _runScheduledDrainerOnQueue:cbQ];'''
    replace_once(objc, anchor, anchor.replace('DrainerOnQueue:cbQ]', 'DrainerOnQueue:cbQ afterFence:0]'))
    replace_once(objc, '''- (void)_runScheduledDrainerOnQueue:(dispatch_queue_t)cbQ {
    void (^runBlock)(void) = ^{''', '''- (void)_runScheduledDrainerOnQueue:(dispatch_queue_t)cbQ afterFence:(uint64_t)producer {
    void (^runBlock)(void) = ^{
        // Only the built-in asynchronous FIFO callback queue can wait here.
        // A failed fence never advances GPU retirement or suppresses a handler.
        if (producer) {
            NMV2DeviceState *state = self->_deviceState ?: nm_v2_state(self->_device);
            const int32_t rc = state && state->_dev
                ? nm_v2_wait_fence(state->_dev, producer, nm_v2_fence_wait_timeout_ns())
                : NM_V2_ERR_BACKEND;
            if (rc != NM_V2_OK)
                nm_v2_oslog_err("yoga_callback_fence f=%llu rc=%d", (unsigned long long)producer, (int)rc);
        }''')
    anchor = '''                         _scheduledHandlers.count == 0 &&
                         _pendingEventSignals.count == 0 &&'''
    replace_once(objc, anchor, '''                         _scheduledHandlers.count == 0 &&
                         !_schedDispatchInFlight && !_schedDrainerActive &&
                         _pendingEventSignals.count == 0 &&''')

    # Plain commits already call waitUntilScheduled. For direct destinations
    # with shadow work/deferred UBOs wait only for the submission milestone.
    # No wait on a missing enqueue predecessor, handler, GPU or event.
    anchor = '''            [self waitUntilScheduled];
        }
        nm_v2_cpuprof_on_commit();'''
    replace_once(objc, anchor, '''            [self waitUntilScheduled];
        } else if (isWs && hasExtIosWrite && _hasShadowAtCommit &&
                   yoga::metal::needsSubmitWait(isWs, wsAsyncOk, _yogaDirectAtCommit,
                       _hasShadowAtCommit, hasPresentAtCommit, _waitFlagAtCommit,
                       _hasTailSignalsAtCommit, _hasSegmentsAtCommit, pthread_main_np() != 0,
                       tNMV2ActiveSubmitQueue || tNMV2ActiveCallbackQueue || [_queue _isOnSubmitQueue]) &&
                   !_submitDoneAtomic.load(std::memory_order_acquire)) {
            [_queue->_queueCond lock];
            const bool issued = _submitSeq != 0;
            [_queue->_queueCond unlock];
            if (issued) {
                NSDate *until = [NSDate dateWithTimeIntervalSinceNow:0.050];
                [_waitCond lock];
                while (!_submitDone) {
                    _waitCondWaiters += 1u;
                    BOOL woke = [_waitCond waitUntilDate:until];
                    _waitCondWaiters -= 1u;
                    if (!woke) break;
                }
                const bool timedOut = !_submitDone;
                [_waitCond unlock];
                if (timedOut) nm_v2_oslog_err("yoga_surface_submit_timeout");
            }
        }
        nm_v2_cpuprof_on_commit();''')


def patch_yoga_planes(objc: Path) -> None:
    """Use identical bounds and view formats for direct, shadow and sliced b3a8."""
    header = Path(__file__).resolve().parents[1] / "package/yoga-metal/YogaB3A8.h"
    shutil.copyfile(header, objc.with_name(header.name))
    anchor = 'static inline int nm_v2_dpu_ubwc_scanout_mode(void) {'
    replace_once(objc, anchor, '#include "YogaB3A8.h"\n\n' + anchor)

    # Keep NativeMetal's lock, view lifetime and direct/shadow selection. A
    # missing pitch alone does not invalidate the two actual base addresses.
    text = objc.read_text()
    old = "    // 'b3a8' (RGB10A8_2P_XR10) reports bpr==0"
    if old in text:
        begin = text.index(old)
        end = text.index("    // '&BGA'", begin)
        objc.write_text(text[:begin] + text[end:])
    # The slice overload stores pitch and height as const, unlike slice zero.
    for name in ('bpr', 'planeHeight'):
        old = f'    const size_t {name} = (planeCount > 0) ? IOSurfaceGet'
        replace_once(objc, old, old.replace('const size_t', 'size_t'))
    slice_anchor = '    const size_t allocSize = IOSurfaceGetAllocSize(iosurface);\n    uint64_t nextPlaneRel = (uint64_t)allocSize;'
    replace_once(objc, slice_anchor,
                 '    const OSType surfFourCC = IOSurfaceGetPixelFormat(iosurface);\n' + slice_anchor)
    # Select both addresses within the lock. Preserve upstream YCbCr and all
    # other surfaces. Derive the actual slice bound even with an implicit A8.
    select = '''    if (surfFourCC == yoga::b3a8::fourCC) {
        yoga::b3a8::Plane resolved{};
        if (!yoga::b3a8::select(iosurface, surfBase, allocSize, planeCount, plane,
                                desc.width, desc.height, resolved)) {
            IOSurfaceUnlock(iosurface, kIOSurfaceLockReadOnly, nullptr);
            nm_v2_log_nil_tex("newTextureWithDescriptor:iosurface:plane:", "b3a8_layout", desc, 0, 0);
            return nil;
        }
        planeBase = resolved.base;
        bpr = resolved.pitch;
        planeHeight = resolved.height;
        nextPlaneRel = resolved.limit;
    } else '''
    for first in ('p0Addr', 'pAddr'):
        original = ('    if (surfBase && planeBase && planeCount > 1) {\n'
                    '        const uintptr_t sAddr = (uintptr_t)surfBase;\n'
                    f'        const uintptr_t {first} = (uintptr_t)planeBase;')
        replace_once(objc, original, select + original.lstrip())
    slice_fmt = '''    const uint16_t fmt = nm_v2_map_mtl_pixel_format((uint64_t)desc.pixelFormat);
    const uint32_t bpp = nm_v2_bytes_per_pixel(fmt);
    const NSUInteger reqMips = desc.mipmapLevelCount ? desc.mipmapLevelCount : 1;'''
    replace_once(objc, slice_fmt, '''    const uint16_t fmt = nm_v2_map_mtl_pixel_format(
        yoga::b3a8::viewFormat(surfFourCC, plane, (uint64_t)desc.pixelFormat));
    const uint32_t bpp = nm_v2_bytes_per_pixel(fmt);
    if (!yoga::b3a8::fits(surfFourCC, plane, bpp)) return nil;
    const NSUInteger reqMips = desc.mipmapLevelCount ? desc.mipmapLevelCount : 1;''')
    if objc.read_text().count("yoga::b3a8::select(") != 2:
        raise SystemExit('NativeMetal b3a8 direct/slice import changed')


def patch_nativemetal_for_x185(nm: Path) -> None:
    """Admit Adreno X1-85 (0x43050c01), which shares the exact A740 (a7xx_gen2) A6xxGPUInfo in Mesa 85fda3b36405."""
    remove_yoga_144_blit(nm)
    # 1. Rust schema chip allowlist
    replace_once(
        nm / 'schema/rust/src/resource.rs',
        'pub const ADRENO740_CHIP_ID: u32 = 0x4305_0A01;\n'
        'pub const ADRENO750_CHIP_ID: u32 = 0x4305_1401;\n\n'
        '#[inline]\n'
        'pub const fn is_supported_adreno_chip(chip_id: u32) -> bool {\n'
        '    chip_id == ADRENO740_CHIP_ID || chip_id == ADRENO750_CHIP_ID\n'
        '}',
        'pub const ADRENO740_CHIP_ID: u32 = 0x4305_0A01;\n'
        'pub const ADRENO750_CHIP_ID: u32 = 0x4305_1401;\n'
        'pub const ADRENO_X185_CHIP_ID: u32 = 0x4305_0C01;\n\n'
        '#[inline]\n'
        'pub const fn is_supported_adreno_chip(chip_id: u32) -> bool {\n'
        '    chip_id == ADRENO740_CHIP_ID || chip_id == ADRENO750_CHIP_ID || chip_id == ADRENO_X185_CHIP_ID\n'
        '}',
    )
    # 2. C schema header
    replace_once(
        nm / 'schema/include/native_metal/resource_contract.h',
        '#define NM_ADRENO740_CHIP_ID              UINT32_C(0x43050a01)\n'
        '#define NM_ADRENO750_CHIP_ID              UINT32_C(0x43051401)',
        '#define NM_ADRENO740_CHIP_ID              UINT32_C(0x43050a01)\n'
        '#define NM_ADRENO750_CHIP_ID              UINT32_C(0x43051401)\n'
        '#define NM_ADRENO_X185_CHIP_ID            UINT32_C(0x43050c01)',
    )
    # 3. air-to-nir C ABI header
    replace_once(
        nm / 'cpp/air-to-nir/include/air_to_nir/air_to_nir_cabi.h',
        '#define NM_AIR_CHIP_ADRENO_740      UINT32_C(0x43050a01)\n'
        '#define NM_AIR_CHIP_ADRENO_750      UINT32_C(0x43051401)',
        '#define NM_AIR_CHIP_ADRENO_740      UINT32_C(0x43050a01)\n'
        '#define NM_AIR_CHIP_ADRENO_750      UINT32_C(0x43051401)\n'
        '#define NM_AIR_CHIP_ADRENO_X185     UINT32_C(0x43050c01)',
    )
    # 4. air-to-nir compiler creation: Mesa freedreno_devices.py lists X1-85 as 0xffff43050c01 (a7xx_gen2).
    replace_once(
        nm / 'cpp/air-to-nir/src/air_to_nir_cabi.cpp',
        '    if (chip_id != NM_AIR_CHIP_ADRENO_740 && chip_id != NM_AIR_CHIP_ADRENO_750) {\n'
        '        return NM_AIR_ERR_UNSUPPORTED_CHIP;\n'
        '    }',
        '    const bool is_x185 = (chip_id == NM_AIR_CHIP_ADRENO_X185);\n'
        '    const bool is_a740_gen2 = (chip_id == NM_AIR_CHIP_ADRENO_740) || is_x185;\n'
        '    if (!is_a740_gen2 && chip_id != NM_AIR_CHIP_ADRENO_750) {\n'
        '        return NM_AIR_ERR_UNSUPPORTED_CHIP;\n'
        '    }',
    )
    replace_once(
        nm / 'cpp/air-to-nir/src/air_to_nir_cabi.cpp',
        '    ctx->dev_id.chip_id = chip_id;\n'
        '    const struct fd_dev_info *info = fd_dev_info_raw(&ctx->dev_id);',
        '    ctx->dev_id.chip_id = is_x185 ? (0xffff00000000ull | uint64_t(chip_id)) : uint64_t(chip_id);\n'
        '    const struct fd_dev_info *info = fd_dev_info_raw(&ctx->dev_id);',
    )
    replace_once(
        nm / 'cpp/air-to-nir/src/air_to_nir_cabi.cpp',
        '    } else if (chip_id == NM_AIR_CHIP_ADRENO_740 &&',
        '    } else if (is_a740_gen2 &&',
    )
    replace_once(
        nm / 'cpp/air-to-nir/src/air_to_nir_cabi.cpp',
        '    if (!preamble_consts_disabled() &&\n'
        '        (chip_id == NM_AIR_CHIP_ADRENO_750 ||\n'
        '         (chip_id == NM_AIR_CHIP_ADRENO_740 && a740_preamble_consts_enabled()))) {',
        '    if (!preamble_consts_disabled() &&\n'
        '        (chip_id == NM_AIR_CHIP_ADRENO_750 ||\n'
        '         (is_a740_gen2 && a740_preamble_consts_enabled()))) {',
    )
    # 5. pm4-a740 emitter: treat Adreno X1-85 (a7xx_gen2) identically to A740 for UBWC/SYSMEM/FastSync fast paths.
    emitter_path = nm / 'cpp/pm4-a740/src/emitter.cpp'
    em_text = emitter_path.read_text()
    em_old = 'limits.chip_id == NM_ADRENO740_CHIP_ID'
    em_new = '(limits.chip_id == NM_ADRENO740_CHIP_ID || limits.chip_id == NM_ADRENO_X185_CHIP_ID)'
    if em_new not in em_text:
        em_count = em_text.count(em_old)
        if em_count != 10:
            raise SystemExit(f'Expected 10 chip_id checks in {emitter_path}, found {em_count}')
        emitter_path.write_text(em_text.replace(em_old, em_new))
        print(f'Patched {em_count} A740_GEN2 chip_id checks in emitter.cpp', flush=True)
    import runpy
    runpy.run_path(str(Path(__file__).resolve().parents[1] / 'scripts/yoga_render_mode.py'))['patch_emitter'](emitter_path)
    rules = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'scripts/yoga_texture_rules.py'))
    rules['patch_emitter_telemetry'](emitter_path)
    runpy.run_path(str(Path(__file__).resolve().parents[1] / 'scripts/yoga_heap_hints.py'))['patch'](nm)
    patch_yoga_presentation(nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm')
    patch_yoga_planes(nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm')
    patch_yoga_handoff(nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm')
    patch_yoga_plugin_progress(nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm')
    patch_yoga_sampler(nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm')
    patch_yoga_imageblock(nm)
    rules['patch_txf'](nm)
    runpy.run_path(str(Path(__file__).resolve().parents[1] / 'scripts/yoga_metal_fragment.py'))['patch'](nm)
    runpy.run_path(str(Path(__file__).resolve().parents[1] / 'scripts/yoga_sampler_lod.py'))['patch'](nm)
    patch_yoga_air_progress(nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm')
    # Keep extended XR disabled: our BGR10A2 compatibility target is UNORM.
    # Select the A8 view only on the second plane of a verified b3a8 surface.
    replace_once(
        nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm',
        '- (BOOL)supportsBGR10A2 { return YES; }\n'
        '- (BOOL)supportsExtendedXR10Formats { return NM_V2_ADVERTISE_EXTENDED_XR10; }',
        '- (BOOL)supportsBGR10A2 { return NO; }\n'
        '- (BOOL)supportsExtendedXR10Formats { return NO; }\n'
        '- (BOOL)isRGB10A2GammaSupported { return NO; }',
    )
    replace_once(
        nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm',
        '    const uint16_t fmt = bindBiPlanarYCbCr ? ycbcrFmt :\n'
        '        nm_v2_map_mtl_pixel_format(xr10Panel ? (uint64_t)MTLPixelFormatRGBA16Float : rawMtlFmt);',
        '    // No FP16 panel layout is registered on Yoga. Keep the private\n'
        '    // WindowServer convention confined to its offscreen textures.\n'
        '    if (xr10Panel) return nil;\n'
        '    if (rawMtlFmt >= 550u && rawMtlFmt <= 555u) {\n'
        '        static std::atomic<uint32_t> sXrLogCount{0u};\n'
        '        if (sXrLogCount.fetch_add(1u, std::memory_order_relaxed) < 8u) {\n'
        '            nm_v2_oslog_err("iosurface_xr10_compat mtlFmt=%llu fourcc=0x%08x plane=%lu/%zu bpr=%zu alloc=%zu %lux%lu",\n'
        '                            (unsigned long long)rawMtlFmt, (unsigned)surfFourCC,\n'
        '                            (unsigned long)plane, planeCount, bpr, allocSize,\n'
        '                            (unsigned long)desc.width, (unsigned long)desc.height);\n'
        '        }\n'
        '    }\n'
        '    const uint16_t fmt = bindBiPlanarYCbCr\n'
        '        ? ycbcrFmt\n'
        '        : nm_v2_map_mtl_pixel_format(yoga::b3a8::viewFormat(surfFourCC, plane, rawMtlFmt));\n'
        '    if (surfFourCC == yoga::b3a8::fourCC &&\n'
        '        !yoga::b3a8::fits(surfFourCC, plane, nm_v2_bytes_per_pixel(fmt))) {\n'
        '        nm_v2_log_nil_tex("newTextureWithDescriptor:iosurface:plane:", "b3a8_view", desc, fmt, 0);\n'
        '        return nil;\n'
        '    }',
    )
    replace_once(
        nm / 'rust/native-metal-v2-ffi/src/lib.rs',
        '        325 => PixelFormat::Rgba32Float as u16,         // MTLPixelFormatRGB32Float\n'
        '        _ => PixelFormat::None as u16,',
        '        325 => PixelFormat::Rgba32Float as u16,         // MTLPixelFormatRGB32Float\n'
        '        // Compatibility for the packed b3a8 color plane only. Keep the\n'
        '        // frontend-only XR10 aliases out of general resource mapping.\n'
        '        550 | 551 => PixelFormat::Bgr10A2Unorm as u16,\n'
        '        _ => PixelFormat::None as u16,',
    )
    print('Patched UniXNU/NativeMetal for Adreno X1-85 (0x43050c01 / Mesa 0xffff43050c01)', flush=True)


def verified_cdhash(path: Path) -> str:
    run('codesign', '--verify', '--strict', path)
    detail = subprocess.run(['codesign', '--display', '--verbose=4', str(path)],
                            check=True, capture_output=True, text=True).stderr
    if not re.search(r'^Page size=4096$', detail, re.M):
        raise SystemExit(f'{path}: expected 4 KiB code-signing page size')
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit(f'{path}: missing CDHash')
    return match[1]


def append_helpers(addon_path, files):
    blob = bytearray(addon_path.read_bytes())
    magic, count, reserved, total = struct.unpack_from('<8sIIQ', blob)
    if magic != b'NGPUADD2' or reserved or total != len(blob) or not 0 < count <= 4096 - len(files):
        raise ValueError('Unexpected addon shape before appending helpers')
    for name, (mode, body) in files.items():
        path = name.encode('ascii') + b'\0'
        packed = zlib.compress(body, 9)
        if (not 2 <= len(path) <= 160 or not body or mode not in (0o600, 0o644, 0o755)
                or not name.startswith(('Library/', 'Wireless/')) or '..' in name or '\0' in name
                or '\\' in name or Path(name).as_posix() != name):
            raise ValueError(f'Invalid wireless entry: {name!r}')
        blob += struct.pack('<IIQQ', len(path), mode, len(body), len(packed))
        blob += path + bytes(-len(path) % 8) + packed + bytes(-len(packed) % 8)
    struct.pack_into('<IIQ', blob, 8, count + len(files), 0, len(blob))
    addon_path.write_bytes(blob)


def package_helpers(addon_path):
    src, sql = os.environ.get('YOGA_WLAN_SRC'), os.environ.get('YOGA_SQLSEC_ROOT')
    if not src and not sql:
        return {}, {}
    if not src or not sql:
        raise SystemExit('Set both YOGA_WLAN_SRC and YOGA_SQLSEC_ROOT for wireless packaging')
    helper = Path(__file__).resolve().parents[1] / 'package/yoga-wifi/supplicant.py'
    files, expected = runpy.run_path(str(helper))['build'](
        Path(sql).resolve(strict=True), Path(src).resolve(strict=True), verified_cdhash)
    append_helpers(addon_path, files)
    return files, expected


def extract_addon_cdhashes(addon_path: Path, helpers=None, expected=None) -> list[str]:
    data = addon_path.read_bytes()
    if len(data) < 24 or data[:8] != b'NGPUADD2' or struct.unpack_from('<Q', data, 16)[0] != len(data):
        raise SystemExit('Invalid NGPUADD2 GPU addon header')
    count = struct.unpack_from('<I', data, 8)[0]
    at = 24
    executables = []
    remaining = dict(helpers or {})
    signed = dict(expected or {})
    seen = set()
    with tempfile.TemporaryDirectory(prefix='yoga-addon-verify-') as td:
        work = Path(td)
        for _ in range(count):
            name_len, mode, size, packed = struct.unpack_from('<IIQQ', data, at)
            at += 24
            name = data[at:at + name_len - 1].decode()
            if (not 1 < name_len <= 160 or name.startswith('/') or '..' in name or '\\' in name
                    or '\0' in name or data[at + name_len - 1] or name.casefold() in seen
                    or Path(name).as_posix() != name or mode & ~0o777):
                raise SystemExit(f'Invalid addon entry path: {name!r}')
            seen.add(name.casefold())
            at += (name_len + 7) & ~7
            body = zlib.decompress(data[at:at + packed])
            at += (packed + 7) & ~7
            if len(body) != size:
                raise SystemExit(f'Invalid decompressed size for {name}')
            if not name.startswith('GPUBundles/') and remaining.pop(name, None) != (mode, body):
                raise SystemExit(f'Unexpected addon record or helper readback mismatch: {name}')
            out = work / name
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_bytes(body)
            out.chmod(mode & 0o777)
            if body[:4] in (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe'):
                executables.append((name, out))
        plugin = 'GPUBundles/NativeAdrenoMetal.bundle/Contents/MacOS/NativeAdrenoMetal'
        if at != len(data) or remaining or not any(name == plugin for name, _ in executables):
            raise SystemExit('Invalid NGPUADD2 length, missing helpers or missing Metal executable')
        hashes = []
        for name, exe in executables:
            cdhash = verified_cdhash(exe)
            if not name.startswith('GPUBundles/') and signed.pop(name, None) != cdhash:
                raise SystemExit(f'Unexpected helper signature: {name}')
            print(f'Addon Mach-O verified: {name} CDHash={cdhash}', flush=True)
            hashes.append(cdhash)
        if signed:
            raise SystemExit('Missing signed wireless executables in addon')
    return sorted(set(hashes))


def verify_trust_bundle(data: bytes, expected_modules: int) -> None:
    """Mirror DarwinBoot ValidTrustCaches structural validation."""
    count = struct.unpack_from('<I', data, 0)[0]
    if count != expected_modules or not 0 < count <= 128:
        raise SystemExit(f'Unexpected TrustCache module count: {count} (expected {expected_modules})')
    starts = list(struct.unpack_from(f'<{count}I', data, 4))
    for index, start in enumerate(starts):
        end = starts[index + 1] if index + 1 < count else len(data)
        if start < 4 + 4 * count or (start & 3) or end > len(data) or end - start < 24:
            raise SystemExit(f'Invalid TrustCache module {index} bounds')
        if struct.unpack_from('<I', data, start)[0] != 2:
            raise SystemExit(f'Invalid TrustCache module {index} version')
        entries = struct.unpack_from('<I', data, start + 20)[0]
        if end - start != 24 + entries * 24:
            raise SystemExit(f'Invalid TrustCache module {index} entry count {entries}')
        for entry in range(entries):
            at = start + 24 + entry * 24
            if not 1 <= data[at + 20] <= 4:
                raise SystemExit(f'Invalid hash type in module {index} entry {entry}')
            if entry and data[at - 24:at - 4] >= data[at:at + 20]:
                raise SystemExit(f'Unsorted CDHashes in module {index} entry {entry}')


def verify_extension(base, extended, hashes):
    verify_trust_bundle(base, expected_modules=3)
    verify_trust_bundle(extended, expected_modules=4)
    old = struct.unpack_from('<3I', base, 4)
    new = struct.unpack_from('<4I', extended, 4)
    if tuple(i + 4 for i in old) != new[:3] or base[old[0]:] != extended[new[0]:new[3]]:
        raise SystemExit('TrustCache base modules changed')
    entries = b''.join(bytes.fromhex(h) + b'\x02\0\0\0' for h in sorted(set(hashes)))
    if not entries or entries != extended[new[3] + 24:]:
        raise SystemExit('TrustCache owner module does not match verified addon CDHashes')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', required=True, type=Path, help='Resolved UniXNU tree directory')
    parser.add_argument('--base-trust', required=True, type=Path, help='Verified 3-module 26C5035r trustcache')
    parser.add_argument('--link-only', action='store_true',
                        help='Stop immediately after the real arm64e bundle link, before signing or packaging')
    parser.add_argument('--gpu-addon', type=Path, help='Output NGPUADD2 gpuaddon path')
    parser.add_argument('--out-trust', type=Path, help='Output 4-module extended trustcache path')
    args = parser.parse_args()
    if args.link_only and (args.gpu_addon or args.out_trust):
        parser.error("link-only does not write addon or trust outputs")
    if not args.link_only and (not args.gpu_addon or not args.out_trust):
        parser.error("both addon and output trust paths are required")
    if os.environ.get("YOGA_NATIVE_LINK_ONLY") == "true" and not args.link_only:
        parser.error("the GPIO67/MDSS build is link-only")

    tree = args.tree.resolve()
    base_trust_bytes = args.base_trust.read_bytes()
    if hashlib.sha256(base_trust_bytes).hexdigest() != BASE_TRUST_SHA256:
        raise SystemExit('Base 26C5035r TrustCache digest mismatch')

    sys.path.insert(0, str(tree / 'scripts'))
    from mesa_patch_identity import validate_recorded_patches

    # 1. Checkout & configure pinned Mesa (85fda3b36405) and build ONLY NIR + freedreno IR3 static compiler libs.
    pins = json.loads((tree / 'scripts/data/adreno-compiler-inputs.json').read_text())
    mesa_src = tree / '.cache/mesa-work'
    fresh = checkout(mesa_src, pins['mesa'])
    if fresh:
        for patch in pins['patches']:
            run('git', '-C', mesa_src, 'apply', tree / patch)
    validate_recorded_patches(tree, mesa_src, pins)

    venv = tree / '.cache/mesa-venv'
    if not (venv / 'bin/python').is_file():
        run(sys.executable, '-m', 'venv', venv)
    run(venv / 'bin/python', '-m', 'pip', 'install', '-q', '-r', tree / 'scripts/requirements-adreno-compiler.txt')

    run(sys.executable, tree / 'scripts/build-turnip-darwin.py', '--target', 'macos27', '--configure-only')
    mesa_build = tree / 'build/mesa-tu-macos27'
    ninja_env = dict(os.environ)
    ninja_env['PATH'] = f'{tree / ".cache/mesa-tools/bin"}:{venv / "bin"}:{ninja_env["PATH"]}'
    run('ninja', '-C', mesa_build, '-j6', *MESA_COMPILER_LIBS, env=ninja_env)
    mesa_lib_paths = [mesa_build / lib for lib in MESA_COMPILER_LIBS]
    for lib in mesa_lib_paths:
        if not lib.is_file():
            raise SystemExit(f'Missing Mesa compiler archive: {lib}')

    # 2. Checkout pinned UniXNU/NativeMetal & apply Adreno X1-85 (0x43050c01) support.
    nm_src = tree / '.cache/gpu-reference' / ('NativeMetal-' + NATIVEMETAL_PIN['commit'])
    checkout(nm_src, NATIVEMETAL_PIN)
    mesa_pin = json.loads((nm_src / 'manifests/mesa_pin.json').read_text())
    if mesa_pin['mesa_commit'] != pins['mesa']['commit'] or mesa_pin['mesa_tree'] != pins['mesa']['tree']:
        raise SystemExit('NativeMetal and UniXNU require different Mesa sources')
    patch_nativemetal_for_x185(nm_src)

    # 3. Build Rust native-metal-v2-ffi for arm64e-apple-darwin (zero Vulkan/Turnip).
    cargo_path = shutil.which('cargo') or str(Path(os.environ.get('CARGO_HOME', Path.home() / '.cargo')) / 'bin/cargo')
    if not Path(cargo_path).is_file():
        raise SystemExit('Cargo +1.98.0 with rust-src is required')
    nm_target_dir = tree / 'build/native-metal-v2/target'
    nm_target_dir.mkdir(parents=True, exist_ok=True)
    cargo_env = dict(os.environ, RUSTC_BOOTSTRAP='1', MACOSX_DEPLOYMENT_TARGET='27.0')
    run(
        cargo_path, '+1.98.0', '-Z', 'build-std=std,panic_unwind', 'build', '--release',
        '--manifest-path', nm_src / 'Cargo.toml',
        '-p', 'native-metal-v2-ffi',
        '--target', 'arm64e-apple-darwin',
        '--target-dir', nm_target_dir,
        env=cargo_env,
    )
    ffi_raw = nm_target_dir / 'arm64e-apple-darwin/release/libnative_metal_v2_ffi.a'
    if not ffi_raw.is_file():
        raise SystemExit(f'Missing Rust staticlib: {ffi_raw}')

    # 4. Prepare PAC-wrapped Rust archive + compile C/C++/ObjC++ sources for arm64e-apple-macos27.0.
    out_dir = tree / 'build/native-metal-v2-plugin-macos27'
    if out_dir.exists():
        shutil.rmtree(out_dir)
    bundle = out_dir / 'NativeAdrenoMetal.bundle'
    contents = bundle / 'Contents'
    code_dir = contents / 'MacOS'
    resources = contents / 'Resources'
    obj_dir = out_dir / 'obj'
    for d in (code_dir, resources, obj_dir):
        d.mkdir(parents=True, exist_ok=True)

    objcopy = next((p for p in ['/opt/homebrew/opt/llvm/bin/llvm-objcopy', shutil.which('llvm-objcopy') or '']
                    if p and Path(p).exists()), None)
    if not objcopy:
        raise SystemExit('llvm-objcopy is required for arm64e PAC symbol renames')
    ffi_pac = out_dir / 'libnative_metal_v2_ffi_pac.a'
    run(objcopy, *[f'--redefine-sym={a}={b}' for a, b in PAC_RENAMES.items()], ffi_raw, ffi_pac)

    sdk = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
    common_flags = ['-target', 'arm64e-apple-macos27.0', '-isysroot', sdk, '-O2', '-g', '-fstack-protector-strong']

    pm4_dir = nm_src / 'cpp/pm4-a740'
    air_dir = nm_src / 'cpp/air-to-nir'
    objc_dir = nm_src / 'objc/NativeAdrenoMetalV2'

    # RustPacBoundary.c
    pac_obj = obj_dir / 'RustPacBoundary.o'
    run('xcrun', 'clang', *common_flags, '-std=c11', '-Wall', '-Wextra', '-Werror',
        '-c', objc_dir / 'RustPacBoundary.c', '-o', pac_obj)

    pm4_inc = [
        f'-I{nm_src / "schema/include"}',
        f'-I{pm4_dir / "include"}',
        f'-I{pm4_dir / "third_party/mesa-registers/generated"}',
        f'-I{objc_dir}',
        f'-I{air_dir / "include"}',
    ]
    air_flags = [
        'xcrun', 'clang++', *common_flags, '-std=c++20', '-DNDEBUG', '-Wall', '-Wextra',
        '-DHAVE_FUNC_ATTRIBUTE_PACKED=1', '-DNM_AIR_HAS_MESA=1',
        '-DUTIL_ARCH_LITTLE_ENDIAN=1', '-DUTIL_ARCH_BIG_ENDIAN=0',
        '-DHAVE_PTHREAD=1', '-DHAVE_TIMESPEC_GET=1', '-DHAVE_STRUCT_TIMESPEC=1',
        f'-I{air_dir / "include"}', f'-I{air_dir / "src"}',
    ]
    for sub in ('include', 'src', 'src/compiler', 'src/compiler/nir', 'src/freedreno',
                'src/freedreno/common', 'src/freedreno/ir3'):
        air_flags += ['-isystem', str(mesa_src / sub)]
    for sub in ('src', 'src/compiler', 'src/compiler/nir', 'src/freedreno/ir3', 'src/freedreno/isa'):
        air_flags += ['-isystem', str(mesa_build / sub)]

    compile_jobs = []
    for rel in PM4_SOURCES:
        obj = obj_dir / ('pm4_' + Path(rel).stem + '.o')
        compile_jobs.append((['xcrun', 'clang++', *common_flags, '-std=c++20', '-DNDEBUG',
                              '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Werror',
                              *pm4_inc, '-c', str(pm4_dir / rel), '-o', str(obj)], obj))
    for name in AIR_SOURCES:
        obj = obj_dir / ('air_' + Path(name).stem + '.o')
        compile_jobs.append(([*air_flags, '-c', str(air_dir / 'src' / name), '-o', str(obj)], obj))
    mm_obj = obj_dir / 'NativeAdrenoMetalV2.o'
    compile_jobs.append((['xcrun', 'clang++', *common_flags, '-std=c++20', '-DNDEBUG',
                          '-fobjc-arc', '-Wno-deprecated-declarations',
                          '-Wall', '-Wextra', '-Wno-missing-field-initializers',
                          *pm4_inc, '-c', str(objc_dir / 'NativeAdrenoMetalV2.mm'), '-o', str(mm_obj)], mm_obj))

    def _compile(job):
        cmd, obj = job
        run(*cmd)
        return obj

    with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
        objs = [pac_obj, *pool.map(_compile, compile_jobs)]

    # 5. Link NativeAdrenoMetal.bundle (self-contained, zero Vulkan/Turnip/m2v).
    exe = code_dir / 'NativeAdrenoMetal'
    link_map = out_dir / 'NativeAdrenoMetal.map'
    run(
        'xcrun', 'clang++', *common_flags, '-bundle',
        *objs, ffi_pac, *mesa_lib_paths,
        f'-Wl,-map,{link_map}', '-Wl,-dead_strip',
        '-lz', '-lobjc',
        '-framework', 'Foundation', '-framework', 'CoreFoundation',
        '-framework', 'Metal', '-framework', 'IOSurface',
        '-framework', 'IOKit', '-framework', 'OSLog',
        '-F', f'{sdk}/System/Library/PrivateFrameworks', '-framework', 'IOGPU',
        '-o', exe,
    )

    if args.link_only:
        run('xcrun', 'lipo', exe, '-verify_arch', 'arm64e')
        if not exe.stat().st_size or not link_map.stat().st_size:
            raise SystemExit("missing NativeMetal link products")
        lm = link_map.read_text(errors='replace')
        expected = [mm_obj.name, pac_obj.name, 'pm4_sysmem_3d.o', 'air_ir3_pipeline.o', ffi_pac.name]
        if any(name not in lm for name in expected):
            raise SystemExit("Missing NativeMetal component in linker map: " +
                             ", ".join(name for name in expected if name not in lm))
        receipt = dict(revision=os.environ.get('GITHUB_SHA'), source=NATIVEMETAL_PIN["commit"],
                       arch='arm64e', components=['air','metal','pm4','rust'], packaged=False,
                       bytes=exe.stat().st_size, sha256=hashlib.sha256(exe.read_bytes()).hexdigest(),
                       map_sha256=hashlib.sha256(link_map.read_bytes()).hexdigest())
        if os.environ.get('YOGA_NATIVE_LINK_ONLY') == 'true':
            with (Path(os.environ['RUNNER_TEMP']) / 'yoga-keyboard-source-audit' / 'metal.json').open('x') as stream:
                json.dump(receipt, stream, indent=2)
        print('PASS NativeMetal arm64e bundle link (not packaged)', json.dumps(receipt))
        return

    # 6. Apply arm64e PAC indirect-branch rewrite for Rust objects (including UniXNU#361 x0-x28 outlined tail-calls).
    pac_rewrite = tree / 'scripts/rust-pac-rewrite.py'
    pac_text = pac_rewrite.read_text()
    old_rule = "if 'OUTLINED_FUNCTION_' in sym_name and 0 <= tracked <= 17:"
    new_rule = "if 'OUTLINED_FUNCTION_' in sym_name and 0 <= tracked <= 28:"
    if old_rule in pac_text:
        pac_rewrite.write_text(pac_text.replace(old_rule, new_rule, 1))
        print('Applied upstream UniXNU#361 outlined tail-call x0-x28 fix to rust-pac-rewrite.py', flush=True)
    run(sys.executable, tree / 'scripts/test-rust-pac-rewrite.py')
    run(sys.executable, pac_rewrite, exe, link_map, ffi_pac.name)
    run('strip', '-x', exe)
    if (code_dir / 'NativeAdrenoMetal.dSYM').exists():
        shutil.move(code_dir / 'NativeAdrenoMetal.dSYM', out_dir / 'NativeAdrenoMetal.dSYM')

    # 7. Bundle metadata + 4 KiB ad-hoc codesign.
    (resources / 'gpu-build.json').write_text(json.dumps({
        'driver': 'UniXNU/NativeMetal (NativeAdrenoMetalV2)',
        'nativemetal_commit': NATIVEMETAL_PIN['commit'],
        'heap_color_policy': 'gpu-ordered-alias-init-and-texture-hints',
        'texture_markers': {'heap_color_alias': 24, 'deferred_sampler_lod': 25, 'texel_add_preserved': 26},
        'imageblock': 'x185-active-lane-stride-yib4',
        'fragment_derivatives': 'x185-fine-no-shfl-xor',
        'windowserver_render_pso_markers': {
            'fragment_fine_derivatives': 27, 'fragment_inline_transparent_border': 28,
            'fragment_inline_opaque_border': 29, 'fragment_inline_lod_clamped': 30,
            'mrt0_premultiplied_over': 31,
        },
        'windowserver_apple4': 'disabled-on-macos-x185',
        'windowserver_cubic': 'x185-dynamic-linear-fallback-aniso1',
        'windowserver_air_markers': [14, 15, 16, 17, 18, 19],
        'windowserver_pass_markers': {'gmem_encoded': 21, 'sysmem_encoded': 22},
        'presentation': 'yoga-gop-linear-no-ca-hooks',
        'mesa_compiler_commit': pins['mesa']['commit'],
        'chip_id': '0x43050c01',
        'target': 'macos27',
    }, indent=2) + '\n')
    (contents / 'Info.plist').write_bytes(plistlib.dumps(dict(
        CFBundleIdentifier='org.blu-sharky.NativeAdrenoMetal',
        CFBundleExecutable='NativeAdrenoMetal',
        CFBundlePackageType='BNDL',
        CFBundleVersion='1',
        CFBundleShortVersionString='1',
        NSPrincipalClass='NativeAdrenoMetalDevice',
    ), fmt=plistlib.FMT_XML))
    run('codesign', '--force', '--sign', '-', '--pagesize', '4096',
        '--identifier', 'org.blu-sharky.NativeAdrenoMetal', bundle)
    verified_cdhash(bundle)

    # 8. The plugin and optional board helpers share one owner module.
    args.gpu_addon.parent.mkdir(parents=True, exist_ok=True)
    args.gpu_addon.unlink(missing_ok=True)
    run(sys.executable, tree / 'scripts/make-gpu-addon.py',
        '--publish', '--no-daemon', '--allow-no-shader-cache', '--prefix', 'GPUBundles', str(args.gpu_addon),
        env=dict(os.environ, ADRENO_PLUGIN_DIR=str(out_dir)))

    helpers, expected = package_helpers(args.gpu_addon)
    hashes = extract_addon_cdhashes(args.gpu_addon, helpers, expected)
    args.out_trust.parent.mkdir(parents=True, exist_ok=True)
    run(sys.executable, tree / 'scripts/trust-append-module.py',
        str(args.base_trust), str(args.out_trust), *hashes)
    extended = args.out_trust.read_bytes()
    verify_extension(base_trust_bytes, extended, hashes)
    print(f'Yoga NativeMetal V2 GPU addon ready: {args.gpu_addon.stat().st_size} bytes, '
          f'extended trustcache: {len(extended)} bytes ({len(hashes)} owner CDHashes), '
          f'SHA256={hashlib.sha256(extended).hexdigest()}', flush=True)


if __name__ == '__main__':
    main()
