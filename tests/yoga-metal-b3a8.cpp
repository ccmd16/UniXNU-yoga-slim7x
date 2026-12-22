// SPDX-License-Identifier: MIT
// Compile the production header against deterministic IOSurface queries and
// compare against the pinned NativeMetal fallback extracted by the test runner.
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

struct Surface {
    size_t width, height;
    void *start[2];
    size_t stride[2], rows[2], elem[2];
};
using IOSurfaceRef = Surface *;
static size_t IOSurfaceGetWidth(Surface *s) { return s->width; }
static size_t IOSurfaceGetHeight(Surface *s) { return s->height; }
static size_t IOSurfaceGetBytesPerElementOfPlane(Surface *s, size_t i) { return s->elem[i]; }
static void *IOSurfaceGetBaseAddressOfPlane(Surface *s, size_t i) { return s->start[i]; }
static size_t IOSurfaceGetBytesPerRowOfPlane(Surface *s, size_t i) { return s->stride[i]; }
static size_t IOSurfaceGetHeightOfPlane(Surface *s, size_t i) { return s->rows[i]; }
#include "YogaB3A8.h"
#include "NativeMetalXR10.h"
using namespace yoga::b3a8;

// The private compositor intermediate can be FP16. A packed Yoga scanout
// and a general-purpose XR10 surface have separate storage contracts.
namespace xr = nm_v2_xr10;
static_assert(xr::usesFP16(552, xr::windowServer("WindowServer")));
static_assert(!xr::usesFP16(552, xr::windowServer("WindowServerOther")));
static_assert(!xr::usesFP16(550, true) && !xr::usesFP16(554, true));
static_assert(xr::private2D(MTLStorageModePrivate, MTLTextureType2D));
static_assert(!xr::private2D(0, MTLTextureType2D));
static_assert(!xr::scanout(nullptr, fourCC, 1, 0, 2944, 1840, 1840, 0,
                           23552, 43335680, 43335680));
static_assert(!xr::scanout([](uint32_t, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t) { return true; }, fourCC, 2, 0, 2944, 1840, 1840, 0,
                           23552, 43335680, 43335680));

static Plane upstream(Surface *iosurface, void *surfBase, size_t allocSize, size_t plane) {
    constexpr size_t planeCount = 2;
    constexpr uint32_t surfFourCC = fourCC;
    auto *planeBase = iosurface->start[plane];
    auto bpr = iosurface->stride[plane];
    auto planeHeight = iosurface->rows[plane];
    size_t planeWidth = 0;
#include "upstream-fallback.inc"
    assert(planeWidth==iosurface->width);
    return {planeBase, bpr, planeHeight, allocSize};
}

// Compiled from both patched import methods, stopping before IOKit pinning.
struct Desc { size_t width, height; };
static unsigned unlocks;
constexpr unsigned kIOSurfaceLockReadOnly = 1;
static void IOSurfaceUnlock(Surface *, unsigned, void *) { ++unlocks; }
static void nm_v2_log_nil_tex(const char *, const char *, Desc, int, int) {}
#define nil false
template<bool sliced>
static bool viaLockedImport(Surface *iosurface, void *surfBase, size_t allocSize, size_t plane,
                            Plane &out) {
    constexpr size_t planeCount = 2;
    constexpr uint32_t surfFourCC = fourCC;
    Desc desc{iosurface->width, iosurface->height};
    void *planeBase = nullptr;
    size_t bpr = 0, planeHeight = 0;
    uint64_t nextPlaneRel = 0;
    if constexpr (sliced) {
#include "slice.inc"
    } else {
        size_t planeWidth=0;
#include "primary.inc"
        assert(planeWidth==iosurface->width);
    }
    IOSurfaceUnlock(iosurface, kIOSurfaceLockReadOnly, nullptr);
    out = {planeBase, bpr, planeHeight, nextPlaneRel};
    return true;
}
#undef nil

