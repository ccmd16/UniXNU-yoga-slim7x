// SPDX-License-Identifier: MIT
#pragma once
#include "YogaQup0ResourceClaim.h"
#include "X1ETlmmIrqCore.h"
#ifndef YOGA_IRQ_HOST_TEST
#include <mach/vm_param.h>
#include <kern/task.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#endif

extern "C" {
void *armcpu_yoga_kbd_irq_domain();
bool armcpu_yoga_kbd_irq_owned(void *,IOService *,uint32_t);
bool armcpu_yoga_gpio67_claim(IOService *,bool (*)(void *),void *);
bool armcpu_yoga_gpio67_owned(IOService *);
bool armcpu_yoga_gpio67_rearm(IOService *);
bool armcpu_yoga_gpio67_quiesce(IOService *);
bool armcpu_yoga_gpio67_release(IOService *,bool);
bool yoga_safe_mmio_wr32(volatile uint32_t *,uint32_t,uint64_t *);
}

namespace yoga::keylease {
struct TlmmAccess {
    static bool read(uintptr_t address,uint32_t &value) {
        uint64_t esr=0;
        return yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(address),&value,&esr) && !esr;
    }
    static bool write(uintptr_t address,uint32_t value) {
        uint64_t esr=0;
        bool ok=yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(address),value,&esr);
#if defined(__aarch64__)
        __asm__ volatile("dsb sy" ::: "memory");
#endif
        return ok && !esr;
    }
};
struct Gpio67Domain {
    static constexpr char property[]="yoga-keyboard-irq-domain";
    static constexpr uint32_t topology[]={3,KbdPin,8,208};
    using Core=x1e::TlmmIrqCore<TlmmAccess>;
    static_assert(KbdPin==67 && Core::validPin(KbdPin) && ResourceClaim::AttentionAddress==0x0f143000 &&
                  ResourceClaim::AttentionSize==4096 && ResourceClaim::ControllerIntid==405);
    static_assert(TpadPin==3 && Core::validPin(TpadPin) && Core::Capacity>=2);
    // Only slot zero is bound. The touchpad keeps its existing RO GPIO3
    // map and QUP0 schedule until a separate grant explicitly opts it in.
    Core core;
    ResourceClaim *claim=nullptr;
    IOService *owner=nullptr;
    IOMemoryMap *page=nullptr;
    bool reserved=false;
    IOInterruptEventSource *event=nullptr;
    uint64_t dispatchUs=0; // ISR-private, non-reentrant parent
    uint64_t pendingUs=0;

    static bool dispatch(void *context) {
        auto &domain=*static_cast<Gpio67Domain *>(context);
        uint64_t ns=0;
        absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
        domain.dispatchUs=ns/1000u;
        return domain.core.dispatch(domain.dispatchUs);
    }
    static void notify(void *context) {
        auto &domain=*static_cast<Gpio67Domain *>(context);
        // Only an acknowledged child can contribute a latency sample.
        // Coalesced notifications retain the oldest outstanding wake.
        uint64_t empty=0;
        if(!domain.core.faulted())
            __atomic_compare_exchange_n(&domain.pendingUs,&empty,domain.dispatchUs,false,
                                        __ATOMIC_RELEASE,__ATOMIC_RELAXED);
        domain.event->interruptOccurred(nullptr,nullptr,0);
    }
    uint64_t takeWake() {
        return __atomic_exchange_n(&pendingUs,uint64_t(0),__ATOMIC_ACQUIRE);
    }
    static bool view(IOMemoryMap *m) {
        if(!m || m->getLength()!=4096 || !m->getVirtualAddress() ||
           (m->getVirtualAddress()&4095u) || m->getVirtualAddress()>UINTPTR_MAX-4096)
            return false;
        const auto options=m->getMapOptions();
        IOByteCount span=0;
        return m->getAddressTask()==kernel_task &&
               (options&kIOMapCacheMask)==kIOMapInhibitCache && !(options&kIOMapReadOnly) &&
               m->getPhysicalSegment(0,&span,kIOMemoryMapperNone)==ResourceClaim::AttentionAddress && span>=4096;
    }
    static bool binding(const ResourceClaim &r) {
        return PAGE_SIZE==4096 && !r.quarantined && r.providerHeld() && r.irq.domain &&
            r.irq.domain==armcpu_yoga_kbd_irq_domain() &&
            r.irq.stillMaskedOwner==armcpu_yoga_kbd_irq_owned &&
            r.client->getProvider()==r.provider && r.keyboardGpio && ResourceClaim::match(r.provider) &&
            !r.provider->getProperty("yoga-keyboard-irq-service") &&
            ResourceClaim::property(r.provider,property,topology,sizeof(topology));
    }
    bool authorized() const {
        return reserved && claim && owner==claim->client && binding(*claim) &&
               armcpu_yoga_gpio67_owned(owner) && !core.faulted() && !core.tripped();
    }
    bool open(ResourceClaim &r,IOInterruptEventSource *source) {
        if(reserved || !source || !binding(r) || !r.stillOwns()) return false;
        owner=r.client;
        claim=&r;
        if(!armcpu_yoga_gpio67_claim(owner,dispatch,this)) return false;
        reserved=true;
        page=ResourceClaim::mapPrivate(ResourceClaim::AttentionAddress,ResourceClaim::AttentionSize,
                                       kIOMapAnywhere|kIOMapInhibitCache);
        if(!view(page) || !authorized()) return false;
        event=source;
        if(core.registerSlot(KbdPin,page->getVirtualAddress(),notify,this)!=0) return false;
        // Start the shared GIC exactly once, after the child was masked.
        return authorized() && armcpu_yoga_gpio67_rearm(owner);
    }
    bool close() {
        if(!reserved) return true;
        if(!armcpu_yoga_gpio67_quiesce(owner)) return false;
        const bool restored=core.restore();
        if(page) {page->release();page=nullptr;}
        reserved=false;
        return armcpu_yoga_gpio67_release(owner,restored) && restored;
    }
};
} // namespace yoga::keylease
