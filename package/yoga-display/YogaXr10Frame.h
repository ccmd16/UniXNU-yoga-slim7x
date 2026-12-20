// SPDX-License-Identifier: MIT
#pragma once
#include "../yoga-usb/YogaXr10Scanout.h"
#include "../yoga-usb/YogaColourPlane.h"

// One serialized work-loop owner. Workers can only see the source, normal
// memory and their own damage words. No worker receives a scanout address.
namespace yoga::xr10 {
using Dispatch = bool (*)(uintptr_t,uint64_t,void (*)(void *,unsigned),void *);
constexpr unsigned width=2944, height=1840, pitch=width*4, stripes=23;
constexpr unsigned pixels=width*height, planeBytes=pixels*4;
constexpr unsigned block=16, pixelsPerWord=64*block;
static_assert(pixels%(stripes*pixelsPerWord)==0 && width%block==0);
constexpr unsigned words=pixels/pixelsPerWord;
constexpr unsigned leadingPixels=pixels/stripes;
constexpr unsigned workspace=planeBytes+words*sizeof(uint64_t);
constexpr uint64_t visible=0x3fcff3fc3fcff3fcull;

struct Capture {
    const uint32_t *source;
    uint32_t *raw;
    uint64_t *damage;
    bool valid;
    bool done[stripes];
    bool carry=false;

    static void stripe(void *ctx,unsigned index) {
        auto &c=*static_cast<Capture *>(ctx);
        constexpr unsigned span=words/stripes;
        for(unsigned w=index*span;w<(index+1)*span;++w) {
            const auto start=w*pixelsPerWord;
            // Packed GOP retries can have a newer private block that has
            // never been published. Carry that obligation over any number
            // of abandoned captures, refreshing it from this source only.
            uint64_t changes=c.valid && c.carry ? c.damage[w] : 0;
            if(!c.valid || changes==UINT64_MAX) {
                __builtin_memcpy(c.raw+start,c.source+start,pixelsPerWord*4);
                c.damage[w]=UINT64_MAX;
                continue;
            }
            for(unsigned bit=0;bit<64;++bit) {
                const auto pos=start+bit*block;
                const auto *in=c.source+pos;
                auto *last=c.raw+pos;
                uint64_t current[block/2], previous[block/2], difference=0;
                __builtin_memcpy(current,in,sizeof(current));
                __builtin_memcpy(previous,last,sizeof(previous));
                for(unsigned i=0;i<block/2;++i) difference|=current[i]^previous[i];
                if(!(difference&visible) && !(changes&(uint64_t(1)<<bit))) continue;
                __builtin_memcpy(last,current,sizeof(current));
                changes|=uint64_t(1)<<bit;
            }
            c.damage[w]=changes;
        }
        c.done[index]=true;
    }

    bool prepare(Dispatch dispatch) {
        if(!dispatch || !dispatch(uintptr_t(source),planeBytes,stripe,this)) {
            // The pool must decline before taking any work or join all tasks.
            for(unsigned i=0;i<stripes;++i) stripe(this,i);
        }
        for(bool complete:done) if(!complete) return false;
        return true;
    }
};

// The only live writes for the packed path. Walk rows in address order,
// never read the MMIO aperture and keep 32-bit stores. A CPU copy to the
// one firmware buffer still is not atomic scanout or a DPU page flip.
inline uint64_t publish(volatile uint32_t *out,const uint32_t *raw,const uint64_t *damage) {
    uint64_t stored=0;
    for(unsigned w=0;w<words;++w) {
        // Adjacent dirty blocks form one sequential run. Never call ctz
        // on zero, or shift a mask by 64 when a run reaches the word end.
        auto bits=damage[w];
        if(!bits) continue;
        do {
            const unsigned first=__builtin_ctzll(bits);
            const auto tail=~bits>>first;
            const unsigned count=tail?__builtin_ctzll(tail):64-first;
            const auto pos=w*pixelsPerWord+first*block;
            const auto end=pos+count*block;
            bits=(count+first==64)?0:(bits & (UINT64_MAX<<(count+first)));
#if defined(__clang__)
#pragma clang loop unroll_count(4)
#endif
            for(unsigned i=pos;i<end;i+=2) {
                uint64_t p;
                __builtin_memcpy(&p,raw+i,sizeof(p));
                const uint64_t c=0xff000000ff000000ull | ((p>>2)&0x000000ff000000ffull) |
                    ((p>>4)&0x0000ff000000ff00ull) | ((p>>6)&0x00ff000000ff0000ull);
                out[i]=uint32_t(c);
                out[i+1]=uint32_t(c>>32);
            }
            stored+=count*block*4;
        } while(bits);
    }
    return stored;
}

struct Frame {
    const uint32_t *src;
    uint64_t srcBytes;
    volatile uint32_t *dst;
    uint64_t dstBytes;
    uint32_t *raw;
    uint64_t rawBytes;

    static bool region(uintptr_t p,uint64_t size,uint64_t required,unsigned align) {
        return p && !(p&(align-1)) && size>=required && p<=UINTPTR_MAX-required;
    }
    static bool distinct(uintptr_t a,unsigned n,uintptr_t b,unsigned m) {
        return a+n<=b || b+m<=a;
    }
    bool safe() const {
        const auto s=uintptr_t(src),d=uintptr_t(dst),r=uintptr_t(raw);
        return region(s,srcBytes,planeBytes,4) && region(d,dstBytes,planeBytes,4) &&
               region(r,rawBytes,workspace,8) && distinct(s,planeBytes,d,planeBytes) &&
               distinct(s,planeBytes,r,workspace) && distinct(d,planeBytes,r,workspace);
    }

    enum class Result { Invalid, Stale, Presented, HeaderChanged };
    template<class Current>
    Result present(bool prior,Dispatch dispatch,Current current,uint64_t &bytes,int &band,
                   bool carry=false) const {
        bytes=0;
        band=-1;
        if(!safe()) return Result::Invalid;
        auto *damage=reinterpret_cast<uint64_t *>(raw+pixels);
        Capture c{src,raw,damage,prior,{},carry};
        if(!c.prepare(dispatch)) return Result::Invalid;
        // The sparse grid misses everything above line 40. Recheck the
        // entire leading stripe after the join, before the final writer
        // check. An unstable sample never reaches the live aperture.
        const volatile uint32_t *live=src;
        for(unsigned i=0;i<leadingPixels;++i)
            if((live[i]^raw[i])&uint32_t(visible)) return Result::HeaderChanged;
        if(!xr10SamplesMatch(src,pitch,raw,&band) || !current()) return Result::Stale;
        bytes=publish(dst,raw,damage);
        // A cold entry ignores the bitmap. Only a completed live write
        // establishes a clean baseline for future guarded retries.
        if(carry) __builtin_memset(damage,0,words*sizeof(*damage));
        return Result::Presented;
    }
};
} // namespace yoga::xr10
