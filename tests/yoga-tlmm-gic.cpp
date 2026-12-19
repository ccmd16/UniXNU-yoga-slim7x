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
        static constexpr uint32_t spec[]={0,373,4}, topology[]={2,67,8,208,88,563}, version=2;
        static constexpr uint32_t irqOwner[]={88,2,24};
        static constexpr uint64_t windows[]={0xb80000,0x4000,0xf143000,4096}, pdc[]={0xb220000,8192};
        if(missing && !strcmp(name,missing)) return nullptr;
#define PROP(key,field) if(!strcmp(name,key)) {static OSData value{field,sizeof(field)};return &value;}
        PROP("compatible",compat)
        PROP("interrupts",spec)
        PROP("yoga-kbd-mmio",windows)
        PROP("yoga-keyboard-pdc-ap",pdc)
        PROP("yoga-keyboard-pdc-owner",irqOwner)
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
    assert(b==1 && (o==0x148||o==0x1c8) && v==(1u<<19));
    ++writes;
    if(o==discard) return;
    auto &e=words[0x148/4];
    if(o==0x1c8) e&=~v;
    else {
        e|=v;
        if(fireWhileEnabling) assert(spiDispatch(595));
    }
}
static void write8(uintptr_t b,unsigned o,uint8_t v) {
    assert(b==1 && o==0x653);
    ++writes;
    if(o!=discard) words[o/4]=(words[o/4]&~0xff000000u)|(uint32_t(v)<<24);
}
static void write64(uintptr_t b,unsigned o,uint64_t v) {
    assert(b==1 && o==0x7298);
    ++writes;
    if(o!=discard) {words[o/4]=uint32_t(v);words[o/4+1]=uint32_t(v>>32);}
}

#include "routes.inc"

