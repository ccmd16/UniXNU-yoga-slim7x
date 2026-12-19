/* SPDX-License-Identifier: MIT */
#pragma once

#include "YogaQup0Timing.h"
#ifndef YOGA_QUP0_HOST_TEST
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include <libkern/libkern.h>
#endif

extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *, uint32_t *, uint64_t *);

namespace yoga::keylease {
/* Implemented in ArmCpu under the same lock used by native SPI attach/share.
 * Exactly INTID405, level, APPS group1, masked/nonpending/inactive at claim.
 * A snapshot or a local driver mutex is not an acceptable implementation. */
struct IrqDomain {
    void *domain;
    bool (*reserveMasked)(void *, IOService *, uint32_t);
    bool (*stillMaskedOwner)(void *, IOService *, uint32_t);
    void (*releaseMasked)(void *, IOService *, uint32_t);
};

enum class Acquire { ReadyReadOnly, Disabled, WrongNub, OpenBusy, IrqUnavailable,
                     MapUnavailable, ClockUnverified };
struct ResourceClaim {
    static constexpr uint64_t QupAddress=GeniBase, QupSize=YOGA_BOARD_QUP_BYTES;
    static constexpr uint64_t AttentionAddress=TlmmBase+YOGA_BOARD_PIN_PAGE_BYTES*KbdPin, AttentionSize=YOGA_BOARD_PIN_PAGE_BYTES;
    static constexpr uint64_t PointerAttentionAddress=TlmmBase+YOGA_BOARD_PIN_PAGE_BYTES*TpadPin;
    static constexpr uint64_t ClockPage=GccBase+YOGA_BOARD_GCC_PAGE_OFFSET, ClockSize=0x1000;
    static constexpr uint32_t ControllerIntid=YOGA_BOARD_QUP_SPI+32, ResourceVersion=YOGA_BOARD_RESOURCE_VERSION;
    IOService *provider=nullptr;
    IOService *client=nullptr;
    IrqDomain irq{};
    IOMemoryMap *geni=nullptr, *keyboardGpio=nullptr, *gcc=nullptr, *pointerGpio=nullptr;
    bool reserved=false, opened=false, quarantined=false;

    ResourceClaim()=default;
    ResourceClaim(const ResourceClaim &)=delete;
    ResourceClaim &operator=(const ResourceClaim &)=delete;

    static bool property(IOService *n,const char *k,const void *v,unsigned count) {
        auto *p=OSDynamicCast(OSData,n->getProperty(k));
        return p && p->getLength()==count && !memcmp(p->getBytesNoCopy(),v,count);
    }
    static bool match(IOService *provider) {
        static const char compat[]="lenovo,yoga-slim7x-qup0-se0";
        static const uint32_t irqSpec[]={0,YOGA_BOARD_QUP_SPI,4};
        static const uint32_t protocol=3, addr=YOGA_BOARD_KBD_ADDRESS, desc=YOGA_BOARD_KBD_HID_DESC, pin=KbdPin;
        static const uint64_t physical[]={QupAddress,QupSize,AttentionAddress,AttentionSize};
        return provider && OSDynamicCast(IOPlatformDevice,provider) && !provider->isInactive() &&
            !provider->getProperty("reg") && !provider->getProperty("ranges") &&
            !provider->getDeviceMemoryCount() &&
            property(provider,"yoga-kbd-mmio",physical,sizeof(physical)) &&
            property(provider,"compatible",compat,sizeof(compat)) &&
            property(provider,"interrupts",irqSpec,sizeof(irqSpec)) &&
            property(provider,"qup-protocol",&protocol,sizeof(protocol)) &&
            property(provider,"hid-keyboard-address",&addr,sizeof(addr)) &&
            property(provider,"hid-descriptor-register",&desc,sizeof(desc)) &&
            property(provider,"hid-attention-gpio",&pin,sizeof(pin)) &&
            property(provider,"ownership-policy-version",&ResourceVersion,sizeof(ResourceVersion));
    }
    static IOMemoryMap *mapPrivate(uint64_t start,uint64_t size,IOOptionBits options) {
        auto *descriptor=IODeviceMemory::withRange(start,size);
        auto *map=descriptor?descriptor->map(options):nullptr;
        if(descriptor) descriptor->release();
        if(map && (!map->getVirtualAddress() || map->getLength()!=size)) {
            map->release();
            return nullptr;
        }
        return map;
    }

