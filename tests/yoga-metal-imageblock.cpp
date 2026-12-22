// SPDX-License-Identifier: MIT
// Evaluate the actual staged NIR builder expressions on scalar lanes. Each
// vector component is independent. This does not run the Mesa backend.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "schema/include/native_metal/resource_contract.h"
#include "pm4_a740/pm4_a740_cabi.h"

constexpr uint32_t NM_AIR_CHIP_ADRENO_X185=0x43050c01;
using nir_def=uint32_t;
struct Builder {
    unsigned size,grid,group;
    nir_def values[5]{};
    unsigned count=0;
    nir_def *constant(unsigned n) { assert(count<5);values[count]=n;return &values[count++]; }
};
static nir_def *nir_load_workgroup_size(Builder *b){return &b->size;}
static nir_def *nir_load_base_workgroup_id(Builder *b,int bits){assert(bits==32);return &b->grid;}
static nir_def *nir_load_workgroup_id(Builder *b){return &b->group;}
static nir_def *nir_imul(Builder *b,nir_def *x,nir_def *y){return b->constant(*x * *y);}
static nir_def *nir_isub(Builder *b,nir_def *x,nir_def *y){return b->constant(*x - *y);}
static nir_def *nir_ult(Builder *b,nir_def *x,nir_def *y){return b->constant(*x < *y);}
static nir_def *nir_umin(Builder *b,nir_def *x,nir_def *y){return b->constant(*x < *y ? *x : *y);}
static nir_def *nir_bcsel(Builder *,nir_def *cond,nir_def *x,nir_def *y){return *cond ? x : y;}
static unsigned before(Builder b) {
#include "before.inc"
    return *wgs;
}
static unsigned after(Builder b,unsigned chip_id=NM_AIR_CHIP_ADRENO_X185) {
#include "after.inc"
    return *wgs;
}
static unsigned missing(unsigned live,unsigned step,unsigned extent) {
    unsigned writes[97]{},holes=0;
    assert(step && extent<=97);
    for(unsigned lid=0;lid<live;++lid)
        for(unsigned i=lid;i<extent;i+=step) ++writes[i];
    for(unsigned i=0;i<extent;++i) {assert(writes[i]<=1);holes+=!writes[i];}
    return holes;
}
using io_service_t=unsigned;
static unsigned seen=0;
static void yoga_plugin_progress(io_service_t port,uint32_t marker){
    const auto bit=1u<<(marker-1u);
    assert(port==77 && !(seen&bit));seen|=bit;
}
#include "progress.inc"
struct NMV2DeviceState { io_service_t _acceleratorPort; uint32_t chip; };
static NMV2DeviceState *nm_v2_state(NMV2DeviceState *self){return self;}
static uint32_t nm_v2_state_chip_id(NMV2DeviceState *st){return st->chip;}
constexpr bool NO=false;
static bool macApple4(NMV2DeviceState *self,bool sWsApple4,const char *process="WindowServer"){
#define getprogname() process
#define TARGET_OS_OSX 1
#include "apple4.inc"
#undef TARGET_OS_OSX
#undef getprogname
}
static bool mobileApple4(NMV2DeviceState *self,bool sWsApple4){
#define TARGET_OS_OSX 0
#include "apple4.inc"
#undef TARGET_OS_OSX
}
static void testApple4(){
    NMV2DeviceState yoga{77,NM_ADRENO_X185_CHIP_ID}, a740{77,NM_ADRENO740_CHIP_ID},
                    a750{77,NM_ADRENO750_CHIP_ID}, noPort{0,NM_ADRENO_X185_CHIP_ID};
    const unsigned prior=seen, denied=1u<<(13-1), reported=1u<<(5-1);
    assert(!macApple4(&yoga,false) && !mobileApple4(&yoga,false));
    assert(macApple4(nullptr,true) && !macApple4(&noPort,true) && seen==prior);
    for(int i=0;i<3;++i) assert(!macApple4(&yoga,true));
    assert(seen==(prior|denied));
    assert(macApple4(&yoga,true,"backboardd") && macApple4(&yoga,true,nullptr));
    assert(macApple4(&yoga,true,"WindowServerHelper"));
    assert(!macApple4(&yoga,false,"Finder"));
    assert(macApple4(&a740,true) && macApple4(&a750,true));
    assert(mobileApple4(&yoga,true) && !macApple4(&yoga,true));
    assert(seen==(prior|denied|reported));
}
static bool ws=false;
static void airResult(bool primary, bool fallback, bool success, bool haveKey, bool hasDir,
                      int storeResult, const char *process="WindowServer", uint32_t cacheChipId=NM_ADRENO_X185_CHIP_ID,
                      bool carried=false) {
    NMV2DeviceState state{77,cacheChipId}, *st=&state;
    constexpr int NM_AIR_OK=0, NM_AIR_CACHE_STORED=2;
    bool cacheHit=primary;
#include "air-primary.inc"
    cacheHit |= fallback;
    const char *cacheDir=hasDir ? "cache" : nullptr;
    constexpr unsigned NM_AIR_REFL_YOGA_TXF=1u<<30;
    struct {struct {unsigned flags;} reflection;} compiled{{carried ? NM_AIR_REFL_YOGA_TXF : 0u}};
    int ast=success ? NM_AIR_OK : -1, cacheKey=0, stores=0;
    auto nm_air_cache_store=[&](const char *,int *,auto *){++stores;return storeResult;};
    if (!cacheHit) {
#include "air-store.inc"
    }
    assert(stores==int(!cacheHit && success && hasDir && haveKey));
#define TARGET_OS_OSX 1
#define getprogname() process
#include "air-report.inc"
#undef getprogname
#undef TARGET_OS_OSX
}
static void testAir() {
    unsigned want=seen;
    airResult(true,false,true,true,true,2,"WindowServerHelper");
    airResult(false,true,true,true,false,2,"backboardd");
    airResult(false,false,true,true,true,2,"WindowServer",NM_ADRENO740_CHIP_ID);
    airResult(false,false,false,true,true,2);
    assert(seen==want);
    for (unsigned repeat=0; repeat<3; ++repeat) {
        airResult(true,false,true,true,true,2);
        want|=1u<<13;assert(seen==want);
        airResult(false,true,true,true,false,2);
        want|=(1u<<14)|(1u<<18);assert(seen==want);
        airResult(false,false,true,false,true,2);
        want|=1u<<15;assert(seen==want);
        airResult(false,false,true,true,true,0); // concurrent sandbox writer
        assert(seen==want);
        airResult(false,false,true,true,true,-2);
        want|=1u<<17;assert(seen==want);
        airResult(false,false,true,true,true,2);
        want|=1u<<16;assert(seen==want);
    }
    airResult(false,false,false,true,true,2,"WindowServer",NM_ADRENO_X185_CHIP_ID,true);
    assert(seen==want);
    for(bool cached:{true,false}) {
        airResult(cached,false,true,true,true,2,"WindowServer",NM_ADRENO_X185_CHIP_ID,true);
        assert(seen==(want|(1u<<25)));
    }
    puts("PASS X1-85 WindowServer AIR results 14-19,26, store errors and deduplication");
}
static bool aliasSeen=false, lodSeen=false;
static bool yoga_pm4_heap_alias_seen(){return aliasSeen;}
static bool yoga_deferred_lod_seen(){return lodSeen;}
static void passReport(const NmPm4PassEmitStats &ps, const char *process="WindowServer",
                       unsigned chip=NM_ADRENO_X185_CHIP_ID) {
    struct State { struct {unsigned chip_id;} _devInfo; io_service_t _acceleratorPort; };
    State state{{chip},77}, *self=&state;
#define TARGET_OS_OSX 1
#define getprogname() process
#include "pass-report.inc"
#undef getprogname
#undef TARGET_OS_OSX
}
static void testPassReport() {
    const unsigned prior=seen;
    passReport({0,0,42}); // a high-tile routing decision alone proves nothing
    passReport({1,1,0},"WindowServerHelper");
    passReport({1,1,0},"backboardd");
    passReport({1,1,0},nullptr);
    passReport({1,1,0},"WindowServer",NM_ADRENO740_CHIP_ID);
    assert(seen==prior);
    passReport({0,1,0});
    assert(seen==(prior|(1u<<21)));
    for(unsigned i=1;i<4;++i) passReport({i,i+1,0});
    assert(seen==(prior|(1u<<20)|(1u<<21)));
    aliasSeen=lodSeen=true;
    passReport({},"other");
    passReport({},"WindowServer",NM_ADRENO740_CHIP_ID);
    assert(seen==(prior|(1u<<20)|(1u<<21)));
    passReport({});
    passReport({});
    assert(seen==(prior|(1u<<20)|(1u<<21)|(1u<<23)|(1u<<24)));
    puts("PASS WindowServer PM4 encoded markers 21/22/24/25, ignores demotions and duplicate observations");
}
static bool nm_v2_is_window_server_proc(){return ws;}
static void dispatch(unsigned llx,unsigned lly,bool rewritten,const char *name) {
    NMV2DeviceState state{77,NM_ADRENO_X185_CHIP_ID};
    struct Command {NMV2DeviceState *_deviceState;} cmd{&state}, *_cmdBuf=&cmd;
    struct String {const char *UTF8String;};
    struct Fn {unsigned _shaderFlags; String _name;} fn{rewritten?512u:0u,{name}};
    struct Pipe {unsigned _imageblockSampleBytes; Fn *_function;} p{8,&fn}, *_pipeline=&p;
    struct Size {unsigned width,height;} threadsPerThreadgroup{16,8};
    unsigned _blockWidth=16,_blockHeight=16;
#include "dispatch.inc"
}
#include "txf.inc"
// Replay the two actual optimizer lambdas on a scalar f2u32(fadd(ffloor, c))
// tree. Only the builder and IR storage are simulated.
namespace txf {
enum { nir_instr_type_alu, nir_op_f2u32, nir_op_fadd, nir_op_ffloor };
struct nir_instr { int type=nir_instr_type_alu; };
struct nir_def { nir_instr *ins; float value; unsigned bit_size=32, num_components=1; };
struct Input { struct {nir_def *ssa;} src{}; uint8_t swizzle[1]{}; };
struct nir_alu_instr : nir_instr {int op; Input src[2]{};};
static nir_instr *nir_def_instr(nir_def *d){return d->ins;}
static nir_alu_instr *nir_instr_as_alu(nir_instr *i){return static_cast<nir_alu_instr *>(i);}
static bool nir_alu_instr_is_exact(nir_alu_instr *){return false;}
static nir_instr *nir_before_instr(nir_instr *i){return i;}
struct Cursor {nir_instr *cursor=nullptr;};
static nir_def *nir_channel(Cursor *,nir_def *d,unsigned c){assert(!c);return d;}
static nir_def *nir_f2u32(Cursor *,nir_def *d){return d;}
static bool match_const_f32_comp(nir_def *d,uint8_t comp,float &out){
    if (d->ins || comp) return false;
    out=d->value;
    return true;
}
static unsigned row(bool patched,unsigned y,float c,unsigned side) {
    nir_alu_instr fl{{},nir_op_ffloor}, add{{},nir_op_fadd}, cast{{},nir_op_f2u32};
    nir_def base{&fl,float(y)}, offset{nullptr,c}, sum{&add,float(y)+c}, coord{&cast,sum.value};
    add.src[side].src.ssa=&offset;
    add.src[1-side].src.ssa=&base;
    cast.src[0].src.ssa=&sum;
    Cursor b;
    bool impl_progress=false, yoga_txf=false;
    unsigned txf_floor_folded=0;
    const unsigned yoga_chip=NM_AIR_CHIP_ADRENO_X185;
    nir_def *out=nullptr;
    bool folded;
    if (patched) {
#include "post-txf.inc"
        folded=try_fold_f2u_comp(&coord,0,&cast,out);
    } else {
#include "pre-txf.inc"
        folded=try_fold_f2u_comp(&coord,0,&cast,out);
    }
    assert(impl_progress==folded && txf_floor_folded==unsigned(folded));
    assert(folded!=yoga_txf && bool(out)==folded);
    return unsigned(folded ? out->value : coord.value);
}
}
static void testTexelRows() {
    const uint32_t chip=NM_AIR_CHIP_ADRENO_X185;
    assert(!yoga_keep_txf_add(0.5f,chip));
    assert(!yoga_keep_txf_add(0.99999f,NM_ADRENO740_CHIP_ID));
    assert(!yoga_keep_txf_add(0.99999f,0x43051401u));
    uint32_t rows[16384];
    for(unsigned i=0;i<16384;++i) rows[i]=(i&1u) ? 0xffffffffu : 0xff888888u;
    unsigned misses=0;
    for(unsigned i=0;i<16383;++i) {
        for(float c:{0.f,0.25f,0.5f,0.75f,0.999f,0.9999f,0.99996f,0.99999f}) {
            const unsigned original=unsigned(float(i)+c);
            const unsigned old=txf::row(false,i,c,i&1);
            const unsigned fixed=txf::row(true,i,c,i&1);
            assert(rows[original]==rows[fixed]);
            if(rows[original]!=rows[old]) ++misses;
            if((i==256 && c==0.99999f)||(i==1024 && c==0.99996f)||(i==2048 && c==0.9999f))
                assert(original==i+1);
        }
    }
    assert(misses>0);
    printf("PASS TXF row model, %u previous pixel mismatches, zero with X1-85 guard\n",misses);
}
int main(){
    testTexelRows();
    unsigned total=0,holes=0,full=0;
    for(unsigned n=1;n<=64;++n) {
        assert(after({n,0,7})==n); // dispatchThreadgroups and indirect
        for(unsigned g=1;g<=3*n;++g) for(unsigned group=0;group*n<g;++group) {
            const unsigned live=g-group*n<n?g-group*n:n;
            const Builder b{n,g,group};
            const unsigned old=before(b),fixed=after(b);
            assert(fixed==live && after(b,0x43051401)==old && after(b,0x43050a01)==old);
            for(unsigned extent:{1u,4u,8u,13u,16u,20u,24u,32u,64u,97u}) {
                ++total;
                if(live==n){++full;assert(old==fixed);}
                holes+=missing(live,old,extent)!=0;
                assert(!missing(live,fixed,extent));
            }
        }
    }
    assert(total==124800 && holes==29634 && full==64320);
    const Builder y{8,14,1};
    assert(missing(6,before(y),16)*16==64 && missing(6,after(y),16)==0);
    dispatch(12,6,true,"blur");assert(!seen);
    ws=true;
    dispatch(16,8,false,nullptr);assert(seen==32);
    dispatch(16,6,false,"blur");assert(seen==160);
    dispatch(16,8,true,"blur");assert(seen==416);
    dispatch(12,6,true,"other");assert(seen==2016);
    for(int i=0;i<3;++i) dispatch(16,6,true,"variable_blur_compute");
    assert(seen==4064);
    testApple4();
    testAir();
    testPassReport();
    puts("PASS Apple4 suppressed only for macOS X1-85 WindowServer, markers 5/13 deduplicated");
    printf("PASS X1-85 imageblock stride model: %u cases, %u full, %u old misses, 0 new. WS markers deduplicated\n",
           total,full,holes);
}
