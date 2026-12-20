// SPDX-License-Identifier: MIT
// Exercise the production packed plane path. RAM timings are not panel FPS.
#include "../yoga-display/YogaXr10Frame.h"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace {
using namespace yoga::xr10;
using Result=Frame::Result;
alignas(4096) uint32_t src[pixels], dst[pixels], reference[pixels];
alignas(4096) unsigned char mem[workspace];
Frame f{src,planeBytes,dst,planeBytes,reinterpret_cast<uint32_t *>(mem),workspace};
constexpr unsigned marker=width*40+368;
enum Scenario { Ok, Incomplete, Moved };
Scenario mode;
bool reverse(uintptr_t p,uint64_t size,void (*task)(void *,unsigned),void *context) {
    assert(p==uintptr_t(src) && size==planeBytes);
    for(unsigned i=stripes;i>0;--i) {
        if(mode==Incomplete && i==3) continue;
        task(context,i-1);
    }
    if(mode==Moved) src[marker]^=4;
    return true;
}
void check() {
    uint64_t stored;
    int band;
    const auto current=[] {return true;};
    auto invalid=[&](Frame u) {
        assert(u.present(false,reverse,current,stored,band)==Result::Invalid);
        assert(!stored && band==-1);
    };
    auto u=f; u.dstBytes--; invalid(u);
    u=f; u.rawBytes--; invalid(u);
    u=f; u.srcBytes--; invalid(u);
    u=f; u.raw=src; invalid(u);
    u=f; u.dst=src+1; invalid(u);
    u=f; u.raw=dst; invalid(u);
    u=f; u.src=reinterpret_cast<const uint32_t *>(UINTPTR_MAX-7); invalid(u);
    u=f; u.raw++; invalid(u);
    std::fill(dst,dst+pixels,0x12345678u);
    std::copy(dst,dst+pixels,reference);
    for(unsigned i=0;i<pixels;++i) src[i]=i*2654435761u;
    mode=Incomplete;
    invalid(f);
    mode=Moved;
    assert(f.present(false,reverse,current,stored,band)==Result::HeaderChanged && !stored);
    mode=Ok;
    assert(f.present(false,reverse,[] {return false;},stored,band)==Result::Stale && !stored);
    assert(!std::memcmp(dst,reference,sizeof(dst)));
    // Even if the live source changes after the final check, publication
    // must depend only on the captured image. No stripe can write early.
    auto mutate=[] {
        assert(!std::memcmp(dst,reference,sizeof(dst)));
        yoga::copyXr10Rows(reference,planeBytes,pitch,src,planeBytes,pitch,width,height,nullptr,false);
        src[pixels-1]^=4;
        return true;
    };
    assert(f.present(false,reverse,mutate,stored,band)==Result::Presented);
    assert(stored==planeBytes && !std::memcmp(dst,reference,sizeof(dst)));
    assert(f.present(true,nullptr,current,stored,band)==Result::Presented && stored==64);
    for(auto &p:src) p^=0xc0300c03u;
    assert(f.present(true,reverse,current,stored,band)==Result::Presented && stored==0);
    for(unsigned frame=0;frame<32;++frame) {
        // Every word boundary, first/last lane, sparse and dense damage.
        unsigned step=frame%4==0?1024u:frame%4==1?1009u:frame%4==2?79u:1u;
        for(unsigned i=(frame*31)%step;i<pixels;i+=step) src[i]^=0x30555aa4u;
        assert(f.present(true,reverse,current,stored,band)==Result::Presented);
        assert(stored<=planeBytes && !(stored%64));
        yoga::copyXr10Rows(reference,planeBytes,pitch,src,planeBytes,pitch,width,height,nullptr,false);
        assert(!std::memcmp(dst,reference,sizeof(dst)));
    }
}
void retryBudget() {
    uint64_t bytes, published=0, old=0;
    int band;
    const auto stable=[] {return true;};
    const auto lost=[] {return false;};
    // A cold display has no usable mask, regardless of allocator contents.
    std::memset(mem,0x5a,sizeof(mem));
    assert(f.present(false,reverse,stable,bytes,band,true)==Result::Presented && bytes==planeBytes);
    for(unsigned rows:{0u,1u,80u,120u,920u,height}) {
        for(unsigned i=0;i<rows*width;++i) src[i]^=0x3fcff3fcu;
        // Two cancelled captures. Some blocks revert to the visible colour
        // and others keep the last private colour, including full mask words.
        for(unsigned attempt=0;attempt<2;++attempt) {
            assert(f.present(true,reverse,lost,bytes,band,true)==Result::Stale && !bytes);
            assert(!std::memcmp(dst,reference,sizeof(dst)));
            for(unsigned i=attempt;i<rows*width;i+=3) src[i]^=0x3fcff3fcu;
        }
        assert(f.present(true,reverse,stable,bytes,band,true)==Result::Presented);
        assert(bytes==uint64_t(rows)*pitch);
        published+=bytes;
        old+=planeBytes;
        yoga::copyXr10Rows(reference,planeBytes,pitch,src,planeBytes,pitch,width,height,nullptr,false);
        assert(!std::memcmp(dst,reference,sizeof(dst)));
        assert(f.present(true,reverse,stable,bytes,band,true)==Result::Presented && !bytes);
    }
    std::printf("PASS XR10 two retries per workload, all pixels match, live bytes %llu vs full redraw %llu\n",
                (unsigned long long)published,(unsigned long long)old);
}
void bench() {
    using Clock=std::chrono::steady_clock;
    constexpr unsigned runs=31;
    for(unsigned rows:{0u,1u,120u,920u,height}) {
        long long us[runs]{};
        for(auto &t:us) {
            for(unsigned i=0;i<rows*width;i++) src[i]^=0x3fcff3fcu;
            auto start=Clock::now();
            int band;
            uint64_t stores;
            auto result=f.present(true,reverse,[]{ return true; },stores,band,true);
            t=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
            assert(result==Result::Presented && stores==uint64_t(rows)*pitch);
        }
        std::sort(us,us+runs);
        std::printf("host serial rows=%u p50/p95=%lld/%lld us\n",rows,us[15],us[29]);
    }
}
}
int main(int argc,char **) {
    check();
    retryBudget();
    std::puts("PASS XR10 capture, stale and short jobs, ordered damage, parity and alias checks");
    if(argc==2) bench();
}