int main() {
    constexpr size_t w=2944, h=1840, color=w*4*h, alpha=w*h;
    constexpr size_t front=4096, gap=8192, total=front+color+gap+alpha;
    std::vector<uint8_t> backing(total+1);
    auto *b=backing.data();
    Surface s{w,h,{b+front,b+front+color+gap},{0,0},{0,0},{4,1}};
    Plane v{};
    for (unsigned i: {0u,1u}) {
        // Old pitch synthesis silently removed both front and interplane padding.
        assert(upstream(&s,b,total,i).base != s.start[i]);
        assert(viaLockedImport<false>(&s,b,total,i,v));
        assert(v.base==s.start[i] && v.pitch==(i?w:w*4) && v.height==h);
        assert(v.limit==(i?total:front+color+gap));
        assert(viaLockedImport<true>(&s,b,total,i,v));
        assert(v.base==s.start[i] && v.pitch==(i?w:w*4) && v.height==h);
        assert(v.limit==(i?total:front+color+gap));
        assert(!viaLockedImport<false>(&s,b,total-1,i,v));
        assert(!viaLockedImport<true>(&s,b,total-1,i,v));
    }
    assert(unlocks==8);
    s.start[1]=b+front+color-1;
    assert(!yoga::b3a8::select(&s,b,total,2,0,w,h,v));
    s.start[1]=s.start[0];
    assert(!yoga::b3a8::select(&s,b,total,2,1,w,h,v));
    s.start[0]=nullptr;
    s.start[1]=nullptr;
    for (unsigned i: {0u,1u}) {
        assert(yoga::b3a8::select(&s,b,color+alpha,2,i,w,h,v));
        assert(v.base==upstream(&s,b,color+alpha,i).base);
        assert(v.limit==(i?color+alpha:color));
    }
    s.start[0]=b+alpha; s.start[1]=b;
    assert(yoga::b3a8::select(&s,b,color+alpha,2,1,w,h,v) && v.limit==alpha);
    assert(yoga::b3a8::select(&s,b,color+alpha,2,0,w,h,v) && v.base==s.start[0]);
    s.stride[0]=w*4-1;
    assert(!yoga::b3a8::select(&s,b,total,2,1,w,h,v));
    s.stride[0]=w*4; s.elem[1]=4;
    assert(!yoga::b3a8::select(&s,b,total,2,1,w,h,v));
    s.elem[1]=1; s.rows[0]=h-1;
    assert(!yoga::b3a8::select(&s,b,total,2,0,w,h,v));
    s.rows[0]=h;
    assert(!yoga::b3a8::select(&s,b,total,2,0,w+1,h,v));
    assert(!yoga::b3a8::select(&s,b,total,2,2,w,h,v));
    assert(!yoga::b3a8::select(&s,b,total,1,0,w,h,v));
    assert(!yoga::b3a8::select(&s,b,SIZE_MAX,2,0,w,h,v));
    s.width=SIZE_MAX;
    assert(!yoga::b3a8::select(&s,b,total,2,0,w,h,v));
    // Last row may stop at the final visible element.
    Surface odd{17,3,{b,b+324},{128,64},{3,3},{4,1}};
    assert(yoga::b3a8::select(&odd,b,469,2,0,17,3,v) && v.limit==324);
    assert(!yoga::b3a8::select(&odd,b,468,2,0,17,3,v));
    for (auto code: {550u,551u}) {
        assert(viewFormat(fourCC,0,code)==code);
        assert(viewFormat(fourCC,1,code)==10u);
        assert(viewFormat(0x34323076u,1,code)==code);
    }
    for (auto code: {552u,553u,554u,555u}) {
        assert(!viewFormat(fourCC,0,code) && !viewFormat(fourCC,1,code));
        assert(viewFormat(0,0,code)==code);
    }
    assert(fits(fourCC,1,1) && fits(fourCC,0,4));
    assert(!fits(fourCC,1,4) && !fits(fourCC,0,8));
    puts("PASS b3a8: reproduced upstream displacement, direct/slice bounds, alpha, view width and unlocks");
}
