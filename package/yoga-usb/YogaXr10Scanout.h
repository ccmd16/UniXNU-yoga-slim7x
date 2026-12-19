// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

namespace yoga {

// Attribute a rise at the instant the shadow is sampled. Disagreement
// between the service and transport must not count as a key-free control.
struct WashInput {
    enum { BeforeFirst, Released, Down, Held, Unknown, Count };
    static unsigned classify(uint64_t owner, uint64_t before, uint64_t hold, uint64_t after) {
        if ((owner & 65535u) != 32 || before != after || after == UINT64_MAX ||
            hold == UINT64_MAX) return Unknown;
        const uint32_t down = uint32_t(after), up = uint32_t(after >> 32);
        const unsigned keys = hold & 65535u, ageMs = (hold >> 16) & 65535u;
        if (down < up || down - up != keys || keys > 14) return Unknown;
        if (!keys) return ageMs ? Unknown : (down ? Released : BeforeFirst);
        // Continuous nonempty state can span multiple keys. No usage is collected.
        return ageMs >= 1000u ? Held : Down;
    }
};

// Independent monotonic counters, not an atomic transaction or panel FPS.
// First is xhci_now_us() at copy completion; ticks count raw 19.2 MHz cycles.
struct DisplaySample {
    uint64_t first, copies, lastTicks, lastBytes;
    uint64_t totalTicks, changed, slow, mapTicks, flushTicks, pathSlow, sparedBytes, rawCopies;
    unsigned validated, retired, rejected, faults, vsyncs, late;
    unsigned striped, unstable, generations;
    unsigned waits, ready, unavailable;
    uint64_t planeBase,planeOffset,planePitch,planeElement;
    unsigned planeBad, gopWcRequested;
    uint64_t largeCopies, largeTicks, largeBytes;
    uint64_t fenceUs, submitUs;
    unsigned fenceMax, fenceLong, submitLong, clockFlags, clockHz;
    unsigned intervals[4], brightRises, shortPulses;
    unsigned washSamples, washTop, washBody, washBoth, washReturns;
    uint64_t washInput[WashInput::Count]; // low samples, high joint rises
    unsigned wakes[4]; // registered, armed, completion work-loop kicks, timer fallbacks
};

// Single writer on the display work loop. No event payload or image history.
// An ordinary white window can cause a rise. Only a rapid return from a
// nearly white source to the lower band counts as a possible flash.
struct Xr10Pulse {
    uint64_t previous, rise;
    int level;
    enum { None, Rise, Pulse };
    int next(uint64_t now,int band) {
        const bool adjacent=previous && now>previous && now-previous<=120000;
        if(!adjacent || band<0 || (rise && now-rise>120000)) rise=0;
        const bool up=adjacent && level==0 && band==2;
        const bool down=rise && band==0;
        if(up) rise=now;
        if(down) rise=0;
        previous=now;
        level=band;
        return up?Rise:down?Pulse:None;
    }
};

// A translucent white overlay raises the mean and compresses the dark-to-light
// range. Measure the same 8-bit channels as the raw XR10 -> GOP copy, from the
// completed, tightly packed CPU shadow only. Never sample the live GOP or
// include a pixel, address, or region average in a report.
struct Xr10Light {
    unsigned mean, variance;
    bool lifted(Xr10Light base) const {
        return mean>=base.mean+16 && variance*3<=base.variance*2+64;
    }
    bool restored(Xr10Light base) const {
        return mean<=base.mean+12 && base.mean<=mean+12 && variance*2+64>=base.variance;
    }
};
struct Xr10LightFrame {
    Xr10Light top, body;
private:
    static Xr10Light region(const uint32_t *shadow,unsigned start,unsigned rows,unsigned step) {
        // 32 columns, at most 12 rows. n*sumSquares and sum*sum fit in uint64_t.
        uint64_t sum=0, sumSquares=0;
        for(unsigned i=0;i<rows;++i) {
            const uint32_t *row=shadow+(start+i*step)*2944;
            for(unsigned x=46;x<2944;x+=92) {
                const uint32_t p=row[x];
                const unsigned luma=(((p>>22)&255u)+2*((p>>12)&255u)+((p>>2)&255u)+2)/4;
                sum+=luma;
                sumSquares+=luma*luma;
            }
        }
        const unsigned n=32*rows;
        return {unsigned(sum/n),unsigned((n*sumSquares-sum*sum)/(n*n))};
    }
public:
    static Xr10LightFrame sample(const uint32_t *shadow) {
        return {region(shadow,12,2,24),region(shadow,130,12,148)};
    }
};

// Single writer under the display command gate. Keep an aggregate baseline
// briefly for gradual fades. A rise alone can be a normal window transition.
struct Xr10Wash {
    enum : unsigned { Top=1, Body=2, Both=4, Return=8 };
    Xr10LightFrame base;
    uint64_t last, baseAt, first, joint;
    unsigned seen;
    void reset(uint64_t now,Xr10LightFrame frame) {
        base=frame;
        last=baseAt=now;
        first=joint=seen=0;
    }
    unsigned next(uint64_t now,Xr10LightFrame frame) {
        const uint64_t start=joint?joint:first;
        if(!last || now<=last || now-last>850000 || (start && now-start>850000)) {
            reset(now,frame);
            return 0;
        }
        last=now;
        const unsigned raised=(frame.top.lifted(base.top)?Top:0u) |
                              (frame.body.lifted(base.body)?Body:0u);
        unsigned events=raised & ~seen;
        if(raised && !seen) first=now;
        seen|=raised;
        if(raised==(Top|Body) && !joint && now-first<=180000) {
            joint=now;
            events|=Both;
        }
        if(seen && frame.top.restored(base.top) && frame.body.restored(base.body)) {
            if(joint && now-joint>=150000) events|=Return;
            reset(now,frame);
        } else if(!seen && (now-baseAt>=250000 ||
                   frame.top.mean+frame.body.mean<base.top.mean+base.body.mean)) {
            reset(now,frame);
        }
        return events;
    }
};

// Only the firmware colour raster, never controller registers or IOSurfaces.
// Same write-only arrangement as sqlsec X1EGopDisplay.cpp b7eb8dd7.
inline bool yogaGopRaster(uint64_t address, uint64_t pitch, uint64_t width, uint64_t height)
{
    return address && !(address & 4095u) && width==2944 && height==1840 &&
           pitch==11776 && address<=UINT64_MAX-11776ull*1840;
}

enum class Xr10FenceDecision : uint8_t { CpuOnly, Ready, Waiting, NoRetry };

// GOP may read a CPU-only source without a fence. If a GPU fence interface is
// linked, one upstream probe owns the readiness snapshot and retry lifecycle.
// A missing timer or no query for this path must never imply a ready frame.
template <typename Probe>
Xr10FenceDecision xr10GopFence(bool anyInterface, bool globalInterface,
                             bool hasTimer, Probe probe)
{
    if (!anyInterface) return Xr10FenceDecision::CpuOnly;
    if (!globalInterface || !hasTimer) return Xr10FenceDecision::NoRetry;
    return probe() ? Xr10FenceDecision::Ready : Xr10FenceDecision::Waiting;
}

inline bool xr10RowLayout(uint64_t stride, uint64_t bytes, uint32_t width, uint32_t height)
{
    const uint64_t rowBytes = uint64_t(width) * sizeof(uint32_t);
    return width && height && stride >= rowBytes && !(stride & 3u) &&
           bytes >= rowBytes && uint64_t(height - 1) <= (bytes - rowBytes) / stride;
}

// Only narrow the flush when the validated colour plane starts at byte zero.
// Narrow cache maintenance only for this panel's page-aligned, tightly packed
// view. Retain the original full flush on all unrecognised layouts.
inline uint64_t xr10FlushBytes(uintptr_t address, uint64_t mapped, uint64_t allocation,
                              uint64_t stride, uint32_t width, uint32_t height)
{
    constexpr uint64_t colour = 2944ull * 1840 * 4;
    static_assert((colour & 4095u) == 0, "colour must end on a Yoga page boundary");
    if (address && !(address & 4095u) && width == 2944 && height == 1840 &&
        stride == 2944 * 4 && allocation >= colour + colour / 4 &&
        mapped >= allocation && mapped <= UINT32_MAX &&
        address <= UINTPTR_MAX - mapped) return colour;
    return mapped;
}

// The shadow stores the last pixels written to the same GOP surface.
// Keep the volatile, 32-bit stores used by the original scanout mapping.
inline uint64_t copyXr10Rows(volatile uint32_t *destination, uint64_t destinationBytes,
                             uint64_t destinationStride, const uint32_t *source,
                             uint64_t sourceBytes, uint64_t sourceStride, uint32_t width,
                             uint32_t height, uint32_t *shadow, bool shadowValid)
{
    if (!destination || !source || (reinterpret_cast<uintptr_t>(destination) & 3u) ||
        (reinterpret_cast<uintptr_t>(source) & 3u) ||
        !xr10RowLayout(destinationStride, destinationBytes, width, height) ||
        !xr10RowLayout(sourceStride, sourceBytes, width, height)) return UINT64_MAX;

    shadowValid = shadow && shadowValid;
    uint64_t stored = 0;
    for (uint32_t y = 0; y < height; ++y) {
        const auto *in = source + sourceStride / 4 * y;
        auto *out = destination + destinationStride / 4 * y;
        auto *prior = shadow ? shadow + uint64_t(width) * y : nullptr;
        uint32_t x = 0;
        // Convert two pixels in one integer register. The CPU source and
        // shadow are normal memory. Keep ordered, 32-bit volatile GOP writes.
        if (shadowValid) {
            for (; width - x >= 2; x += 2) {
                const uint64_t p = uint64_t(in[x]) | (uint64_t(in[x + 1]) << 32);
                const uint64_t colors = 0xff000000ff000000ull |
                    ((p >> 2) & 0x000000ff000000ffull) |
                    ((p >> 4) & 0x0000ff000000ff00ull) |
                    ((p >> 6) & 0x00ff000000ff0000ull);
                const uint64_t old = uint64_t(prior[x]) | (uint64_t(prior[x + 1]) << 32);
                const uint64_t delta = old ^ colors;
                if (!delta) continue;
                if (uint32_t(delta)) {
                    out[x] = uint32_t(colors);
                    prior[x] = uint32_t(colors);
                    ++stored;
                }
                if (delta >> 32) {
                    out[x + 1] = uint32_t(colors >> 32);
                    prior[x + 1] = uint32_t(colors >> 32);
                    ++stored;
                }
            }
        }
        for (; x < width; ++x) {
            const uint32_t p = in[x];
            const uint32_t color = 0xff000000u | ((p >> 2) & 0xffu) |
                                   ((p >> 4) & 0xff00u) | ((p >> 6) & 0xff0000u);
            if (shadowValid && prior[x] == color) continue;
            out[x] = color;
            if (prior) prior[x] = color;
            ++stored;
        }
    }
    return stored * sizeof(uint32_t);
}

// The allocation is shared by the ordinary BGRA diff and the optional
// raw XR10 diff. Invalidate on representation/geometry changes; the caller
// still clears shadowValid on GOP rebind, blank, direct or GPU writes.
struct Xr10ShadowLayout {
    uint32_t width = 0, height = 0;
    uint64_t inputPitch = 0, outputPitch = 0;