static IOPlatformDevice nub;
static IOService owner,other;
static unsigned delivered;
static std::atomic<bool> entered{},proceed{},done{};
static void notify(void *ctx) {
    assert(ctx==&owner && !(read32(1,YogaKbdPdcGic::enable)&YogaKbdPdcGic::bit));
    ++delivered;
}
static void lostMask(void *ctx) {
    assert(ctx==&owner);
    ++delivered;
}
static void hold(void *ctx) {
    notify(ctx);
    entered=true;
    while(!proceed) std::this_thread::yield();
}
static void init() {
    using namespace YogaKbdPdcGic;
    memset(words,0,sizeof(words));
    memset(gSpiRoutes,0,sizeof(gSpiRoutes));
    gSpiUsed=0;
    line={};
    words[0]=0x12;words[1]=31;
    for(auto id:{240u,405u,595u}) words[0x80/4+id/32]|=1u<<(id%32);
    words[priority/4]=0x80000000;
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
    using namespace YogaKbdPdcGic;
    init();
    static_assert(parent==595);     // PDC88, never SPI208 or QUP405.
    for(auto id:{parent}) {
        for(unsigned offset:{0x80u,0x100u,0x200u,0x300u,0xd00u,0xc00u}) {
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
    for (auto key:{"yoga-keyboard-pdc-ap","yoga-keyboard-pdc-owner","yoga-keyboard-irq-domain","interrupts"}) {
        nub.missing=key;
        assert(!claim() && !writes);
    }
    nub.missing=nullptr;
    words[1]=15;
    assert(!claim() && !writes);
    words[1]=31;
    // Another client on the TLMM summary cannot receive or block a PDC key.
    words[0x11c/4]=1u<<16;
    gSpiRoutes[240]=1u<<6;
    gSpiUsed=ARMCPU_SPI_SLOTS;
    assert(!claim() && !writes);
    gSpiUsed=0;
    assert(claim() && !claim() && armcpu_yoga_gpio67_owned(&owner));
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
        assert(armcpu_spi_attach(id,false,notify,&owner,nullptr,nullptr)==kIOReturnExclusiveAccess);
        assert(armcpu_spi_share(id,notify,&owner)==kIOReturnExclusiveAccess);
    }
    assert(armcpu_spi_mask(parent,false)==kIOReturnExclusiveAccess);
    assert(spiDispatch(parent) && !delivered);
    armcpu_yoga_kbd_irq_release(armcpu_yoga_kbd_irq_domain(),&owner,405);
    assert(owner.refs==1);
    for(unsigned n=0;n<8192;++n){
        assert(armcpu_yoga_gpio67_rearm(&owner));
        assert(!armcpu_yoga_gpio67_rearm(&owner));
        assert(spiDispatch(parent) && spiDispatch(parent) && delivered==n+1);
    }
    assert(armcpu_spi_count(parent)==16385);
    fireWhileEnabling=true;
    assert(armcpu_yoga_gpio67_rearm(&owner) && delivered==8193);
    fireWhileEnabling=false;
    armcpu_yoga_gpio67_release(&other,true);
    assert(armcpu_yoga_gpio67_owned(&owner));
    armcpu_yoga_gpio67_release(&owner,true);
    assert(!armcpu_yoga_gpio67_owned(&owner) && read64(1,router)==0x203 && read8(1,priority)==0x80);
    assert(spiDispatch(parent) && delivered==8193);
    for(unsigned n=0;n<96;++n){
        assert(claim() && gSpiUsed==1 && armcpu_yoga_gpio67_rearm(&owner));
        assert(!armcpu_yoga_gpio67_quiesce(&other));
        assert(armcpu_yoga_gpio67_quiesce(&owner) && armcpu_yoga_gpio67_owned(&owner));
        assert(!armcpu_yoga_gpio67_rearm(&owner) && armcpu_yoga_gpio67_quiesce(&owner));
        assert(!armcpu_yoga_gpio67_release(&other,true));
        assert(armcpu_yoga_gpio67_release(&owner,true));
        assert(!(words[enable/4]&bit));
    }
    discard=enable;
    assert(claim() && !armcpu_yoga_gpio67_rearm(&owner));
    armcpu_yoga_gpio67_release(&owner,true);
    finish();
    init();
    assert(armcpu_yoga_gpio67_claim(&owner,lostMask,&owner) && armcpu_yoga_gpio67_rearm(&owner));
    discard=disable;
    assert(spiDispatch(parent) && delivered==1 && !armcpu_yoga_gpio67_owned(&owner));
    assert(line.maskFault && spiDispatch(parent) && delivered==1);
    discard=0;
    assert(!armcpu_yoga_gpio67_rearm(&owner));
    assert(!armcpu_yoga_gpio67_quiesce(&owner));
    armcpu_yoga_gpio67_release(&owner,false);
    finish();
    for(bool maskFails:{true,false}) {
        init();
        assert(claim() && armcpu_yoga_gpio67_rearm(&owner));
        if(maskFails) discard=disable;
        assert(armcpu_yoga_gpio67_quiesce(&owner)==!maskFails);
        armcpu_yoga_gpio67_release(&owner,false);
        assert(!line.client && line.unusable && !claim() && spiDispatch(parent) && !delivered);
        assert(armcpu_spi_attach(parent,false,notify,&owner,nullptr,nullptr)==kIOReturnExclusiveAccess);
        finish();
    }
    for(unsigned off:{router,priority}) {
        init();
        discard=off;
        assert(!claim() && !delivered && !claim() && !(words[enable/4]&bit));
        finish();
    }
    init();
    assert(claim());
    words[router/4]=0x68;
    const unsigned beforeLoss=writes;
    assert(!armcpu_yoga_gpio67_owned(&owner) && !armcpu_yoga_gpio67_rearm(&owner));
    armcpu_yoga_gpio67_release(&owner,true);
    assert(line.unusable && !claim() && words[router/4]==0x68 && beforeLoss==writes);
    finish();
    init();
    assert(armcpu_yoga_gpio67_claim(&owner,lostMask,&owner) && armcpu_yoga_gpio67_rearm(&owner));
    words[0x80/4+parent/32]&=~bit;
    const auto beforeGroupLoss=writes;
    assert(spiDispatch(parent) && delivered==1 && line.maskFault);
    assert(!armcpu_yoga_gpio67_quiesce(&owner));
    assert(!armcpu_yoga_gpio67_release(&owner,false) && writes==beforeGroupLoss);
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
    puts("PASS pinned ArmCpu GPIO67: topology, conflicts, 8192 edges, early IRQ, 96 reopens, write loss, concurrent detach");
}
