// SPDX-License-Identifier: BSD-2-Clause-Patent
// Yoga Slim 7x adaptation of the X1EGopDisplay.cpp MMU-500 programming
// sequence in sqlsec/Snapdragon-Hackintosh f3b09b6423285ada8f43e8861f366564e156e82c
// (2026 sqlsec and Snapdragon Hackintosh contributors, based on the
// BSD-2-Clause-Patent xnulinux / Droid-VM/macOS-DroidVM XnuDisplay).
// The slot builder's MIT notice is in YogaDpuSlotMap.h.
/*
Copyright (c) 2026, UniXNU contributors. All rights reserved.

SPDX-License-Identifier: BSD-2-Clause-Patent

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice,
   this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

Subject to the terms and conditions of this license, each copyright holder
and contributor hereby grants to those receiving rights under this license
a perpetual, worldwide, non-exclusive, no-charge, royalty-free, irrevocable
(except for failure to satisfy the conditions of this license) patent
license to make, have made, use, offer to sell, sell, import, and otherwise
transfer this software, where such license applies only to those patent
claims, already acquired or hereafter acquired, licensable by such copyright
holder or contributor that are necessarily infringed by:

(a) their Contribution(s) (the licensed copyrights of copyright holders and
    non-copyrightable additions of contributors, in source or binary form)
    alone; or

(b) combination of their Contribution(s) with the work of authorship to
    which such Contribution(s) was added by such copyright holder or
    contributor, if, at the time the Contribution is added, such addition
    causes such combination to be necessarily infringed. The patent license
    shall not apply to any other combinations which include the
    Contribution.

Except as expressly stated above, no rights or licenses from any copyright
holder or contributor is granted under this license, whether expressly, by
implication, estoppel or otherwise.

DISCLAIMER

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDERS OR CONTRIBUTORS BE
LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.
*/
#pragma once
#include "YogaHamoaDma.h"
#include "YogaDpuSlotMap.h"
#ifndef YOGA_DMA_WINDOW_FIXTURE
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#endif

extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *,uint32_t,uint64_t *);

namespace yoga::dpu::hamoa {
// One instance per panel, serialized on the same gate as CTL0 writes.
// The panel owner must latch the GOP address on both VIGs before close().
// If either that latch or the CB restore fails, keep every page pinned.
class DpuSmmu final {
    enum Error : uint32_t {
        Table=16, BadOas, Access, Readback, TlbTimeout, StreamChanged,
        Fault, Retire, BadOwner, BadContext
    };
    static constexpr unsigned none=cb4::slotCount;
    static constexpr uint32_t faultMask=0xc00001feu;
    // Arm IHI 0062D.c sections 16.5.29, 16.5.38-40. This is a non-secure
    // stage-1 AArch64 bank. AFE/TRE are effectively one for long descriptors
    // even on implementations where they do not read back as written.
    static constexpr uint32_t enabled=(1u<<6)|(1u<<5)|(1u<<2)|(1u<<1)|1u;
    static constexpr uint32_t ctlMask=0x4fdfd7f9u; // exclude NSCFG, RES, AFE and TRE
    static constexpr uint32_t epd1=1u<<23, as16=1u<<4;
    // TCR2 must precede TCR, which defines the interpretation of TTBR0.
    enum Field : unsigned { Tcr2,Tcr,BaseLo,BaseHi,Mair,count };
    static constexpr uint32_t fields[count]={0x10,0x30,0x20,0x24,0x38};
    static constexpr unsigned ptBytes=cb4::tableCount*cb4::pageBytes;
    static constexpr unsigned mapBytes=cb4::pagesPerSlot*sizeof(uint64_t);
    static_assert(kBytes%cb4::pageBytes==0 && kBytes<=cb4::slotBytes);
    DmaWindow io{};
    uint32_t saved[count]{}, installed[count]{}, error{}, fault{}, mapped{};
    uint32_t mismatch[4]{}; // offset, expected, actual, mask. Offset zero is SCTLR.
    // Surface-local refusals are recoverable and distinct from a CB fault.
    enum Import : uint32_t { Eligible, BadRange, InFlight, NoSlot, Prepare, Segment };
    uint32_t importStatus{};
    bool decline(Import why) {importStatus=why;return false;}
    uint64_t faultAddress{}, paLimit{}, console{};
    IOBufferMemoryDescriptor *table{};
    uint64_t *pt{};
    bool wired{}, modified{}, live{};
    struct Slot {
        IOMemoryDescriptor *memory{};
        uint64_t base{}, bytes{};
        bool prepared{};
        bool release() {
            if(prepared && memory->complete(kIODirectionOut)!=kIOReturnSuccess) return false;
            if(memory) memory->release();
            *this={};
            return true;
        }
    } slots[cb4::slotCount]{}, incoming{};
    unsigned active=none, previous=none, pending=none, cursor{};

