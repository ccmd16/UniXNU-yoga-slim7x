// SPDX-License-Identifier: MIT
#include "YogaHamoaMdss.h"

using namespace yoga::dpu;
using namespace yoga::dpu::hamoa;

// Exercise the full board entry points in a freestanding arm64e object
// without linking any kernel, IOService, or platform before installation.
struct View {
    virtual void *getAddressTask() = 0;
    virtual uint64_t getLength() = 0;
    virtual uint64_t getPhysicalSegment(uint64_t,uint64_t *,uint32_t) = 0;
    virtual uint32_t getMapOptions() = 0;
    virtual uintptr_t getVirtualAddress() = 0;
};
bool start(Provider &provider,const Binding &b,const Platform &owner,View **maps,
           void *task,MapOptions flags) {
    return provider.acquire(b,owner,maps[0],maps[1],maps[2],task,flags);
}
Flip issue(Provider &p,uint64_t epoch,uint32_t address,uint32_t pitch) {
    return p.submit(epoch,address,pitch);
}
Flip verify(Provider &p,uint64_t epoch,uint32_t address) { return p.latch(epoch,address); }
Flip restore(Provider &p,uint64_t epoch) { return p.restore(epoch); }
bool stop(Provider &p,uint64_t epoch) { return p.detach(epoch); }
Measurement startup(Provider &p) { return p.sampleForStart(); }

#ifdef PORT_TEST
#include <cassert>
#include <initializer_list>
#include <cstdio>
#include <cstring>
#include "X1EDpuTiming.h"
#include "X1EDpu10Bit.h"
namespace {
using namespace x1e_dpu;
constexpr unsigned left = 0x4000, right = 0x6000;
constexpr unsigned flush = (kDpuCtl0Off+kCtlFlushOff)/4;
constexpr unsigned frame = (kDpuIntf5Off+kIntfFrameCnt)/4;
constexpr unsigned first = (left+0x14)/4, second = (right+0x14)/4;
constexpr uint32_t gop = 0x30000000, slot = 0x10000000;
constexpr uint64_t epoch = 76;
constexpr MapOptions flags{0xf0,0x10,1,64};
unsigned task;
unsigned generation() { return 3; }

struct Array final : View {
    uint32_t *va;
    uint64_t pa,len,span;
    uint32_t options = flags.inhibitCache | flags.readOnly;
    void *addressTask = &task;
    Array(uint32_t *v,uint64_t p,uint64_t n): va(v),pa(p),len(n),span(n) {}
    void *getAddressTask() override { return addressTask; }
    uint64_t getLength() override { return len; }
    uint32_t getMapOptions() override { return options; }
    uint64_t getPhysicalSegment(uint64_t offset,uint64_t *bytes,uint32_t attributes) override {
        assert(!offset && attributes == flags.mapperNone);
        *bytes = span;
        return pa;
    }
    uintptr_t getVirtualAddress() override { return uintptr_t(va); }
};

struct Rig {
    alignas(4096) uint32_t mdp[0x8f000/4]{};
    alignas(4096) uint32_t edp[4096/4]{};
    Array m{mdp,0x0ae01000,0x8f000}, h{edp,kEdpPhysBase,0x200};
    Array l{edp+kEdpLinkOff/4,kEdpPhysBase+kEdpLinkOff,0xc00};
    View *maps[3]{&m,&h,&l};
    Binding b{42,epoch,Present,522540000,{gop,kBytes},
              {{slot,kBytes},{slot+0x2000000,kBytes},{slot+0x4000000,kBytes}}};
    Provider provider{};
    unsigned stores{},failStore{};
    unsigned published{},publicationFault{};
    bool afterStore{};
    unsigned checks{},denyAt{},pins{},unpins{},advanceAt{};
    uint64_t time = 1;
    bool live{},revoked{},deny{},fetchedStopped{},badRelease{},reenter{};

