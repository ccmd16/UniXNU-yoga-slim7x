// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included once in the anonymous board namespace, before the MSI handler.
uint32_t counts[10]{};
bool mapError=false,owned=false;
bool failedAccess() {return __atomic_load_n(&mapError,__ATOMIC_ACQUIRE);}
bool online() {return __atomic_load_n(&owned,__ATOMIC_ACQUIRE) && !failedAccess() && !yoga_halting();}
void disarm();
void publish(unsigned i,uint32_t v) {
    __atomic_store_n(&counts[i],v,__ATOMIC_RELEASE);
}
bool refuse(uint32_t e) {
    publish(1,e);
    return false;
}
struct Map {
    IOMemoryMap *map=nullptr;
    volatile uint8_t *va=nullptr;
    unsigned length=0;
    bool open(uint64_t pa,uint32_t len) {
        if(map || !len || ((pa|len)&4095u)) return false;
        auto *md=IOMemoryDescriptor::withPhysicalAddress(pa,len,kIODirectionInOut);
        if(!md) return false;
        map=md->createMappingInTask(kernel_task,0,
            IOOptionBits(kIOMapAnywhere)|IOOptionBits(kIOMapInhibitCache));
        md->release();
        IOByteCount span=0;
        if(!map || map->getLength()!=len ||
           map->getPhysicalSegment(0,&span,kIOMemoryMapperNone)!=pa || span<len) return false;
        va=reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        length=len;
        return va!=nullptr;
    }
    uint32_t r32(uint32_t off) const {
        uint64_t esr=0;
        uint32_t value=0;
        if(!va || (off&3) || off>length-4 ||
           !yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(va+off),&value,&esr) || esr) {
            __atomic_store_n(&mapError,true,__ATOMIC_RELEASE);
            return 0;
        }
        __builtin_arm_dsb(0xf);
        return value;
    }
    void w32(uint32_t off,uint32_t v) const {
        if(failedAccess()) return;
        uint64_t esr=0;
        if(!va || (off&3) || off>length-4 ||
           !yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(va+off),v,&esr) || esr)
            __atomic_store_n(&mapError,true,__ATOMIC_RELEASE);
        __builtin_arm_dsb(0xf);
    }
};