    bool fail(uint32_t reason) {
        if(!error) error=reason;
        return false;
    }
    static void barrier() {
#if defined(__aarch64__)
        __asm__ volatile("dsb sy; isb" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    }
    static bool clean(const void *addr,unsigned bytes) {
        if(!addr || !bytes || uintptr_t(addr)>UINTPTR_MAX-bytes) return false;
#if defined(YOGA_CB4_TEST)
        return yoga_cb4_test_clean(addr,bytes);
#elif defined(__aarch64__)
        uint64_t ctr;
        __asm__ volatile("mrs %0, ctr_el0":"=r"(ctr));
        const uintptr_t line=4u<<((ctr>>16)&15u);
        if(line>cb4::pageBytes) return false;
        const auto last=uintptr_t(addr)+bytes-1;
        for(uintptr_t p=uintptr_t(addr)&~(line-1);;p+=line) {
            __asm__ volatile("dc cvac, %0"::"r"(p):"memory");
            if(last-p<line) break;
        }
        __asm__ volatile("dsb sy" ::: "memory");
        return true;
#else
        return false;
#endif
    }
    bool rd(uint32_t offset,uint32_t &value) {
        // Independent of sticky software errors: rollback must still work.
        uint64_t esr=0;
        if(!io.view[2] || offset>4092 || (offset&3)) return fail(Access);
        const auto *reg=reinterpret_cast<const volatile uint32_t *>(io.view[2]->getVirtualAddress()+offset);
        return (yoga_safe_mmio_rd32(reg,&value,&esr) && !esr) || fail(Access);
    }
    bool wr(uint32_t offset,uint32_t value) {
        switch(offset) {
            case 0: case 8: case 0x10: case 0x20: case 0x24: case 0x30: case 0x38:
            case 0x58: case 0x618: case 0x7f0: break;
            default: return fail(Access);
        }
        uint64_t esr=0;
        auto *reg=reinterpret_cast<volatile uint32_t *>(io.view[2]->getVirtualAddress()+offset);
        return (yoga_safe_mmio_wr32(reg,value,&esr) && !esr) || fail(Access);
    }
    bool matches(uint32_t offset,uint32_t expected,uint32_t actual,uint32_t mask,
                 Error reason=Readback) {
        if(!((actual^expected)&mask)) return true;
        if(!mismatch[3]) {
            mismatch[0]=offset;
            mismatch[1]=expected;
            mismatch[2]=actual;
            mismatch[3]=mask;
            IOLog("Yoga CB4: readback off=%x expected=%x actual=%x mask=%x\n",
                  offset,expected,actual,mask);
        }
        return fail(reason);
    }
    bool checkCtl(uint32_t expected) {
        uint32_t actual=0;
        return rd(0,actual) && matches(0,expected,actual,ctlMask);
    }
    bool checkTranslation(const uint32_t (&image)[count]) {
        // TBI only affects tagged 64-bit inputs. The two VIGs supply
        // 32-bit IOVAs. Preserve both TBI bits, including fixed-one TBI.
        // Check EPD1 and A1 before ignoring an inactive TTBR1 geometry.
        // Table 2-9: T0SZ=32, 4K, L1 starts at bit 37-32=5, not bit 12.
        // Firmware may use another geometry, so retain bits 4:3 there.
        // Only Attr0 is changed or referenced by these block/leaf PTEs.
        const uint32_t masks[count]={
            0x00038f17u, // SEP, HD/HA/HAD, AS, PASize
            (image[Tcr]&epd1) ? 0x00c0ffbfu : 0xffffffbfu,
            (image[Tcr]&0xc03fu)==32u ? 0xffffffe0u : 0xfffffff8u,
            (image[Tcr2]&as16) ? UINT32_MAX : 0x00ffffffu,
            0xffu
        };
        for(unsigned i=0;i<count;++i) {
            uint32_t actual=0;
            if(!rd(fields[i],actual) || !matches(fields[i],image[i],actual,masks[i])) return false;
        }
        return true;
    }
    bool flush() {
        barrier();
        if(!wr(0x618,0) || !wr(0x7f0,0)) return false;
        barrier();
        for(unsigned i=0;i<8192;++i) {
            uint32_t status=0;
            if(!rd(0x7f4,status)) return false;
            if(!(status&1)) {barrier(); return true;}
        }
        return fail(TlbTimeout);
    }
    bool status() {
        uint32_t word=0;
        if(!rd(0x58,word)) return false;
        if(!(word&faultMask)) return true; // FSR.FORMAT alone carries no fault
        if(!fault) {
            uint32_t hi=0,lo=0;
            fault=word;
            fail(Fault);
            if(rd(0x60,lo) && rd(0x64,hi)) faultAddress=(uint64_t(hi)<<32)|lo;
            IOLog("Yoga CB4: fault fsr=%x far=%llx\n",fault,(unsigned long long)faultAddress);
        }
        return false;
    }
    bool owner() {
        return io.alive() || fail(BadOwner);
    }
    bool sameRoute() {
        DmaWindow::Snapshot now{};
        if(!owner() || !io.stream(now,true) || !io.attributes(now)) return fail(StreamChanged);
        now.ctl=io.config.ctl;
        return !memcmp(&now,&io.config,sizeof(now)) || fail(StreamChanged);
    }
    bool allocate() {
        const auto opts=IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryMapperNone);
        // PTEs are physically discontinuous if necessary. The final 64 KiB
        // are an unlinked staging area, never reachable via a table pointer.
        table=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,opts,ptBytes+mapBytes,4096);
        if(!table || table->getLength()!=ptBytes+mapBytes ||
           table->prepare(kIODirectionInOut)!=kIOReturnSuccess) return fail(Table);
        wired=true;
        pt=static_cast<uint64_t *>(table->getBytesNoCopy());
        if(!pt || (uintptr_t(pt)&4095u)) return fail(Table);
        memset(pt,0,ptBytes);
        auto *l2=pt+512;
        pt[2]=0x80000000ull|cb4::blockFlags;
        pt[3]=0xc0000000ull|cb4::blockFlags;
        for(unsigned i=0;i<cb4::tableCount;++i) {
            IOByteCount span=0;
            const uint64_t pa=table->getPhysicalSegment(i*4096,&span,kIOMemoryMapperNone);
            if(pa<0x80000000ull || pa>=paLimit || (pa&4095u) || span<4096 ||
               (pa>=console && pa-console<kBytes)) return fail(Table);
            if(!i) {
                installed[BaseLo]=uint32_t(pa);
                installed[BaseHi]=uint32_t(pa>>32);
            } else if(i==1) pt[0]=pa|3;
            else l2[128+i-2]=pa|3;
        }
        return clean(pt,ptBytes) || fail(Table);
    }
    bool program() {
        uint32_t id2=0;
        if(!io.reg(0,0x28,id2)) return fail(Access);
        if(!(id2&(1u<<12))) return fail(BadContext); // IDR2.PTFS_4K
        const unsigned oas=(id2>>4)&15u;
        constexpr unsigned bits[]={32,36,40,42,44,48};
        if(oas>=sizeof(bits)/sizeof(bits[0])) return fail(BadOas);
        paLimit=1ull<<bits[oas];
        if(!allocate() || !sameRoute() || !status() || !checkCtl(io.config.ctl)) return false;
        for(unsigned i=0;i<count;++i)
            if(!rd(fields[i],saved[i])) return false;
        installed[Tcr2]=oas|(7u<<15)|(saved[Tcr2]&0x70u); // preserve AS and TBI
        installed[Tcr]=32u|epd1|(32u<<16)|(2u<<30); // legal 4K TG1 even when disabled
        installed[Mair]=(saved[Mair]&~0xffu)|0x44u;
        modified=true;
        for(unsigned i=0;i<count;++i)
            if(!wr(fields[i],installed[i])) return false;
        barrier();
        if(!checkTranslation(installed)) return false;
        if(!flush() || !status() || !wr(0,enabled)) return false;
        barrier();
        if(!checkCtl(enabled)) return false;
        // HamoaPanel defers the first import for three measured firmware
        // scans. Keep the identity GOP visible without spinning the gate.
        return sameRoute() && checkCtl(enabled);
    }
    bool restore() {
        // VIGs must already be on their identity-mapped boot addresses.
        // No translation table may be released on uncertain readback.
        if(!sameRoute()) return false;
        uint32_t ctl=0,fs=0;
        if(!rd(0,ctl)) return false;
        const bool translating=ctl&1u;
        if(!matches(0,translating?enabled:io.config.ctl,ctl,ctlMask,BadContext)) return false;
        // An enabled CB with different translation registers is no longer
        // ours. A disabled CB can be an interrupted install or restore.
        if(translating && !checkTranslation(installed)) return false;
        if(!rd(0x58,fs)) return false;
        if(fs&faultMask) (void)status();
        if(!wr(0,io.config.ctl)) return false;
        barrier();
        if(!checkCtl(io.config.ctl)) return false;
        for(unsigned i=0;i<count;++i)
            if(!wr(fields[i],saved[i])) return false;
        barrier();
        if(!checkTranslation(saved)) return false;
        if((fs&(1u<<30)) && !wr(8,1)) return false; // terminate stalled request
        if((fs&faultMask) && !wr(0x58,fs&faultMask)) return false;
        if(!flush() || !checkCtl(io.config.ctl) || !status()) return false;
        modified=false;
        return true;
    }
    uint64_t *entries(unsigned slot) {return pt+1024+slot*cb4::pagesPerSlot;}
    bool releaseIncoming() {
        return incoming.release() || fail(Retire);
    }
    bool load(IOMemoryDescriptor *mem,uint64_t offset,uint64_t length) {
        mem->retain();
        incoming.memory=mem;
        incoming.base=offset;
        incoming.bytes=length;
        if(mem->prepare(kIODirectionOut)!=kIOReturnSuccess) return decline(Prepare);
        incoming.prepared=true;
        // Core XNU physical segments only; never use an Adreno IOVA.
        auto *scratch=pt+ptBytes/sizeof(*pt);
        return cb4::buildSlotMap(scratch,mem->getLength(),offset,length,paLimit,
            [this,mem](uint64_t off,uint64_t &span)->uint64_t {
                IOByteCount available=0;
                const uint64_t pa=mem->getPhysicalSegment(off,&available,kIOMemoryMapperNone);
                span=available;
                if(pa<console+kBytes && (pa>=console || span>console-pa)) return 0;
                return pa;
            }) || decline(Segment);
    }
    bool replace(unsigned index) {
        auto *dest=entries(index);
        auto &old=slots[index];
        // Break the L2 links before replacing any live leaf PTE. Clean
        // only the occupied table pages (including any old tail) and
        // the two L2 cache lines, never the producer's pixel storage.
        constexpr unsigned coverage=cb4::tableEntries*cb4::pageBytes;
        constexpr unsigned maxTables=(kBytes+coverage-1)/coverage;
        uint64_t links[maxTables];
        static_assert(maxTables*cb4::pageBytes+2*sizeof(links)<=65536);
        const auto span=old.bytes>incoming.bytes?old.bytes:incoming.bytes;
        const unsigned pages=unsigned((span+coverage-1)/coverage);
        auto *l2=pt+512+128+index*cb4::slotTables;
        const unsigned linkBytes=pages*sizeof(*l2), leafBytes=pages*cb4::pageBytes;
        if(old.memory) {
            memcpy(links,l2,linkBytes);
            memset(l2,0,linkBytes);
            if(!clean(l2,linkBytes) || !flush()) return fail(Table);
        }
        memcpy(dest,pt+ptBytes/sizeof(*pt),leafBytes);
        if(!clean(dest,leafBytes)) return fail(Table);
        if(old.memory) {
            memcpy(l2,links,linkBytes);
            if(!clean(l2,linkBytes)) return fail(Table);
        }
        if(!flush()) return false;
        // Both descriptors stay wired across any failed table or TLB sync.
        if(old.memory && !old.release()) return fail(Retire);
        old=incoming;
        incoming={};
        ++mapped;
        return true;
    }

public:
    DpuSmmu()=default;
    DpuSmmu(const DpuSmmu &)=delete;
    DpuSmmu &operator=(const DpuSmmu &)=delete;
    bool ready() const {return live && !error;}
    bool held() const {return io.provider!=nullptr;}
    uint32_t maps() const {return mapped;}
    uint32_t importReason() const {return importStatus;}
    uint32_t reason() const {return error;}
    const uint32_t *readback() const {return mismatch;}
    uint32_t fsr() const {return fault;}
    uint64_t far() const {return faultAddress;}

