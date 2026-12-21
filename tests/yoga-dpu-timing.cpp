// SPDX-License-Identifier: MIT
#include "YogaPanelClock.h"
#include "X1EDpuTiming.h" // Test oracle only, pinned external upstream header.
#include <pexpert/pexpert.h>
#include <cassert>
#include <cstdio>
#include <cstring>

extern "C" unsigned native_legacy_refresh_hz(void);
static unsigned boot = 60;
extern "C" int PE_parse_boot_argn(const char *name, void *out, int size) {
    assert(!strcmp(name, "vsync") && size == 4);
    if (boot == ~0u) return 0;
    std::memcpy(out, &boot, sizeof(boot));
    return 1;
}

#ifdef UPSTREAM_ALONE
int main() {
    for (unsigned n = 0; n < 250; ++n) {
        boot = n;
        assert(native_legacy_refresh_hz() == n);
    }
    puts("Upstream weak hook verified");
}
#else
using namespace yoga::dpu;
struct Fixture {
    Grant g{5, 0x39270, 0x42c, 2944, 1840, 11776, 522540000, 5, true, true, true};
    bool active{}, deny{}, revoke{}, mode90{true}, torn{}, boundary{}, wrongLink{}, off{}, lostStatus{};
    unsigned reads{}, acquires{}, releases{}, failAt{}, frame{100}, line{58}, duration{5000};
    uint64_t ns{0};
    bool end{};
    static Fixture &get(void *p) { return *static_cast<Fixture *>(p); }
    static bool acquire(void *p, Grant *out) {
        auto &s = get(p);
        assert(!s.active);
        s.acquires++;
        if (s.deny) return false;
        s.active = true;
        s.end = false;
        s.reads = 0;
        *out = s.g;
        return true;
    }
    static bool release(void *p, uint64_t gen) {
        auto &s = get(p);
        assert(s.active && s.g.generation == gen);
        s.active = false;
        s.releases++;
        return !s.revoke;
    }
    static uint64_t now(void *p) {
        auto &s = get(p);
        assert(s.active);
        const auto ns = s.ns + (s.end ? s.duration : 0);
        s.end = true;
        return ns;
    }
    static bool read(void *p, uint64_t gen, Window w, uint32_t off, uint32_t *v) {
        auto &s = get(p);
        assert(s.active && s.g.generation == gen);
        assert(!s.failAt || s.reads < s.failAt);
        if (++s.reads == s.failAt) return false;
        const auto total = s.mode90 ? 1920u : 2880u;
        if (w == Window::Mdp) {
            switch (off) {
                case 0x39000: *v = 1; break;
                case 0x3926c: *v = s.lostStatus && s.reads > 10 ? UINT32_MAX : 1; break;
                case 0x39004: case 0x39170: *v = 0; break;
                case 0x39008: *v = (1512u << 16) | 16u; break;
                case 0x3900c: *v = total * 1512; break;
                case 0x39014: *v = 8 * 1512; break;
                case 0x3901c: *v = (total - 1840) * 1512 + 40; break;
                case 0x39024: *v = total * 1512 - 1; break;
                case 0x390a8: *v = s.off ? 0 : 3; break;
                case 0x390ac: *v = s.frame + (s.boundary && s.reads > 2); break;
                case 0x390b0: *v = s.line; break;
                default: assert(false);
            }
        } else {
            switch (off) {
                case 0: *v = 0x10040001; break;
                case 0x41c: *v = (total << 16) | 3024; break;
                case 0x420: *v = ((total - 1848) << 16) | 72;
                    if (s.torn && s.reads > 14) ++*v;
                    break;
                case 0x428: *v = s.wrongLink ? 0 : (1840u << 16) | 2944; break;
                default: assert(false);
            }
        }
        return true;
    }
    Owner owner() { return {this, acquire, read, now, release}; }
    Measurement sample(Status expected) {
        const auto result = sampleForStart(owner());
        assert(!active && result.status == expected);
        return result;
    }
    Measurement next(unsigned df, Status expected, uint64_t dt = 1000000000ull) {
        frame += df;
        ns += dt;
        return sample(expected);
    }
};

