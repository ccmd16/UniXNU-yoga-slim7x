// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#define YOGA_B3A8_LAYOUT_ONLY
#include "../yoga-metal/YogaB3A8.h"
#undef YOGA_B3A8_LAYOUT_ONLY

// Buffer-relative facts only. These do not grant permission to map a surface
// into a display IOMMU or establish that the panel latched a frame.
namespace yoga {
// Observe only visible bits. The raw shadow is tightly packed, even if the
// IOSurface has padded rows. A mismatch invalidates the next delta copy.
// A match cannot prove producer completion or hardware presentation.
inline bool xr10SamplesMatch(const volatile uint32_t *pixels,uint64_t pitch,const uint32_t *prior,
                             int *level=nullptr) {
    if(level) *level=-1;
    if(!pixels || !prior || pitch<2944*4 || pitch>UINT32_MAX || (pitch&3)) return false;
    unsigned bright=0;
    for(unsigned i=0;i<23;++i) {
        const unsigned y=i*80+40;
        for(unsigned k=1;k<=7;++k) {
            const unsigned x=k*368;
            const uint32_t shadow=prior[y*2944+x];
            if((pixels[y*(pitch/4)+x]^shadow)&0x3fcff3fcu) return false;
            // Classify only, never retain a pixel or suppress a frame.
            constexpr uint32_t white=(0x3c0u<<20)|(0x3c0u<<10)|0x3c0u;
            bright+=(shadow&white)==white;
        }
    }
    if(level) *level=bright>=153?2:bright<=80?0:1;
    return true;
}

struct ColourPlane {
    uint64_t base, offset, stride, width, height, element;
    // Relative to the same base as offset. Zero also covers a missing
    // second offset. Never infer a CPU pitch from a producer fallback.
    uint64_t alphaOffset=0;
    bool valid(uint64_t w,uint64_t h,uint64_t allocation) const {
        if(!w || !h || width!=w || height!=h || element!=4 ||
           w>UINT32_MAX/4 || stride<w*4 || (stride&3) || stride>UINT32_MAX ||
           base>allocation || offset>allocation-base || ((base+offset)&3)) return false;
        if(alphaOffset>allocation-base || (alphaOffset && alphaOffset==offset)) return false;
        const uint64_t end=alphaOffset>offset ? alphaOffset : allocation-base;
        return b3a8::fitsRows(end-offset,stride,h,w*4);
    }
    bool mapped(uintptr_t address,uint64_t length,uint64_t allocation) const {
        return address && !(address&3) && length>=allocation && length<=UINT32_MAX &&
               address<=UINTPTR_MAX-length && valid(width,height,allocation);
    }
};
}
#if defined(YOGA_IOSURFACE_PROVIDER)
// Same named const getters as X1EGopDisplay.cpp (sqlsec b7eb8dd7).
// Resolve via this profile's retained IOSurface, never through object offsets.
extern "C" {
uint64_t yogaSurfaceBase(const void *) __asm__("__ZNK9IOSurface13getBaseOffsetEv");
uint64_t yogaPlaneOffset(const void *,uint32_t) __asm__("__ZNK9IOSurface14getPlaneOffsetEj");
uint64_t yogaPlaneStride(const void *,uint32_t) __asm__("__ZNK9IOSurface19getPlaneBytesPerRowEj");
uint64_t yogaPlaneWidth(const void *,uint32_t) __asm__("__ZNK9IOSurface13getPlaneWidthEj");
uint64_t yogaPlaneHeight(const void *,uint32_t) __asm__("__ZNK9IOSurface14getPlaneHeightEj");
uint64_t yogaPlaneElement(const void *,uint32_t) __asm__("__ZNK9IOSurface23getPlaneBytesPerElementEj");
}
#endif
namespace yoga {
inline ColourPlane queryColour(const void *surface) {
#if defined(YOGA_IOSURFACE_PROVIDER)
    return {yogaSurfaceBase(surface),yogaPlaneOffset(surface,0),yogaPlaneStride(surface,0),
            yogaPlaneWidth(surface,0),yogaPlaneHeight(surface,0),yogaPlaneElement(surface,0),
            yogaPlaneOffset(surface,1)};
#else
    (void)surface;
    return {};
#endif
}
}