    bool open(IOService *nub,IOService *client,uint64_t consolePa) {
        if(held()) return false;
        error=fault=mapped=io.error=0;
        for(auto &word:mismatch) word=0;
        faultAddress=0;
        if(!nub || !client || nub==client || nub->isInactive() || client->isInactive() ||
           !nub->isOpen(client)) return fail(BadOwner);
        using D=DmaWindow;
        if(PAGE_SIZE!=4096 || !D::property(nub,"mdss-smmu-ro",D::ranges,sizeof(D::ranges)) ||
           !D::property(nub,"mdss-stream",D::streams,sizeof(D::streams)) ||
           !D::property(nub,"mdss-smmu-cb4",D::ranges+4,2*sizeof(uint64_t)))
            return fail(D::Properties);
        if(!D::page(consolePa) || consolePa>(1ull<<32)-kBytes) return fail(D::Console);
        console=consolePa;
        io.provider=nub;
        io.holder=client;
        if(io.map(0) && io.stream(io.config,true) && io.map(1) && io.attributes(io.config) &&
           io.map(2,true) && rd(0,io.config.ctl) && !(io.config.ctl&1u) && status() && program()) {
            live=true;
            return true;
        }
        if(!error) fail(io.error?io.error:uint32_t(D::NotIdentity));
        (void)close();
        return false;
    }
    bool translationOwned() {
        // A latched FSR still permits a controlled restore. A foreign stream
        // or replacement translation table does not.
        return live && sameRoute() && installedContext();
    }
    bool installedContext() {
        return checkCtl(enabled) && checkTranslation(installed);
    }
    bool poll() {
        return ready() && owner() && status() && installedContext();
    }
    bool stage(IOMemoryDescriptor *mem,uint64_t offset,uint64_t length,uint32_t &iova) {
        iova=0;
        importStatus=Eligible;
        if(pending!=none) return decline(InFlight);
        if(!mem || length>kBytes || !cb4::validRange(mem->getLength(),offset,length))
            return decline(BadRange);
        if(!poll() || !sameRoute()) return false;
        unsigned index=none;
        for(unsigned i=0;i<none;++i) {
            auto &s=slots[i];
            if(s.memory==mem && s.base==offset && s.bytes==length) {
                // The producer fence publishes the content. A repeat of
                // the visible descriptor needs neither a map nor a TLBI.
                index=i;
                break;
            }
        }
        if(index==none) {
            for(unsigned i=0;i<none;++i) {
                const auto j=(cursor+i)%none;
                if(j!=active && j!=previous && (index==none || !slots[j].memory)) index=j;
                if(index!=none && !slots[index].memory) break;
            }
            if(index==none) return decline(NoSlot);
            if(!load(mem,offset,length)) {
                (void)releaseIncoming();
                return false;
            }
            // prepare() may block. Recheck the lease and live context before
            // publishing any leaf or breaking a cached slot's table links.
            if(!poll() || !sameRoute()) {
                (void)releaseIncoming();
                return false;
            }
            if(!replace(index)) return false;
            cursor=(index+1)%none;
        }
        if(!poll()) return false;
        pending=index;
        iova=cb4::windowBase+index*cb4::slotBytes;
        return true;
    }
    void latched() {
        if(pending==none) return;
        if(active!=pending) previous=active;
        active=pending;
        pending=none;
    }
    void discard() {pending=none;}
    bool scanning(IOMemoryDescriptor *mem) const {
        return active<none && pending==none && mem && slots[active].memory==mem && slots[active].prepared;
    }
    bool close() {
        live=false;
        if(modified && !restore()) return false;
        if(!releaseIncoming()) return false;
        for(auto &s:slots) if(!s.release()) return fail(Retire);
        if(wired && table->complete(kIODirectionInOut)!=kIOReturnSuccess) return fail(Retire);
        wired=false;
        if(table) {table->release(); table=nullptr;}
        pt=nullptr;
        pending=active=previous=none;
        cursor=0;
        io.close();
        return true;
    }
};
} // namespace yoga::dpu::hamoa
