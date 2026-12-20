// SPDX-License-Identifier: BSD-2-Clause-Patent
// tests/yoga-tlmm-pinned.py supplies the SPI dispatcher and actual owner.
#include <cassert>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <thread>

struct OSData {
    const void *bytes;
    unsigned size;
    unsigned getLength() const {return size;}
    const void *getBytesNoCopy() const {return bytes;}
};
struct IOService {
    IOService *provider{},*client{};
    unsigned refs=0;
    bool inactive=false;
    const char *missing=nullptr;
    bool isInactive() const {return inactive;}
    IOService *getProvider() {return provider;}
    bool isOpen(IOService *c) {return c==client;}
    unsigned getDeviceMemoryCount() const {return 0;}
    void retain(){++refs;}
    void release(){assert(refs);--refs;}
    OSData *getProperty(const char *name) {
        static constexpr char compat[]="lenovo,yoga-slim7x-qup0-se0";
        static constexpr uint32_t spec[]={0,373,4}, topology[]={3,67,8,208}, version=2;
        static constexpr uint64_t windows[]={0xb80000,0x4000,0xf143000,4096};
        if(missing && !strcmp(name,missing)) return nullptr;
#define PROP(key,field) if(!strcmp(name,key)) {static OSData value{field,sizeof(field)};return &value;}
        PROP("compatible",compat)
        PROP("interrupts",spec)
        PROP("yoga-kbd-mmio",windows)
        PROP("yoga-keyboard-irq-domain",topology)
#undef PROP
        if(!strcmp(name,"ownership-policy-version")) {
            static OSData data{&version,sizeof(version)};
            return &data;
        }
        return nullptr;
    }
};
using IOPlatformDevice=IOService;
#define OSDynamicCast(t,v) static_cast<t *>(v)
using IOLock=std::mutex;
static IOLock *IOLockAlloc(){return new std::mutex;}
static void IOLockFree(IOLock *v){delete v;}
static void IOLockLock(IOLock *v){v->lock();}
static void IOLockUnlock(IOLock *v){v->unlock();}
static void IODelay(unsigned){std::this_thread::yield();}
using IOReturn=int;
enum {kIOReturnSuccess=0,kIOReturnNotReady,kIOReturnBadArgument,kIOReturnExclusiveAccess,
      kIOReturnNoResources,kIOReturnTimeout,kIOReturnNotFound};
static bool armcpu_gic_ready=true;
static uintptr_t gDist=1;
static uint32_t words[16384]{};
static unsigned writes=0;
static unsigned discard=0,rwp=0;
static bool fireWhileEnabling=false;
static bool spiDispatch(uint32_t);
static uint32_t read32(uintptr_t base,unsigned o) {assert(base==1 && !(o%4));if(!o && rwp){--rwp;return words[0]|(1u<<31);}return words[o/4];}
static uint64_t read64(uintptr_t b,unsigned o) {return read32(b,o)|(uint64_t(read32(b,o+4))<<32);}
static uint8_t read8(uintptr_t b,unsigned o) {return read32(b,o&~3u)>>(8*(o&3));}
static bool waitClear(uintptr_t b,unsigned o,uint32_t mask){return !(read32(b,o)&mask);}
static void write32(uintptr_t b,unsigned o,uint32_t v) {
    assert(b==1 && (o==0x11c||o==0x19c) && v==(1u<<16));
    ++writes;
    if(o==discard) return;
    auto &e=words[0x11c/4];
    if(o==0x19c) e&=~v;
    else {
        e|=v;
        if(fireWhileEnabling) assert(spiDispatch(240));
    }
}
static void write8(uintptr_t b,unsigned o,uint8_t v) {
    assert(b==1 && o==0x4f0);
    ++writes;
    if(o!=discard) words[o/4]=(words[o/4]&~0xffu)|v;
}
static void write64(uintptr_t b,unsigned o,uint64_t v) {
    assert(b==1 && o==0x6780);
    ++writes;
    if(o!=discard) {words[o/4]=uint32_t(v);words[o/4+1]=uint32_t(v>>32);}
}

#include "routes.inc"
#include "X1ETlmmIrqCore.h"

