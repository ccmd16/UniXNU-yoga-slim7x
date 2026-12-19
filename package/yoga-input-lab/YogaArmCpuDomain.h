// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included once in the pinned UniXNU ArmCpu.cpp. Like its SPI dispatcher,
// the route is permanent. Only the registered workloop target is revocable.
// Linux hamoa.dtsi: GPIO67 -> PDC88 -> SPI563. TLMM summary 208 is shared.
// Here only the QUP owner can enable it, one notification per drain.
#pragma once

namespace YogaKbdPdcGic {
constexpr uint32_t parent=32+563;
constexpr uint32_t enable=0x100+(parent/32)*4, disable=enable+0x80;
constexpr uint32_t bit=1u<<(parent%32), priority=0x400+parent, router=0x6000+8*parent;
enum : uint32_t { Masked, Armed, InCallback };
struct Route {
    IOService *client;
    void (*wake)(void *);
    void *argument;
    uint32_t slotMask, state, maskFault;
    uint64_t previousRoute;
    uint8_t previousPriority;
    bool unusable, quiescing, quiesced;
};
static Route line;

static bool topology(IOService *owner)
{
    if (!yogaKbdIrqNub(owner)) return false;
    const auto *w=OSDynamicCast(OSData,owner->getProvider()->getProperty("yoga-keyboard-pdc-ap"));
    const auto *p=OSDynamicCast(OSData,owner->getProvider()->getProperty("yoga-keyboard-pdc-owner"));
    const auto *t=OSDynamicCast(OSData,owner->getProvider()->getProperty("yoga-keyboard-irq-domain"));
    static constexpr uint64_t window[]={0x0b220000,0x2000};
    static constexpr uint32_t route[]={2,67,8,208,88,parent-32}, pin[]={88,2,24};
    return t && t->getLength()==sizeof(route) && !memcmp(t->getBytesNoCopy(),route,sizeof(route)) &&
           p && p->getLength()==sizeof(pin) && !memcmp(p->getBytesNoCopy(),pin,sizeof(pin)) &&
           w && w->getLength()==sizeof(window) && !memcmp(w->getBytesNoCopy(),window,sizeof(window));
}

// Shared by the permanent primary ISR and the locked control plane. Only
// inspect the dedicated SPI, never acknowledge a different pin or GIC group.
static bool directed();
static bool maskOwned()
{
    if (!directed()) return false;
    write32(gDist,disable,bit);
    __asm__ volatile ("dsb sy" ::: "memory");
    return yogaKeyboardRwp() && !(read32(gDist,enable)&bit);
}

// Called under spiRegistrationLock except by the permanent primary ISR.
// No IOKit, I2C, PDC or GPIO access in this handler. The acquisition CAS
// pins the callback context until the release store, including a concurrent
// detach between the distributor mask and interruptOccurred().
static void interrupt(void *)
{
    uint32_t expected=Armed;
    if (!__atomic_compare_exchange_n(&line.state,&expected,InCallback,false,
                                     __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) return;
    // One bounded readback. On a loss the worker may quiesce this SPI
    // if it is still ours, but must never rearm or release the child as
    // clean. Wake exactly once, including the error path.
    if (!maskOwned()) __atomic_store_n(&line.maskFault,1u,__ATOMIC_RELEASE);
    line.wake(line.argument);
    __atomic_store_n(&line.state,uint32_t(Masked),__ATOMIC_RELEASE);
}

// Refuse a routed PDC parent, firmware-owned group, edge trigger or
// orphaned pending input. An asserted level while arming is expected.
static bool valid(uint32_t id,bool idle)
{
    const uint32_t word=(id/32)*4, flag=1u<<(id%32);
    const auto routes=__atomic_load_n(&gSpiRoutes[id],__ATOMIC_ACQUIRE);
    if (routes!=line.slotMask ||
        !(read32(gDist,0x80+word)&flag) || (read32(gDist,0xd00+word)&flag) ||
        (read32(gDist,0xc00+4*(id/16))&(2u<<((id%16)*2)))) return false;
    if (!idle) return true;
    return !((read32(gDist,0x100+word)|read32(gDist,0x200+word)|read32(gDist,0x300+word))&flag);
}

static bool directed()
{
    return gDist && armcpu_gic_ready && line.slotMask && valid(parent,false) &&
           read64(gDist,router)==gBootAffinity && read8(gDist,priority)==0xa0;
}

static bool eligible(IOService *owner,bool idle)
{
    if (!owner || line.unusable || gYogaKbdMaskedOwner!=owner || !gDist || !armcpu_gic_ready ||
        !yogaKeyboardRwp() || (read32(gDist,0)&0x12u)!=0x12u ||
        ((read32(gDist,4)&31u)+1u)*32u<=parent || !yogaKbdGicReadOnly(false)) return false;
    return valid(parent,idle);
}

static bool attached(IOService *owner)
{
    if (line.client!=owner || !eligible(owner,false) || !directed()) return false;
    // A different core can enter the timer while the primary has acquired
    // the callback but hasn't reached ICENABLER. Do not retire a good
    // route on that intermediate state. No workloop lock in the ISR.
    for (unsigned i=0;i<1000;++i) {
        const auto state=__atomic_load_n(&line.state,__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&line.maskFault,__ATOMIC_ACQUIRE)) return false;
        if (state==Armed) return true;
        if (state==Masked) return yogaKeyboardRwp() && !(read32(gDist,enable)&bit);
        IODelay(1);
    }
    return false;
}

static bool install(IOService *owner,void (*wake)(void *),void *argument)
{
    if (line.client || !eligible(owner,true)) return false;
    const auto used=__atomic_load_n(&gSpiUsed,__ATOMIC_ACQUIRE);
    if (!line.slotMask && used>=ARMCPU_SPI_SLOTS) return false;

    // A quiescent, masked Group 1 level source only. Never change the
    // group, trigger type, pending bits, PDC state or QUP interrupt state.
    line.previousRoute=read64(gDist,router);
    line.previousPriority=read8(gDist,priority);
    if (!line.slotMask) {
        line.slotMask=1u<<used;
        gSpi[used]={parent,interrupt,nullptr,0};
        __atomic_store_n(&gSpiUsed,used+1,__ATOMIC_RELEASE);
        __atomic_store_n(&gSpiRoutes[parent],line.slotMask,__ATOMIC_RELEASE);
    }
    write8(gDist,priority,0xa0);
    write64(gDist,router,gBootAffinity);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (!eligible(owner,true) || read64(gDist,router)!=gBootAffinity || read8(gDist,priority)!=0xa0) {
        // Restore only if ownership is still known. Never retry uncertain
        // writes or allow another consumer onto a dirty permanent route.
        if (eligible(owner,true)) {
            write64(gDist,router,line.previousRoute);
            write8(gDist,priority,line.previousPriority);
            __asm__ volatile ("dsb sy" ::: "memory");
        }
        line.unusable=true;
        return false;
    }
    // A live GPIO claim also holds the QUP reference. The QUP release
    // callback refuses to give that reference up before detach.
    line.client=owner;
    line.wake=wake;
    line.argument=argument;
    return true;
}

static bool rearm(IOService *owner)
{
    if (line.quiescing || line.client!=owner) return false;
    // interruptOccurred may already have scheduled the workloop on a
    // second core while the primary is unwinding. It never takes this lock.
    for (unsigned i=0;i<1000 && __atomic_load_n(&line.state,__ATOMIC_ACQUIRE)==InCallback;++i)
        IODelay(1);
    if (__atomic_load_n(&line.state,__ATOMIC_ACQUIRE)!=Masked || !attached(owner) ||
        !yogaKeyboardRwp() || (read32(gDist,enable)&bit)) return false;
    __atomic_store_n(&line.state,uint32_t(Armed),__ATOMIC_RELEASE);
    __asm__ volatile ("dsb sy" ::: "memory");
    write32(gDist,enable,bit);
    __asm__ volatile ("dsb sy" ::: "memory");
    // A pending level may have run the ISR before the readback.
    if ((read32(gDist,enable)&bit) || __atomic_load_n(&line.state,__ATOMIC_ACQUIRE)!=Armed)
        return true;
    uint32_t expected=Armed;
    return !__atomic_compare_exchange_n(&line.state,&expected,uint32_t(Masked),false,
                                         __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}

static bool quiesce()
{
    if (line.quiescing) return line.quiesced;
    line.quiescing=true;
    // Only the worker, never primary IRQ context, calls here. Close the
    // admission gate before clearing pointers. A preempted callback must
    // finish: timing out and freeing its event source would be unsafe.
    for (;;) {
        uint32_t expected=Armed;
        if (__atomic_compare_exchange_n(&line.state,&expected,uint32_t(Masked),false,
                                        __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE) || expected==Masked) break;
        IODelay(1);
    }
    // If the owner or targeting changed, a disable would affect someone
    // else's interrupt. Account for a failed mask even on a later readback.
    line.quiesced=maskOwned() && attached(line.client);
    if (!line.quiesced) line.unusable=true;
    return line.quiesced;
}

static void detach(bool clean)
{
    // Quiesce first even if the caller could not restore the child. A
    // failed readback keeps the dedicated route unavailable.
    if (quiesce() && clean && attached(line.client) && valid(parent,true)) {
        write64(gDist,router,line.previousRoute);
        write8(gDist,priority,line.previousPriority);
        __asm__ volatile ("dsb sy" ::: "memory");
        line.unusable=read64(gDist,router)!=line.previousRoute ||
                      read8(gDist,priority)!=line.previousPriority;
    } else line.unusable=true;
    line.quiescing=false;
    line.quiesced=false;
    line.client=nullptr;
    line.wake=nullptr;
    line.argument=nullptr;
}

// attach and share are serialized with install. Outside this lock the
// public primary-context mask API inspects only the permanent route bit.
static bool reserved(uint32_t id)
{
    return id==parent && line.slotMask;
}
} // namespace YogaKbdPdcGic

extern "C" bool armcpu_yoga_gpio67_claim(IOService *owner,void (*wake)(void *),void *argument)
{
    if (!owner || !wake || !argument || !YogaKbdPdcGic::topology(owner)) return false;
    auto *lock=spiRegistrationLock();
    if (!lock) return false;
    IOLockLock(lock);
    const bool ok=YogaKbdPdcGic::install(owner,wake,argument);
    IOLockUnlock(lock);
    return ok;
}
extern "C" bool armcpu_yoga_gpio67_owned(IOService *owner)
{
    if (!owner || !YogaKbdPdcGic::topology(owner)) return false;
    auto *lock=spiRegistrationLock();
    if (!lock) return false;
    IOLockLock(lock);
    const bool ok=YogaKbdPdcGic::attached(owner);
    IOLockUnlock(lock);
    return ok;
}
extern "C" bool armcpu_yoga_gpio67_rearm(IOService *owner)
{
    if (!owner || !YogaKbdPdcGic::topology(owner)) return false;
    auto *lock=spiRegistrationLock();
    if (!lock) return false;
    IOLockLock(lock);
    const bool ok=YogaKbdPdcGic::rearm(owner);
    IOLockUnlock(lock);
    return ok;
}
extern "C" bool armcpu_yoga_gpio67_quiesce(IOService *owner)
{
    if (!owner) return false;
    auto *lock=spiRegistrationLock();
    if (!lock) return false;
    IOLockLock(lock);
    const bool ok=YogaKbdPdcGic::line.client==owner && YogaKbdPdcGic::quiesce();
    IOLockUnlock(lock);
    return ok;
}
extern "C" bool armcpu_yoga_gpio67_release(IOService *owner,bool clean)
{
    if (!owner) return false;
    auto *lock=spiRegistrationLock();
    if (!lock) return false;
    IOLockLock(lock);
    const bool ours=YogaKbdPdcGic::line.client==owner;
    if (ours) YogaKbdPdcGic::detach(clean);
    const bool ok=ours && !YogaKbdPdcGic::line.unusable;
    IOLockUnlock(lock);
    return ok;
}
