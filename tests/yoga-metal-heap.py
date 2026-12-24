#!/usr/bin/env python3
"""Run the patched NativeMetal planner/heap/manifest regressions with its Linux mock transport."""
from pathlib import Path
import os
import re
import runpy
import shlex
import shutil
import subprocess
import sys
import tempfile

builder = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'tools/build-yoga-gpu-addon-ci.py'))
frontend_only = sys.argv[2:] == ['--frontend-only']
if len(sys.argv) != 2 and not frontend_only:
    raise SystemExit(f"usage: {sys.argv[0]} <NativeMetal {builder['NATIVEMETAL_PIN']['commit']}> [--frontend-only]")
source = Path(sys.argv[1]).resolve()
objc = Path('objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm')
ffi = Path('rust/native-metal-v2-ffi/src/lib.rs')
transport = Path('rust/backend-xnu-adreno/src/transport.rs')
runner = [os.environ['YOGA_QEMU']] if os.environ.get('YOGA_QEMU') else []
cxx = shlex.split(os.environ.get('CXX', 'clang++'))


def exercise_planes(root, patched, upstream):
    begin = upstream.index("    // 'b3a8' (RGB10A8_2P_XR10) reports bpr==0")
    end = upstream.index("    // '&BGA'", begin)
    (root/'upstream-fallback.inc').write_text(upstream[begin:end])
    marker = '    if (surfFourCC == yoga::b3a8::fourCC) {'
    assert patched.count(marker) == 2
    begin = 0
    for overload in ('primary', 'slice'):
        begin = patched.index(marker, begin)
        end = patched.index(' else if (surfBase && planeBase', begin)
        (root/(overload + '.inc')).write_text(patched[begin:end] + '\n')
        begin = end
    header = (root/objc).parent
    assert (header/'YogaB3A8.h').read_bytes() == (
        Path(__file__).resolve().parents[1]/'package/yoga-metal/YogaB3A8.h').read_bytes()
    assert patched.count('yoga::b3a8::viewFormat(') == patched.count('yoga::b3a8::fits(') == 2
    # Exercise upstream's actual XR10 predicates against both Yoga planes.
    # Only the SDK enum names and the platform macro are needed for this test.
    assert patched.count('if (xr10Panel) return nil;') == 1
    assert patched.count('- (BOOL)supportsBGR10A2 { return YES; }') == 1
    assert patched.count('mrt0Fmt == NM_FMT_BGR10A2_UNORM &&') == 1
    assert patched.count('- (BOOL)supportsExtendedXR10Formats { return NO; }') == 1
    assert 'nm_v2_xr10::private2D(desc.storageMode, desc.textureType)' in patched
    (root/'Metal').mkdir()
    (root/'Metal/Metal.h').write_text('''
using MTLPixelFormat = unsigned;
using MTLStorageMode = unsigned;
using MTLTextureType = unsigned;
constexpr MTLPixelFormat MTLPixelFormatBGRA10_XR = 552;
constexpr MTLStorageMode MTLStorageModePrivate = 2;
constexpr MTLTextureType MTLTextureType2D = 2;
#ifndef __APPLE__
extern "C" const char *getprogname();
#endif
''')
    (root/'TargetConditionals.h').write_text('#define TARGET_OS_OSX 1\n')
    flags = [*cxx, '-std=c++20', '-Wall', '-Wextra', '-Werror',
             '-I', str(root), '-I', str(header), str(Path(__file__).with_name('yoga-metal-b3a8.cpp').resolve())]
    if os.environ.get('SANITIZE'):
        flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run([*flags, '-o', 'planes'], cwd=root, check=True)
    subprocess.run([*runner, root/'planes'], check=True)


def exercise_samplers(root, patched, upstream):
    # Compile the two real descriptor blocks against the pinned A7xx packer.
    def block(text, start, end):
        begin = text.index(start)
        return text[begin:text.index(end, begin)]
    def sampler(text, start):
        return block(text, start, '        if (descriptor.compareFunction') + block(
            text, '        sp.unnormalized_coords = descriptor.normalizedCoordinates',
            '        sp.lod_min_clamp = descriptor.lodMinClamp')
    mapping = patched.index('static inline uint32_t nm_v2_map_sampler_addr(')
    end = patched.index('\n}', patched.index('static inline uint32_t nm_v2_map_sampler_border(', mapping)) + 2
    (root/'map-sampler.inc').write_text(patched[mapping:end]+'\n')
    (root/'original-sampler.inc').write_text(sampler(upstream, '        sp.addr_s = nm_v2_map_sampler_addr(descriptor.'))
    (root/'yoga-sampler.inc').write_text(sampler(patched, '        const auto yogaS = descriptor.sAddressMode;'))
    for name,text in [('original', upstream), ('yoga', patched)]:
        start = '        // MTLSamplerMinMagFilter has Nearest'
        (root/(name+'-filter.inc')).write_text(block(text, start, '        switch (descriptor.mipFilter)'))
    (root/'air-filter.inc').write_text(block(upstream, '            sp.min_filter = is.min_filter',
                                             '            sp.mip_filter = is.mip_filter'))
    assert patched.index('if (nm_a740_pack_sampler_descriptor(&sp, s->_a740Descriptor)') < patched.index(
        'if (yogaCubic) yoga_ws_once(yogaCubic->_acceleratorPort, 20u);')
    pm = source/'cpp/pm4-a740'
    app = root/'sampler'
    subprocess.run([*cxx, '-std=c++20', '-O2', '-I', str(root), '-I', str(pm/'include'),
                    '-I', str(root/'schema/include'), '-I', str(pm/'third_party/mesa-registers/generated'),
                    Path(__file__).with_name('yoga-metal-sampler.cpp'), pm/'src/descriptors_a740.cpp',
                    pm/'src/ubwc_a740.cpp', '-o', app], check=True)
    subprocess.run([*runner, app], check=True)


