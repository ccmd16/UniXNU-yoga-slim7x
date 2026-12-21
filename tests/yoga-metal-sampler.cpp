// SPDX-License-Identifier: MIT
// yoga-metal-heap.py extracts the original and staged Objective-C++ expressions.
// Only the descriptor property reads are mocked. Use the real X1-85 packer.
#include <cassert>
#include <cstdio>
#include <cstring>
#include "pm4_a740/descriptors_a740.h"

enum MTLSamplerAddressMode {
    MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeMirrorClampToEdge,
    MTLSamplerAddressModeRepeat, MTLSamplerAddressModeMirrorRepeat,
    MTLSamplerAddressModeClampToZero, MTLSamplerAddressModeClampToBorderColor
};
enum MTLSamplerBorderColor {
    MTLSamplerBorderColorTransparentBlack, MTLSamplerBorderColorOpaqueBlack,
    MTLSamplerBorderColorOpaqueWhite
};
struct Descriptor {
    MTLSamplerAddressMode sAddressMode, tAddressMode, rAddressMode;
    MTLSamplerBorderColor borderColor;
    bool normalizedCoordinates;
};
#include "map-sampler.inc"

static void encode(Descriptor descriptor, bool patched, uint32_t *out) {
    NmA740SamplerDescParams sp{};
    if (patched) {
#include "yoga-sampler.inc"
    } else {
#include "original-sampler.inc"
    }
    assert(nm_a740_pack_sampler_descriptor(&sp, out) == NM_EMIT_OK);
}

using NSUInteger=unsigned;
constexpr unsigned MTLSamplerMinMagFilterLinear=1;
struct NMV2DeviceState { unsigned chip; };
static NMV2DeviceState *nm_v2_state(NMV2DeviceState *s){return s;}
static unsigned nm_v2_state_chip_id(NMV2DeviceState *s){return s->chip;}
static void filters(unsigned min, unsigned mag, const char *process, unsigned chip,
                    unsigned aniso, bool eligible) {
    NMV2DeviceState state{chip}, *self=&state, *yogaCubic=nullptr;
    struct { unsigned minFilter,magFilter,maxAnisotropy; } descriptor{min,mag,aniso};
    struct { unsigned min_filter,mag_filter; } is{min,mag};
    uint32_t words[3][16]{};
    for(int which=0;which<3;++which){
        NmA740SamplerDescParams sp{};
        sp.max_anisotropy=aniso;
#define NM_V2_NOTE_UNSUPPORTED(detail) ((void)(detail))
#define TARGET_OS_OSX 1
#define getprogname() process
        if(which==0){
#include "original-filter.inc"
        } else if(which==1){
#include "yoga-filter.inc"
        } else {
#include "air-filter.inc"
        }
#undef getprogname
#undef TARGET_OS_OSX
#undef NM_V2_NOTE_UNSUPPORTED
        assert(nm_a740_pack_sampler_descriptor(&sp,words[which])==NM_EMIT_OK);
    }
    const bool changed=eligible && (min==2 || mag==2);
    assert(bool(yogaCubic)==changed);
    assert(!std::memcmp(words[1],words[changed ? 2 : 0],sizeof(words[0])));
    const unsigned delta=(min==2 ? 8u : 0u) | (mag==2 ? 2u : 0u);
    assert((words[0][0]^words[1][0])==(changed ? delta : 0u));
    // Model 8x magnification between adjacent texel centers on a linear ramp.
    // This illustrates quantization only, without assuming a particular UI shader.
    if (changed && mag==2) {
        const auto sample=[](uint32_t word, unsigned phase) {
            const unsigned mode=(word>>1)&3u;
            assert(mode<=1u);
            return mode==1u ? phase : (phase<4u ? 0u : 8u);
        };
        for (unsigned p=1;p<8;++p) {
            assert(sample(words[0][0],p)!=p);
            assert(sample(words[1][0],p)==p);
        }
    }
}