    bool raw() const { return width != 0; }
    bool usable(bool valid, bool wantRaw, const Xr10ShadowLayout &requested) const {
        return valid && wantRaw == raw() &&
            (!wantRaw || (width == requested.width && height == requested.height &&
             inputPitch == requested.inputPitch && outputPitch == requested.outputPitch));
    }
    void forOrdinary(bool &valid) {
        if (raw()) { valid = false; *this = {}; }
    }
};

// Alternative shadow representation: store packed XR10, not the converted
// BGRA. The mask excludes component low bits and the unused top two bits,
// making a zero delta exactly equivalent to unchanged BGRA output.
template <bool denseHint>
inline uint64_t copyXr10RawShadowImpl(volatile uint32_t *destination, uint64_t destinationBytes,
                                  uint64_t destinationStride, const uint32_t *source,
                                  uint64_t sourceBytes, uint64_t sourceStride,
                                  uint32_t width, uint32_t height, uint32_t *shadow, bool shadowValid)
{
    if (!shadow || !destination || !source || (reinterpret_cast<uintptr_t>(destination) & 3u) ||
        (reinterpret_cast<uintptr_t>(source) & 3u) ||
        !xr10RowLayout(destinationStride, destinationBytes, width, height) ||
        !xr10RowLayout(sourceStride, sourceBytes, width, height)) return UINT64_MAX;
    constexpr uint32_t mask = (0x3fcu << 20) | (0x3fcu << 10) | 0x3fcu;
    constexpr uint64_t maskPair = uint64_t(mask) * 0x100000001ull;
    uint64_t stored = 0;
    for (uint32_t y = 0; y < height; ++y) {
        const auto *in = source + sourceStride / 4 * y;
        auto *out = destination + destinationStride / 4 * y;
        auto *prior = shadow + uint64_t(width) * y;
        auto load = [](const uint32_t *p) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
            uint64_t v;
            __builtin_memcpy(&v,p,sizeof(v));
            return v;
#else
            return uint64_t(p[0]) | (uint64_t(p[1]) << 32);
#endif
        };
        auto write = [&](uint32_t x, uint32_t p) {
            out[x] = 0xff000000u | ((p >> 2) & 0xffu) |
                      ((p >> 4) & 0xff00u) | ((p >> 6) & 0xff0000u);
            prior[x] = p;
            ++stored;
        };
        auto writePair = [&](uint32_t x, uint64_t p) {
            const uint64_t c = 0xff000000ff000000ull |
                ((p >> 2) & 0x000000ff000000ffull) |
                ((p >> 4) & 0x0000ff000000ff00ull) |
                ((p >> 6) & 0x00ff000000ff0000ull);
            out[x]=uint32_t(c);
            out[x+1]=uint32_t(c>>32);
            prior[x]=uint32_t(p);
            prior[x+1]=uint32_t(p>>32);
            stored+=2;
        };
        auto diffPair = [&](uint32_t x, uint64_t p, uint64_t delta) {
            if (uint32_t(delta) && (delta >> 32)) writePair(x,p);
            else if (uint32_t(delta)) write(x,uint32_t(p));
            else if (delta >> 32) write(x+1,uint32_t(p >> 32));
        };
        uint32_t x = 0;
        if (shadowValid) {
            for (; width - x >= 4; x += 4) {
                const uint64_t p0=load(in+x), p1=load(in+x+2);
                const uint64_t d0=(p0^load(prior+x))&maskPair, d1=(p1^load(prior+x+2))&maskPair;
                if (!(d0|d1)) continue;
                if constexpr (denseHint) {
                    // Masked deltas are less than 2^31 in each lane, so
                    // adding this bias cannot carry across pixel lanes.
                    // A high bit then means that pixel really changed.
                    constexpr uint64_t bias=0x7fffffff7fffffffull, high=0x8000000080000000ull;
                    static_assert((maskPair&high)==0);
                    if ((((d0+bias)&(d1+bias))&high)==high) {
                        writePair(x,p0);
                        writePair(x+2,p1);
                        continue;
                    }
                }
                diffPair(x,p0,d0);
                diffPair(x+2,p1,d1);
            }
        }
        for (; width - x >= 2; x += 2) {
            const auto p=load(in+x);
            if(shadowValid) diffPair(x,p,(p^load(prior+x))&maskPair);
            else writePair(x,p);
        }
        if (x < width) {
            const auto p=in[x];
            if (!shadowValid || ((p^prior[x])&mask)) write(x,p);
        }
    }
    return stored * sizeof(uint32_t);
}