    bool providerHeld() const {
        return provider && client && opened && reserved && !provider->isInactive() &&
               provider->isOpen(client);
    }
    bool stillOwns() const {
        return providerHeld() && irq.stillMaskedOwner(irq.domain,client,ControllerIntid);
    }
    IOMemoryMap *mapEngineForWrite() const {
        if(!stillOwns() || !match(provider) || !geni || !keyboardGpio || !gcc)
            return nullptr;
        return mapPrivate(QupAddress,QupSize,kIOMapAnywhere|kIOMapInhibitCache);
    }
    static bool guardedRead(IOMemoryMap *m,uint64_t offset,uint32_t &value) {
        if (!m || !m->getVirtualAddress() || m->getLength()<4 ||
            offset>m->getLength()-4 || (offset&3u)) return false;
        auto *p=reinterpret_cast<const volatile uint32_t *>(m->getVirtualAddress()+offset);
        uint64_t esr=0;
        return yoga_safe_mmio_rd32(p,&value,&esr);
    }
    bool cpuRead(uint64_t address, uint32_t &value) const {
        if(!stillOwns()) return false;
        if(address>=ClockPage && address-ClockPage<ClockSize) {
            const uint32_t offset=uint32_t(address-GccBase);
            if(offset==GccBranch || offset==GccRcgr || offset==GccDfs || offset==GccRcgr+4 ||
               (offset>=GccRcgr+0x1c && offset<=GccRcgr+0x38 && (offset&3u)==0))
                return guardedRead(gcc,address-ClockPage,value);
            return false;
        }
        if(address==QupAddress+GeniSelect || address==QupAddress+GeniDivider ||
           address==QupAddress+GeniScl)
            return guardedRead(geni,address-QupAddress,value);
        if(address==AttentionAddress || address==AttentionAddress+4)
            return guardedRead(keyboardGpio,address-AttentionAddress,value);
        return false;
    }
    /* Caller is the existing controller owner's serialized work loop, never
     * a second IOService. No production profile advertises or calls this
     * yet. Partial/malformed metadata and a missing flag do not even map. */
    static bool pointerBinding(IOService *nub) {
        static constexpr uint32_t identity[]={YOGA_BOARD_PTR_ADDRESS,YOGA_BOARD_PTR_HID_DESC,TpadPin};
        static constexpr uint64_t window[]={PointerAttentionAddress,AttentionSize};
        return match(nub) &&
            property(nub,"yoga-legacy-pointer-hid",identity,sizeof(identity)) &&
            property(nub,"yoga-legacy-pointer-gpio-ro",window,sizeof(window));
    }
    bool mapLegacyPointerAttention() {
        unsigned opt=0;
        if(pointerGpio || !stillOwns() || !geni || !gcc || !keyboardGpio ||
           !PE_parse_boot_argn("ytp",&opt,sizeof(opt)) || opt!=1 ||
           !pointerBinding(provider)) return false;
        pointerGpio=mapPrivate(PointerAttentionAddress,AttentionSize,
                              kIOMapAnywhere|kIOMapInhibitCache|kIOMapReadOnly);
        if(!pointerGpio) return false;
        if(pointerAttentionLevel()>=0) return true;
        pointerGpio->release();pointerGpio=nullptr;
        return false;
    }
    int pointerAttentionLevel() const {
        auto read=[this](uint64_t address,uint32_t &value) {
            return stillOwns() && pointerGpio && pointerBinding(provider) &&
                (address==PointerAttentionAddress || address==PointerAttentionAddress+4) &&
                guardedRead(pointerGpio,address-PointerAttentionAddress,value);
        };
        return keylease::attention(read,TpadPin);
    }
    int attentionLevel() const {
        auto read=[this](uint64_t a,uint32_t &v){return cpuRead(a,v);};
        return keylease::attention(read,KbdPin);
    }
    // Use one full sample on each side of the keyboard length store.
    // Every register still needs its own live provider and IRQ proof.
    // A sample is local to one synchronous commit, never a bus lease.
    bool sampleKeyboardClock(ClockSnapshot &s,bool before) const {
        auto read=[this](uint64_t a,uint32_t &v){return cpuRead(a,v);};
        uint32_t dfs=0;
        if(before && !read(GccBase+GccDfs,dfs)) return false;
        if(!sample(read,s)) return false;
        if(!before && !read(GccBase+GccDfs,dfs)) return false;
        const uint32_t level=(dfs>>1)&15;
        return (dfs&1u) && level<8 && s.dfs==dfs && qualify(s,level)==Timing::Good;
    }
    Timing liveTiming() const {
        auto read=[this](uint64_t a,uint32_t &v){return cpuRead(a,v);};
        uint32_t state=0;
        /* Linux programs the selected SE clock performance index into
         * SE_GENI_CLK_SEL. The first lab version qualifies that same active
         * DFS level and stable physical 19.2 MHz XO path only. If DFS is
         * disabled, no mapping from an arbitrary selector is asserted. */
        if(!read(GccBase+GccDfs,state)) return Timing::Unreadable;
        const uint32_t level=(state>>1)&15;
        const Timing why=keylease::timing(read,(state&1u) && level<8,level);
        uint32_t after=0;
        if(why==Timing::Good &&
           (!read(GccBase+GccDfs,after) || state!=after)) return Timing::Changing;
        return why;
    }

