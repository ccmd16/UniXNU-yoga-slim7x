// SPDX-License-Identifier: MIT
// Host evaluation of the staged AIR expressions, descriptor and MRT packers.
// No device instructions are executed. Model a reference 2x2 quad explicitly.
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <thread>
#include "air_to_nir/air_to_nir.hpp"
#include "air_to_nir/air_cache_cabi.h"
#include "native_metal/command_batch.h"
#include "pm4_a740/descriptors_a740.h"
#include "pm4_a740/mesa_a740_regs.hpp"

using namespace nm::air;
using Quad = std::array<float, 4>;
constexpr unsigned yoga=NM_AIR_CHIP_ADRENO_X185;
struct nir_def { Quad v; unsigned bit_size=32; };
struct Builder {
    nir_def pool[8]{};
    unsigned used=0, fine=0;
    nir_def *make(Quad v, unsigned bits=32) {
        assert(used<8);
        pool[used]={v,bits};
        return &pool[used++];
    }
};
static nir_def *nir_f2f32(Builder *b,nir_def *d){assert(d->bit_size==16);return b->make(d->v);}
static nir_def *nir_f2f16(Builder *b,nir_def *d){assert(d->bit_size==32);return b->make(d->v,16);}
static nir_def *nir_fabs(Builder *b,nir_def *d){
    Quad q=d->v;
    for(auto &v:q) v=std::fabs(v);
    return b->make(q);
}
static nir_def *nir_fadd(Builder *b,nir_def *x,nir_def *y){
    Quad q=x->v;
    for(unsigned i=0;i<4;++i) q[i]+=y->v[i];
    return b->make(q);
}
static nir_def *nir_ddx_fine(Builder *b,nir_def *d){
    assert(d->bit_size==32);
    ++b->fine;
    auto [a,c,e,f]=d->v;
    return b->make({c-a,c-a,f-e,f-e});
}
static nir_def *nir_ddy_fine(Builder *b,nir_def *d){
    assert(d->bit_size==32);
    ++b->fine;
    auto [a,c,e,f]=d->v;
    return b->make({e-a,f-c,e-a,f-c});
}
// A shared top/left derivative models a counterexample, not an assertion
// about the lane layout or output of any particular device.
static nir_def *nir_ddx(Builder *b,nir_def *d){
    float x=d->v[1]-d->v[0]; return b->make({x,x,x,x});
}
static nir_def *nir_ddy(Builder *b,nir_def *d){
    float y=d->v[2]-d->v[0]; return b->make({y,y,y,y});
}
static bool starts_with(std::string_view a,std::string_view b){return a.starts_with(b);}
static unsigned reflect(const LoweredReflectionMeta &meta, uint32_t chip_id=yoga) {
    struct {const LoweredReflectionMeta &meta;} res{meta};
    NmAirReflection refl{};
#include "reflect.inc"
    return refl.flags;
}
struct nir_shader { struct {AirStage stage;} info; };
constexpr auto MESA_SHADER_FRAGMENT=AirStage::Fragment;
#include "shfl.inc"
    return true; // reached the upstream eligibility scan
}
static Quad derivative(uint32_t chip, AirStage stage, std::string_view name, Quad v, unsigned bits,
                       unsigned expectedFine) {
    Builder b_;
    LoweredReflectionMeta meta_;
    AirEntryPointMeta entry_{};
    entry_.stage=stage;
    struct Arg { nir_def *ssa; } out{};
    std::array<Arg,1> args{{{b_.make(v,bits)}}};
    auto apply=[&](){
#include "deriv.inc"
        return false;
    };
    assert(apply() && out.ssa->bit_size==bits && b_.fine==expectedFine);
    assert(reflect(meta_,chip)==((chip==yoga && expectedFine) ? NM_AIR_REFL_YOGA_FINE_FS : 0u));
    return out.ssa->v;
}

