// SPDX-License-Identifier: MIT
// Pinned CPU conversion slots for an already-owned MDSS display domain.
// Never infer a DPU address from a CPU pointer, a physical page or the GPU.
#pragma once
#include "../yoga-display/YogaPanelSession.h"
#ifndef YOGA_DPU_BUFFER_FIXTURE
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMapper.h>
#include <kern/task.h>
#endif

// XNU selects these three whole runs while adopting the high bank, before
// publishing any outside pages to VM. The query does not allocate or map
// memory. A physical descriptor alone confers no allocation ownership.
extern "C" bool yoga_mdss_reserved_slots(uint64_t out[3],uint64_t slotBytes);

namespace yoga::dpu::hamoa {
struct IdentityDomain {
    void *ctx;
    bool (*current)(void *,uint64_t);
    bool (*contains)(void *,uint64_t,uint64_t);
};
class DisplayBuffers final {
public:
    enum Reason : uint8_t {
        Good, NoReservation, BadRanges, BadDescriptor, BadMapping, BadPage, Cache, StaleDomain
    };
private:
    Reason error{};
    bool fail(Reason r) {
        if(!error) error=r;
        return false;
    }
    static constexpr unsigned none=3;
    struct Slot {
        IOMemoryDescriptor *memory{};
        IOMemoryMap *view{};
        uint32_t *cpu{};
        uint64_t iova{}, bytes{};
        bool prepared{}, mapped{};
    };
    Slot slots[3]{};
    IOMapper *domain{};
    IdentityDomain identity{};
    uint64_t epoch{};
    unsigned writer=none, ready=none;