def exercise_fragment(root, patched):
    air = Path('cpp/air-to-nir')
    pm = source/'cpp/pm4-a740'
    src = root/air/'src'
    lower = (src/'air_to_nir.cpp').read_text()
    ir = (src/'ir3_pipeline.cpp').read_text()
    cabi = (src/'air_to_nir_cabi.cpp').read_text()
    rb = (pm/'src/sysmem_3d.cpp').read_text()

    def emit(name, text, start, end):
        assert text.count(start) == 1, start
        pos = text.index(start)
        (root/(name+'.inc')).write_text(text[pos:text.index(end, pos)] + '\n')

    # Compile the exact staged allocation and post-pack branches with the
    # real A740 layout/descriptor functions and test-owned data only.
    glass = runpy.run_path(str(Path(__file__).resolve().parents[1]/'scripts/yoga_glass_probe.py'))
    for key, name in (('PRIVATE','private'), ('SUBSTITUTE','substitute'), ('TILE_COPY','tile'), ('HEAP','heap'), ('OWNED','owned')):
        block = glass[key]
        assert patched.count(block) == 1, key
        if key == 'OWNED':
            block = block.split('    if (yogaUbwcFits && !yogaOwned)')[0]
        (root / (name+'.inc')).write_text(block.replace('desc.', 'desc->').replace('__unsafe_unretained ', ''))
    assert patched.count('yoga_tile_copy(tex,') == 3
    tex = patched.split('@interface NMV2Texture :', 1)[1].split('@end', 1)[0]
    for field in set(re.findall('tex->(_[A-Za-z0-9]+)', glass['TILE_COPY'])):
        assert field in tex, field
    assert 'yoga_tile_copy' not in patched.split('- (MTLResourceID)gpuResourceID {', 1)[1].split('\n}', 1)[0]
    assert patched.count('yoga_glass::converted(yoga') == 2
    selected = patched.index('yoga_glass::start(')
    assert patched.index('_acceleratorPort = _backendBox->_acceleratorPort;') < selected
    assert patched.index('nm_v2_device_get_info(_dev, &_devInfo);') < selected
    assert selected < patched.index('nm_air_compiler_create(')
    assert selected < patched.index('nm_air_cache_compute_key(')
    assert patched.index('yoga_glass::start(') < patched.index('nm_v2_fill_base_limits(deviceObj);')
    # Check ARC, selector syntax and ivar access on the real target ABI.
    tier = patched.split('- (MTLArgumentBuffersTier)argumentBuffersSupport {', 1)[1].split('\n}', 1)[0]
    (root/'tier.inc').write_text(tier)
    (root/'metal3.inc').write_text(glass['FAMILY'])
    (root/'wsapple4.inc').write_text(glass['APPLE4'])
    probe = root / 'glass.mm'
    probe.write_text('''
#include <stdint.h>
#define NO false
enum { MTLStorageModePrivate, MTLTextureType2D, MTLTextureUsageRenderTarget = 4,
       NM_LAYOUT_TILED_6_3, MTLArgumentBuffersTier1, MTLArgumentBuffersTier2 };
namespace yoga_glass {
enum { Tile, Caps, Tier1Reported, FamilySuppressed, Window = 512 };
unsigned app();
uint64_t active(unsigned);
void converted(uint64_t,unsigned);
void mark(unsigned);
void publish(unsigned,void(*)(unsigned,unsigned));
}
void yoga_plugin_progress(unsigned,unsigned);
struct State { unsigned _acceleratorPort; };
State *nm_v2_state(id);
bool nm_v2_is_depth_stencil_format(unsigned);
unsigned nm_v2_is_bc_format(unsigned);
@interface MTLTextureDescriptor
@property(readonly) unsigned storageMode,textureType,usage,mipmapLevelCount,sampleCount,width,height;
@end
__attribute__((objc_root_class))
@interface NMV2Texture {
@public
    MTLTextureDescriptor *_desc;
    id _parentTexture,_parentBuffer,_iosurfaceRoot,_iosurfaceShadowRoot;
    void *_iosurface;
    unsigned _layout,_nmPixelFormat,_hasMipLayout,_hwDescMips,_hwDescWidth,_hwDescHeight;
    struct { unsigned token_id; } _rootRes;
}
@end
@implementation NMV2Texture
''' + glass['PRIVATE'] + glass['TILE_COPY'] + '''
- (void)encode:(uint32_t *)outWords { yoga_tile_copy(self,outWords); }
- (unsigned)argumentBuffersSupport {''' + tier + '''
}
- (bool)apple4 {
''' + glass['APPLE4'] + '''
    return true;
}
- (bool)metal3 {
''' + glass['FAMILY'] + '''
    return true;
}
@end
''')
    subprocess.run(['clang++', '-std=c++20', '-target', 'arm64e-apple-macos27.0', '-fobjc-arc',
                    '-Wall', '-Wextra', '-Werror', '-ffreestanding', '-c', probe, '-o', root/'glass.o'], check=True)
    header = root/'YogaGlass.h'
    original = header.read_text()
    text = original.replace('"/Library/Preferences/org.unixnu.yoga.ws-route"', '"pref"')
    text = text.replace('info.st_uid != 0', 'info.st_uid != getuid()')
    header.write_text('extern long glassClock;\n' + text.replace('std::time(nullptr)', 'glassClock'))
    emit('deriv', lower, 'const bool derivative_x = starts_with(name,', '        // Workgroup / SIMD barriers:')
    emit('shfl', ir, 'bool lower_fs_deriv_to_shfl_xor(', '    unsigned deriv_cnt = 0;')
    emit('reflect', ir, 'if (chip_id == NM_AIR_CHIP_ADRENO_X185 && res.meta.yoga_used_fine_fs)', '    if (yoga_txf)')
    assert 'res.meta = std::move(built.meta);' in ir and 'out.meta = std::move(meta_);' in lower
    assert 'out_shader->reflection = res.reflection;' in cabi
    assert 'fsFn->_shaderFlags |= 1u << 31' not in patched
    emit('publish', patched, 'id yogaPublished = nm_v2_publish_pipeline(', '\n}')
    emit('fp16', lower, 'static float fp16_bits_to_float32(', 'static bool parse_user_locn_tag')
    emit('decode', lower, 'si.address_s = static_cast<uint32_t>', '                si.raw_state[0]')
    emit('inline-map', patched, 'static uint32_t nm_v2_map_air_inline_addr(', 'static BOOL nm_v2_map_mtl_fc_type')
    emit('inline-params', patched, 'sp.min_filter = is.min_filter', '            NMV2InlineSamplerSlot &outSlot')
    assert patched.count('if (sp.mip_filter == NM_A740_MIP_NONE) sp.lod_min_clamp = 0.0f;')==3
    emit('axes', patched, 'if (drawTail && _pipeline->_yogaBgrTarget', '\n    }\n    if (emittedFbBarrier) {')
    emit('blend-map', patched, 'static inline uint32_t nm_v2_map_blend_factor(', 'static inline uint32_t nm_v2_map_vertex_format')
    emit('blend-params', patched, 'ms.blend_enable = (!synthesizedEmptyDepthFs', '        uint32_t regid = fsFn')
    emit('rb-map', rb, 'enum adreno_rb_blend_factor map_blend_factor(', 'enum adreno_stencil_op map_stencil_op(')
    emit('rb-pack', rb, 'const auto rb_bl = A6XX_RB_MRT_BLEND_CONTROL(', '            const uint32_t pair[2]')
    # ARC uses real ObjC pointer comparisons and the target C ABI. Stub only
    # the SDK and surrounding object fields needed by the observer.
    mm = root/'publish.mm'
    mm.write_text('''
#include "air_to_nir/air_to_nir_cabi.h"
#include "native_metal/resource_contract.h"
#define TARGET_OS_OSX 1
#define NM_V2_HAS_AIR_COMPILER 1
enum { NM_BLEND_ONE=1, NM_BLEND_ONE_MINUS_SRC_ALPHA=5, NM_BLEND_OP_ADD=0 };
extern "C" const char *getprogname();
extern "C" int strcmp(const char *,const char *);
void yoga_ws_once(unsigned,unsigned);
struct Slot { unsigned slot,dwords[16]; };
@interface Pipeline { @public unsigned _fsInlineSamplerCount; Slot _fsInlineSamplers[16]; } @end
@interface Device { @public struct {unsigned chip_id;} _devInfo; unsigned _acceleratorPort; } @end
@interface Function { @public bool _hasAirCompiled; NmAirCompiledShader _airCompiled; } @end
id nm_v2_publish_pipeline(Device *,id,id);
id publish(Device *st,id cacheKey,Pipeline *pso,Function *fsFn,bool synthesizedEmptyDepthFs,
           unsigned blendEnable,unsigned colorWriteMask,
           unsigned rgbOp,unsigned alphaOp,unsigned srcRgb,unsigned srcAlpha,unsigned dstRgb,unsigned dstAlpha) {
#include "publish.inc"
}
''')
    subprocess.run(['clang++', '-std=c++20', '-target', 'arm64e-apple-macos27.0', '-fobjc-arc',
                    '-Wall', '-Wextra', '-Werror', '-ffreestanding', '-I', root/air/'include',
                    '-I', root/'schema/include', '-c', mm, '-o', root/'publish.o'], check=True)
    # Link the complete portable AIR frontend and cache. The Mesa-only builder
    # blocks above run with a host quad evaluator, without a GPU or Apple SDK.
    app = root/'fragment'
    files = [src/name if (src/name).exists() else source/air/'src'/name for name in builder['AIR_SOURCES']]
    flags = ['-std=c++20', '-pthread', '-I', root, '-I', root/air/'include', '-I', source/air/'src',
             '-I', pm/'include', '-I', root/'schema/include', '-I', pm/'third_party/mesa-registers/generated']
    if os.environ.get('SANITIZE'):
        flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run([*cxx, *flags, Path(__file__).with_name('yoga-metal-fragment.cpp'),
                    Path(__file__).with_name('yoga-metal-glass.cpp'), *files,
                    pm/'src/descriptors_a740.cpp', pm/'src/ubwc_a740.cpp', '-o', app], check=True)
    header.write_text(original)
    env = {k:v for k,v in os.environ.items() if not k.startswith('NM_AIR_')}
    pref = root/'pref'
    pref.write_text('ut\n')
    pref.chmod(0o644)
    subprocess.run([*runner, app], cwd=root, env=env, check=True)
    keys = set()
    choices = [('b', 32), ('e', 64), ('f', 128), ('c', 192), ('bc', 224), ('m', 256), ('bcm', 480)]
    for mode, mask in [('', 0), *choices, *(('w'+m, 512 | v) for m, v in choices)]:
        if mode:
            pref.write_text(mode + '\n')
        else:
            pref.unlink()  # absent file must use the stable policy
        result = subprocess.check_output([*runner, app, 'profile', str(mask)], cwd=root, env=env, text=True)
        key = result.split(' key=',1)[1].splitlines()[0]
        assert key not in keys
        keys.add(key)
        if mask:
            legacy = subprocess.check_output([*runner, app, 'profile', str(mask)], cwd=root,
                                             env=dict(env, NM_AIR_LEGACY_V34='1'), text=True)
            assert legacy.split(' key=',1)[1].splitlines()[0] == key
    for malformed in ('wu','wt','wut','wsysmem','wwb','w','wbcx'):
        pref.write_text(malformed + '\n')
        subprocess.check_output([*runner, app, 'profile', '0'], cwd=root, env=env, text=True)
    print(f"PASS Glass WS/app isolation, 300s snapshot, Apple4/Tier1/Metal3, Mesa bridge, {len(keys)} distinct AIR cache keys")
    subprocess.run([*runner, app, 'force'], cwd=root, env=dict(env, NM_AIR_FORCE_FINE_DERIV='1'), check=True)


