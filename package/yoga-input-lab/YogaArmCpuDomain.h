// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in the pinned UniXNU ArmCpu.cpp. A permanent GIC route hosts
// one revocable multi-pin dispatcher. The QUP SPI stays masked separately.
#pragma once
namespace YogaTlmmGic {
constexpr uint32_t parent=32+208;
constexpr uint32_t enable=0x100+(parent/32)*4, disable=enable+0x80;
constexpr uint32_t bit=1u<<(parent%32), priority=0x400+parent, router=0x6000+8*parent;
enum : uint32_t { Closed, Open, InCallback };
struct Route {
    IOService *client;
    bool (*dispatch)(void *);
    void *argument;
    uint32_t slotMask, state, storm, orphaned;
    bool started, unusable;
};
static Route line;

static bool topology(IOService *owner)
{
    if (!yogaKbdIrqNub(owner)) return false;
    const auto *t=OSDynamicCast(OSData,owner->getProvider()->getProperty("yoga-keyboard-irq-domain"));
    static constexpr uint32_t route[]={3,67,8,208};
    return t && t->getLength()==sizeof(route) && !memcmp(t->getBytesNoCopy(),route,sizeof(route));
}
static bool reserved(uint32_t id) {
    return id==parent && __atomic_load_n(&line.slotMask,__ATOMIC_ACQUIRE);
}
static bool valid()
{
    constexpr uint32_t word=(parent/32)*4;
    return gDist && armcpu_gic_ready && ((read32(gDist,4)&31u)+1u)*32u>parent &&
           (read32(gDist,0)&0x12u)==0x12u &&
           (read32(gDist,0x80+word)&bit) && !(read32(gDist,0xd00+word)&bit) &&
           !(read32(gDist,0xc00+4*(parent/16))&(2u<<((parent%16)*2))) &&
           __atomic_load_n(&gSpiRoutes[parent],__ATOMIC_ACQUIRE)==line.slotMask;
}
static bool directed() {
    return valid() && read64(gDist,router)==gBootAffinity && read8(gDist,priority)==0xa0;
}
static bool prepareParent()
{
    // ArmCpu 7620b651 initDistributor masks every SPI. It does not seed
    // SPI priorities or IROUTERs. Match attach's routing policy under the
    // registration lock, even if firmware re-enabled an unclaimed summary.
    // Never reprogram an active interrupt, clear pending or change groups.
    constexpr uint32_t active=0x300+(parent/32)*4;
    if (!valid() || (read32(gDist,active)&bit)) return false;
    const bool enabled=(read32(gDist,enable)&bit)!=0;
    if (enabled) {
        write32(gDist,disable,bit);
        __asm__ volatile ("dsb sy" ::: "memory");
        if (!yogaKeyboardRwp() || (read32(gDist,enable)&bit)) return false;
        if (read32(gDist,active)&bit) {
            write32(gDist,enable,bit);
            __asm__ volatile ("dsb sy" ::: "memory");
            return false;
        }
    }
    const auto oldRoute=read64(gDist,router);
    const auto oldPriority=read8(gDist,priority);
    if (oldPriority!=0xa0) write8(gDist,priority,0xa0);
    if (oldRoute!=gBootAffinity) write64(gDist,router,gBootAffinity);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (directed()) return true;
    if (valid() && !(read32(gDist,enable)&bit)) {
        write64(gDist,router,oldRoute);
        write8(gDist,priority,oldPriority);
        __asm__ volatile ("dsb sy" ::: "memory");
        if (enabled && read64(gDist,router)==oldRoute && read8(gDist,priority)==oldPriority) {
            write32(gDist,enable,bit);
            __asm__ volatile ("dsb sy" ::: "memory");
        }
    }
    return false;
}
static bool attached(IOService *owner)
{
    return line.client==owner && gYogaKbdMaskedOwner==owner && directed() &&
        !__atomic_load_n(&line.storm,__ATOMIC_ACQUIRE) && yogaKbdGicReadOnly(false) &&
        (!line.started || (read32(gDist,enable)&bit));
}
static void tripStorm() {
    if (directed()) {
        write32(gDist,disable,bit);
        __asm__ volatile ("dsb sy" ::: "memory");
    }
    __atomic_store_n(&line.storm,1u,__ATOMIC_RELEASE);
}
static void interrupt(void *)
{
    // No IORegistry, IOLock, or QUP access. The CAS pins the whole
    // dispatcher and all slot maps until the wakeup has returned.
    uint32_t expected=Open;
    if (!__atomic_compare_exchange_n(&line.state,&expected,InCallback,false,
                                     __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {
        // Bound late interrupts if the distributor ignored a disable.
        if (expected==Closed && __atomic_add_fetch(&line.orphaned,1u,__ATOMIC_RELAXED)>=256)
            tripStorm();
        return;
    }
    __atomic_store_n(&line.orphaned,0u,__ATOMIC_RELAXED);
    if (line.dispatch(line.argument)) tripStorm();
    __atomic_store_n(&line.state,uint32_t(Open),__ATOMIC_RELEASE);
}
static bool install(IOService *owner,bool (*dispatch)(void *),void *arg)
{
    if (line.client || line.unusable || gYogaKbdMaskedOwner!=owner ||
        !yogaKbdGicReadOnly(false) ||
        __atomic_load_n(&line.storm,__ATOMIC_ACQUIRE)) return false;
    const auto used=__atomic_load_n(&gSpiUsed,__ATOMIC_ACQUIRE);
    if ((!line.slotMask && used>=ARMCPU_SPI_SLOTS) || !prepareParent()) return false;
    if (!line.slotMask) {
        gSpi[used]={parent,interrupt,nullptr,0};
        __atomic_store_n(&line.slotMask,1u<<used,__ATOMIC_RELEASE);
        __atomic_store_n(&gSpiUsed,used+1,__ATOMIC_RELEASE);
        __atomic_store_n(&gSpiRoutes[parent],line.slotMask,__ATOMIC_RELEASE);
    }
    line.client=owner;
    line.dispatch=dispatch;
    line.argument=arg;
    return true;
}
static bool start(IOService *owner)
{
    if (!attached(owner) || line.started) return false;
    line.started=true;
    __atomic_store_n(&line.state,uint32_t(Open),__ATOMIC_RELEASE);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (!(read32(gDist,enable)&bit)) {
        write32(gDist,enable,bit);
        __asm__ volatile ("dsb sy" ::: "memory");
    }
    return attached(owner);
}
static void quiesce()
{
    for (;;) {
        uint32_t expected=Open;
        if (__atomic_compare_exchange_n(&line.state,&expected,uint32_t(Closed),false,
                                        __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE) || expected==Closed) break;
        IODelay(1);
    }
    // The private entry stays reserved. Stop delivery before the client
    // restores a firmware configuration that may have INTR_ENABLE set.
    if (line.started) {
        if (!directed()) line.unusable=true;
        else if (read32(gDist,enable)&bit) {
            write32(gDist,disable,bit);
            __asm__ volatile ("dsb sy" ::: "memory");
            if (!yogaKeyboardRwp() || (read32(gDist,enable)&bit)) line.unusable=true;
        }
        line.started=false;
    }
}
template<class F> static bool locked(F action)
{
    auto *lock=spiRegistrationLock();
    if (!lock) return false;
    IOLockLock(lock);
    const bool ok=action();
    IOLockUnlock(lock);
    return ok;
}
} // namespace YogaTlmmGic

extern "C" bool armcpu_yoga_gpio67_claim(IOService *owner,bool (*dispatch)(void *),void *arg)
{
    return owner && dispatch && arg && YogaTlmmGic::topology(owner) &&
        YogaTlmmGic::locked([&](){return YogaTlmmGic::install(owner,dispatch,arg);});
}
extern "C" bool armcpu_yoga_gpio67_owned(IOService *owner)
{
    return owner && YogaTlmmGic::topology(owner) &&
        YogaTlmmGic::locked([&](){return YogaTlmmGic::attached(owner);});
}
extern "C" bool armcpu_yoga_gpio67_rearm(IOService *owner)
{
    return owner && YogaTlmmGic::topology(owner) &&
        YogaTlmmGic::locked([&](){return YogaTlmmGic::start(owner);});
}
extern "C" bool armcpu_yoga_gpio67_quiesce(IOService *owner)
{
    return owner && YogaTlmmGic::locked([&](){
        if (YogaTlmmGic::line.client!=owner) return false;
        YogaTlmmGic::quiesce();
        return true;
    });
}
extern "C" bool armcpu_yoga_gpio67_release(IOService *owner,bool clean)
{
    return owner && YogaTlmmGic::locked([&](){
        auto &route=YogaTlmmGic::line;
        if (route.client!=owner) return false;
        YogaTlmmGic::quiesce();
        route.client=nullptr;
        route.dispatch=nullptr;
        route.argument=nullptr;
        if (!clean) route.unusable=true;
        return !route.unusable;
    });
}