static void testPolicy(bool force) {
    assert(!reflect({}));
    for(unsigned chip:{NM_AIR_CHIP_ADRENO_740,yoga,NM_AIR_CHIP_ADRENO_750})
        for(auto stage:{AirStage::Vertex,AirStage::Compute,AirStage::Fragment})
            for(unsigned bits:{16u,32u}){
                bool fine=force && stage==AirStage::Fragment;
                nir_shader shader{{stage}};
                assert(lower_fs_deriv_to_shfl_xor(&shader,chip)==(!fine && stage==AirStage::Fragment));
                auto eval=[&](const char *s, unsigned axes){
                    return derivative(chip,stage,s,{0,2,-1,4},bits,fine ? axes : 0u);
                };
                for(auto op:{"air.dfdx.f32","air.fast_dfdx.f32"})
                    assert(eval(op,1)==(fine ? Quad{2,2,5,5} : Quad{2,2,2,2}));
                for(auto op:{"air.dfdy.f32","air.fast_dfdy.f32"})
                    assert(eval(op,1)==(fine ? Quad{-1,2,-1,2} : Quad{-1,-1,-1,-1}));
                assert(eval("air.fwidth.f32",2)==(fine ? Quad{3,4,6,7} : Quad{3,3,3,3}));
            }
    puts("PASS staged fragment dfdx/dfdy/fast/fwidth, FP16 widening, SHFL gate, A740/A750 and non-FS controls");
}

#include "fp16.inc"
#include "inline-map.inc"
struct Slot { uint32_t dwords[16]{}; };
static NmAirInlineSamplerInfo decode(uint64_t raw0){
    NmAirInlineSamplerInfo si{};
#include "decode.inc"
    return si;
}
static Slot pack(const NmAirInlineSamplerInfo &is){
    NmA740SamplerDescParams sp{};
#include "inline-params.inc"
    Slot slot{};
    assert(nm_a740_pack_sampler_descriptor(&sp,slot.dwords)==NM_EMIT_OK);
    return slot;
}
static NmAirInlineSamplerInfo sampler(unsigned s,unsigned t,unsigned border,unsigned mip=2,
                                      uint64_t lo=0,uint64_t hi=0x7c00){
    // R deliberately uses border. A 2D sample only exercises S and T.
    return decode(s | (t<<3) | (1u<<9) | (1u<<11) | (mip<<13) | (8u<<16) |
                  (lo<<24) | (hi<<40) | (uint64_t(border)<<56));
}
static NmAirCompiledShader cacheRoundTrip() {
    assert(std::string_view(nm_air_compiler_revision()).ends_with("-yib7"));
    uint8_t sample[16]={42}; // synthetic payload, never submitted
    NmAirCompileRequest request{};
    request.function_name="rounded";
    request.bitcode_bytes=sample;
    request.bitcode_size=sizeof(sample);
    NmAirCacheKey key{};
    assert(nm_air_cache_compute_key(yoga,&request,&key)==NM_AIR_OK);
    NmAirCompiledShader written{}, loaded{};
    written.ir3_bytes=sample;
    written.ir3_byte_count=sizeof(sample);
    auto &r=written.reflection;
    r.chip_id=yoga;
    r.binary_bytes=sizeof(sample);
    r.stage=NM_AIR_STAGE_FRAGMENT;
    r.flags=NM_AIR_REFL_YOGA_FINE_FS|NM_AIR_REFL_YOGA_TXF|NM_AIR_REFL_NEED_PIXLOD;
    auto inlineSampler=sampler(0,1,0,2,0x3800,0x4300);
    r.inline_sampler_count=1;
    r.inline_samplers=&inlineSampler;
    assert(nm_air_cache_load(".",yoga,&key,&loaded)==NM_AIR_CACHE_MISS);
    assert(nm_air_cache_store(".",&key,&written)==NM_AIR_CACHE_STORED);
    assert(nm_air_cache_load(".",yoga,&key,&loaded)==NM_AIR_CACHE_HIT);
    assert(loaded.reflection.flags==r.flags && loaded.reflection.inline_sampler_count==1);
    auto &is=loaded.reflection.inline_samplers[0];
    assert(is.address_s==0 && is.address_t==1 && is.lod_min==0.5f && is.lod_max==3.5f);
    // Exercise PR #96's actual deep-copy and concurrent cache reader
    // with one immutable result shared across compiler waiters.
    std::array<std::thread,8> workers;
    for (auto &t:workers) t=std::thread([&]{
        for (unsigned j=0;j<8;++j) {
            NmAirCompiledShader copy{},hit{};
            assert(nm_air_shader_clone(&loaded,&copy)==NM_AIR_OK);
            assert(copy.ir3_bytes!=loaded.ir3_bytes && copy.ir3_byte_count==loaded.ir3_byte_count);
            assert(!std::memcmp(copy.ir3_bytes,loaded.ir3_bytes,loaded.ir3_byte_count));
            assert(copy.reflection.flags==r.flags && copy.reflection.chip_id==yoga);
            assert(copy.reflection.inline_samplers!=loaded.reflection.inline_samplers);
            copy.reflection.inline_samplers[0].address_s=3;
            assert(nm_air_cache_load(".",yoga,&key,&hit)==NM_AIR_CACHE_HIT);
            assert(hit.reflection.inline_samplers[0].address_s==0 && hit.reflection.flags==r.flags);
            nm_air_shader_free(&hit);
            nm_air_shader_free(&copy);
        }
    });
    for(auto &t:workers)t.join();
    assert(is.address_s==0);
    puts("PASS real AIR yib7 cache miss/store/hit and 64 concurrent #96 deep clones with private reflection");
    return loaded;
}

