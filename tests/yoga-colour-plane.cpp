// SPDX-License-Identifier: MIT
#include "YogaColourPlane.h"
#include <cassert>
#include <cstdio>
int main() {
    constexpr uint64_t n=2944ULL*1840*4;
    yoga::ColourPlane p{0,0,11776,2944,1840,4};
    assert(p.valid(2944,1840,n) && p.mapped(4096,n,n));
    assert(!p.valid(2944,1840,n-1) && !p.valid(2943,1840,n));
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
    std::puts("PASS b3a8 base, plane offset, padded pitch, truncation, no inferred stride");
}