inline uint64_t copyXr10RawShadow(volatile uint32_t *dst,uint64_t dstBytes,uint64_t dstStride,
                                  const uint32_t *src,uint64_t srcBytes,uint64_t srcStride,
                                  uint32_t width,uint32_t height,uint32_t *shadow,bool valid)
{
    return copyXr10RawShadowImpl<false>(dst,dstBytes,dstStride,src,srcBytes,srcStride,width,height,shadow,valid);
}

// Do not depend solely on the previous frame after a cursor-only update.
inline bool xr10LooksDense(const uint32_t *in,const uint32_t *prior) {
    unsigned changed=0;
    for(unsigned i=0;i<23;++i) {
        const auto at=(i*80+40)*2944+1472;
        if(((in[at]^prior[at])&0x3fcff3fcu) && ++changed>=6) return true;
    }
    return false;
}
// Keep the saturated inner loop off mixed stripes. Only choose it when 192
// spread-out visible pixels in this exact-size, cache-coherent stripe all
// changed. This is an optimization hint, never a correctness predicate.
inline bool xr10NearFullStripe(const uint32_t *src,const uint32_t *prior) {
    constexpr unsigned width=2944, rows=80, count=width*rows, samples=192;
    constexpr uint32_t visible=0x3fcff3fcu;
    for(unsigned i=0;i<samples;++i) {
        const unsigned offset=i*(count/samples)+((i*1171u)%(count/samples));
        if (!((src[offset]^prior[offset])&visible)) return false;
    }
    return true;
}

