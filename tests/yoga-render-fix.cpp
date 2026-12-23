// SPDX-License-Identifier: MIT
// Model the selected SSA graph on the CPU. Run the actual injected callback
// and the upstream v325 expression. No GPU or Mesa runtime is required.
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

using vec = std::array<float, 4>;
constexpr unsigned NM_AIR_CHIP_ADRENO_X185 = 0x43050c01u;
constexpr unsigned NM_AIR_REFL_YOGA_FS_NORM = 1u << 29;
constexpr unsigned NM_AIR_REFL_YOGA_FS_SPLIT_NORM = 1u << 27;
enum { MESA_SHADER_FRAGMENT, MESA_SHADER_VERTEX, MESA_SHADER_COMPUTE };
enum { nir_metadata_control_flow, nir_instr_type_alu };
enum { nir_op_fdot2, nir_op_fdot3, nir_op_fdot4, nir_op_fsqrt, nir_op_frsq, nir_op_fadd, nir_op_fmul, nir_op_ffma };
struct nir_instr { unsigned type=nir_instr_type_alu; };
struct nir_def {
    vec v{};
    unsigned bit_size=16, num_components=1;
    nir_instr *instr=nullptr;
};
struct nir_alu_src {
    struct { nir_def *ssa=nullptr; } src;
    unsigned swizzle[4]{0,1,2,3};
};
struct nir_alu_instr {
    nir_instr instr{};
    unsigned op=nir_op_fsqrt;
    nir_def def{};
    nir_alu_src src[3]{};
    bool exact=false;
};
struct nir_builder {
    unsigned cursor=0, used=0;
    nir_def pool[9]{};
    nir_def *make(float v, unsigned bs=32) {
        assert(used < std::size(pool));
        auto *p=&pool[used++];
        p->v[0]=v;
        p->bit_size=bs;
        return p;
    }
};
static nir_instr *nir_def_instr(nir_def *d) { return d->instr; }
static bool nir_alu_instr_is_exact(nir_alu_instr *a) { return a->exact; }
static unsigned nir_before_instr(nir_instr *) { return 1; }
static nir_alu_instr *nir_instr_as_alu(nir_instr *i) { return reinterpret_cast<nir_alu_instr *>(i); }
static void nir_def_replace(nir_def *old, nir_def *rep) { *old=*rep; }
static float half(float x) {
    const float rounded=static_cast<float>(static_cast<_Float16>(x));
    return std::abs(rounded) < 0x1p-14f ? std::copysign(0.f,rounded) : rounded;
}
static nir_def *nir_f2f16(nir_builder *b, nir_def *v) {
    assert(v->bit_size==32 && v->num_components==1);
    return b->make(half(v->v[0]),16);
}
static nir_def *nir_f2f32(nir_builder *b, nir_def *v) {
    assert(v->bit_size==16);
    auto *d=b->make(0);
    d->num_components=v->num_components;
    d->v=v->v;
    return d;
}
static nir_def *nir_mov_alu(nir_builder *b, nir_alu_src src, unsigned n) {
    auto *d=b->make(0,src.src.ssa->bit_size);
    d->num_components=n;
    for(unsigned i=0;i<n;++i) d->v[i]=src.src.ssa->v[src.swizzle[i]];
    return d;
}
static nir_def *nir_fdot(nir_builder *b, nir_def *x, nir_def *y) {
    assert(x==y && x->bit_size==32);
    float s=0;
    for(unsigned i=0;i<x->num_components;++i) s+=x->v[i]*y->v[i];
    return b->make(s);
}
static nir_def *nir_fsqrt(nir_builder *b,nir_def *x) { return b->make(std::sqrt(x->v[0])); }
static nir_def *nir_frsq(nir_builder *b,nir_def *x) { return b->make(1.f/std::sqrt(x->v[0])); }
static nir_def *nir_channel(nir_builder *b,nir_def *v,unsigned i){
    assert(i<v->num_components);
    return b->make(v->v[i],v->bit_size);
}
static nir_def *nir_vec2(nir_builder *b,nir_def *x,nir_def *y){
    assert(x->bit_size==y->bit_size);
    auto v=b->make(x->v[0],x->bit_size);
    v->v[1]=y->v[0];v->num_components=2;
    return v;
}
#include "widen.inc"

