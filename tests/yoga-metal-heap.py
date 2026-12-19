#!/usr/bin/env python3
"""Exercise both frontend layout decisions against NativeMetal's actual PM4 calculators, no GPU."""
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
bool nm_v2_shared_rt_ubwc_allowed(uint32_t chip) { return chip==NM_ADRENO750_CHIP_ID; }
/*before*/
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
    unsigned changed=0, same=0;
    uint64_t saved=0;
    const bool disabled=std::getenv("NATIVE_METAL_DISABLE_HEAP_UBWC")!=nullptr;
    for (uint32_t chip:{NM_ADRENO_X185_CHIP_ID,NM_ADRENO740_CHIP_ID,NM_ADRENO750_CHIP_ID}) {
        for (auto fmt:{NM_FMT_R8_UNORM,NM_FMT_BGRA8_UNORM,NM_FMT_RGBA8_UNORM,NM_FMT_RGBA16_FLOAT,
                       NM_FMT_BGR10A2_UNORM,NM_FMT_BC1_RGBA}) {
            for (MTLTextureDescriptor desc: {
                MTLTextureDescriptor{40,44}, {170,54}, {128,255}, {128,256}, {128,257}, {16,2047},
                {16,2048}, {15,24}, {2944,1840}, {64,64,7}, {64,64,1}, {64,64,3},
                {64,64,5,MTLTextureType2D,MTLStorageModeShared},
                {64,64,5,MTLTextureType2D,MTLStorageModeMemoryless}, {64,64,5,MTLTextureType2DArray}
            }) for (int variant=0;variant<5;++variant) {
                unsigned samples=variant==1?2:1, mips=variant==2?2:1, slices=variant==3?2:1;
                const bool is3D=variant==4;
                auto before=prior(desc,fmt,samples,mips,is3D,slices,chip);
                auto after=nm_v2_heap_color_layout_for_desc(desc,fmt,samples,mips,is3D,slices,chip);
                if (before==after) {
                    if (!disabled && !variant && chip==NM_ADRENO_X185_CHIP_ID &&
                        fmt==NM_FMT_BGRA8_UNORM && desc.width==40) std::abort();
                    ++same;
                    continue;
                }
                assert(!disabled && !variant && chip==NM_ADRENO_X185_CHIP_ID && (desc.usage&4));
                assert(desc.width*desc.height<32768 && desc.storageMode==MTLStorageModePrivate);
                assert(desc.textureType==MTLTextureType2D && before==NM_LAYOUT_UBWC_4 && after==NM_LAYOUT_TILED_6_3);
                auto oldSize=checkLayout(desc,fmt,before), newSize=checkLayout(desc,fmt,after);
                assert(oldSize>=newSize+4096);
                saved+=oldSize-newSize;
                ++changed;
            }
        }
    }
    assert(changed+same==1350 && (disabled ? !changed : changed>0));
    std::printf("heap UBWC disabled=%d, changed=%u, unchanged=%u, fixture bytes saved=%llu\n",
                disabled,changed,same,(unsigned long long)saved);
}
'''
with tempfile.TemporaryDirectory() as td:
    work = Path(td)
    objc = work/'NativeAdrenoMetalV2.mm'
    objc.write_text(pin, encoding='utf-8')
    builder['patch_heap_and_submit'](objc)
    patched = objc.read_text(encoding='utf-8')
    builder['patch_heap_and_submit'](objc)
    assert patched == objc.read_text(encoding='utf-8')
    query = section(patched[patched.index('- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:'):],
                    'if (heapColorLayout == NM_LAYOUT_UBWC_4)', 'if (sampleCount == 1 && !is3D && (mips > 1')
    alloc = section(patched, 'if (heapColorLayout == NM_LAYOUT_UBWC_4)', ' else if (sampleCount == 1 && !is3D')
    code = fixture.replace('/*before*/', selector(pin).replace('nm_v2_heap_color_layout_for_desc', 'prior'))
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
    subprocess.run([exe], env=env, check=True)
    subprocess.run([exe], env=dict(env, NATIVE_METAL_DISABLE_HEAP_UBWC='1'), check=True)