    Rig() {
        resetWhileStopped();
        assert(bindGop(2944,1840,11776,32,0));
        m.options &= ~flags.readOnly;
        mdp[(kDpuIntf5Off+kIntfTeEn)/4] = 1;
        mdp[(kDpuIntf5Off+0x26c)/4] = 1;
        mdp[(kDpuCtl0Off+0xf4)/4] = 32;
        mdp[(kDpuIntf5Off+kIntfHsyncCtl)/4] = kExpectedHsyncCtl;
        mdp[(kDpuIntf5Off+kIntfVsyncPwF0)/4] = kExpectedVpw;
        mdp[(kDpuIntf5Off+0xa8)/4] = 3;
        mdp[frame] = UINT32_MAX;
        edp[kEdpHwVerOff/4] = kExpectedEdpHwVer;
        edp[(kEdpLinkOff+kEdpLinkActiveHvOff)/4] = kExpectedDpActiveHv;
        mode(kTiming60);
        mdp[(kDpuCtl0Off+0xfc)/4] = 0x30000;
        for (unsigned pipe : {left,right}) {
            auto *p = mdp + pipe/4;
            p[0] = p[0xc/4] = (1840u << 16) | 1472;
            p[8/4] = pipe == left ? 0 : 1472;
            p[0x14/4] = gop;
            p[0x24/4] = kPitch;
            p[0x30/4] = x1e_10bit::kSrcFmtBgra8;
            p[0x34/4] = x1e_10bit::kUnpackBgra;
            p[0x38/4] = 0x80000000;
        }
    }
    void mode(const X1EDpuTiming5 &t) {
        mdp[(kDpuIntf5Off+kIntfVsyncPerF0)/4] = t.intfVsyncPer;
        mdp[(kDpuIntf5Off+kIntfDispVStartF0)/4] = t.intfDispVStart;
        mdp[(kDpuIntf5Off+kIntfDispVEndF0)/4] = t.intfDispVEnd;
        edp[(kEdpLinkOff+kEdpLinkTotalHvOff)/4] = t.dpTotalHv;
        edp[(kEdpLinkOff+kEdpLinkStartHvOff)/4] = t.dpStartHv;
    }
    static Rig &get(void *ctx) { return *static_cast<Rig *>(ctx); }
    Platform platform{this,[](void *ctx,const Binding &b,Use use,uint32_t iova) {
        auto &r = get(ctx);
        assert(!r.live && b.display == r.b.display && b.epoch == r.b.epoch);
        if (use == Use::Program || use == Use::Verify) {
            assert(canPresent(b.held) && iova);
            assert(iova == gop || iova == slot || iova == b.slot[1].iova || iova == b.slot[2].iova);
        }
        if (r.deny || r.revoked) return false;
        ++r.pins;
        return r.live = true;
    },[](void *ctx,uint64_t e) {
        auto &r = get(ctx);
        assert(!r.revoked && r.live && e == r.b.epoch);
        if (r.reenter) {
            r.reenter = false;
            dp3::observe(generation);
            assert(dp3::snapshot(generation()).status == unsigned(Status::Denied));
        }
        if (++r.checks == r.denyAt) r.revoked = true;
        if (r.checks == r.advanceAt) ++r.mdp[frame];
        return !r.revoked;
    },[](void *ctx,uint64_t e) {
        auto &r = get(ctx);
        assert(r.live && e == r.b.epoch);
        ++r.unpins;
        r.live = false;
        return !r.badRelease && !r.revoked;
    },[](void *ctx) { return get(ctx).time; },
    [](void *ctx,uint64_t) { return get(ctx).fetchedStopped; },nullptr,
    [](void *ctx,volatile uint32_t *word,uint32_t value) {
        auto &r=get(ctx);
        assert(r.live && !r.revoked);
        assert(word==r.mdp+first || word==r.mdp+second || (word==r.mdp+flush && value==3));
        const bool fail=++r.stores==r.failStore;
        if(!fail || r.afterStore) *word=value;
        return !fail;
    }};
    bool open() { return start(provider,b,platform,maps,&task,flags); }
    Flip submit() { checks = 0; return issue(provider,epoch,slot,kPitch); }
    Flip latch() { checks = 0; return verify(provider,epoch,slot); }
    void edge() {
        time += 16666666;
        mdp[flush] = 0;
        ++mdp[frame];
    }
    void quarantined() {
        assert(!stop(provider,epoch));
        assert(restore(provider,epoch) == Flip::Lost);
        fetchedStopped = true;
        assert(stop(provider,epoch));
    }
    ~Rig() { assert(!provider.epoch() && !live && pins == unpins); }
};

void observeOnly() {
    Rig r;
    r.b.held = TimingOnly;
    r.b.boot = {};
    for (auto &s:r.b.slot) s = {};
    assert(!r.open()); // MDP requested writable, timing grant must reject
    r.m.options |= flags.readOnly;
    assert(r.open());
    assert(startup(r.provider).status == Status::First);
    dp3::observe(generation);
    r.time += 1000000000;
    r.mdp[frame] += 60;
    assert(startup(r.provider).milliHz == 60000);
    dp3::observe(generation);
    auto snap = dp3::snapshot(generation());
    assert(snap.milliHz == 60000 && snap.frames == 60);
    assert(r.submit() == Flip::Refused && restore(r.provider,epoch) == Flip::Refused);
    assert(!r.mdp[flush] && r.mdp[first] == gop && r.mdp[second] == gop);
    assert(stop(r.provider,epoch) && !r.open());
}

void malformed() {
    Rig r;
    auto initial = r.b;
    for (unsigned bit = 1; bit <= LinearBgra; bit <<= 1) {
        r.b.held = Present ^ bit;
        assert(!r.open());
    }
    r.b.held=BootPresent;
    assert(!r.open()); // no guarded reader
    r.b.held=BootPresent & ~MeasuredCadence;
    assert(!r.open());
    r.b = initial;
    r.b.slot[1].iova = gop + 4096; assert(!r.open());
    r.b.slot[1].iova = slot + kBytes - 4096; assert(!r.open());
    r.b.slot[1].iova = 0xfffff000; assert(!r.open());
    r.b.slot[1].iova = slot + 1; assert(!r.open());
    r.b = initial;
    r.b.slot[2].length -= 4096; assert(!r.open());
    r.b = initial;
    r.b.boot.iova = 0; assert(!r.open());
    r.b = initial;
    assert(!r.pins);
    r.h.addressTask = nullptr; assert(!r.open());
    r.h.addressTask = &task;
    r.l.pa -= 0x200; assert(!r.open()); // AUX
    r.l.pa += 0x200;
    r.l.len += 4; assert(!r.open());
    r.l.len -= 4;
    --r.m.span; assert(!r.open());
    ++r.m.span;
    r.m.options = 0; assert(!r.open());
    r.m.options = flags.inhibitCache;
    auto *va = r.l.va;
    r.l.va = r.mdp + 0x400/4; assert(!r.open());
    r.l.va = va;
    for (auto pos : {0x4000u,0x6008u,0x6014u,0x4024u,0x6030u,0x4034u,0x6038u,
                     0x150f4u,0x150fcu,0x15018u,0x390a8u,0x3926cu}) {
        r.mdp[pos/4] ^= 1;
        assert(!r.open());
        r.mdp[pos/4] ^= 1;
    }
    assert(r.open());
    const unsigned n = r.pins;
    assert(issue(r.provider,epoch,gop,kPitch) == Flip::Refused);
    assert(issue(r.provider,epoch,slot+4096,kPitch) == Flip::Refused);
    assert(issue(r.provider,epoch,slot,kPitch+4) == Flip::Refused);
    assert(!r.provider.slotIova(3) && n == r.pins);
    assert(stop(r.provider,epoch));
}

unsigned good(bool latch) {
    Rig r;
    static uint32_t old[0x8f000/4];
    memcpy(old,r.mdp,sizeof(old));
    assert(r.open() && r.provider.epoch() == epoch && r.provider.bootIova() == gop);
    assert(restore(r.provider,epoch) == Flip::Latched);
    r.reenter = true;
    assert(r.submit() == Flip::Pending);
    unsigned count = r.checks;
    old[first] = old[second] = slot;
    old[flush] = 3;
    assert(!memcmp(old,r.mdp,sizeof(old)));
    assert(!stop(r.provider,epoch) && restore(r.provider,epoch) == Flip::Refused);
    assert(r.submit() == Flip::Refused && r.latch() == Flip::Pending);
    r.mdp[flush] = 0; // flush clear alone cannot retire either
    assert(r.latch() == Flip::Pending);
    r.edge();
    assert(r.latch() == Flip::Latched);
    if (latch) count = r.checks;
    assert(!stop(r.provider,epoch) && r.submit() == Flip::Refused);
    assert(restore(r.provider,epoch) == Flip::Pending);
    assert(!stop(r.provider,epoch));
    ++r.mdp[frame];
    r.time += 16666666;
    assert(verify(r.provider,epoch,gop) == Flip::Pending); // flush not drained yet
    r.edge();
    assert(verify(r.provider,epoch,gop) == Flip::Latched);
    assert(r.mdp[first] == gop && r.mdp[second] == gop && !r.mdp[flush]);
    assert(stop(r.provider,epoch));
    return count;
}

void fault(unsigned kind) {
    Rig r;
    assert(r.open() && r.submit() == Flip::Pending);
    r.edge();
    switch (kind) {
    case 0: r.mdp[second] = gop; break;
    case 1: r.mdp[(right+0x30)/4] = x1e_10bit::kSrcFmtAr30; break;
    case 2: r.mode(kTiming90); break;
    case 3: r.mdp[flush] = 1u << 17; break;
    case 4: r.time += 100000000; break;
    case 5: r.badRelease = true; break;
    case 6: r.deny = true; break;
    case 7: r.mdp[frame] -= 2; break;
    case 8: r.time = 0; break;
    case 9: assert(verify(r.provider,epoch+1,slot) == Flip::Lost); break;
    case 10: assert(verify(r.provider,epoch,gop) == Flip::Lost); break;
    case 11: r.time = 1; break; // frozen clock cannot corroborate a frame
    case 12: r.mdp[frame] += 5; break; // spurious frame jump
    default: assert(false);
    }
    assert(r.latch() == Flip::Lost);
    r.quarantined();
}

void crossFrame() {
    Rig r;
    assert(r.open());
    // Race the bracketed timing read, then the plane validation.
    for (unsigned at : {3u,26u}) {
        r.advanceAt = at;
        assert(r.submit() == Flip::Refused);
        assert(!r.mdp[flush] && r.mdp[first] == gop && r.mdp[second] == gop);
    }
    assert(stop(r.provider,epoch));
}

void republish(unsigned fault) {
    Rig r;
    r.b.held=BootPresent;
    r.platform.load=[](const volatile uint32_t *p,uint32_t &out) {out=*p;return true;};
    assert(!r.open() && !r.pins); // no access to an established GOP mapping
    r.publicationFault=fault;
    r.platform.prepareBoot=[](void *ctx,uint64_t stamp,uint32_t front) {
        auto &panel=Rig::get(ctx);
        assert(panel.live && front==slot && stamp==epoch && !panel.published);
        assert(panel.mdp[first]==slot && panel.mdp[second]==slot && !panel.mdp[flush]);
        ++panel.published;
        panel.edge(); // a complete copy need not fit in one frame
        if(panel.publicationFault==1) return false;
        if(panel.publicationFault==2) panel.deny=true; // lost before reacquiring Program
        if(panel.publicationFault==3) panel.mdp[second]=gop; // unsolicited pipe change
        return true;
    };
    assert(r.open() && r.submit()==Flip::Pending && r.stores==3);
    assert(restore(r.provider,epoch)==Flip::Refused && !r.published);
    r.edge();
    assert(r.latch()==Flip::Latched);
    if(fault==4) r.mdp[flush]=3;
    if(fault==5) r.mdp[second]=gop;
    if(!fault) {
        assert(restore(r.provider,epoch)==Flip::Pending && r.published==1 && r.stores==6);
        assert(verify(r.provider,epoch,gop)==Flip::Pending && !stop(r.provider,epoch));
        r.edge();
        assert(verify(r.provider,epoch,gop)==Flip::Latched && stop(r.provider,epoch));
    } else {
        assert(restore(r.provider,epoch)==Flip::Lost && r.published==unsigned(fault<4));
        assert(r.stores==3 && r.mdp[first]==slot);
        r.quarantined();
        assert(r.stores==3);
    }
}

void revoke(bool latch,unsigned pos) {
    Rig r;
    assert(r.open());
    if (latch) {
        assert(r.submit() == Flip::Pending);
        r.edge();
    }
    r.denyAt = pos;
    assert((latch ? r.latch() : r.submit()) == Flip::Lost);
    assert(r.revoked && r.checks == pos);
    r.quarantined();
}
} // namespace