enum MTLBlendFactor {
    MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorSourceColor, MTLBlendFactorOneMinusSourceColor,
    MTLBlendFactorSourceAlpha, MTLBlendFactorOneMinusSourceAlpha, MTLBlendFactorDestinationColor,
    MTLBlendFactorOneMinusDestinationColor, MTLBlendFactorDestinationAlpha, MTLBlendFactorOneMinusDestinationAlpha,
    MTLBlendFactorSourceAlphaSaturated, MTLBlendFactorBlendColor, MTLBlendFactorOneMinusBlendColor,
    MTLBlendFactorBlendAlpha, MTLBlendFactorOneMinusBlendAlpha, MTLBlendFactorSource1Color,
    MTLBlendFactorOneMinusSource1Color, MTLBlendFactorSource1Alpha, MTLBlendFactorOneMinusSource1Alpha
};
enum MTLBlendOperation { MTLBlendOperationAdd, MTLBlendOperationSubtract, MTLBlendOperationReverseSubtract,
                         MTLBlendOperationMin, MTLBlendOperationMax };
#include "blend-map.inc"
#include "rb-map.inc"
struct Blend {
    uint8_t blend_enable,src_rgb_factor,dst_rgb_factor,rgb_blend_op,src_alpha_factor,dst_alpha_factor,alpha_blend_op;
};
static Blend blend(MTLBlendFactor src=MTLBlendFactorOne){
    bool synthesizedEmptyDepthFs=false;
    struct {
        bool isBlendingEnabled=true;
        MTLBlendFactor sourceRGBBlendFactor, destinationRGBBlendFactor=MTLBlendFactorOneMinusSourceAlpha;
        MTLBlendFactor sourceAlphaBlendFactor=MTLBlendFactorOne, destinationAlphaBlendFactor=MTLBlendFactorOneMinusSourceAlpha;
        MTLBlendOperation rgbBlendOperation=MTLBlendOperationAdd, alphaBlendOperation=MTLBlendOperationAdd;
    } ca{};
    ca.sourceRGBBlendFactor=src;
    Blend ms{};
#include "blend-params.inc"
    return ms;
}
static uint32_t packedBlend(Blend state){
    unsigned i=0;
    Blend mrts[]={state};
#include "rb-pack.inc"
    return static_cast<uint32_t>(rb_bl.value);
}

