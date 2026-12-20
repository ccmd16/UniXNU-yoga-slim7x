// SPDX-License-Identifier: BSD-2-Clause-Patent
// Boot display DMA contract for the 83ED, X1E80100, APPS MMU-500.
// References: linux/drivers/iommu/arm/arm-smmu/{arm-smmu.h,arm-smmu-qcom.c},
// hamoa.dtsi and sqlsec/Snapdragon-Hackintosh b7eb8dd7 X1EGopDisplay.cpp.
// Identity clients retain the original read-only view. The exclusive
// DpuSmmu owner uses the same selector checks with an explicit CB4 grant.
// No global or stream-selector page is ever mapped writable.
#pragma once
#ifndef YOGA_DMA_WINDOW_FIXTURE
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#include <mach/vm_param.h>
#include <kern/task.h>
#endif
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *,uint32_t *,uint64_t *);

namespace yoga::dpu::hamoa {
class DmaWindow final {
public:
    enum Reason : uint32_t {
        None=0, Owner=1, Properties=2, Console=3, Descriptor=4, Geometry=5,
        Routes=6, Context=7, NotIdentity=8, Fault=9, Changed=10, Access=11,
        TooMany=12, Extended=13, WrongBank=14, Bypass=15
    };
private:
    friend class DpuSmmu;
    // Never derive a register range from an SMR.
    static constexpr uint64_t ranges[]={0x15000000,4096,0x15001000,4096,0x15084000,4096};
    static constexpr uint32_t streams[]={0x1c00,2};
    static constexpr unsigned bank=4;
    static_assert(ranges[4]-ranges[0]==(128+bank)*4096);
    struct Selector { uint32_t index,match,binding; };
    struct Snapshot {
        uint32_t cr0,id0,id1,cbar,cba2r,ctl;
        Selector route[2];
    };
    IOMemoryMap *view[3]{};
    IOService *provider{},*holder{};
    uint64_t generation{};
    Snapshot config{};
    uint32_t error{};