static void compareDonor(bool mode90) {
    using namespace x1e_dpu;
    Fixture f;
    f.mode90 = mode90;
    X1EDpuTimingOps ops{};
    ops.ctx = &f;
    ops.rdMdp = [](void *p, uint32_t off) {
        uint32_t value;
        assert(Fixture::read(p, Fixture::get(p).g.generation, Window::Mdp, off, &value));
        return value;
    };
    ops.rdEdp = [](void *p, uint32_t off) {
        uint32_t value;
        assert(Fixture::read(p, Fixture::get(p).g.generation, Window::Edp, off, &value));
        return value;
    };
    Grant g{};
    assert(Fixture::acquire(&f, &g));
    const auto timing = x1eReadTiming5(ops, kDpuIntf5Off);
    assert(timing == (mode90 ? kTiming90 : kTiming60));
    assert(Fixture::release(&f, g.generation));
    Beam b{};
    assert(readBeam(f.owner(), b) == Status::Ready && b.blank());
    assert(b.firstActive == timing.intfDispVStart / 1512 &&
           b.totalLines == timing.dpTotalHv >> 16 && b.line == 58 && b.frame == 100);
    f.line = b.firstActive;
    assert(readBeam(f.owner(), b) == Status::Ready && !b.blank());
    f.line = b.totalLines;
    assert(readBeam(f.owner(), b) == Status::Unstable && !b.generation);
    f.line = 1;
    f.sample(Status::First);
    const auto m = f.next(mode90 ? 91 : 61, Status::Ready, 1010000000);
    assert(m.milliHz == x1eComputeMilliHz(m.frames, m.elapsedNs));
}
static void bind() {
    resetWhileStopped();
    assert(bindGop(2944, 1840, 11776, 32, 0));
}
int main() {
    Fixture f;
    // The running board only hands off GOP. Every boot rate must pass
    // through unchanged in this configuration.
    for (unsigned n = 0; n < 250; ++n) {
        bind();
        boot = n;
        assert(native_legacy_refresh_hz() == n);
        f.sample(Status::AlreadyStarted);
    }
    resetWhileStopped();
    boot = 60;
    f.sample(Status::WrongGop);
    assert(!bindGop(2944, 1840, 11776, 32, 1));
    assert(!bindGop(2944, 1840, 11772, 32, 0));
    assert(!bindGop(2944, 1840, 11776, 24, 0));
    f.sample(Status::WrongGop);
    assert(f.acquires == 0);
    bind();
    compareDonor(false);
    bind();
    compareDonor(true);
    bind();
    assert(sampleForStart({}).status == Status::NoOwner);
    f.off = true;
    f.sample(Status::CountersOff);
    assert(f.reads == 1 && f.releases == 1);
    f = {};
    f.deny = true;
    f.sample(Status::Denied);
    assert(!f.reads && !f.releases);
    f = {};
    f.g.mdpBytes--;
    f.sample(Status::BadGrant);
    f.g.mdpBytes++;
    f.g.edpBytes--;
    f.sample(Status::BadGrant);
    f.g.edpBytes++;
    f.g.linkActive = false;
    f.sample(Status::BadGrant);
    f.g.linkActive = true;
    f.g.clocksHeld = false;
    f.sample(Status::BadGrant);
    f.g.clocksHeld = true;
    f.g.intf = 0;
    f.sample(Status::BadGrant);
    assert(!f.reads && f.releases == 5);
    for (unsigned n = 1; n <= 21; ++n) {
        f = {};
        f.failAt = n;
        f.sample(Status::ReadFailed);
        assert(f.releases == 1 && f.reads == n);
    }
    f = {};
    f.lostStatus = true;
    f.sample(Status::ReadFailed);
    assert(f.reads==13);
    f.lostStatus = false;
    f.wrongLink = true;
    f.sample(Status::Fingerprint);
    f.wrongLink = false;
    f.torn = true;
    f.sample(Status::Unstable);
    f.torn = false;
    f.boundary = true;
    f.sample(Status::Unstable);
    f.boundary = false;
    f.duration = 1000001;
    f.sample(Status::Clock);
    f.duration = 0;
    f.sample(Status::First);
    f.sample(Status::Clock);
    f.sample(Status::First);
    f.next(90, Status::Expired, 2000000001ull);
    f.sample(Status::First);
    f.next(0, Status::RateMismatch);
    f.sample(Status::First);
    f.next(60, Status::RateMismatch);
    f.sample(Status::First);
    f.next(~0u, Status::RateMismatch);
    f.sample(Status::First);
    ++f.g.generation;
    f.next(90, Status::First);
    f.mode90 = false;
    f.next(60, Status::First);
    boot = 90;
    f.next(30, Status::TooEarly, 500000000);
    assert(f.next(30, Status::Ready, 500000000).milliHz == 60000);
    assert(native_legacy_refresh_hz() == 60);
    const auto acquired = f.acquires;
    f.sample(Status::AlreadyStarted);
    assert(f.acquires == acquired && native_legacy_refresh_hz() == 60);
    assert(!bindGop(2944, 1840, 11776, 32, 0));
    bind();
    boot = 60;
    f = {};
    f.frame = ~40u;
    f.sample(Status::First);
    f.next(90, Status::Ready);
    f.revoke = true;
    f.sample(Status::Revoked);
    assert(native_legacy_refresh_hz() == 60);
    Beam late{};
    assert(readBeam(f.owner(), late) == Status::Revoked && !late.generation && !late.hz);
    bind();
    f = {};
    f.sample(Status::First);
    assert(native_legacy_refresh_hz() == 60);
    f.next(90, Status::AlreadyStarted);
    assert(native_legacy_refresh_hz() == 60);
    const unsigned values[] = {0, 60, 241, ~0u};
    for (unsigned n : values) {
        bind();
        boot = n;
        f = {};
        f.frame = ~40u;
        f.sample(Status::First);
        const auto m = f.next(90, Status::Ready);
        assert(m.milliHz == 90000 && m.frames == 90 && m.elapsedNs == 1000000000ull);
        assert(f.reads == 21 && f.releases == 2);
        assert(native_legacy_refresh_hz() == (n == 60 ? 90 : n == ~0u ? 0 : n));
    }
    puts("Yoga panel handoff, 21 read faults, upstream timing and 60/90 fixtures passed");
}
#endif
