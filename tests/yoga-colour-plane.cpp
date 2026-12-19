// SPDX-License-Identifier: MIT
#include "YogaColourPlane.h"
#include "YogaXr10Scanout.h"
#include <cassert>
#include <cstdio>
static void washTests(uint32_t *pixels) {
    using Frame=yoga::Xr10LightFrame;
    using Wash=yoga::Xr10Wash;
    // Alternating bars, with lower channel bits and high padding bits set.
    auto paint=[&](unsigned m,unsigned d) {
        for(unsigned y=0;y<1840;++y) for(unsigned x=0;x<2944;++x) {
            const unsigned a=(x/92)%2?m+d:m-d;
            pixels[y*2944+x]=0xc0300c03u | (a<<22) | (a<<12) | (a<<2);
        }
        return Frame::sample(pixels);
    };
    const auto normal=paint(170,58);
    const auto pale=paint(215,19);
    assert(pale.top.mean==215 && pale.top.variance==19*19);
    assert(normal.body.mean==170 && normal.body.variance==58*58);
    const Frame top{pale.top,normal.body}, body{normal.top,pale.body};
    const Frame lighter{{200,58*58},{190,58*58}};
    constexpr unsigned onset=Wash::Top|Wash::Body|Wash::Both;
    constexpr unsigned durations[]={149999u,150000u,400000u,850000u,850001u};
    for(unsigned duration : durations) {
        Wash w{};
        assert(!w.next(1,normal));
        assert(w.next(33333,pale)==onset);
        assert(!w.next(66666,pale));
        assert(w.next(33333+duration,normal)==
               (duration>=150000 && duration<=850000?Wash::Return:0u));
        assert(!w.next(33334+duration,normal));
    }
    Wash w{};
    assert(!w.next(1,normal) && !w.next(1000,lighter));
    assert(w.next(20000,top)==Wash::Top && !w.next(250000,normal));
    assert(w.next(300000,body)==Wash::Body && !w.next(550000,normal));
    for(unsigned i=0;i<3;++i) {
        const uint64_t t=600000+666667*i;
        assert(w.next(t,top)==Wash::Top);
        assert(w.next(t+33000,pale)==(Wash::Body|Wash::Both));
        assert(w.next(t+400000,normal)==Wash::Return);
    }
    assert(!w.next(1,pale) && !w.next(400000,normal)); // clock reset
    assert(!w.next(1400000,pale) && !w.next(1800000,normal)); // missing frames
    assert(w.next(1900000,pale)==onset);
    w={}; // generation or shadow validity change
    assert(!w.next(2300000,normal));
    // Repeated 2/3 s fades, with the two observed mean-level changes.
    // Use synthetic contrast in the status band, never recorded pixels.
    auto fades=[](Frame dark,Frame light) {
        Wash wash{};
        unsigned rises=0, returns=0;
        for(unsigned i=0;i<130;++i) {
            const unsigned t=i<10?40:(i-10)%40;
            const unsigned level=t<2?6*t:t<18?12:t<30?30-t:0;
            auto mix=[&](unsigned a,unsigned b) {return (a*(12-level)+b*level)/12;};
            auto band=[&](yoga::Xr10Light a,yoga::Xr10Light b) {
                return yoga::Xr10Light{mix(a.mean,b.mean),mix(a.variance,b.variance)};
            };
            const unsigned e=wash.next(1+i*1000000/60,
                {band(dark.top,light.top),band(dark.body,light.body)});
            rises+=(e&Wash::Both)!=0;
            returns+=(e&Wash::Return)!=0;
        }
        assert(rises==3 && returns==3);
    };
    fades({{173,30*30},{192,60*60}},{{212,10*10},{220,21*21}});
    fades({{183,30*30},{170,58*58}},{{221,10*10},{215,19*19}});
}
int main() {
    constexpr uint64_t n=2944ULL*1840*4;
    yoga::ColourPlane p{0,0,11776,2944,1840,4};
    assert(p.valid(2944,1840,n) && p.mapped(4096,n,n));
    assert(!p.valid(2944,1840,n-1) && !p.valid(2943,1840,n));
    p.alphaOffset=n-4;
    assert(!p.valid(2944,1840,n+8192));
    p.alphaOffset=n;
    assert(p.valid(2944,1840,n+8192));
    p.alphaOffset=n+8193;
    assert(!p.valid(2944,1840,n+8192));
    p.alphaOffset=0;
    p.base=4096;
    p.offset=4096;
    assert(p.valid(2944,1840,n+8192) && !p.valid(2944,1840,n+8191));
    assert(!p.mapped(4096,n,n+8192) && !p.mapped(UINTPTR_MAX-3,n+8192,n+8192));
    p.stride=12288;
    assert(p.valid(2944,1840,8192+1839*12288+11776));
    assert(!p.valid(2944,1840,n+8192));
    p.stride=2944;
    assert(!p.valid(2944,1840,n+8192));
    p.stride=11776;
    p.offset=UINT64_MAX;
    assert(!p.valid(2944,1840,n+8192));
    p.offset=1;
    assert(!p.valid(2944,1840,n+8192));
    p.offset=0;
    p.element=1;
    assert(!p.valid(2944,1840,n+8192));
    assert(!yoga::queryColour(nullptr).valid(2944,1840,n));
    static uint32_t src[1840*3072],prior[1840*2944];
    constexpr unsigned row=1800;
    src[row*3072+1472]=3;
    assert(yoga::xr10SamplesMatch(src,12288,prior));
    src[row*3072+1472]=4;
    assert(!yoga::xr10SamplesMatch(src,12288,prior));
    prior[row*2944+1472]=4;
    assert(yoga::xr10SamplesMatch(src,12288,prior));
    assert(!yoga::xr10SamplesMatch(src,11775,prior));
    int band=-1;
    assert(yoga::xr10SamplesMatch(src,12288,prior,&band) && band==0);
    src[40*3072+368]=0x3fffffffu;
    assert(!yoga::xr10SamplesMatch(src,12288,prior,&band) && band==-1);
    for(unsigned i=0;i<23;i++) for(unsigned k=1;k<=7;k++) {
        const unsigned y=i*80+40,x=k*368;
        src[y*3072+x]=prior[y*2944+x]=0x3fffffffu;
    }
    assert(yoga::xr10SamplesMatch(src,12288,prior,&band) && band==2);
    washTests(prior);
    std::puts("PASS b3a8 base, plane offset, padded pitch, truncation, no inferred stride");
}
