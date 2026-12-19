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

// Independent scalar model. The converted shadow stores clipped bytes, while
// the packed shadow tracks the 9 significant bits of each channel, even in
// headroom and footroom. Neither uses bits 30 and 31.
uint32_t referenceColour(uint32_t pixel) {
    uint32_t result=0xff000000u;
    for(unsigned i=0;i<3;++i) {
        const int value=int((pixel>>(10*i))%1024u);
        result|=uint32_t(std::clamp(value/2-192,0,255))<<(8*i);
    }
    return result;
}
bool packedChange(uint32_t before,uint32_t after) {
    for(unsigned i=0;i<3;++i) {
        if((before%1024u)/2!=(after%1024u)/2) return true;
        before>>=10;
        after>>=10;
    }
    return false;
}
bool compareFrame(uint32_t w,uint32_t h,uint32_t pitch,bool valid) {
    // Keep a separate input history, independent of either shadow's updates.
    // Full-panel frames here are cold initializations for bench().
    static uint32_t previous[75*7];
    const bool small=pitch<=75 && h<=7;
    assert(small || !valid);
    uint64_t converted=0, packed=0;
    for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x) {
        const unsigned pos=y*pitch+x;
        const uint32_t old=valid?previous[pos]:0;
        if(!valid || referenceColour(old)!=referenceColour(img[pos])) converted+=4;
        if(!valid || packedChange(old,img[pos])) packed+=4;
        if(small) previous[pos]=img[pos];
    }
    auto a=yoga::copyXr10Rows(dst[0],sizeof(dst[0]),pitch*4,img,sizeof(img),pitch*4,w,h,sh[0],valid);
    auto b=yoga::copyXr10RawShadow(dst[1],sizeof(dst[1]),pitch*4,img,sizeof(img),pitch*4,w,h,sh[1],valid);
    if(a!=converted || b!=packed || memcmp(dst[0],dst[1],pitch*h*4)!=0) return false;
    for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x) {
        const unsigned pos=y*pitch+x;
        if(dst[0][pos]!=referenceColour(img[pos])) return false;
    }
    return true;
}
void correctness() {
    // Every single-channel value, including the first visible increment.
    for(unsigned c=0;c<=1023;++c) {
        auto p=c*0x100401u;
        assert(yoga::xr10Pixel(p|0xc0000000u)==referenceColour(p));
        for(unsigned lane=0;lane<3;++lane) {
            const auto component=c<<(10*lane);
            assert(yoga::xr10Pixel(component)==referenceColour(component));
        }
        img[0]=p;
        const auto n=yoga::copyXr10RawShadow(dst[1],4,4,img,4,4,1,1,sh[1],c!=0);
        assert(n==((c%2)?0:4));
        assert(dst[1][0]==referenceColour(p));
    }
    // One 4-pixel group plus an odd tail. The first two pixels change only
    // inside clipped ranges, the others cross the black/white knee or bit 1.
    constexpr uint32_t edges[]={0,1023,384,892,512};
    std::copy_n(edges,5,img);
    assert(compareFrame(5,1,5,false));
    for(unsigned i=0;i<5;++i) img[i]^=2u;
    assert(compareFrame(5,1,5,true));
    assert(compareFrame(5,1,5,true));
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
                    case 0: img[i]^=x&0xc0100401u;break; // Write discarded bits only.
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
            uint64_t expectedPacked=0;
            if(mode==1) {img[(j*107)%N]^=0x3cc33454u;expectedPacked=4;}
            if(mode==2 || mode==4 || mode==6) {
                const unsigned step=mode==2?100:mode==4?20:4;
                expectedPacked=((N+step-1)/step)*4ull;
                for(unsigned i=0;i<N;i+=step) img[i]^=0x3cc33454u;
            }
            if(mode==3 || mode==5 || mode==7) {
                const unsigned dx=mode==3?224:mode==5?589:1472;
                const unsigned dy=mode==3?240:mode==5?460:920;
                expectedPacked=4ull*dx*dy;
                for(unsigned y=0;y<dy;++y)
                    for(unsigned x=0;x<dx;++x) img[(500+y)*W+400+x]^=0x3cc33454u;
            }
            if(mode==8 || mode==9 || (mode==10 && (j&1))) {
                expectedPacked=4ull*N;
                for(auto &v : img) v^=0x3cc33454u;
            }
            uint64_t counts[2];
            for(unsigned order=0;order<2;++order) {
                const unsigned i=(j+order)&1;
                auto fn=i?yoga::copyXr10RawShadow:yoga::copyXr10Rows;
                auto a=std::chrono::steady_clock::now();
                counts[i]=fn(dst[i],sizeof(dst[i]),W*4,img,sizeof(img),W*4,W,H,sh[i],mode!=9);
                auto b=std::chrono::steady_clock::now();
                us[i][j]=std::chrono::duration_cast<std::chrono::microseconds>(b-a).count();
            }
            assert(counts[1]==expectedPacked && counts[0]<=counts[1] && memcmp(dst[0],dst[1],sizeof(dst[0]))==0);
        }
        for(auto &series:us) std::sort(series,series+runs);
        std::printf("%-12s converted p50/p95 %lld/%lld us, raw %lld/%lld us\n",
            labels[mode],us[0][runs/2],us[0][runs*95/100],us[1][runs/2],us[1][runs*95/100]);
    }
}
}
int main(int argc,char **) {
    correctness();
    std::puts("XR10 parity: 7100 mixed-width/pitch/dirty-bit test frames");
    if(argc==1) bench();
}