// Dispatch must join before returning, or decline without claiming any rows.
using StripeDispatch = bool (*)(uintptr_t,uint64_t,void (*)(void *,unsigned),void *);
template <bool saturationFast=true>
inline uint64_t copyDenseXr10(volatile uint32_t *dst,uint64_t dstBytes,uint64_t dstStride,
                              const uint32_t *src,uint64_t srcBytes,uint64_t srcStride,
                              uint32_t width,uint32_t height,uint32_t *shadow,bool valid,
                              StripeDispatch dispatch)
{
    constexpr unsigned row=2944*4, stripe=row*80, bytes=stripe*23;
    const auto fits=[](uintptr_t a) {return a && !(a&3) && a<=UINTPTR_MAX-bytes;};
    if(!fits(uintptr_t(dst)) || !fits(uintptr_t(src)) || !fits(uintptr_t(shadow)) ||
       width!=2944 || height!=1840 || dstStride!=row || srcStride!=row ||
       dstBytes<bytes || srcBytes<bytes) return UINT64_MAX;
    struct Job {
        volatile uint32_t *out;
        const uint32_t *in;
        uint32_t *prior;
        bool valid;
        uint64_t stored[23];
    } job{dst,src,shadow,valid,{}};
    auto copy=[](void *arg,unsigned i) {
        auto &j=*static_cast<Job *>(arg);
        const auto at=i*(stripe/4);
        const auto convert=saturationFast && j.valid && xr10NearFullStripe(j.in+at,j.prior+at)
            ? copyXr10RawShadowImpl<true> : copyXr10RawShadowImpl<false>;
        j.stored[i]=convert(j.out+at,stripe,row,j.in+at,stripe,row,2944,80,j.prior+at,j.valid);
#if defined(__aarch64__)
        __asm__ volatile("dsb sy" ::: "memory");
#endif
    };
    if(!dispatch || !dispatch(uintptr_t(src),bytes,copy,&job))
        return copyXr10RawShadow(dst,dstBytes,dstStride,src,srcBytes,srcStride,width,height,shadow,valid);
    uint64_t total=0;
    for(auto n:job.stored) {
        if(n>stripe) return UINT64_MAX;
        total+=n;
    }
    return total;
}
}  // namespace yoga