struct Shader {
    struct { unsigned stage=MESA_SHADER_FRAGMENT; } info;
    nir_alu_instr root{}, dot{};
    nir_def input{};
    Shader(float x,float y) {
        input.num_components=4;
        input.v={half(x),half(y),4,5};
        dot.op=nir_op_fdot2;
        dot.src[0].src.ssa=dot.src[1].src.ssa=&input;
        dot.def.instr=&dot.instr;
        dot.def.v[0]=half(half(input.v[0]*input.v[0])+half(input.v[1]*input.v[1]));
        root.src[0].src.ssa=&dot.def;
        root.def.v[0]=half(std::sqrt(dot.def.v[0]));
    }
    Shader(const Shader&)=delete;
};

static bool nir_shader_alu_pass(Shader *s, bool (*pass)(nir_builder *,nir_alu_instr *,void *),
                                unsigned metadata, void *data) {
    assert(metadata==nir_metadata_control_flow);
    nir_builder b;
    const bool progress=pass(&b,&s->root,data);
    assert(b.cursor==unsigned(progress));
    return progress;
}

static unsigned run(Shader *nir, unsigned chip_id=NM_AIR_CHIP_ADRENO_X185) {
#include "dispatch.inc"
    struct { unsigned flags=0; } refl;
#include "report.inc"
    return refl.flags;
}

static nir_def *nir_fmul(nir_builder *b,nir_def *x,nir_def *y) {return b->make(x->v[0]*y->v[0]);}
static nir_def *nir_flt(nir_builder *b,nir_def *x,nir_def *y) {return b->make(x->v[0]<y->v[0]);}
static nir_def *nir_imm_floatN_t(nir_builder *b,float c,unsigned bs) {return b->make(c,bs);}
static nir_def *nir_bcsel(nir_builder *,nir_def *c,nir_def *a,nir_def *b) {return c->v[0]?a:b;}
static float contracted(float value, bool positive=false) {
    nir_builder b;
    auto *x=b.make(value);
    nir_alu_instr s,r;
    auto *sq=&s,*best_rsq=&r;
    s.src[0].src.ssa=x;
    r.def=*nir_frsq(&b,x);
    const auto is_strictly_pos_float=[=](nir_def *){ return positive; };
    unsigned folded_fast=0, folded_guarded=0;
#include "contract.inc"
    assert(folded_fast==unsigned(positive) && folded_fast+folded_guarded==1);
    return rep->v[0];
}