// The board binds only GPIO67. Model a second client here to verify that
// the shared ISR never clears or disables an unrelated low-level source.
struct PinPages {
    static inline uint32_t config[2]={0xa481,0x260},status[2]={1,0};
    static uint32_t &reg(uintptr_t addr) {
        assert(addr==0x1008 || addr==0x100c || addr==0x2008 || addr==0x200c);
        return (addr&4 ? status : config)[(addr>>12)-1];
    }
    static bool read(uintptr_t addr,uint32_t &v) {v=reg(addr);return true;}
    static bool write(uintptr_t addr,uint32_t v) {reg(addr)=v;return true;}
};
static void checkPins() {
    x1e::TlmmIrqCore<PinPages> core;
    unsigned wakes[2]={};
    auto wake=[](void *p){++*static_cast<unsigned *>(p);};
    auto &cfg=PinPages::config;
    auto &pending=PinPages::status;
    assert(core.registerSlot(67,0x1000,wake,&wakes[0])==0);
    assert(cfg[0]==0xa470 && !pending[0]);
    assert(core.registerSlot(67,0x2000,wake,wakes)<0);
    assert(core.registerSlot(3,0x1000,wake,wakes)<0);
    assert(core.registerSlot(3,0x2000,wake,&wakes[1])==1);
    assert(core.armSlot(0) && core.armSlot(1));
    pending[0]=1;
    assert(!core.dispatch(10) && wakes[0]==1 && !wakes[1]);
    assert(cfg[0]==0xa470 && cfg[1]==0x271 && !pending[0]);
    pending[1]=1;
    assert(!core.dispatch(20) && wakes[0]==1 && wakes[1]==1);
    assert(core.armSlot(0) && core.armSlot(1));
    pending[0]=pending[1]=1;
    assert(!core.dispatch(30) && wakes[0]==2 && wakes[1]==2);
    assert(core.countIrq(0)==2 && core.countIrq(1)==2 && !core.countSpurious());
    assert(core.restore() && cfg[0]==0xa481 && cfg[1]==0x260);
    puts("PASS TLMM per-pin mask/ack, duplicate rejection, simultaneous delivery and enabled firmware restore");
}