    static bool aperture(uint64_t address,uint64_t length) {
        return address && !(address&4095u) && address<=(1ull<<32)-kBytes && length==kBytes;
    }
    static bool separate(uint64_t a,uint64_t b) {
        return a>=b ? a-b>=kBytes : b-a>=kBytes;
    }
    bool translation(uint64_t address,uint64_t pa) const {
        if(domain) return domain->mapToPhysicalAddress(address)==pa;
        return address==pa && identity.contains(identity.ctx,epoch,pa);
    }
    bool consolePages(uint32_t iova,uint64_t pa) const {
        for(uint64_t off=0;off<kBytes;off+=4096)
            if(!translation(iova+off,pa+off)) return false;
        return true;
    }
    static Reason reservedRanges(uint64_t console,uint64_t (&pa)[3]) {
        if(!yoga_mdss_reserved_slots(pa,kBytes)) return NoReservation;
        for(unsigned i=0;i<3;++i) {
            if(!aperture(pa[i],kBytes) || pa[i]<0x80000000ull || !separate(pa[i],console))
                return BadRanges;
            for(unsigned j=0;j<i;++j) if(!separate(pa[i],pa[j])) return BadRanges;
        }
        return Good;
    }
    bool reservations(uint64_t console,uint64_t (&pa)[3]) {
        const auto check=reservedRanges(console,pa);
        if(check!=Good) return fail(check);
        for(unsigned i=0;i<3;++i) {
            for(uint64_t off=0;off<kBytes;off+=4096)
                if(!translation(pa[i]+off,pa[i]+off)) return fail(BadRanges);
        }
        return true;
    }
    bool allocate(IOService *nub,uint64_t console,uint32_t boot,unsigned index,uint64_t reserved) {
        auto &s=slots[index];
        // A dedicated IOMapper can use high physical RAM. In the boot
        // identity domain use only the early kernel reservation. Requesting
        // DMA32 pages from the high-bank VM allocator cannot satisfy this.
        if(!current()) return fail(StaleDomain);
        const auto options=IOOptionBits(kIODirectionOut)|IOOptionBits(kIOMemoryMapperNone);
        IOBufferMemoryDescriptor *owned=nullptr;
        if(domain) {
            owned=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,options,kBytes,4096);
            s.memory=owned;
        } else {
            s.memory=IOMemoryDescriptor::withAddressRange(reserved,kBytes,options,TASK_NULL);
        }
        if(!s.memory || s.memory->getLength()!=kBytes ||
           s.memory->prepare(kIODirectionOut)!=kIOReturnSuccess) return fail(BadDescriptor);
        s.prepared=true;
        if(owned) s.cpu=static_cast<uint32_t *>(owned->getBytesNoCopy());
        else {
            // Only previously unused, page-aligned conventional RAM outside
            // both the kernel physmap and the boot framebuffer can reach here.
            const auto opts=IOOptionBits(kIOMapAnywhere)|IOOptionBits(kIOMapCopybackCache);
            auto *v=s.view=s.memory->map(opts);
            IOByteCount length=0;
            if(!v || v->getAddressTask()!=kernel_task || v->getLength()!=kBytes ||
               v->getPhysicalSegment(0,&length,kIOMemoryMapperNone)!=reserved || length<kBytes ||
               (v->getMapOptions()&(kIOMapCacheMask|kIOMapReadOnly))!=kIOMapCopybackCache)
                return fail(BadMapping);
            s.cpu=reinterpret_cast<uint32_t *>(v->getVirtualAddress());
        }
        if(!s.cpu || (uintptr_t(s.cpu)&4095u) || uintptr_t(s.cpu)>UINTPTR_MAX-kBytes)
            return fail(BadMapping);
        if(domain) {
            IODMAMapSpecification spec{};
            spec.alignment=4096;
            spec.numAddressBits=32;
            spec.device=nub;
            if(domain->iovmMapMemory(s.memory,0,kBytes,kIODMAMapReadAccess,&spec,
                                      nullptr,nullptr,&s.iova,&s.bytes)!=kIOReturnSuccess)
                return false;
            s.mapped=true;
        } else {
            IOByteCount span=0;
            s.iova=s.memory->getPhysicalSegment(0,&span,kIOMemoryMapperNone);
            if(span<kBytes || s.iova!=reserved) return fail(BadMapping);
            s.bytes=kBytes;
        }
        if(!aperture(s.iova,s.bytes) || !separate(s.iova,boot)) return false;
        for(unsigned n=0;n<index;++n)
            if(!separate(s.iova,slots[n].iova) ||
               !separate(uintptr_t(s.cpu),uintptr_t(slots[n].cpu))) return false;
        // Check every 4K translation after mapping. The owner's live pin
        // prevents the mappings from being replaced after this check.
        for(uint64_t off=0;off<kBytes;off+=4096) {
            IOByteCount span=0;
            const auto pa=s.memory->getPhysicalSegment(off,&span,kIOMemoryMapperNone);
            if(!pa || (pa&4095u) || span<4096 || (pa>=console && pa-console<kBytes) ||
               !translation(s.iova+off,pa)) return fail(BadPage);
        }
        return true;
    }
public:
    // Read only the early kernel reservation record. This makes missing
    // low RAM visible even when the clock check prevents DMA inspection.
    // Never publish or reuse the addresses. open() validates them again.
    static bool hasReservation(uint64_t console) {
        uint64_t ranges[3]{};
        return reservedRanges(console,ranges)==Good;
    }
    DisplayBuffers()=default;
    DisplayBuffers(const DisplayBuffers &)=delete;
    DisplayBuffers &operator=(const DisplayBuffers &)=delete;