int main() {
    for(unsigned min=0;min<3;++min) for(unsigned mag=0;mag<3;++mag){
        filters(min,mag,"WindowServer",NM_ADRENO_X185_CHIP_ID,1,true);
        filters(min,mag,"WindowServerHelper",NM_ADRENO_X185_CHIP_ID,1,false);
        filters(min,mag,"backboardd",NM_ADRENO_X185_CHIP_ID,1,false);
        filters(min,mag,nullptr,NM_ADRENO_X185_CHIP_ID,1,false);
        filters(min,mag,"WindowServer",NM_ADRENO_X185_CHIP_ID,4,false);
        filters(min,mag,"WindowServer",NM_ADRENO740_CHIP_ID,1,false);
        filters(min,mag,"WindowServer",NM_ADRENO750_CHIP_ID,1,false);
    }
    puts("PASS 5 X1-85 WindowServer cubic requests match AIR linear fallback, 58 controls unchanged");
    unsigned changed=0, mixed=0, controls=0;
    for (unsigned i=0; i<216; ++i) for (unsigned c=0; c<3; ++c) {
        Descriptor d{MTLSamplerAddressMode(i%6), MTLSamplerAddressMode((i/6)%6),
                     MTLSamplerAddressMode(i/36), MTLSamplerBorderColor(c), true};
        const auto has=[&](MTLSamplerAddressMode mode) {
            return d.sAddressMode==mode || d.tAddressMode==mode || d.rAddressMode==mode;
        };
        const bool zero=has(MTLSamplerAddressModeClampToZero);
        const bool border=has(MTLSamplerAddressModeClampToBorderColor);
        uint32_t before[16]{}, after[16]{};
        static_assert(sizeof(before)==NM_A740_BINDLESS_DESC_BYTES);
        encode(d,false,before);
        encode(d,true,after);
        if (zero && !border && c) {
            // FASTBORDERCOLOREN remains set. Only the color changes to zero.
            assert(before[2]==(c==1 ? 0x14u : 0x1cu) && after[2]==0x10u);
            before[2]=after[2];
            ++changed;
        } else if (zero && border) ++mixed;
        else ++controls;
        assert(!std::memcmp(before,after,sizeof(before)));
    }
    assert(changed==122 && mixed==90 && controls==436);

    const uint16_t formats[]={NM_FMT_A8_UNORM, NM_FMT_R8_UNORM, NM_FMT_RG16_FLOAT,
        NM_FMT_RGBA8_UNORM, NM_FMT_BGRA8_UNORM, NM_FMT_BGR10A2_UNORM, NM_FMT_RGBA16_FLOAT};
    for (uint16_t fmt:formats) {
        NmA740TextureDescParams p{};
        p.gpu_va=0x102000000ull;
        p.width=p.height=64;
        p.depth_or_layers=p.mip_levels=p.sample_count=1;
        p.stride_bytes=512;
        p.layout=NM_LAYOUT_LINEAR;
        p.tex_type=NM_A740_TEX_2D;
        p.pixel_format=fmt;
        const uint8_t sw[]={NM_A740_SWIZ_RED,NM_A740_SWIZ_GREEN,NM_A740_SWIZ_BLUE,NM_A740_SWIZ_ALPHA};
        uint32_t tex[16]{};
        assert(nm_a740_pack_texture_descriptor_ex(&p,sw,0.0f,tex)==NM_EMIT_OK);
        // The A7xx texture swizzle supplies constant one on absent alpha.
        const bool noAlpha=fmt==NM_FMT_R8_UNORM || fmt==NM_FMT_RG16_FLOAT;
        assert(((tex[0]>>13)&7)==(noAlpha ? 5u : 3u));
    }
    puts("PASS A7xx sampler: 122 zero-border corrections, 90 mixed and 436 controls unchanged, 7 texture views");
}
