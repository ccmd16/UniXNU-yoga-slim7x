// SPDX-License-Identifier: BSD-2-Clause-Patent
// Do not walk the loader's outside ranges again. arm_vm_init has already
// subtracted reserved memory, both loader inputs and all display buffers.
bool poolInit() {
    uint64_t pa=0,len=0;
    if(!yoga_wifi_reserved(&pa,&len) || len<(32ull<<20) || len>(128ull<<20) ||
       (len&(len-1)) || pa<0x80000000ull || pa>0x100000000ull-len || (pa&(len-1))) return false;
    auto *md=IOMemoryDescriptor::withPhysicalAddress(pa,len,kIODirectionInOut);
    if(!md) return false;
    gPoolMap=md->createMappingInTask(kernel_task,0,
        IOOptionBits(kIOMapAnywhere)|IOOptionBits(kIOMapCopybackCache));
    md->release();
    IOByteCount span=0;
    if(!gPoolMap || gPoolMap->getLength()!=len || !gPoolMap->getVirtualAddress() ||
       gPoolMap->getPhysicalSegment(0,&span,kIOMemoryMapperNone)!=pa || span<len) return false;
    gPoolVa=reinterpret_cast<uint8_t *>(gPoolMap->getVirtualAddress());
    gPoolPa=pa;
    gPoolLen=len;
    return poolTail("reserved DMA32");
}
