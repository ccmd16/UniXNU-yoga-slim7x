// SPDX-License-Identifier: MIT
#include "YogaDp3Monitor.h"
using namespace yoga::dpu;
using namespace yoga::dpu::dp3;

// No system implementation of Service is linked into this compilation unit.
Status inspect(const Service &s, uint64_t display, Beam &out) {
    return ReadPort(s, display).beam(out);
}
Measurement prepare(const Service &s, uint64_t display) {
    return ReadPort(s, display).sample();
}
uint64_t registerOwner(const Service &s, uint64_t id) { return attach(s, id); }
bool unregisterOwner(uint64_t ticket) { return detach(ticket); }

#ifdef PORT_TEST
#include "X1EDpuTiming.h"  // only the pinned upstream constants in this fixture
#include <cassert>
#include <cstdio>
#include <atomic>
#include <thread>

// Compiled separately, like the panel owner and display workloop.
Snapshot present(unsigned (*)());

namespace {
std::atomic<unsigned> activeGeneration{};
unsigned currentGeneration() { return activeGeneration.load(); }
Snapshot onFrame(unsigned gen) {
    activeGeneration = gen;
    return present(currentGeneration);
}

struct Backend {
    Lease lease{15, 19, 8, 0x8f000, 0x200, 0xc00,
                2944, 1840, 11776, 522540000, 5, 3, true, true, true, true};
    uint64_t time = 100;
    uint32_t frame = 200, pins = 0, releases = 0, reads = 0, revokeAt = 0;
    bool active = false, refuse = false, revokeOnUnpin = false;
    bool mode90 = false, torn = false, off = false;
    uint32_t line = 900;
    uint64_t detachDuringRead = 0;
    bool losePower = false;
    std::atomic<unsigned> *pause = nullptr;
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
        if (b.detachDuringRead) {
            assert(!unregisterOwner(b.detachDuringRead));
            assert(present(currentGeneration).status == uint32_t(Status::Busy));
            b.detachDuringRead = 0;
        }
        if (b.losePower) {
            ++activeGeneration;
            b.losePower = false;
        }
        if (b.pause) {
            b.pause->store(1);
            while (b.pause->load() == 1) std::this_thread::yield();
            b.pause = nullptr;
            return false;
        }
        const auto &mode = b.mode90 ? kTiming90 : kTiming60;
        switch (w.region) {
        case Region::Dp3Ahb0:
            ++b.ahb;
            assert(w.byte == 0);
            *out = kExpectedEdpHwVer;
            return true;
        case Region::Dp3Link2:
            ++b.link;
            switch (w.byte) {
                case 0x1c: *out = mode.dpTotalHv; break;
                case 0x20: *out = mode.dpStartHv; break;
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
                case 0x3900c: *out = mode.intfVsyncPer; break;
                case 0x39014: *out = kExpectedVpw; break;
                case 0x3901c: *out = mode.intfDispVStart; break;
                case 0x39024: *out = mode.intfDispVEnd; break;
                case 0x390a8: *out = b.off ? 0 : 3; break;
                case 0x390ac: *out = b.frame + (b.torn && b.reads % 21 == 0); break;
                case 0x390b0: *out = b.line; break;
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

void testMonitor() {
    resetWhileStopped();
    Backend b;
    const auto s = b.service();
    assert(!registerOwner(s, 15));
    assert(bindGop(2944, 1840, 11776, 32, 0) && rateForStart(60) == 60);
    assert(!registerOwner(s, 0));
    auto incomplete = s;
    incomplete.unpin = nullptr;
    assert(!registerOwner(incomplete, 15));
    const auto absent = onFrame(0);
    assert(!absent.status && !absent.frames && !absent.samples && !absent.milliHz &&
           !absent.gaps && !b.pins);
    const auto ticket = registerOwner(s, 15);
    assert(ticket && !registerOwner(s, 15) && !unregisterOwner(ticket + 1));
    assert(snapshot(1).status == uint32_t(Status::Waiting));
    b.frame = UINT32_MAX - 10;
    b.detachDuringRead = ticket;
    unsigned generation = 1;
    auto step = [&](uint64_t ns, unsigned frames, Status expected) {
        b.time += ns;
        b.frame += frames;
        ++b.lease.token;
        const auto result = onFrame(generation);
        assert(!b.active && result.status == uint32_t(expected));
        return result;
    };
    assert(step(0, 0, Status::First).samples == 1 && !b.detachDuringRead);
    ++b.line;
    assert(step(1000, 0, Status::TooEarly).frames == 0);
    assert(step(499999000, 30, Status::TooEarly).frames == 30);
    auto measured = step(500000000, 30, Status::Ready);
    assert(measured.samples == 4 && measured.frames == 60 && !measured.gaps &&
           measured.milliHz == x1e_dpu::x1eComputeMilliHz(60, 1000000000));
    assert(step(10000000, 1, Status::Ready).milliHz == 60000);
    ++generation;
    const auto stale = snapshot(generation);
    assert(stale.status == uint32_t(Status::Revoked) && !stale.milliHz && !stale.samples);
    auto reset = step(10000000, 1, Status::First);
    assert(reset.gaps == 1 && !reset.frames && reset.samples == 1 && !reset.milliHz);
    ++b.lease.generation;
    assert(step(10000000, 1, Status::First).gaps == 2);
    b.mode90 = true;
    assert(step(10000000, 1, Status::First).gaps == 3);
    measured = step(2000000000, 180, Status::Ready);
    assert(measured.milliHz == 90000 && measured.frames == 180 && rateForStart(60) == 60);
    --b.line;
    assert(step(100, 0, Status::Unstable).gaps == 4);
    auto failure = [&](uint64_t ns, unsigned frames, Status status) {
        step(10000000, 1, Status::First);
        const auto gap = snapshot(generation).gaps;
        const auto error = step(ns, frames, status);
        assert(error.gaps == gap + 1 && !error.milliHz && !error.frames && !error.samples);
    };
    failure(0, 0, Status::Clock);
    failure(10000000, UINT32_MAX, Status::RateMismatch);
    failure(1000000000, 0, Status::RateMismatch);
    failure(2000000001, 180, Status::Expired);
    step(1000000, 0, Status::First);
    for (unsigned i = 1; i < 10; ++i) step(100000000, 8, Status::TooEarly);
    assert(!step(100000000, 8, Status::RateMismatch).milliHz);
    b.reads = 0;
    b.torn = true;
    step(1000, 1, Status::Unstable);
    b.torn = false;
    b.revokeAt = b.reads + 8;
    step(1000, 1, Status::ReadFailed);
    b.off = true;
    step(1000, 1, Status::CountersOff);
    b.off = false;
    b.losePower = true;
    assert(!step(1000, 1, Status::Revoked).samples);
    step(1000, 1, Status::First);
    step(1000000000, 90, Status::Ready);
    b.revokeOnUnpin = true;
    assert(!step(1000, 0, Status::Revoked).milliHz);
    assert(b.pins == b.releases);
    b.refuse = true;
    step(1000, 1, Status::Denied);
    assert(b.pins == b.releases + 1);
    assert(unregisterOwner(ticket) && !unregisterOwner(ticket));
    const auto pins = b.pins;
    assert(!onFrame(1).status && b.pins == pins);
    const auto next = registerOwner(s, 15);
    assert(next && next != ticket && !unregisterOwner(ticket) && !snapshot(1).gaps);
    assert(unregisterOwner(next));
    puts("PASS runtime DP3 ownership, reentrant detach, counter rollover, 60/90 Hz, gaps and frozen timer");
}

void testConcurrentRevoke() {
    Backend b;
    const auto s = b.service();
    std::atomic<unsigned> pause{0};
    b.pause = &pause;
    const auto ticket = registerOwner(s, 15);
    assert(ticket);
    std::thread reader([&] {
        const auto result = onFrame(1);
        assert(result.status == uint32_t(Status::ReadFailed) && !result.frames);
    });
    while (!pause.load()) std::this_thread::yield();
    assert(!registerOwner(s, 15) && !unregisterOwner(ticket));
    assert(snapshot(1).status == uint32_t(Status::Busy));
    observe(currentGeneration);
    pause = 2;
    reader.join();
    assert(unregisterOwner(ticket) && !onFrame(1).status);
    assert(b.pins == 1 && b.releases == 1 && b.reads == 1 && !b.active);
    puts("PASS concurrent unregister denied until failed read and unpin completed");
}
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
    testMonitor();
    testConcurrentRevoke();
}
#endif
