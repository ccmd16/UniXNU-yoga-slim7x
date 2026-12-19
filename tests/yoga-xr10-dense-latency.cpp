// SPDX-License-Identifier: MIT
// Host-only A/B on the same frame stream, not scanout FPS or click latency.
#include "YogaXr10Scanout.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
constexpr unsigned width=2944, height=1840, n=width*height;
constexpr unsigned run=101, warm=10, maxMode=6;
using Clock=std::chrono::steady_clock;
uint32_t rand32(uint32_t &x) { x^=x<<13; x^=x>>17; return x^=x<<5; }
void validateSmall()
{
    for(unsigned w=1;w<=33;++w) {
        constexpr unsigned pitch=37,h=5;
        uint32_t seed=17,in[pitch*h]{},out[2][pitch*h]{},shadow[2][33*h]{};
        for(unsigned frame=0;frame<110;++frame) {
            for(unsigned i=0;i<pitch*h;++i) {
                const auto r=rand32(seed);
                if(frame%4==0 || r%4) in[i]^=frame%7==0 ? 0xc0100401u : r;
            }
            const bool valid=frame%19!=0;
            auto a=yoga::copyXr10RawShadowImpl<false>(out[0],sizeof(out[0]),pitch*4,
                in,sizeof(in),pitch*4,w,h,shadow[0],valid);
            auto b=yoga::copyXr10RawShadowImpl<true>(out[1],sizeof(out[1]),pitch*4,
                in,sizeof(in),pitch*4,w,h,shadow[1],valid);
            assert(a==b && __builtin_memcmp(out[0],out[1],sizeof(out[0]))==0 &&
                   __builtin_memcmp(shadow[0],shadow[1],sizeof(shadow[0]))==0);
        }
    }
}
void bench()
{
    std::vector<uint32_t> src(n),out[2]={std::vector<uint32_t>(n),std::vector<uint32_t>(n)};
    std::vector<uint32_t> sh[2]={std::vector<uint32_t>(n),std::vector<uint32_t>(n)};
    constexpr unsigned permille[maxMode]={0,50,250,950,999,1000};
    const auto serial=[](uintptr_t,uint64_t,void (*job)(void *,unsigned),void *ctx) {
        for(unsigned stripe=0;stripe<23;++stripe) job(ctx,stripe);
        return true;
    };
    std::array<decltype(&yoga::copyDenseXr10<false>),2> copy={
        yoga::copyDenseXr10<false>,yoga::copyDenseXr10<true>};
    for(unsigned mode=0;mode<maxMode;++mode) {
        uint32_t seed=31;
        for(auto &x:src) x=rand32(seed);
        for(unsigned i=0;i<2;++i) copy[i](out[i].data(),n*4,width*4,src.data(),n*4,width*4,width,height,sh[i].data(),false,serial);
        std::array<int64_t,run> t[2]{};
        for(unsigned j=0;j<warm+run;++j) {
            for(auto &x:src) if(rand32(seed)%1000<permille[mode]) x^=0x3cc33454u;
            uint64_t count[2]{};
            for(unsigned k=0;k<2;++k) {
                const unsigned i=(k+j)&1;
                const auto a=Clock::now();
                count[i]=copy[i](out[i].data(),n*4,width*4,src.data(),n*4,width*4,width,height,sh[i].data(),true,serial);
                const auto b=Clock::now();
                if(j>=warm) t[i][j-warm]=std::chrono::duration_cast<std::chrono::microseconds>(b-a).count();
            }
            assert(count[0]==count[1] && out[0]==out[1] && sh[0]==sh[1]);
        }
        for(auto &era:t) std::sort(era.begin(),era.end());
        std::printf("%5.1f%% writes, raw p50/p95/p99 %lld/%lld/%lld us, dense %lld/%lld/%lld us\n",permille[mode]/10.0,
            (long long)t[0][50],(long long)t[0][95],(long long)t[0][99],
            (long long)t[1][50],(long long)t[1][95],(long long)t[1][99]);
    }
}
}
int main(int argc,char**)
{
    validateSmall();
    std::puts("PASS: dense lane parity, narrow/odd rows, padded stores and shadow refresh");
    if(argc==2) bench();
}