int hamoaChecks() {
    {
        Rig r;
        r.platform.store=nullptr;
        assert(!r.open() && !r.pins);
    }
    for(bool late : {false,true}) for(unsigned at=1;at<=3;++at) {
        Rig r;
        r.failStore=at;
        r.afterStore=late;
        assert(r.open() && r.submit()==Flip::Lost);
        assert(r.stores==at && r.mdp[first]==(at>1||late ? slot:gop));
        assert(r.mdp[second]==(at>2||(at==2&&late) ? slot:gop));
        assert(r.mdp[flush]==(at==3&&late ? 3u:0u));
        r.quarantined();
        assert(r.stores==at);
    }
    std::puts("PASS guarded dual VIG and CTL stores: six early/late failure stops");
    observeOnly();
    malformed();
    crossFrame();
    for(unsigned fault=0;fault<6;++fault) republish(fault);
    std::puts("PASS GOP publication requires a latched slot, producer handoff, new beam and renewed owner");
    for (unsigned kind=0;kind<13;++kind) fault(kind);
    for (bool latch:{false,true}) {
        const unsigned positions = good(latch);
        for (unsigned pos=1;pos<=positions;++pos) revoke(latch,pos);
        std::printf("PASS Hamoa %s, all %u revocations and quarantined recovery\n",
                    latch?"latch":"submit",positions);
    }
    std::puts("PASS Hamoa IOKit map contract, DP3 registration, dual VIG, frame+flush, GOP restore");
    return 0;
}
#ifndef YOGA_SCANOUT_TEST
int main() { return hamoaChecks(); }
#endif
#endif