// Replay AIR which already expressed length as separate operations.
static float expanded(float x, float y, bool fused, bool reciprocal=false) {
    Shader q(x,y);
    nir_alu_instr sq{};
    sq.op=nir_op_fmul;
    sq.def.instr=&sq.instr;
    sq.def.num_components=2;
    sq.src[0].src.ssa=sq.src[1].src.ssa=&q.input;
    q.dot.op=fused ? nir_op_ffma : nir_op_fadd;
    q.dot.src[fused?2:1].src.ssa=&sq.def;
    q.dot.src[fused?2:1].swizzle[0]=1;
    if (!fused) q.dot.src[0].src.ssa=&sq.def;
    q.root.op=reciprocal ? nir_op_frsq : nir_op_fsqrt;
    if (x==3 && y==4) {
        sq.exact=true;assert(!run(&q));
        sq.exact=false;
        sq.src[1].swizzle[1]=0;assert(!run(&q));
        sq.src[1].swizzle[1]=1;
        assert(!run(&q,0x43050a01u));
    }
    const float old=q.dot.def.v[0];
    assert(run(&q)==(NM_AIR_REFL_YOGA_FS_NORM|NM_AIR_REFL_YOGA_FS_SPLIT_NORM));
    assert(q.dot.def.v[0]==old);
    return q.root.def.v[0];
}
static void controls() {
    for(bool fused:{true,false}) {
        assert(expanded(3,4,fused)==5.f && expanded(3,4,fused,true)==half(.2f));
        assert(expanded(2944,1840,fused)==half(std::hypot(2944.f,1840.f)));
        assert(expanded(256,1,fused)==256.f);
        assert(expanded(0x1p-11f,0,fused)==0x1p-11f);
    }
    Shader g(3,4);
    for(unsigned chip:{0x43050a01u,0x43051401u}) assert(!run(&g,chip));
    for(unsigned stage:{MESA_SHADER_VERTEX,MESA_SHADER_COMPUTE}) {
        g.info.stage=stage;
        assert(!run(&g));
    }
    g.info.stage=MESA_SHADER_FRAGMENT;
    g.dot.exact=true;
    assert(!run(&g));
    g.dot.exact=false;
    g.root.exact=true;
    assert(!run(&g));
    g.root.exact=false;
    g.root.def.bit_size=32;
    assert(!run(&g));
    g.root.def.bit_size=16;
    g.dot.op=nir_op_fadd;
    assert(!run(&g));
    g.dot.op=nir_op_fdot2;
    auto distinct=g.input;
    g.dot.src[1].src.ssa=&distinct;
    assert(!run(&g));
    g.dot.src[1].src.ssa=&g.input;
    g.dot.src[1].swizzle[0]=2;
    assert(!run(&g));
    g.dot.src[0].swizzle[0]=2;
    assert(run(&g) && g.root.def.v[0]==half(std::sqrt(32.f)));
    for(unsigned op:{nir_op_fdot3,nir_op_fdot4}) {
        Shader q(3,4);
        q.dot.op=op;
        q.root.op=nir_op_frsq;
        assert(run(&q) && q.root.def.v[0]==half(1.f/std::sqrt(op==nir_op_fdot3?41.f:66.f)));
    }
    assert(contracted(0)==0 && contracted(-0.f)==0 && contracted(4,true)==2);
    assert(std::isnan(contracted(std::numeric_limits<float>::infinity())));
    assert(std::isnan(contracted(std::numeric_limits<float>::infinity(),true)));
    Shader zero(0,0);
    assert(run(&zero) && zero.root.def.v[0]==0);
    zero.root.op=nir_op_frsq;
    assert(run(&zero) && std::isinf(zero.root.def.v[0]));
}

int main() {
    controls();
    for(float d:{0x1p-11f,0x1p-7f,1.f,255.875f,256.f,2944.f}) {
        Shader g(d,0);
        float before=g.dot.def.v[0];
        if(d>=256) assert(std::isnan(contracted(before)));
        if(d<0x1p-7f) assert(before==0);
        assert(run(&g)==NM_AIR_REFL_YOGA_FS_NORM);
        assert(g.root.def.v[0]==d && g.dot.def.v[0]==before);
    }
    // Compare capsule coverage in normalized screen units with a float
    // reference, at the same quantized input locations and output format.
    unsigned bad=0,partial=0,total=0;
    auto coverage=[](float v){return std::clamp(10.5f-v*2048.f,0.f,1.f);};
    for(int y=-14;y<=14;++y) for(int x=-60;x<=60;++x) {
        float dx=std::max(0.f,std::abs(x+.5f)-32.f)/2048.f,dy=(y+.5f)/2048.f;
        Shader g(dx,dy);
        float truth=coverage(half(std::hypot(dx,dy)));
        bad+=(std::abs(coverage(g.root.def.v[0])-truth)>.01f);
        partial+=(truth>0 && truth<1);
        ++total;
        assert(run(&g) && coverage(g.root.def.v[0])==truth);
        for(bool fma:{true,false}) assert(coverage(expanded(dx,dy,fma))==truth);
    }
    assert(bad>0 && partial>0);
    std::printf("PASS staged X1-85 geometric lowering, %u mask pixels, %u partial, "
                "%u half-FTZ mismatches before and 0 after, expanded MUL, FMA, native sqrt edge cases and stage controls\n",
                total,partial,bad);
}
