// SPDX-License-Identifier: MIT
// Adapted from tools/stage1-kc/native-display/X1EDpuSlotMap.h
// https://github.com/sqlsec/Snapdragon-Hackintosh/tree/f3b09b6423285ada8f43e8861f366564e156e82c
/*
MIT License

Copyright (c) 2026 sqlsec and the Snapdragon Hackintosh contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/
#pragma once

namespace yoga::dpu::hamoa::cb4 {
constexpr unsigned pageBytes=4096, tableEntries=512, slotBytes=32u<<20;
constexpr unsigned slotCount=4, pagesPerSlot=slotBytes/pageBytes;
constexpr unsigned slotTables=pagesPerSlot/tableEntries;
constexpr unsigned tableCount=2+slotCount*slotTables;
constexpr uint32_t windowBase=0x10000000u;
static_assert(tableCount==66 && windowBase+slotCount*slotBytes==0x18000000u);

// Stage-1 Normal NC (MAIR0[0]); AF and AP[2:1]=11. DPU fetch only:
// neither a privileged nor an unprivileged access may store via this CB.
constexpr uint64_t readOnly=(1ull<<10)|(3ull<<6);
constexpr uint64_t pageFlags=readOnly|3;
constexpr uint64_t blockFlags=readOnly|1;

inline bool validRange(uint64_t length,uint64_t base,uint64_t bytes) {
    // Each leaf grants access to a whole page of the prepared raster.
    return !((base|bytes)&(pageBytes-1)) && bytes && bytes<=slotBytes &&
           base<=length && bytes<=length-base;
}

// The caller owns/wires the memory and keeps these scratch PTEs invisible
// to the walker until every segment has passed the physical range checks.
template<class SegmentReader>
bool buildSlotMap(uint64_t *staged,uint64_t length,uint64_t base,uint64_t bytes,
                  uint64_t paLimit,SegmentReader readSegment) {
    if(!staged || !validRange(length,base,bytes)) return false;
    const auto pages=unsigned(bytes/pageBytes);
    unsigned written=0;
    while(written<pages) {
        uint64_t span=0;
        const uint64_t offset=written*pageBytes, remaining=bytes-offset;
        const auto physical=readSegment(base+offset,span);
        if(physical<0x80000000ull || (physical&(pageBytes-1)) || physical>=paLimit ||
           !span || (span<remaining && (span&(pageBytes-1)))) return false;
        const unsigned count=span>=remaining ? pages-written : unsigned(span/pageBytes);
        if(count>(paLimit-physical)/pageBytes) return false;
        for(unsigned p=0;p<count;++p)
            staged[written++]=(physical+p*pageBytes)|pageFlags;
    }
    while(written<pagesPerSlot) staged[written++]=0;
    return true;
}
} // namespace yoga::dpu::hamoa::cb4
