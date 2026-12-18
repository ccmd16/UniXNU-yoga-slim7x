// SPDX-License-Identifier: MIT
#include "YogaXr10Scanout.h"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace {
constexpr unsigned W=2944,H=1840,N=W*H,runs=31;
static uint32_t img[N], dst[2][N], sh[2][N];
bool compareFrame(uint32_t w,uint32_t h,uint32_t pitch,bool valid) {
    auto a=yoga::copyXr10Rows(dst[0],sizeof(dst[0]),pitch*4,img,sizeof(img),pitch*4,w,h,sh[0],valid);
    auto b=yoga::copyXr10RawShadow(dst[1],sizeof(dst[1]),pitch*4,img,sizeof(img),pitch*4,w,h,sh[1],valid);
    return a==b && memcmp(dst[0],dst[1],pitch*h*4)==0;
}
void correctness() {
    // Production copy admission calls upstream exactly once per attempt. An
    // unknown first result and a known outstanding fence both wait.
    using Fence = yoga::Xr10FenceDecision;
    unsigned queries=0;
    auto probe=[&]{ return ++queries>=3; };
    assert(yoga::xr10GopFence(false,false,false,probe)==Fence::CpuOnly);
    assert(yoga::xr10GopFence(true,false,true,probe)==Fence::NoRetry);
    assert(yoga::xr10GopFence(true,true,false,probe)==Fence::NoRetry);
    assert(!queries);
    assert(yoga::xr10GopFence(true,true,true,probe)==Fence::Waiting && queries==1);
    assert(yoga::xr10GopFence(true,true,true,probe)==Fence::Waiting && queries==2);
    assert(yoga::xr10GopFence(true,true,true,probe)==Fence::Ready && queries==3);
    const yoga::Xr10ShadowLayout panel{W,H,W*4,W*4};
    auto mode=panel;
    bool valid=true;
    assert(mode.raw() && mode.usable(valid,true,panel));
    assert(!mode.usable(false,true,panel)); // GOP/destination mapping replaced.
    assert(!mode.usable(valid,true,{W,H,W*4+16,W*4}));
    assert(!mode.usable(valid,true,{W,H,W*4,W*4+16}));
    assert(!mode.usable(valid,true,{W-1,H,W*4,W*4}));
    assert(!mode.usable(valid,false,panel)); // Raw bytes cannot be read as BGRA.
    mode.forOrdinary(valid);
    assert(!mode.raw() && !valid && !mode.usable(valid,false,panel));
    assert(mode.usable(true,false,panel) && !mode.usable(true,true,panel));
    uint32_t x=1;
    for(unsigned w=1;w<=71;++w) {
        constexpr unsigned pitch=75,h=7;
        assert(compareFrame(w,h,pitch,false));
        for(unsigned pass=0;pass<100;++pass) {
            for (unsigned i=0;i<pitch*h;++i) {
                x^=x<<13;x^=x>>17;x^=x<<5;
                switch(pass%4) {
                    case 0: img[i]^=x&0xc0300c03u;break; // Write discarded bits only.
                    case 1: if((x&15u)==0)img[i]^=x;break;
                    case 2: img[i]^=x;break;
                    default: break;
                }
            }
            assert(compareFrame(w,h,pitch,true));
        }

    }
    assert(compareFrame(71,7,75,false));
    for (auto &plane : dst)
        for (unsigned i=0;i<75*7;i++) plane[i]=0xdeadbeef;
    assert(compareFrame(71,7,75,false)); // New destination: prior shadow is not valid.
    for (unsigned y=0;y<7;y++)
        for (unsigned x=71;x<75;x++) assert(dst[0][y*75+x]==0xdeadbeef);
}
void bench() {
    for(auto mode:{0,1,2,3,4,5,6,7,8,9,10}) {
        const char *labels[]={"repeat","one-pixel","1%-spread","1%-rect","5%-spread","5%-rect","25%-spread","25%-rect","all-change","cold","0/100 flip"};
        long long us[2][runs];
        assert(compareFrame(W,H,W,false));
        for(unsigned j=0;j<runs;++j) {
            if(mode==1) img[(j*107)%N]^=0x3cc33454u;
            if(mode==2 || mode==4 || mode==6) {
                const unsigned step=mode==2?100:mode==4?20:4;
                for(unsigned i=0;i<N;i+=step) img[i]^=0x3cc33454u;
            }
            if(mode==3 || mode==5 || mode==7) {
                const unsigned dx=mode==3?224:mode==5?589:1472;
                const unsigned dy=mode==3?240:mode==5?460:920;
                for(unsigned y=0;y<dy;++y)
                    for(unsigned x=0;x<dx;++x) img[(500+y)*W+400+x]^=0x3cc33454u;
            }
            if(mode==8 || mode==9 || (mode==10 && (j&1))) for(auto &v : img) v^=0x3cc33454u;
            uint64_t counts[2];
            for(unsigned order=0;order<2;++order) {
                const unsigned i=(j+order)&1;
                auto fn=i?yoga::copyXr10RawShadow:yoga::copyXr10Rows;
                auto a=std::chrono::steady_clock::now();
                counts[i]=fn(dst[i],sizeof(dst[i]),W*4,img,sizeof(img),W*4,W,H,sh[i],mode!=9);
                auto b=std::chrono::steady_clock::now();
                us[i][j]=std::chrono::duration_cast<std::chrono::microseconds>(b-a).count();
            }
            assert(counts[0]==counts[1] && memcmp(dst[0],dst[1],sizeof(dst[0]))==0);
        }
        for(auto &series:us) std::sort(series,series+runs);
        std::printf("%-12s old p50/p95 %lld/%lld us, raw %lld/%lld us\n",
            labels[mode],us[0][runs/2],us[0][runs*95/100],us[1][runs/2],us[1][runs*95/100]);
    }
}
}
int main(int argc,char **) {
    correctness();
    std::puts("XR10 parity: 7100 mixed-width/pitch/dirty-bit test frames");
    if(argc==1) bench();
}