    // The owner must keep the dedicated domain alive until close succeeds,
    // including cleanup after a partially successful open.
    uint32_t reason() const { return error; }
    bool current() const {
        return epoch && (domain ? !domain->isInactive() : identity.current(identity.ctx,epoch));
    }
    bool open(IOMapper *dedicated,const IdentityDomain *direct,IOService *nub,uint64_t console,Surface boot,
              Binding &grant,scanout::Backing &backing) {
        if(epoch || !grant.epoch || !nub || bool(dedicated)==bool(direct) ||
           (dedicated && (dedicated->isInactive() || dedicated->getPageSize()!=4096)) ||
           (direct && (!direct->ctx || !direct->current || !direct->contains)) ||
           !aperture(boot.iova,boot.length) ||
           !console || (console&4095u) || console>UINT64_MAX-kBytes) return false;
        error=Good;
        epoch=grant.epoch;
        if(direct) identity=*direct;
        else {domain=dedicated; domain->retain();}
        if(!current() || !consolePages(boot.iova,console)) return fail(StaleDomain);
        uint64_t reserved[3]{};
        if(direct && !reservations(console,reserved)) return false;
        for(unsigned i=0;i<3;++i)
            if(!allocate(nub,console,boot.iova,i,reserved[i])) return fail(BadMapping);
        if(!consolePages(boot.iova,console) || !current()) return fail(StaleDomain);
        grant.boot=boot;
        backing.consolePa=console;
        for(unsigned i=0;i<3;++i) {
            const auto &s=slots[i];
            grant.slot[i]={uint32_t(s.iova),kBytes};
            backing.slots[i]={s.cpu,uint32_t(s.iova),kBytes};
        }
        return true;
    }
    bool writing() const { return writer!=none; }
    bool begin(unsigned i) {
        if(i>=3 || writing() || !epoch || !slots[i].prepared || !slots[i].cpu) return false;
        ready=none;
        writer=i;
        return true;
    }
    bool end(unsigned i,bool commit) {
        if(i>=3 || writer!=i) return false;
        writer=none;
        if(!commit) return true;
        if(domain && domain->isInactive()) return false;
        auto &s=slots[i];
        // Physical reservations outside VM are not part of XNU's direct
        // map. Never ask a physical-cache helper to dereference those PAs.
        // Clean those slots via their verified kernel mapping below.
        if(!s.view && s.memory->performOperation(kIOMemoryIncoherentIOStore,0,kBytes)!=kIOReturnSuccess)
            return fail(Cache);
        // XNU can implement Store as a no-op on coherent Apple platforms.
        // Clean the owned normal RAM to PoC before CTL flush on Hamoa.
#if defined(__aarch64__) && !defined(YOGA_DPU_BUFFER_FIXTURE)
        uint64_t ctr;
        __asm__ volatile("mrs %0, ctr_el0":"=r"(ctr));
        const uintptr_t line=4u<<((ctr>>16)&15u);
        if(line>4096) return fail(Cache);
        for(uintptr_t n=uintptr_t(s.cpu);n<uintptr_t(s.cpu)+kBytes;n+=line)
            __asm__ volatile("dc cvac, %0"::"r"(n):"memory");
        __asm__ volatile("dsb sy":::"memory");
#elif defined(YOGA_DPU_BUFFER_FIXTURE)
        if(s.view && !s.view->cleanReservation(s.cpu,kBytes)) return fail(Cache);
#else
        if(s.view) return fail(Cache);
#endif
        ready=i;
        return true;
    }
    bool consume(uint32_t iova) {
        if(ready>=3 || slots[ready].iova!=iova || writing()) return false;
        ready=none;
        return true;
    }
    bool close() {
        if(writing()) return false;
        ready=none;
        for(unsigned n=3;n;--n) {
            auto &s=slots[n-1];
            if(s.mapped) {
                if(domain->iovmUnmapMemory(s.memory,nullptr,s.iova,s.bytes)!=kIOReturnSuccess)
                    return false; // mapped memory must remain wired and owned
                s.mapped=false;
            }
            if(s.view) {s.view->release();s.view=nullptr;}
            if(s.prepared) {
                if(s.memory->complete(kIODirectionOut)!=kIOReturnSuccess) return false;
                s.prepared=false;
            }
            if(s.memory) s.memory->release();
            s={};
        }
        if(domain) domain->release();
        domain=nullptr;
        identity={};
        epoch=0;
        return true;
    }
};
} // namespace yoga::dpu::hamoa