static IOPlatformDevice nub;
static IOService owner,other;
static unsigned delivered;
static std::atomic<bool> entered{},proceed{},done{};
static bool notify(void *ctx) {
    assert(ctx==&owner && (read32(1,YogaTlmmGic::enable)&YogaTlmmGic::bit));
    ++delivered;
    return false;
}
static void otherSpi(void *) {assert(false);}
static bool trip(void *ctx) {
    notify(ctx);
    return true;
}
static bool hold(void *ctx) {
    notify(ctx);
    entered=true;
    while(!proceed) std::this_thread::yield();
    return false;
}
static void init() {
    using namespace YogaTlmmGic;
    memset(words,0,sizeof(words));
    memset(gSpiRoutes,0,sizeof(gSpiRoutes));
    gSpiUsed=0;
    line={};
    words[0]=0x12;words[1]=31;
    for(auto id:{240u,405u,595u}) words[0x80/4+id/32]|=1u<<(id%32);
    words[priority/4]=0x80;
    words[router/4]=0x203;
    gBootAffinity=0x100000034ull;
    nub.client=&owner;owner.provider=&nub;
    writes=discard=delivered=0;
    assert(!owner.refs);
    assert(armcpu_yoga_kbd_irq_reserve(armcpu_yoga_kbd_irq_domain(),&owner,405));
}
static void finish() {
    armcpu_yoga_kbd_irq_release(armcpu_yoga_kbd_irq_domain(),&owner,405);
    assert(!owner.refs && !gYogaKbdMaskedOwner);
}
static bool claim(){return armcpu_yoga_gpio67_claim(&owner,notify,&owner);}
int main(){
    using namespace YogaTlmmGic;
    checkPins();
    init();
    static_assert(parent==240 && priority==0x4f0 && router==0x6780);
    for(auto id:{parent}) {
        for(unsigned offset:{0x80u,0x300u,0xd00u,0xc00u}) {
            auto &v=words[offset/4+(offset==0xc00?id/16:id/32)];
            const unsigned delta=offset==0xc00 ? 2u<<((id%16)*2) : 1u<<(id%32);
            v^=delta;
            assert(!claim() && !writes);
            v^=delta;
        }
        gSpiRoutes[id]=1;
        assert(!claim() && !writes);
        gSpiRoutes[id]=0;
    }
    for (auto key:{"yoga-kbd-mmio","yoga-keyboard-irq-domain","interrupts"}) {
        nub.missing=key;
        assert(!claim() && !writes);
    }
    nub.missing=nullptr;
    words[1]=6;
    assert(!claim() && !writes);
    words[1]=31;
    // A pending summary must survive retargeting. PDC595 is unrelated.
    words[0x200/4+parent/32]|=bit;
    gSpiRoutes[595]=1u<<6;
    gSpiUsed=ARMCPU_SPI_SLOTS;
    assert(!claim() && !writes);
    gSpiUsed=0;
    assert(claim() && !claim() && armcpu_yoga_gpio67_owned(&owner));
    assert(read64(1,router)==gBootAffinity && read8(1,priority)==0xa0 && !(words[enable/4]&bit));
    assert(words[0x200/4+parent/32]&bit);
    rwp=16;
    assert(armcpu_yoga_kbd_irq_owned(armcpu_yoga_kbd_irq_domain(),&owner,405));
    assert(!rwp);
    rwp=20;
    assert(armcpu_yoga_gpio67_owned(&owner));
    rwp=1025;
    assert(!armcpu_yoga_gpio67_owned(&owner));
    rwp=0;
    assert(!armcpu_yoga_gpio67_rearm(&other));
    for(auto id:{parent,405u}) {
        assert(armcpu_spi_attach(id,false,otherSpi,&owner,nullptr,nullptr)==kIOReturnExclusiveAccess);
        assert(armcpu_spi_share(id,otherSpi,&owner)==kIOReturnExclusiveAccess);
    }
    assert(armcpu_spi_mask(parent,false)==kIOReturnExclusiveAccess);
    assert(spiDispatch(parent) && !delivered);
    armcpu_yoga_kbd_irq_release(armcpu_yoga_kbd_irq_domain(),&owner,405);
    assert(owner.refs==1);
    fireWhileEnabling=true;
    assert(armcpu_yoga_gpio67_rearm(&owner) && delivered==1);
    fireWhileEnabling=false;
    assert(!armcpu_yoga_gpio67_rearm(&owner));
    const auto initial=writes;
    for(unsigned n=0;n<8192;++n) assert(spiDispatch(parent) && delivered==n+2);
    assert(writes==initial && armcpu_spi_count(parent)==8194);
    assert(!armcpu_yoga_gpio67_release(&other,true) && armcpu_yoga_gpio67_owned(&owner));
    assert(armcpu_yoga_gpio67_release(&owner,true));
    assert(!armcpu_yoga_gpio67_owned(&owner) && !(words[enable/4]&bit));
    assert(spiDispatch(parent) && delivered==8193);
    for(unsigned n=0;n<96;++n){
        // Simulate resume resetting the boot affinity and priority.
        words[router/4]=0x203;
        words[priority/4]=0x80;
        if(n&1u) words[enable/4]|=bit;
        assert(claim() && gSpiUsed==1 && !(words[enable/4]&bit));
        assert(armcpu_yoga_gpio67_rearm(&owner) && armcpu_yoga_gpio67_owned(&owner));
        assert(!armcpu_yoga_gpio67_quiesce(&other));
        assert(armcpu_yoga_gpio67_quiesce(&owner) && armcpu_yoga_gpio67_owned(&owner));
        assert(!(words[enable/4]&bit) && spiDispatch(parent) && delivered==8193);
        assert(armcpu_yoga_gpio67_release(&owner,true));
    }
    discard=enable;
    assert(claim() && !armcpu_yoga_gpio67_rearm(&owner));
    assert(armcpu_yoga_gpio67_release(&owner,true));
    finish();
    for(bool enabled:{true,false}) for(unsigned off:{router,priority,disable}) {
        init();
        if(enabled) words[enable/4]|=bit;
        discard=off;
        if(!enabled && off==disable) {
            assert(claim() && armcpu_yoga_gpio67_rearm(&owner));
            assert(!armcpu_yoga_gpio67_release(&owner,true) && !claim());
            assert(!line.argument && spiDispatch(parent) && !delivered);
        } else {
            assert(!claim() && !delivered && !gSpiUsed && bool(words[enable/4]&bit)==enabled);
            assert(read64(1,router)==0x203 && read8(1,priority)==0x80);
        }
        finish();
    }
    init();
    words[enable/4]|=bit;
    assert(armcpu_yoga_gpio67_claim(&owner,trip,&owner) && armcpu_yoga_gpio67_rearm(&owner));
    assert(spiDispatch(parent) && delivered==1 && !(words[enable/4]&bit));
    assert(line.storm && !armcpu_yoga_gpio67_owned(&owner));
    assert(armcpu_yoga_gpio67_release(&owner,true) && !claim());
    finish();
    init();
    assert(claim() && armcpu_yoga_gpio67_rearm(&owner));
    words[router/4]=0x68;
    const unsigned beforeLoss=writes;
    assert(!armcpu_yoga_gpio67_owned(&owner) && !armcpu_yoga_gpio67_rearm(&owner));
    assert(!armcpu_yoga_gpio67_release(&owner,true));
    assert(line.unusable && !claim() && words[router/4]==0x68 && beforeLoss==writes);
    finish();

    init();
    assert(armcpu_yoga_gpio67_claim(&owner,hold,&owner));
    assert(armcpu_yoga_gpio67_rearm(&owner));
    std::thread irq([]{assert(spiDispatch(parent));});
    while(!entered) std::this_thread::yield();
    std::thread close([]{armcpu_yoga_gpio67_release(&owner,true);done=true;});
    for(unsigned n=0;n<256;++n) {assert(!done);std::this_thread::yield();}
    proceed=true;
    irq.join();close.join();
    assert(done && delivered==1 && spiDispatch(parent) && delivered==1 && !line.argument);
    finish();
    IOLockFree(gSpiRegistrationLock);
    puts("PASS pinned ArmCpu GPIO67: topology, conflicts, 8192 summary IRQs, early IRQ, 96 disabled/enabled firmware reopens, write loss, concurrent detach");
}