def exercise_imageblock(root, patched, upstream):
    air = Path('cpp/air-to-nir/src')
    ir = (root/air/'ir3_pipeline.cpp').read_text()
    assert ir.count('if (yoga_slice) refl.flags |= NM_AIR_REFL_YOGA_SLICE;') == 1
    assert 'chip_id, &used_shfl_deriv, &yoga_slice)' in ir
    assert ir.count('if (yoga_keep_txf_add(c, yoga_chip))') == 1
    assert ir.count('if (yoga_txf) refl.flags |= NM_AIR_REFL_YOGA_TXF;') == 1
    for arg, flag in (('nir', 'yoga_txf'), ('fb_nir', 'yoga_fb_txf')):
        assert ir.count(f'opt_txf_floor_half_and_guarded_inc_select({arg}, chip_id, {flag});') == 1
    assert ir.count('if (fb_better) {\n                    yoga_txf = yoga_fb_txf;') == 1
    for name, text in [('pre', (source/air/'ir3_pipeline.cpp').read_text()), ('post', ir)]:
        begin = text.index('auto try_fold_f2u_comp = ')
        end = text.index('\n        };', begin) + len('\n        };')
        (root/(name+'-txf.inc')).write_text(text[begin:end])
    first = ir.index('static bool yoga_keep_txf_add(')
    (root/'txf.inc').write_text(ir[first:ir.index('\n}',first)+2])
    assert 'widen_half_vector_norm' not in ir and 'native_frag_sqrt' not in ir
    assert 'NM_AIR_REFL_YOGA_FS_NORM' not in patched
    assert 'yoga_round_away' not in (root/air/'air_to_nir.cpp').read_text()
    for var in ('nir', 'fb_nir'):
        assert sum(line.strip() == f'fold_sqrt_with_rsq({var});' for line in ir.splitlines()) == 1
    assert 'sRev + "-yib9"' in (root/air/'air_to_nir_cabi.cpp').read_text()
    assert 'put_lstr(buf, nm_air_compiler_revision());' in (source/air/'air_cache.cpp').read_text()
    assert 'fn->_shaderFlags |= 1u << 9;' in patched
    assert 'dpWords[5] = (uint32_t)nonUniformThreads.height;' in patched
    assert 'dpWords[9] = (uint32_t)threadsPerThreadgroup.height;' in patched
    assert 'if (region) extent=nir_umin' in (source/air/'air_imageblock.inc').read_text()
    assert 'SP_CS_NDRANGE_7(' in (source/'cpp/pm4-a740/src/emitter.cpp').read_text()
    for filename, text in [('before', (source/air/'ir3_pipeline.cpp').read_text()), ('after', ir)]:
        start = text.index('nir_def *wgs = nir_load_workgroup_size(&b);',
                           text.index('for (auto &cand : candidates)'))
        end = text.index('nir_def *lid_x', start)
        (root/(filename+'.inc')).write_text(text[start:end])
        for axis in 'xy':
            assert f'{axis}_axis.step_const_idx].src, wgs_{axis});' in text[end:]
    start = patched.index('static void yoga_plugin_progress(io_service_t, uint32_t);')
    (root/'progress.inc').write_text(patched[start:patched.index('static inline BOOL nm_v2_is_window_server_proc', start)])
    # Exercise the generated AIR result paths without SDK dependencies. Preserve
    # the source ordering of primary, fallback, cold compile and store events.
    primary = patched.index('if (nm_air_cache_load(cacheDir,')
    fallback = patched.index('if (!cacheHit && haveKey && seedPack)', primary)
    start = patched.index('const bool yogaDiskHit = cacheHit;', primary, fallback)
    (root/'air-primary.inc').write_text(patched[start:fallback])
    start = patched.index('if (ast == NM_AIR_OK && haveKey && cacheDir)', fallback)
    assert patched.count('nm_air_cache_store(cacheDir, &cacheKey, &compiled)') == 1
    (root/'air-store.inc').write_text(patched[start:patched.index('                    if (inFlight)', start)])
    start = patched.index('if (TARGET_OS_OSX && cacheChipId == NM_ADRENO_X185_CHIP_ID)', start)
    (root/'air-report.inc').write_text(patched[start:patched.index('#else', start)])
    # Both commit paths invoke the existing periodic observer only on success.
    assert len(re.findall(r'if \(crc == NM_V2_OK\) \{\s+logPassEmitPeriodic\(\);', patched)) == 2
    periodic = patched.index('if (n == 16u || n == 64u || (n & 255u) == 0u)')
    start = patched.index('nm_pm4_a740_get_pass_emit_stats(&ps);', periodic)
    start = patched.index('if (TARGET_OS_OSX && self->_devInfo.chip_id', start)
    (root/'pass-report.inc').write_text(patched[start:patched.index('const uint64_t poolH', start)])
    emitter = (root/'cpp/pm4-a740/src/emitter.cpp').read_text()
    finish = emitter.index('st = writer.finish(out);\n    if (st == NM_EMIT_OK) {\n        if (yoga_heap_alias)')
    published = emitter[finish:emitter.index('    return st;', finish)]
    for mode in ('gmem', 'sysmem'):
        assert f'g_pm4_{mode}_emitted.fetch_add(batch_{mode}_emitted,' in published
    start = patched.index('if (_pipeline->_imageblockSampleBytes && nm_v2_is_window_server_proc())')
    assert patched.rindex('if (drc != NM_V2_OK)', 0, start) > patched.index('const int32_t drc = nm_v2_batch_commit_compute_bundle(')
    (root/'dispatch.inc').write_text(patched[start:patched.index('        if (needCsBindless)', start)])
    # Removing only the two opt-in branches must recover upstream family
    # policy including the Apple3 watchdog and both stock opt-out checks.
    def family(text):
        start = text.index('- (BOOL)supportsFamily:(MTLGPUFamily)gpuFamily {')
        return text[start:text.index('\n}', start)]
    original = family(upstream)
    start = original.index('            return sWsApple4;')
    end = original.index('\n', start)
    glass = runpy.run_path(str(Path(__file__).resolve().parents[1]/'scripts/yoga_glass_probe.py'))
    assert family(patched).count(glass['FAMILY']) == 1
    assert family(patched).count(glass['APPLE4']) == 1
    current = family(patched).replace(glass['FAMILY'], '').replace(glass['APPLE4'], '')
    assert current.startswith(original[:start]) and current.endswith(original[end:])
    (root/'apple4.inc').write_text(current[start:-len(original[end:])] + '\n')
    app = root/'imageblock'
    subprocess.run([*cxx, '-std=c++20', '-O2', '-Wall', '-Wextra', '-Werror', '-I', str(root),
                    '-I', str(root/'schema/include'), '-I', str(source/'cpp/pm4-a740/include'),
                    Path(__file__).with_name('yoga-metal-imageblock.cpp'), '-o', app], check=True)
    subprocess.run([*runner, app], check=True)