using io_service_t=unsigned;
static uint64_t seen;
static void yoga_plugin_progress(io_service_t port,unsigned m){
    assert(port==42 && ((m>=27 && m<=31) || (m>=37 && m<=44)) && !(seen & (1ULL<<(m-1))));
    seen|=1ULL<<(m-1);
}
#include "progress.inc"
struct Pipeline { unsigned _fsInlineSamplerCount; Slot _fsInlineSamplers[2]; };
using id=Pipeline*;
static id publish(Pipeline *pso, const NmAirCompiledShader &result, Blend ms, unsigned chip=yoga,
                  const char *process="WindowServer",bool winner=true,unsigned colorWriteMask=15,
                  bool synthesizedEmptyDepthFs=false,bool noFragment=false) {
    struct {struct {unsigned chip_id;} _devInfo; unsigned _acceleratorPort;} state{{chip},42}, *st=&state;
    struct {bool _hasAirCompiled; const NmAirCompiledShader &_airCompiled;} fn{true,result}, *fsFn=noFragment ? nullptr : &fn;
    auto nm_v2_publish_pipeline=[&](auto*,int,id obj){return winner ? obj : nullptr;};
    const int cacheKey=0;
    const auto [blendEnable,srcRgb,dstRgb,rgbOp,srcAlpha,dstAlpha,alphaOp]=ms;
#define getprogname() process
#define TARGET_OS_OSX 1
#define NM_V2_HAS_AIR_COMPILER 1
#include "publish.inc"
#undef NM_V2_HAS_AIR_COMPILER
#undef TARGET_OS_OSX
#undef getprogname
}
static void testPublication() {
    auto shader=cacheRoundTrip();
    const auto bounded=pack(shader.reflection.inline_samplers[0]);
    assert((bounded.dwords[1]>>20)==128 && ((bounded.dwords[1]>>8)&4095u)==896);
    Pipeline pso{2,{bounded,pack(sampler(1,0,1))}};
    publish(&pso,shader,blend(),NM_AIR_CHIP_ADRENO_740);
    publish(&pso,shader,blend(),yoga,"WindowServerHelper");
    publish(&pso,shader,blend(),yoga,"WindowServer",false);
    publish(&pso,shader,blend(),yoga,"WindowServer",true,15,true);
    publish(&pso,shader,blend(),yoga,"WindowServer",true,15,false,true);
    auto straight=blend(MTLBlendFactorSourceAlpha);
    Pipeline control{2,{pack(sampler(1,1,2)),pack(sampler(2,3,1,0))}};
    assert((control._fsInlineSamplers[0].dwords[1]>>8)==4094);
    assert(publish(&control,{},straight)==&control && !seen);
    assert(publish(&control,{},blend(),yoga,"WindowServer",true,0)==&control && !seen);
    publish(&control,shader,straight);
    assert(seen==(1u<<26));
    Pipeline transparent{1,{pack(sampler(0,1,0,0))}};
    publish(&transparent,{},straight);
    assert(seen==(3u<<26));
    Pipeline opaque{1,{pack(sampler(1,0,2))}};
    publish(&opaque,{},straight);
    assert(seen==(7u<<26));
    publish(&pso,shader,straight);
    assert(seen==(15u<<26));
    for(int i=0;i<3;++i) assert(publish(&pso,shader,blend())==&pso && seen==(31u<<26));
    shader.reflection.flags=NM_AIR_REFL_YOGA_SLICE;
    shader.reflection.stage=NM_AIR_STAGE_COMPUTE;
    publish(&control,shader,straight);
    shader.reflection.flags=NM_AIR_REFL_YOGA_FS_NORM;
    shader.reflection.stage=NM_AIR_STAGE_FRAGMENT;
    publish(&control,shader,straight,NM_AIR_CHIP_ADRENO_740);
    publish(&control,shader,straight,yoga,"WindowServerHelper");
    assert(seen==(31u<<26));
    for(int i=0;i<3;++i) publish(&control,shader,straight);
    assert(seen==((31u<<26)|(1ULL<<36)));
    shader.reflection.flags=NM_AIR_REFL_CS_WGS_IDIV;
    shader.reflection.stage=NM_AIR_STAGE_COMPUTE;
    publish(&control,shader,straight);
    assert(seen==((31u<<26)|(1ULL<<36)));
    shader.reflection.stage=NM_AIR_STAGE_FRAGMENT;
    shader.reflection.flags=NM_AIR_REFL_YOGA_FS_NORM|NM_AIR_REFL_YOGA_FS_SPLIT_NORM;
    publish(&control,shader,straight);
    assert(seen==((31u<<26)|(3ULL<<36)));
    nm_air_shader_free(&shader);
    puts("PASS published X1-85 WindowServer pipeline markers 27-31/37/38, compute isolation and deduplication");
}

static void testAxes(){
    auto base=seen;
    // No mip levels implies a zero interval even for a positive min override.
    auto one=pack(sampler(0,0,0,0,0x3c00,0x4300));
    assert((one.dwords[1]&0xffffff40u)==0x40u);
    struct Bound { uint32_t _a740Descriptor[16]; } dyn{};
    struct Table { Bound *fragmentSamplers[16]; } bindings{}, *_slots=&bindings;
    struct State { unsigned _acceleratorPort; } st{42};
    struct CB { State *_deviceState; } cb{&st}, *_cmdBuf=&cb;
    struct Pso { bool _yogaGeometry; unsigned _fsInlineSamplerCount;
                 Slot _fsInlineSamplers[2]; } pso{false,1,{one}}, *_pipeline=&pso;
    auto draw=[&](bool drawTail,bool pipelineJustChanged,bool preparedFsBindless,
                  unsigned _fsSampMask,unsigned fsReflSampMask) {
#include "axes.inc"
    };
    draw(true,true,true,0,0);
    pso._yogaGeometry=true;
    draw(false,true,true,0,0);
    draw(true,false,false,0,0);
    assert(seen==base);
    draw(true,true,false,0,0);
    assert(seen==(base|(1ULL<<38)|(1ULL<<41)));
    pso._fsInlineSamplers[0]=pack(sampler(1,0,0));
    auto reverse=pack(sampler(0,1,0));
    std::memcpy(dyn._a740Descriptor,reverse.dwords,sizeof reverse.dwords);
    bindings.fragmentSamplers[15]=&dyn;
    draw(true,false,true,32768,0);
    assert((seen&(1ULL<<39)) && !(seen&(1ULL<<40)));
    draw(true,false,true,32768,32768);
    assert(seen&(1ULL<<40));
    pso._fsInlineSamplerCount=2;
    pso._fsInlineSamplers[0]=pack(sampler(1,1,0));
    pso._fsInlineSamplers[1]=pack(sampler(0,0,1));
    draw(true,true,true,0,0);
    assert(seen==(base|(63ULL<<38)));
    puts("PASS no-mip clamps and committed geometry draw S/T controls");
}