    bool fail(Reason cause) {
        if (!error) error=cause;
        return false;
    }
    static bool page(uint64_t pa) {
        // The selected physical window must be installed DRAM in the
        // panel's 32-bit address space. The caller separately owns every
        // page via the prepared descriptor, or the original PE_Video.
        return pa>=0x80000000ull && pa<=0xfffff000ull && !(pa&4095u);
    }
    static bool property(IOService *nub,const char *name,const void *wanted,unsigned length) {
        const auto *value=OSDynamicCast(OSData,nub->getProperty(name));
        return value && value->getLength()==length && value->getBytesNoCopy() &&
               !memcmp(value->getBytesNoCopy(),wanted,length);
    }
    bool map(unsigned n,bool writable=false) {
        if(n>=3 || (writable && n!=2)) return fail(Access);
        const auto pa=ranges[2*n];
        auto *memory=IODeviceMemory::withRange(pa,4096);
        if (!memory) return fail(Descriptor);
        const unsigned mode=unsigned(kIOMapInhibitCache)|(writable?0u:unsigned(kIOMapReadOnly));
        auto *v=memory->map(unsigned(kIOMapAnywhere)|mode);
        memory->release();
        view[n]=v;
        if (!v || v->getAddressTask()!=kernel_task || v->getLength()!=4096 ||
            (v->getMapOptions()&(kIOMapCacheMask|kIOMapReadOnly))!=mode)
            return fail(Descriptor);
        const auto va=v->getVirtualAddress();
        IOByteCount span=0;
        if (!va || (va&4095u) || va>UINTPTR_MAX-4096 ||
            v->getPhysicalSegment(0,&span,kIOMemoryMapperNone)!=pa || span<4096)
            return fail(Descriptor);
        for (unsigned i=0;i<n;++i)
            if (view[i]->getVirtualAddress()==va) return fail(Descriptor);
        return true;
    }
    bool reg(unsigned n,uint32_t offset,uint32_t &out) {
        if (error || n>=3 || !view[n] || (offset&3u) || offset>4092u) return fail(Access);
        const auto *word=reinterpret_cast<const volatile uint32_t *>(view[n]->getVirtualAddress()+offset);
        uint64_t esr=0;
        return (yoga_safe_mmio_rd32(word,&out,&esr) && !esr) || fail(Access);
    }
    bool stream(Snapshot &s,bool native=false) {
        if (!reg(0,0,s.cr0) || !reg(0,0x20,s.id0) || !reg(0,0x24,s.id1)) return false;
        const unsigned count=s.id0&255u, sidBits=(s.id0>>9)&15u;
        // 4K stride, CB offset 0x80000, Group 0 classic SMR format,
        // stage 1 supported. Extra SMR banks beyond 128 have firmware
        // access restrictions. Never guess their contents.
        if (s.cr0&8) return fail(Extended);
        if (count>128) return fail(TooMany);
        if ((s.cr0&1) || (s.id0&0x48000000u)!=0x48000000u || sidBits<13 ||
            !count || (s.id1>>28)!=6 || (s.id1&255)<=bank ||
            (s.id1&255)>128 || ((s.id1>>16)&255)>bank) return fail(Geometry);
        unsigned seen=0;
        for (unsigned i=0;i<count;++i) {
            uint32_t smr=0;
            if (!reg(0,0x800+4*i,smr)) return false;
            if (!(smr>>31)) continue;
            const uint32_t mask=(smr>>16)&0x7fffu;
            if(native) {
                // CB4 must not route a non-MDSS stream. Extra display
                // streams may exist within the firmware's 0x1cXX group.
                uint32_t route=0;
                if(!reg(0,0xc00+4*i,route)) return false;
                if(!(route&0x30000u) && (route&255u)==bank &&
                   ((mask&0x7f00u) || (smr&0x7f00u)!=0x1c00u))
                    return fail(Routes);
            }
            for (unsigned j=0;j<2;++j) {
                const auto sid=streams[0]|(j?streams[1]:0u);
                if ((smr^sid)&(0x7fffu&~mask)) continue;
                if ((seen&(1u<<j)) || (smr&0x8000u)) return fail(Routes);
                auto &r=s.route[j];
                r.index=i;
                r.match=smr;
                if (!reg(0,0xc00+4*i,r.binding)) return false;
                if (((r.binding>>16)&3u)==1) return fail(Bypass);
                if ((r.binding&0x3030000u)!=0) return fail(Context);
                if ((r.binding&255u)!=bank) return fail(WrongBank);
                seen|=1u<<j;
            }
        }
        // Native VIG0/1 require SID 1c00. If the firmware also routes
        // 1c02, the loop above has required the very same CB4.
        return seen==3u || (native && seen==1u) || fail(Routes);
    }
    bool attributes(Snapshot &s) {
        if (!reg(1,4*bank,s.cbar) || !reg(1,0x800+4*bank,s.cba2r)) return false;
        if (((s.cbar>>16)&3u)!=1 || !(s.cba2r&1u)) return fail(Context);
        return true;
    }
    bool state(Snapshot &s) {
        uint32_t fsr=0;
        if (!reg(2,0,s.ctl) || !reg(2,0x58,fsr)) return false;
        if (s.ctl&1) return fail(NotIdentity);
        return !(fsr&0xc00001feu) || fail(Fault);
    }
    bool alive() const {
        return provider && holder && !provider->isInactive() && !holder->isInactive() &&
               provider->isOpen(holder);
    }
    bool verify(uint64_t epoch) {
        if (error || !epoch || generation!=epoch) return false;
        if (!alive()) return fail(Owner);
        Snapshot s{};
        if (!stream(s) || !attributes(s) || !state(s)) return false;
        // Entirely u32 fields; compare route indices as well as their
        // values so a newly overlapping/relocated selector revokes the pin.
        static_assert(sizeof(Snapshot)==12*sizeof(uint32_t));
        return !memcmp(&config,&s,sizeof(s)) || fail(Changed);
    }
    static bool current(void *ctx,uint64_t epoch) {
        return ctx && static_cast<DmaWindow *>(ctx)->verify(epoch);
    }
    static bool contains(void *ctx,uint64_t epoch,uint64_t pa) {
        const auto *w=static_cast<const DmaWindow *>(ctx);
        return w && epoch && w->generation==epoch && !w->error && page(pa);
    }

public:
    DmaWindow()=default;
    DmaWindow(const DmaWindow &)=delete;
    DmaWindow &operator=(const DmaWindow &)=delete;
    uint32_t reason() const {return error;}

    // Called only by the exclusive boot-mode holder. The resource
    // lifecycle serializes acquire/pin/close and owns both service refs.
    template<class Domain>
    bool acquire(IOService *nub,uint64_t epoch,uint64_t consolePa,Domain &out,IOService *client) {
        if (provider || generation) return false;
        out={};
        error=None;
        if (!epoch || !nub || !client || nub==client || nub->isInactive() ||
            client->isInactive() || !nub->isOpen(client)) return fail(Owner);
        if (PAGE_SIZE!=4096 || !property(nub,"mdss-smmu-ro",ranges,sizeof(ranges)) ||
            !property(nub,"mdss-stream",streams,sizeof(streams))) return fail(Properties);
        if (!page(consolePa) || consolePa>(1ull<<32)-kBytes) return fail(Console);
        provider=nub;
        holder=client;
        if (map(0) && stream(config) && map(1) && attributes(config) && map(2) && state(config)) {
            generation=epoch;
            if (verify(epoch)) {
                out={this,current,contains};
                return true;
            }
        }
        close();
        return false;
    }
    void close() {
        generation=0;
        for (unsigned i=3;i;--i) {
            if (view[i-1]) view[i-1]->release();
            view[i-1]=nullptr;
        }
        provider=nullptr;
        holder=nullptr;
        config={};
    }
};
} // namespace yoga::dpu::hamoa
