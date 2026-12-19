// SPDX-License-Identifier: MIT
#include "../yoga-display/YogaXr10Frame.h"
#include <cassert>
#include <cstdio>
#include <cstring>

namespace {
constexpr unsigned W=2944,H=1840,N=W*H;
static uint32_t img[N], dst[2][N], sh[2][N];
bool compareFrame(uint32_t w,uint32_t h,uint32_t pitch,bool valid) {
    auto a=yoga::copyXr10Rows(dst[0],sizeof(dst[0]),pitch*4,img,sizeof(img),pitch*4,w,h,sh[0],valid);
    uint64_t b=0;
    for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x) {
        const auto lane=y*pitch+x;
        const auto p=img[lane];
        if(valid && !((sh[1][y*w+x]^p)&0x3fcff3fcu)) continue;
        sh[1][y*w+x]=p;
        dst[1][lane]=0xff000000u|((p>>2)&255u)|((p>>4)&0xff00u)|((p>>6)&0xff0000u);
        b+=4;
    }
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
}
int main() {
    correctness();
    std::puts("XR10 scalar fallback and visible-bit reference: 7100 mixed-width/pitch frames");
}