static void testPixels(){
    const auto over=packedBlend(blend()), doubled=packedBlend(blend(MTLBlendFactorSourceAlpha));
    const unsigned unit=FACTOR_ONE | (BLEND_DST_PLUS_SRC<<5) | (FACTOR_ONE_MINUS_SRC_ALPHA<<8);
    assert(over==(unit|(unit<<16)));
    assert((doubled&31u)==FACTOR_SRC_ALPHA && (doubled>>16)==unit);
    auto composite=[](unsigned word,float src,float alpha,float dst){
        assert(((word>>8)&31u)==FACTOR_ONE_MINUS_SRC_ALPHA);
        return src*((word&31u)==FACTOR_ONE ? 1.f : alpha)+dst*(1-alpha);
    };
    for(unsigned c:{0u,1u,2u}){
        auto border=pack(sampler(0,1,c)), edge=pack(sampler(1,1,c));
        assert(border.dwords[2]==(c==0 ? 0x10u : c==1 ? 0x14u : 0x1cu));
        auto row=[](const Slot &s,int x){
            const unsigned mode=(s.dwords[0]>>5)&7u;
            assert(((s.dwords[0]>>8)&7u)==A6XX_TEX_CLAMP_TO_EDGE);
            if(x>=8 && mode==A6XX_TEX_CLAMP_TO_BORDER) return (s.dwords[2]&12u) ? 1.f : 0.f;
            assert(mode==A6XX_TEX_CLAMP_TO_BORDER || mode==A6XX_TEX_CLAMP_TO_EDGE);
            return x>=7 ? .5f : 0.f;
        };
        for(int x=8;x<96;++x){
            assert(row(edge,x)==.5f && row(border,x)==(c ? 1.f : 0.f));
            if(!c) for(float bg:{0.f,1.f}){
                assert(composite(over,.25f,row(edge,x),bg)!=bg);
                assert(composite(over,0.f,row(border,x),bg)==bg);
            }
        }
    }
    // Signed distance near a rounded corner. Compare against independent
    // adjacent pixel differences for each row/column of each quad.
    unsigned partial=0, differing=0;
    for(float radius:{3.25f,7.75f,14.5f,24.25f})
        for(int y=0;y<28;y+=2) for(int x=0;x<28;x+=2){
            Quad q{};
            for(int i=0;i<4;++i) q[i]=std::hypot(x+(i&1)+.5f,y+(i>>1)+.5f)-radius;
            auto upstream=derivative(yoga,AirStage::Fragment,"air.fwidth.f32",q,32,0);
            auto coarse=derivative(NM_AIR_CHIP_ADRENO_740,AirStage::Fragment,"air.fwidth.f32",q,32,0);
            for(int i=0;i<4;++i){
                const float w=std::fabs(q[i]-q[i^1])+std::fabs(q[i]-q[i^2]);
                assert(w>0 && upstream[i]==coarse[i]);
                auto coverage=[&](float width){return std::clamp(.5f-q[i]/width,0.f,1.f);};
                float a=coverage(w);
                if(a==0 || a==1) continue;
                ++partial;
                differing+=std::fabs(coverage(coarse[i])-a)>1.e-5f;
                // White over white cannot form a dark outline. Applying
                // alpha twice to premultiplied source RGB would do so.
                assert(composite(over,a,a,1)==1 && composite(doubled,a,a,1)<1);
                assert(composite(over>>16,a,a,1)==1);
            }
        }
    assert(partial && differing);
    printf("PASS packed border/edge row model, premultiplied MRT, %u partial rounded pixels, %u shared-width differences\n",
           partial,differing);
}
int main(int argc,char**){
    testPolicy(argc>1);
    if(argc==1) { testPublication(); testAxes(); testPixels(); }
}