    void clearMaps() {
        if(pointerGpio) { pointerGpio->release(); pointerGpio=nullptr; }
        if(gcc) { gcc->release(); gcc=nullptr; }
        if(keyboardGpio) { keyboardGpio->release(); keyboardGpio=nullptr; }
        if(geni) { geni->release(); geni=nullptr; }
    }
    void detachMapsButQuarantine() {
        clearMaps();
        quarantined=true; // keep both the open and native IRQ claim until reboot
    }
    void releaseReadOnly() {
        if(quarantined) return;
        clearMaps();
        if(reserved) { irq.releaseMasked(irq.domain,client,ControllerIntid); reserved=false; }
        if(opened) { provider->close(client); opened=false; }
        if(client) { client->release(); client=nullptr; }
        if(provider) { provider->release(); provider=nullptr; }
        irq={};
    }

    Acquire acquireReadOnly(IOService *nub,IOService *owningDriver,const IrqDomain &d) {
        // Lifecycle is owned by a single serialized IOKit gate.
        unsigned opt=0;
        if(!PE_parse_boot_argn("ykb",&opt,sizeof(opt)) || opt!=1)
            return Acquire::Disabled;
        if(provider) return Acquire::OpenBusy;
        if(!owningDriver || owningDriver->getProvider()!=nub || !match(nub))
            return Acquire::WrongNub;
        if(!d.domain || !d.reserveMasked || !d.stillMaskedOwner || !d.releaseMasked)
            return Acquire::IrqUnavailable;
        if(!nub->open(owningDriver,0,nullptr)) return Acquire::OpenBusy; // never seize
        provider=nub;provider->retain();client=owningDriver;client->retain();
        irq=d;opened=true;
        if(!irq.reserveMasked(irq.domain,client,ControllerIntid)) {
            releaseReadOnly();return Acquire::IrqUnavailable;
        }
        reserved=true;
        constexpr IOOptionBits options=kIOMapAnywhere|kIOMapInhibitCache|kIOMapReadOnly;
        // The platform's singleton arm-io ranges is not extended. The
        // board-reserved nub has no ordinary reg or mapped resources;
        // these fixed apertures are privately mapped only while opened
        // and with the native IRQ reservation held, never from DT offsets.
        if(!stillOwns() || !match(provider)) {
            releaseReadOnly();return Acquire::IrqUnavailable;
        }
        geni=mapPrivate(QupAddress,QupSize,options);
        keyboardGpio=mapPrivate(AttentionAddress,AttentionSize,options);
        // This shared GCC page is read-only status, not a GCC power/clock lease.
        gcc=mapPrivate(ClockPage,ClockSize,options);
        if(!geni || !keyboardGpio || !gcc) {
            releaseReadOnly();return Acquire::MapUnavailable;
        }
        if(liveTiming()!=Timing::Good || attentionLevel()<0) {
            releaseReadOnly();return Acquire::ClockUnverified;
        }
        return Acquire::ReadyReadOnly;
    }
};
} // namespace yoga::keylease
