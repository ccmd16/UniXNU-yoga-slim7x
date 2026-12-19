#!/usr/bin/env python3
"""Compare #129 and guarded X1-85 heap layouts with the pinned PM4 calculators, no GPU."""
from pathlib import Path
import os
import runpy
import subprocess
import sys
import tempfile

builder = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'tools/build-yoga-gpu-addon-ci.py'))
if len(sys.argv) != 2:
    raise SystemExit(f"usage: {sys.argv[0]} <NativeMetal {builder['NATIVEMETAL_PIN']['commit']}>")
root = Path(sys.argv[1]).resolve()
pm = root / 'cpp/pm4-a740'
pin = (root / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm').read_text(encoding='utf-8')


def section(text, start, end):
    idx = text.index(start)
    return text[idx:text.index(end, idx)]


def selector(text):
    # Use a POD object on the host in place of ObjC property access.
    body = section(text, 'static inline uint16_t nm_v2_heap_color_layout_for_desc(',
                   '- (id<MTLTexture>)_newHeapTextureWithDescriptor:')
    return body.replace('MTLTextureDescriptor *desc', 'const MTLTextureDescriptor &desc')


fixture = r'''
#include "pm4_a740/ubwc_a740.h"
#include <cassert>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <initializer_list>
using BOOL = bool;
using NSUInteger = uint64_t;
using MTLTextureUsage = unsigned;
constexpr bool YES = true, NO = false;
enum { MTLTextureType2D, MTLTextureType2DMultisample, MTLTextureType2DArray,
       MTLTextureType2DMultisampleArray, MTLStorageModePrivate, MTLStorageModeShared,
       MTLStorageModeMemoryless };
enum { MTLTextureUsageUnknown=0, MTLTextureUsageShaderRead=1, MTLTextureUsageShaderWrite=2,
       MTLTextureUsageRenderTarget=4 };
struct MTLTextureDescriptor {
    NSUInteger width, height;
    unsigned usage=5, textureType=MTLTextureType2D, storageMode=MTLStorageModePrivate;
};
bool nm_v2_is_bc_format(uint16_t fmt) { return fmt==NM_FMT_BC1_RGBA; }
/*shared*/
/*before*/
/*flag_free*/
/*after*/
struct MTLSizeAndAlign { uint64_t size, align; };
static MTLSizeAndAlign sizeFor(MTLTextureDescriptor desc, uint16_t fmt, uint16_t heapColorLayout) {
    /*query*/
    std::abort();
}
static uint64_t checkLayout(MTLTextureDescriptor desc, uint16_t fmt, uint16_t heapColorLayout) {
    uint16_t layout=0;
    uint32_t pitch=0, layerSizeBytes=0;
    uint64_t totalBytes=0, align=0;
    /*allocate*/
    auto query = sizeFor(desc, fmt, heapColorLayout);
    assert(layout==heapColorLayout && pitch && align==4096 && align==query.align);
    assert(totalBytes==query.size && totalBytes==layerSizeBytes);
    auto validate=[&](uint64_t size) {
        if(layout==NM_LAYOUT_UBWC_4) {
            NmA740Ubwc4Layout ubwc{};
            return nm_a740_validate_ubwc4_surface(4096,size,1,desc.width,desc.height,pitch,fmt,1,1,1,&ubwc);
        }
        NmA740Tiled63Layout tiled{};
        return nm_a740_validate_tiled63_surface(4096,size,1,desc.width,desc.height,pitch,fmt,1,1,&tiled);
    };
    assert(validate(totalBytes)==NM_EMIT_OK && validate(totalBytes-1)==NM_EMIT_ERR_BOUNDS_OVERFLOW);
    return totalBytes;
}
int main() {
    unsigned changed=0, same=0, linear=0, tiled=0, otherUbwc=0;
    uint64_t saved=0;
    const bool disabled=std::getenv("NATIVE_METAL_DISABLE_HEAP_UBWC") ||
                        std::getenv("NATIVE_METAL_DISABLE_UBWC") ||
                        std::getenv("NATIVE_METAL_DISABLE_HEAP_TILED");
    for (uint32_t chip:{NM_ADRENO_X185_CHIP_ID,NM_ADRENO740_CHIP_ID,NM_ADRENO750_CHIP_ID}) {
        for (auto fmt:{NM_FMT_R8_UNORM,NM_FMT_BGRA8_UNORM,NM_FMT_RGBA8_UNORM,NM_FMT_RGBA16_FLOAT,
                       NM_FMT_BGR10A2_UNORM,NM_FMT_BC1_RGBA}) {
            for (MTLTextureDescriptor desc: {
                MTLTextureDescriptor{40,44}, {170,54}, {128,255}, {128,256}, {128,257}, {16,2047},
                {16,2048}, {15,24}, {2944,1840}, {64,64,7}, {64,64,1}, {64,64,3},
                {64,64,5,MTLTextureType2D,MTLStorageModeShared},
                {64,64,5,MTLTextureType2D,MTLStorageModeMemoryless}, {64,64,5,MTLTextureType2DArray},
                {2944,1840,7}, {2944,1840,3}, {1537,977}, {2048,2048}, {2944,1840,0},
                {128,128,5,MTLTextureType2DMultisample}, {128,128,5,MTLTextureType2DMultisampleArray}
            }) for (int variant=0;variant<5;++variant) {
                unsigned samples=variant==1?2:1, mips=variant==2?2:1, slices=variant==3?2:1;
                const bool is3D=variant==4;
                auto before=prior(desc,fmt,samples,mips,is3D,slices,chip);
                auto after=nm_v2_heap_color_layout_for_desc(desc,fmt,samples,mips,is3D,slices,chip);
                if (chip==NM_ADRENO_X185_CHIP_ID) {
                    assert(after==flagFree(desc,fmt,samples,mips,is3D,slices,chip));
                    assert(after!=NM_LAYOUT_UBWC_4);
                    if (after==NM_LAYOUT_LINEAR) ++linear;
                    if (after==NM_LAYOUT_TILED_6_3) ++tiled;
                    if (!disabled && !variant && fmt==NM_FMT_BGRA8_UNORM && desc.width==2944 &&
                        desc.height==1840 && desc.usage==5) {
                        assert(before==NM_LAYOUT_UBWC_4 && after==NM_LAYOUT_TILED_6_3);
                    }
                } else {
                    assert(before==after);
                    otherUbwc += after==NM_LAYOUT_UBWC_4;
                }
                if (before==after) {
                    ++same;
                    continue;
                }
                assert(!disabled && !variant && chip==NM_ADRENO_X185_CHIP_ID && (desc.usage&6));
                assert(before==NM_LAYOUT_UBWC_4 && after==NM_LAYOUT_TILED_6_3);
                auto oldSize=checkLayout(desc,fmt,before), newSize=checkLayout(desc,fmt,after);
                assert(oldSize>=newSize+4096);
                saved+=oldSize-newSize;
                ++changed;
            }
        }
    }
    assert(changed+same==1980 && linear);
    assert(disabled ? !changed : changed && tiled && otherUbwc);
    std::printf("heap UBWC disabled=%d, changed=%u, unchanged=%u, X185 linear=%u tiled=%u, fixture bytes saved=%llu\n",
                disabled,changed,same,linear,tiled,(unsigned long long)saved);
}
'''
with tempfile.TemporaryDirectory() as td:
    work = Path(td)
    objc = work/'NativeAdrenoMetalV2.mm'
    legacy = work/'prior.mm'
    legacy.write_text(pin, encoding='utf-8')
    builder['patch_heap_and_submit'](legacy, protect_heap_aliases=False)
    previous = legacy.read_text(encoding='utf-8')
    objc.write_text(pin, encoding='utf-8')
    builder['patch_heap_and_submit'](objc)
    patched = objc.read_text(encoding='utf-8')
    builder['patch_heap_and_submit'](objc)
    assert patched == objc.read_text(encoding='utf-8')
    query = section(patched[patched.index('- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:'):],
                    'if (heapColorLayout == NM_LAYOUT_UBWC_4)', 'if (sampleCount == 1 && !is3D && (mips > 1')
    alloc = section(patched, 'if (heapColorLayout == NM_LAYOUT_UBWC_4)', ' else if (sampleCount == 1 && !is3D')
    name = 'nm_v2_heap_color_layout_for_desc'
    start = 'static inline uint16_t '+name
    end = '- (id<MTLTexture>)_newHeapTextureWithDescriptor:'
    # No changes relative to #129 in non-heap allocation, IOSurface import,
    # command submission, or either size / allocation caller.
    assert previous.replace(section(previous, start, end), section(patched, start, end)) == patched
    shared = section(pin, 'static inline BOOL nm_v2_shared_rt_ubwc_allowed(', '#if NM_V2_HAS_AIR_REFLECTION_TYPES')
    code = fixture.replace('/*shared*/', shared).replace('/*before*/', selector(previous).replace(name, 'prior'))
    # The pin's own heap-UBWC-off path is the reference for every X1 case.
    off = selector(pin).replace(name, 'flagFree').replace('!sDisableHeapUbwc &&', 'false && !sDisableHeapUbwc &&')
    code = code.replace('/*flag_free*/', off)
    code = code.replace('/*after*/', selector(patched)).replace('/*query*/', query)
    code = code.replace('/*allocate*/', alloc.replace('return nil;', 'std::abort();'))
    test = work/'case.cpp'
    test.write_text(code, encoding='utf-8')
    exe = work/('case.exe' if os.name == 'nt' else 'case')
    flags = ['-std=c++20', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers',
             '-DNM_ADRENO_X185_CHIP_ID=0x43050c01u',
             '-I'+str(root/'schema/include'), '-I'+str(pm/'include'), '-I'+str(pm/'third_party/mesa-registers/generated')]
    if os.environ.get('SANITIZE'):
        flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run([os.environ.get('CXX', 'clang++'), *flags, pm/'src/ubwc_a740.cpp', test, '-o', exe], check=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith('NATIVE_METAL_')}
    for controls in ({}, {'HEAP_UBWC':'1'}, {'UBWC':'1'}, {'HEAP_TILED':'1'}, {'SHARED_RT_UBWC':'0'},
                     {'HEAP_STORAGE_UBWC':'1'}, {'HEAP_CS_ONLY_UBWC':'1'}):
        options = {'NATIVE_METAL_DISABLE_'+key: value for key,value in controls.items()}
        subprocess.run([exe], env={**env, **options}, check=True)
