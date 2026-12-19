// SPDX-License-Identifier: MIT
#include "YogaDp3ReadPort.h"
using namespace yoga::dpu;
using namespace yoga::dpu::dp3;

// No system implementation of Service is linked into this compilation unit.
Status inspect(const Service &s, uint64_t display, Beam &out) {
    return ReadPort(s, display).beam(out);
}
Measurement prepare(const Service &s, uint64_t display) {
    return ReadPort(s, display).sample();
}

#ifdef PORT_TEST
#include "X1EDpuTiming.h"  // only the pinned upstream constants in this fixture
#include <cassert>
#include <cstdio>

namespace {
struct Backend {
    Lease lease{15, 19, 8, 0x8f000, 0x200, 0xc00,
                2944, 1840, 11776, 522540000, 5, 3, true, true, true, true};
    uint64_t time = 100;
    uint32_t frame = 200, pins = 0, releases = 0, reads = 0, revokeAt = 0;
    bool active = false, refuse = false, revokeOnUnpin = false;
    uint32_t mdp = 0, ahb = 0, link = 0;
    static Backend &get(void *p) { return *static_cast<Backend *>(p); }
    static bool pin(void *p, uint64_t display, Lease *l) {
        auto &b = get(p);
        assert(!b.active && display == 15);
        ++b.pins;
        if (b.refuse) return false;
        *l = b.lease;
        return b.active = true;
    }
    static bool read(void *p, uint64_t token, uint64_t gen, Word w, uint32_t *out) {
        using namespace x1e_dpu;
        auto &b = get(p);
        assert(b.active && b.lease.token == token && b.lease.generation == gen);
        if (++b.reads == b.revokeAt) { *out = 0xfeed; return false; }
        switch (w.region) {
        case Region::Dp3Ahb0:
            ++b.ahb;
            assert(w.byte == 0);
            *out = kExpectedEdpHwVer;
            return true;
        case Region::Dp3Link2:
            ++b.link;
            switch (w.byte) {
                case 0x1c: *out = kTiming60.dpTotalHv; break;
                case 0x20: *out = kTiming60.dpStartHv; break;
                case 0x28: *out = kExpectedDpActiveHv; break;
                default: assert(false);
            }
            return true;
        case Region::Mdp0:
            ++b.mdp;
            switch (w.byte) {
                case 0x39000: *out = 1; break;
                case 0x39004: case 0x39170: *out = 0; break;
                case 0x39008: *out = kExpectedHsyncCtl; break;
                case 0x3900c: *out = kTiming60.intfVsyncPer; break;
                case 0x39014: *out = kExpectedVpw; break;
                case 0x3901c: *out = kTiming60.intfDispVStart; break;
                case 0x39024: *out = kTiming60.intfDispVEnd; break;
                case 0x390a8: *out = 3; break;
                case 0x390ac: *out = b.frame; break;
                case 0x390b0: *out = 900; break;
                default: assert(false);
            }
            return true;
        }
        return false;
    }
    static uint64_t now(void *p) { assert(get(p).active); return get(p).time; }
    static bool unpin(void *p, uint64_t token, uint64_t gen) {
        auto &b = get(p);
        assert(b.active && token == b.lease.token && gen == b.lease.generation);
        b.active = false;
        ++b.releases;
        return !b.revokeOnUnpin;
    }
    Service service() { return {this, pin, read, now, unpin}; }
};
}

int main() {
    unsigned mdp = 0, ahb = 0, link = 0;
    Word w{};
    for (uint32_t off = 0; off < 0x90000; ++off) {
        if (decode(Window::Mdp, off, w)) {
            assert(w.region == Region::Mdp0 && !(off & 3) && w.byte == off);
            ++mdp;
        }
        if (decode(Window::Edp, off, w)) {
            assert(!(off & 3));
            if (off == 0) { assert(w.region == Region::Dp3Ahb0); ++ahb; }
            else {
                assert(w.region == Region::Dp3Link2 && w.byte + 0x400 == off);
                assert(off == 0x41c || off == 0x420 || off == 0x428);
                ++link;
            }
        }
    }
    assert(mdp == 11 && ahb == 1 && link == 3);
    assert(!decode(static_cast<Window>(77), 0, w));
    assert(!decode(Window::Mdp, UINT32_MAX, w));
    assert(!decode(Window::Edp, UINT32_MAX, w));
    Backend b;
    Beam out{};
    assert(inspect(b.service(), 15, out) == Status::WrongGop && b.pins == 0);
    assert(bindGop(2944, 1840, 11776, 32, 0));
    assert(inspect({}, 15, out) == Status::NoOwner);
    assert(inspect(b.service(), 0, out) == Status::NoOwner && !b.pins);
    Service incomplete = b.service();
    incomplete.unpin = nullptr;
    assert(inspect(incomplete, 15, out) == Status::NoOwner && !b.pins);
    b.refuse = true;
    assert(inspect(b.service(), 15, out) == Status::Denied);
    assert(b.pins == 1 && !b.releases && !b.reads);
    for (int n = 0; n < 18; ++n) {
        b = {};
        auto &l = b.lease;
        switch (n) {
        case 0: ++l.displayId; break;
        case 1: l.token = 0; break;
        case 2: l.generation = 0; break;
        case 3: l.controller = 0; break;
        case 4: l.intf = 6; break;
        case 5: l.mdpBytes = 0x39170; break;
        case 6: l.ahbBytes = 0; break;
        case 7: l.linkBytes = 0x28; break;
        case 8: l.ahbBytes = 0x400; break;
        case 9: l.linkBytes = 0x1000; break;
        case 10: l.mdpBytes = 0x90000; break;
        case 11: --l.linkBytes; break;
        case 12: l.clocksHeld = false; break;
        case 13: l.powerHeld = false; break;
        case 14: l.linkActive = false; break;
        case 15: l.len8ac2 = false; break;
        case 16: l.pixelHz = 0; break;
        case 17: l.stride = 0; break;
        }
        assert(inspect(b.service(), 15, out) == Status::BadGrant);
        assert(!b.reads && b.pins == 1 && b.releases == 1 && !b.active && !out.generation);
    }
    for (unsigned n = 1; n <= 21; ++n) {
        b = {};
        b.revokeAt = n;
        out.generation = 999;
        assert(inspect(b.service(), 15, out) == Status::ReadFailed);
        assert(b.reads == n && b.pins == 1 && b.releases == 1 && !out.generation);
    }
    b = {};
    b.revokeOnUnpin = true;
    assert(inspect(b.service(), 15, out) == Status::Revoked && !out.generation);
    b = {};
    b.lease.mdpBytes = 0x39174;
    b.lease.ahbBytes = 4;
    b.lease.linkBytes = 0x2c;
    assert(inspect(b.service(), 15, out) == Status::Ready && out.generation == 8);
    assert(b.mdp == 15 && b.ahb == 1 && b.link == 5 && !b.active);
    assert(prepare(b.service(), 15).status == Status::First);
    b.time += 1000000000;
    b.frame += 60;
    ++b.lease.generation;
    ++b.lease.token;
    assert(prepare(b.service(), 15).status == Status::First);
    b.time += 1000000000;
    b.frame += 60;
    ++b.lease.token;
    assert(prepare(b.service(), 15).status == Status::Ready);
    assert(b.pins == b.releases && !b.active && rateForStart(90) == 60);
    assert(prepare(b.service(), 15).status == Status::AlreadyStarted);
    puts("PASS 11+1+3 whitelisted words, 18 invalid grants, 21 read faults, release and epoch checks");
}
#endif