def check_patches(root):
    patch = builder['patch_nativemetal_for_x185']
    patch(root)
    patched = (root/objc).read_text()
    assert 'yoga_pm4_blit_published' not in patched and 'yoga_ws_once(self->_acceleratorPort, 23u)' not in patched
    assert 'yogaClearPipeline' not in patched and 'nm_pm4_enable_x185_compositor' not in patched
    assert 'used_compositor_route' not in (root/'cpp/pm4-a740/src/emitter.cpp').read_text()
    assert "nm_air_shader_clone(&inFlight->result, &compiled)" in patched
    assert "yogaCloned = (ast == NM_AIR_OK);" in patched
    assert "yoga_ws_once(port, yogaCloned ? 32u : 16u);" in patched
    assert 'Qualcomm Adreno X1-85 (NativeMetal V2)' in patched and '@"AdrenoX185"' in patched
    assert (root/'schema/resource_contract.schema').read_text().count('"ADRENO_X185_CHIP_ID"')==1
    for rel in ('cpp/pm4-a740/src/ib_writer.cpp', 'cpp/pm4-a740/include/pm4_a740/ib_writer.hpp'):
        assert (root/rel).read_bytes() == (source/rel).read_bytes()
    compiler = (root/'cpp/air-to-nir/src/ir3_pipeline.cpp').read_bytes()
    lowering = {p:p.read_bytes() for p in (root/'cpp/air-to-nir/src/air_to_nir.cpp',
                root/'cpp/air-to-nir/include/air_to_nir/air_to_nir.hpp',
                root/'cpp/air-to-nir/include/air_to_nir/air_to_nir_cabi.h')}
    cabi = root/'cpp/air-to-nir/src/air_to_nir_cabi.cpp'
    revision = cabi.read_bytes()
    patch(root)
    assert (root/objc).read_text() == patched
    assert (root/'cpp/air-to-nir/src/ir3_pipeline.cpp').read_bytes() == compiler
    assert cabi.read_bytes() == revision
    # An incremental build cannot use a pre-#157 compiler key.
    for old in (b'-yib1', b'-yib2', b'-yib3', b'-yib4', b'-yib5', b'-yib6', b'-yib7', b'-yib8'):
        cabi.write_bytes(revision.replace(b'-yib9', old))
        patch(root)
        assert (root/objc).read_text() == patched and cabi.read_bytes() == revision
        assert all(p.read_bytes() == data for p, data in lowering.items())
    # Keep the upstream system logger. No per-error file writes on the render thread.
    assert 'nmv2-err.log' not in patched
    assert 'os_log(nm_v2_os_log(), "nmv2-err #' in patched
    assert patched.count('nm_v2_init_ca_pacing_from_bootargs(') == 1
    assert '[[maybe_unused]] static void nm_v2_init_ca_pacing_from_bootargs(' in patched
    assert 'nm_v2_device_dpu_ubwc_scanout_mode(dev)' in patched
    assert 'if (geomUbwcScanoutEligible && st->_devInfo.chip_id != NM_ADRENO_X185_CHIP_ID &&' in patched
    assert 'if (st->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID || nm_v2_dpu_ubwc_scanout_mode(st->_dev) < 2)' in patched
    assert patched.count('if (yoga_has_mobile_dpu_layout(iosurface)) return nil;') == 3
    begin = patched.index('static inline bool yoga_has_mobile_dpu_layout(')
    guard = patched[begin:patched.index('\n}', begin)+2]
    (root/'tags.cpp').write_text('''
#include <cassert>
#include <cstring>
using IOSurfaceRef = unsigned;
using CFTypeRef = const char *;
#define CFSTR(x) x
unsigned releases = 0, errors = 0;
CFTypeRef IOSurfaceCopyValue(unsigned tags, const char *key) {
    if (!std::strcmp(key, "Opd2404UbwcSurfId")) return (tags & 1) ? key : nullptr;
    assert(!std::strcmp(key, "Opd2404Ubwc4"));
    return (tags & 2) ? key : nullptr;
}
void CFRelease(CFTypeRef ref) { assert(ref); ++releases; }
void nm_v2_oslog_err(const char *) { ++errors; }
''' + guard + '''
int main() {
    for (unsigned tags=0; tags<4; ++tags) {
        assert(yoga_has_mobile_dpu_layout(tags) == (tags != 0));
        assert(releases == tags && errors == tags);
    }
}
''')
    subprocess.run([*cxx, '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    'tags.cpp', '-o', 'tags'], cwd=root, check=True)
    subprocess.run([*runner, root/'tags'], check=True)
    assert 'NMV2DeviceState *commitSt = cb->_deviceState ?: nm_v2_state(_device);' in patched
    assert 'isWs && !sWsInlineCommit && hasExtIosWrite && !wsAsyncOk' in patched
    exercise_planes(root, patched, (source/objc).read_text())
    exercise_samplers(root, patched, (source/objc).read_text())
    exercise_imageblock(root, patched, (source/objc).read_text())
    exercise_fragment(root, patched)
    # Sizing, placement and GPU-ordered alias init must stay on the same upstream
    # implementation. In particular, no return to a blanket heap UBWC override.
    for rel in ('rust/metal-plan/src/batch_builder.rs', 'rust/backend-xnu-adreno/src/lib.rs'):
        assert (root/rel).read_bytes() == (source/rel).read_bytes()
    hints = runpy.run_path(str(Path(__file__).resolve().parents[1]/'scripts/yoga_heap_hints.py'))
    rel = 'rust/metal-plan/src/resource.rs'
    before = (source/rel).read_text()
    assert before.count(hints['ANCHOR']) == 1
    assert (root/rel).read_text() == before.replace(hints['ANCHOR'], hints['PATCHED'])
    assert patched.count('nm_v2_heap_color_layout_for_desc(') == 3
    selector = 'static inline uint16_t nm_v2_heap_color_layout_for_desc('
    end = '- (id<MTLTexture>)_newHeapTextureWithDescriptor:'
    upstream = (source/objc).read_text()
    assert patched[patched.index(selector):patched.index(end, patched.index(selector))] == \
        upstream[upstream.index(selector):upstream.index(end, upstream.index(selector))]


def draw_bundle_abi(root):
    """Match ObjC++'s real draw record to Rust, including the cached PSO tail."""
    header = source / objc.with_name('NativeMetalV2FFI.h')
    record = 'NmV2DrawBundle'
    text = header.read_text().split(f'typedef struct {record} {{', 1)[1].split('}', 1)[0]
    fields = re.findall(r'\b(\w+)(?:\[\d+\])?;', re.sub(r'/\*.*?\*/', '', text, flags=re.S))
    assert len(fields) == 117 and fields[-3:] == ['cached_pso', 'cached_cull_mode', 'cached_front_facing_cw']
    probes = [('sizeof', 'size_of'), ('alignof', 'align_of')]
    pairs = [(f'{op}({record})', f'{rs}::<{record}>()') for op, rs in probes]
    pairs.extend((f'offsetof({record},{field})', f'offset_of!({record},{field})') for field in fields)
    cpp = ['#include "NativeMetalV2FFI.h"', '#include <cstdio>', 'int main() {']
    cpp.extend(f'std::printf("%zu\\n", {c});' for c, _ in pairs)
    (root/'draw.cpp').write_text('\n'.join(cpp + ['}']))
    subprocess.run([*cxx, '-std=c++20', '-I', str(header.parent),
                    'draw.cpp', '-o', 'draw'], cwd=root, check=True)
    values = subprocess.check_output([*runner, root/'draw'], text=True).splitlines()
    assert len(values) == len(pairs)
    with (root/ffi).open('a') as out:
        out.write('\n#[test]\nfn yoga_draw_bundle_layout() {\n')
        for (_, rs), value in zip(pairs, values):
            out.write(f'    assert_eq!(std::mem::{rs}, {int(value)});\n')
        out.write('}\n')


def exercise_x185(root):
    # Change only the mock GPU's reported ID in the scratch tree. The schema's
    # gen2 GMEM, swizzle, bank-bit and macrotile values match gYogaDeviceInfo.
    replace = builder['replace_once']
    replace(root/transport, 'chip_id: ADRENO740_CHIP_ID,',
            'chip_id: native_metal_schema::ADRENO_X185_CHIP_ID,')
    replace(root/transport, '    ADRENO740_CHIP_ID, ADRENO740_GMEM_BASE,', '    ADRENO740_GMEM_BASE,')
    # Use upstream's real registry and packet serializer, including the
    # unlocked lease snapshot that feeds normal production submissions.
    fixture = root / 'rust/metal-plan/src/batch_builder.rs'
    anchor = '    #[test]\n    fn v417_lazy_gpu_ubwc_flag_init_for_aliased_heap_textures() {'
    replace(fixture, anchor, r"""
    #[test]
    fn yoga_heap_image_hints_live_and_snapshot() {
        for snapshot in [false, true] {
            for expected in [33u64, 9, 11] {
                let mut reg = ResourceRegistry::new(1, MemoryLimits::default());
                let standalone = reg_rt(&mut reg, 21);
                let buf = reg_buf(&mut reg, 22, 4096);
                assert_eq!(RegistryView::Live(&reg).barrier_hints(buf), 4);
                let mut heap = reg.get_live(standalone).unwrap().descriptor;
                heap.token.id = 23;
                heap.token.kind = ResourceKind::Heap as u16;
                heap.gpu_addr.va = ADRENO740_VA_START + 0x200_0000;
                heap.gpu_addr.size_bytes = 1024 * 1024;
                heap.visibility.capability_flags |= visibility_flags::UBWC_APPROVED_BY_BACKEND;
                heap.width = 0; heap.height = 0; heap.stride_bytes = 0; heap.pixel_format = 0;
                reg.register_resource(heap, None, None).unwrap();
                let mut targets = [standalone; 2];
                if expected != 33 {
                    let (layout, size, pitch) = if expected == 11 {
                        let u = crate::layout::compute_ubwc4_layout(
                            128, 128, PixelFormat::Bgra8Unorm as u16, 1, 1, 1).unwrap();
                        (ImageLayout::Ubwc4, u.total_bo_bytes, u.pixel_pitch)
                    } else { (ImageLayout::Linear, 128 * 512, 512) };
                    for (i, tok) in targets.iter_mut().enumerate() {
                        tok.id = 24 + i as u64;
                        reg.create_heap_subresource(heap.token, *tok, 0, size, 4096, layout,
                            PixelFormat::Bgra8Unorm as u16, 128, 128, pitch).unwrap();
                        reg.clear_needs_ubwc_flag_init(tok.id);
                        if i == 0 { assert!(reg.mark_aliasable(*tok).unwrap()); }
                    }
                    assert!(reg.resources_alias(targets[0], targets[1]));
                }
                let mut plan = CommandPlan::new(901, BackendKind::XnuAdreno, 0,
                    batch_flags::ALLOW_UBWC | batch_flags::ALLOW_GMEM_BINNING);
                for texture in targets {
                    assert_eq!(RegistryView::Live(&reg).barrier_hints(texture), expected);
                    plan.begin_render_pass_with_desc(RenderPassDescriptor {
                        color_attachments: vec![RenderPassAttachment {
                            texture, load_action: LoadAction::Load, store_action: StoreAction::Store,
                            clear_value: [0; 4], resolve_texture: None,
                        }],
                        depth_stencil_attachment: None, render_width: 128, render_height: 128,
                        sample_count: 1, render_mode: RenderMode::Sysmem,
                        stencil_clear_value: 0, stencil_flags: 0,
                    }, true).unwrap();
                    plan.end_render_pass().unwrap();
                }
                let frozen = if snapshot {
                    let mut scratch = PrepareScratch::default();
                    let mut vecs = PreparedVecs::default();
                    scratch.reset(16, 8);
                    vecs.prepare_for_batch(16, 16);
                    plan.pin_and_snapshot_with_scratch(&mut reg, &mut scratch, &mut vecs, &mut Vec::new()).unwrap();
                    assert!(scratch.resolved_meta.can_unlock);
                    for texture in targets {
                        assert_eq!(RegistryView::Snap(&scratch.resolved_meta).barrier_hints(texture), expected);
                    }
                    plan.prepare_inprocess_unlocked_with_scratch(1, &mut scratch, vecs).unwrap()
                        .serialize_inprocess().unwrap()
                } else {
                    plan.freeze_to_batch_inprocess(&reg, &mut CacheOwnershipTracker::default(), 1).unwrap()
                };
                let (commands, _) = decode_batch(&frozen.batch_bytes);
                let barriers: Vec<_> = commands.iter().filter(|c| c.opcode == CommandOpcode::Barrier as u16).collect();
                assert_eq!(barriers.len(), 1);
                let b = barriers[0];
                assert_eq!(b.pass_id, 0);
                let flags = command_flags::REQUIRES_CACHE_FLUSH | command_flags::REQUIRES_CACHE_INVALIDATE;
                assert_eq!(b.flags & flags, flags);
                let color = u64::from(stage_mask::COLOR_OUTPUT);
                assert_eq!(b.inline_args, [color, color, expected, 0, 0]);
            }
        }
    }

""" + anchor)
    # Also exercise the live alias / idle reuse checks with the full UI size.
    original = (root/ffi).read_text()
    test = 'heap_ubwc_alloc_inits_flags_when_unaliased_and_preserves_live_overlap'
    start = original.index('    fn ' + test)
    case = original[start:original.index('\n    }', start)+6]
    large = case.replace(test, 'yoga_large_heap').replace('128, 128,', '2944, 1840,')
    assert large.count('                128,\n                128,') == 3
    large = large.replace('                128,\n                128,', '                2944,\n                1840,')
    replace(root/ffi, case, case + '\n\n    #[test]\n' + large)
    with (root/ffi).open('a') as out:
        out.write(r"""
// Check the actual Yoga wait policy independently of the upstream default.
#[test]
fn yoga_wait_policy_and_poisoned_status() {
    use backend_xnu_adreno::abi::status_page::{FLAG_IRQ_RETIRE, FLAG_POISONED};
    assert_eq!(DEFAULT_WAIT_SPIN_US, 15);
    for (input, expected) in [(None, 15000), (Some("bad"), 15000), (Some("0"), 0),
                              (Some(" 45 "), 45000), (Some("501"), 500000)] {
        assert_eq!(parse_wait_spin_budget_ns(input), expected);
    }
    assert_eq!(remaining_timeout_after_spin(16_000, 15_000), 1_000);
    assert_eq!(remaining_timeout_after_spin(10_000, 15_000), 1);
    assert_eq!(remaining_timeout_after_spin(0, 15_000), 0);
    assert!(status_page_can_spin(FLAG_IRQ_RETIRE, 2, u32::MAX));
    assert!(!status_page_can_spin(FLAG_IRQ_RETIRE, u32::MAX, 2));
    assert!(!status_page_can_spin(FLAG_IRQ_RETIRE | FLAG_POISONED, 2, 2));
    assert!(!status_page_can_spin(0, 2, 2));
}

#[test]
fn yoga_device_and_xr_compat() {
    let mut dev = core::ptr::null_mut();
    assert_eq!(nm_v2_device_create(0, &mut dev), NM_V2_OK);
    let mut info = NmV2DeviceInfo::default();
    assert_eq!(nm_v2_device_get_info(dev, &mut info), NM_V2_OK);
    assert_eq!(info.chip_id, 0x43050c01);
    assert!(!native_metal_schema::is_supported_adreno_chip(0));
    assert_eq!(nm_v2_map_mtl_pixel_format(0), PixelFormat::None as u16);
    for fmt in [94, 550, 551] {
        assert_eq!(nm_v2_map_mtl_pixel_format(fmt), PixelFormat::Bgr10A2Unorm as u16);
        assert_eq!(nm_v2_required_linear_bytes_per_row(nm_v2_map_mtl_pixel_format(fmt), 2944), 11776);
    }
    for fmt in 552..=555 {
        assert_eq!(nm_v2_map_mtl_pixel_format(fmt), PixelFormat::None as u16);
    }
    // Owned R8 allocations use a 256-byte pitch alignment. The b3a8 fallback
    // for imported IOSurfaces is only 64-byte aligned. Test both real views.
    let alpha = nm_v2_map_mtl_pixel_format(10);
    assert_eq!(nm_v2_bytes_per_pixel(alpha), 1);
    assert_eq!(nm_v2_required_linear_bytes_per_row(alpha, 2944), 3072);
    let mut backing = vec![0u8; 27086848 + 4095 + 12288];
    let base = (backing.as_mut_ptr() as u64 + 4095) & !4095;
    let kind = ResourceKind::ExternalIoSurface as u16;
    let color = nm_v2_map_mtl_pixel_format(550);
    assert_eq!(nm_v2_bytes_per_pixel(color), 4);
    let mut surface = NmV2ResourceInfo::default();
    let mut access = 3;
    for (front, gap) in [(0u64, 0u64), (4096, 8192)] {
        let total = 27086848 + front + gap;
        assert_eq!(nm_v2_resource_alloc_ex(dev, kind, total, 4096, color, ImageLayout::Linear as u16,
            2944, 1840, 11776, base, access, &mut access, &mut surface), NM_V2_OK);
        let mut rgb = NmV2ResourceInfo::default();
        let mut a8 = NmV2ResourceInfo::default();
        for (offset, pitch, format, view) in [(front, 11776u32, color, &mut rgb),
                                               (front + 11776 * 1840 + gap, 2944u32, alpha, &mut a8)] {
            assert_eq!(nm_v2_resource_create_view(dev, surface.token_id, surface.token_generation,
                surface.token_kind, surface.token_flags, kind, offset, u64::from(pitch) * 1840,
                format, 2944, 1840, pitch, view), NM_V2_OK);
            assert_eq!(view.gpu_va, surface.gpu_va + offset);
        }
        assert_eq!(a8.gpu_va-rgb.gpu_va, 11776 * 1840 + gap);
        let mut invalid = NmV2ResourceInfo::default();
        let import = |generation, at, view: &mut NmV2ResourceInfo|
            nm_v2_resource_create_view(dev, surface.token_id, generation,
                surface.token_kind, surface.token_flags, kind, at, 2944 * 1840,
                alpha, 2944, 1840, 2944, view);
        assert_eq!(import(surface.token_generation, total-100, &mut invalid), NM_V2_ERR_INVALID_ARG);
        assert_eq!(import(surface.token_generation, u64::MAX-42, &mut invalid), NM_V2_ERR_INVALID_ARG);
        assert_eq!(import(surface.token_generation+1, front, &mut invalid), NM_V2_ERR_PLAN);
        for view in [&a8, &rgb, &surface] {
            assert_eq!(nm_v2_resource_destroy(dev, view.token_id, view.token_generation,
                view.token_kind, view.token_flags), NM_V2_OK);
        }
        assert_eq!(import(surface.token_generation, front, &mut invalid), NM_V2_ERR_PLAN);
    }
    nm_v2_device_destroy(dev);
}
""")
    draw_bundle_abi(root)
    required = ('yoga_heap_image_hints_live_and_snapshot',
                'yoga_large_heap', 'yoga_device_and_xr_compat', 'yoga_wait_policy_and_poisoned_status',
                'yoga_draw_bundle_layout', 'wait_spin_budget_timeout_and_status_page_guards',
                'nm03_opt_nm1_gmem_fb_fetch_and_status_page_view_retire', test,
                'xr10_is_a_frontend_alias_only_and_fp16_views_share_their_backing',
                'v417_lazy_gpu_ubwc_flag_init_for_aliased_heap_textures',
                'rule1_3_5_heap_aliasing_inserts_barrier_and_retains_parent_heap',
                'xnu_backend_method19_submit_manifest_seed_and_legacy',
                'method21_flex_manifest_carries_up_to_160_accesses_and_falls_back_to_method19')
    env = {k:v for k,v in os.environ.items() if not k.startswith(('NATIVE_METAL_', 'NM_V2_'))}
    result = subprocess.run(['cargo', 'test', '--locked', '--offline', '--lib',
                             '-p', 'backend-xnu-adreno', '-p', 'metal-plan', '-p', 'native-metal-v2-ffi',
                             '--', 'yoga_', 'ubwc', 'heap', 'manifest', 'view', 'fence', 'destroy_ex',
                             'wait_spin_budget_timeout_and_status_page_guards'], env=env, cwd=root,
                            stdout=subprocess.PIPE, text=True)
    print(result.stdout)
    result.check_returncode()
    for name in required:
        assert name + ' ... ok' in result.stdout, name


with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    for sub in ('schema', 'rust', 'cpp/air-to-nir/include'):
        shutil.copytree(source/sub, root/sub)
    for rel in (objc, objc.with_name('NativeMetalXR10.h'), 'Cargo.toml', 'Cargo.lock', 'cpp/air-to-nir/src/air_to_nir_cabi.cpp',
                'cpp/air-to-nir/src/air_to_nir.cpp', 'cpp/air-to-nir/src/ir3_pipeline.cpp',
                'cpp/pm4-a740/src/emitter.cpp',
                'cpp/pm4-a740/src/ib_writer.cpp', 'cpp/pm4-a740/include/pm4_a740/ib_writer.hpp'):
        (root/rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source/rel, root/rel)
    check_patches(root)
    if frontend_only:
        print('PASS NativeMetal frontend patches and b3a8 views (Rust suite not run)')
    else:
        exercise_x185(root)
