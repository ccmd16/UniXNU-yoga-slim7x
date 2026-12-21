// SPDX-License-Identifier: MIT
// Board timing for the LEN8AC2 panel. Register layout cross-checked with
// sqlsec/Snapdragon-Hackintosh b7eb8dd7, X1EDpuTiming.h and X1EGopDisplay.cpp.
// No address discovery, MMIO mapping, write or interrupt operation is supplied.
#pragma once
#include <stdint.h>

namespace yoga::dpu {
// The board owner pins read-only windows until release, validating all reads.
// Its generation must change on remap, panel, clock, mode or power transitions.
enum class Window : uint8_t { Mdp, Edp };
struct Grant {
    uint64_t generation;
    uint32_t mdpBytes, edpBytes;
    uint32_t width, height, stride, pixelHz;
    uint32_t intf;
    bool len8ac2, linkActive, clocksHeld;
    bool countersMoving=false; // direct hardware observation by this epoch's board owner
};
struct Owner {
    void *ctx;
    bool (*acquire)(void *, Grant *);
    bool (*read32)(void *, uint64_t generation, Window, uint32_t offset, uint32_t *);
    uint64_t (*nowNs)(void *);
    bool (*release)(void *, uint64_t generation); // always unpin, false on revocation
};
enum class Status : uint8_t {
    NoOwner, Denied, BadGrant, ReadFailed, Revoked, Fingerprint, Unstable,
    Clock, First, TooEarly, Expired, RateMismatch, Ready, AlreadyStarted,
    WrongGop, CountersOff, Waiting, Busy
};
struct Measurement {
    Status status;
    uint32_t milliHz, frames;
    uint64_t elapsedNs;
};
// A bracketed observation only. It cannot prove a flip completed.
struct Beam {
    uint64_t generation, ns;
    uint32_t frame, line, totalLines, firstActive, hz;
    bool blank() const { return totalLines && line < firstActive; }
};

namespace panel {
constexpr uint32_t kStarted = 1u << 31, kBound = 1u << 30;
constexpr uint64_t kSecond = 1000000000ull;
// Kext builds need a single external owner. Inline variables are private
// to each translation unit with -fapple-kext.
#if defined(KERNEL) || defined(YOGA_DISPLAY_LINK)
extern uint32_t choice;
extern Beam first;
#else
inline uint32_t choice;
inline Beam first;
#endif

inline bool valid(const Grant &g) {
    return g.generation && g.len8ac2 && g.linkActive && g.clocksHeld &&
           g.intf == 5 && g.width == 2944 && g.height == 1840 &&
           g.stride == 11776 && g.pixelHz == 522540000 &&
           g.mdpBytes >= 0x39174 && g.edpBytes >= 0x42c;
}

struct Timing {
    uint32_t period, start, end, linkTotal, linkStart;

    bool matches(uint32_t total) const {
        // Dual-pipe half-line clock. The two EDID timings differ only in
        // vertical blanking (1040 vs 80). Cross-check both engines.
        const uint32_t blank = total - 1840;
        return period == 1512 * total && start == 1512 * blank + 40 &&
            end == period - 1 && linkTotal == ((total << 16) | 3024u) &&
            linkStart == (((blank - 8) << 16) | 72u);
    }
    bool same(const Timing &t) const {
        return period == t.period && start == t.start && end == t.end &&
               linkTotal == t.linkTotal && linkStart == t.linkStart;
    }
};

struct Reader {
    const Owner &owner;
    uint64_t generation;
    bool failed;

    uint32_t read(Window window, uint32_t offset) {
        uint32_t value = 0;
        if (failed) return 0;
        if (!owner.read32(owner.ctx, generation, window, offset, &value)) {
            failed = true;
            return 0;
        }
        return value;
    }
    uint32_t intf(uint32_t reg) { return read(Window::Mdp, 0x39000 + reg); }
    uint32_t edp(uint32_t reg) { return read(Window::Edp, reg); }
    Timing timing() {
        return {intf(0x0c), intf(0x1c), intf(0x24), edp(0x41c), edp(0x420)};
    }
};

inline Status capture(const Owner &owner, const Grant &g, Beam &out) {
    if (!valid(g)) return Status::BadGrant;
    Reader r{owner, g.generation, false};
    const auto start = owner.nowNs(owner.ctx);
    // EN is a programming register. A successful observation of live counters
    // can supersede its low bits, never an inaccessible MMIO window.
    const auto enable = r.intf(0xa8);
    if (r.failed || enable == UINT32_MAX) return Status::ReadFailed;
    if ((enable & 3u) != 3u && !g.countersMoving) return Status::CountersOff;
    const auto frame = r.intf(0xac);
    // Do not apply the donor's mode-switch precondition to an inherited
    // video mode. Linux can leave programmable fetch enabled in blanking.
    const auto engine = r.intf(0), config = r.intf(4), fetch = r.intf(0x170);
    const bool active = (engine & 1u) && config != UINT32_MAX && fetch != UINT32_MAX &&
        r.intf(8) == ((1512u << 16) | 16u) &&
        r.intf(0x14) == 1512 * 8 && r.edp(0) == 0x10040001u &&
        r.edp(0x428) == ((1840u << 16) | 2944u);
    if (r.failed) return Status::ReadFailed;
    if (!active) return Status::Fingerprint;
    const auto timing = r.timing();
    const auto line = r.intf(0xb0);
    const auto again = r.timing();
    const auto endFrame = r.intf(0xac);
    if (r.failed) return Status::ReadFailed;
    const auto end = owner.nowNs(owner.ctx);
    if (end < start || end - start > 1000000ull) return Status::Clock;
    if (frame != endFrame || !timing.same(again)) return Status::Unstable;
    const unsigned hz = timing.matches(2880) ? 60u : timing.matches(1920) ? 90u : 0u;
    if (!hz || ((config & (1u << 31)) && (!fetch || fetch > timing.period)))
        return Status::Fingerprint;
    const auto total = timing.period / 1512u;
    if (line >= total) return Status::Unstable;
    out = {g.generation, start + (end - start) / 2, frame, line, total,
           timing.start / 1512u, hz};
    return Status::Ready;
}

inline Measurement discard(Status s) {
    first = {};
    return {s, 0, 0, 0};
}

// Common to startup and runtime sampling. Neither a software timer nor
// elapsed time alone can stand in for advancement of INTF_FRAME_COUNT.
inline Measurement measure(uint32_t hz, uint32_t frames, uint64_t elapsed) {
    if (elapsed < kSecond) return {Status::TooEarly, 0, 0, elapsed};
    if (elapsed > 2 * kSecond) return {Status::Expired, 0, 0, elapsed};
    if (!frames || frames > 181) return {Status::RateMismatch, 0, frames, elapsed};
    const auto mhz = uint32_t((1000000000000ull * frames + elapsed / 2) / elapsed);
    const auto target = hz * 1000u;
    // Integer frame quantization plus at most 1 ms of read skew.
    const bool valid = mhz + 1200u >= target && mhz <= target + 1200u;
    return {valid ? Status::Ready : Status::RateMismatch, mhz, frames, elapsed};
}
} // namespace panel

// Serialize binding, sampling, cancellation and teardown on the display owner
// workloop. After start, quiesce all consumers before resetting the choice.
inline void resetWhileStopped() {
    panel::first = {};
    __atomic_store_n(&panel::choice, 0u, __ATOMIC_RELEASE);
}

inline bool bindGop(uint32_t width, uint32_t height, uint32_t stride,
                    uint32_t depth, uint32_t rotation) {
    const bool ok = width == 2944 && height == 1840 && stride == 11776 &&
                    depth == 32 && rotation == 0;
    auto prior = __atomic_load_n(&panel::choice, __ATOMIC_ACQUIRE);
    if ((prior & panel::kStarted) ||
        !__atomic_compare_exchange_n(&panel::choice, &prior, ok ? panel::kBound : 0u,
                                     false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return false;
    panel::first = {};
    return ok;
}

// Snapshot only under a current grant. An invalid result never exposes a
// partially-read mode, a stale frame or a provider pointer.
inline Status readBeam(const Owner &owner, Beam &out) {
    out = {};
    if (!(__atomic_load_n(&panel::choice, __ATOMIC_ACQUIRE) & panel::kBound))
        return Status::WrongGop;
    if (!owner.acquire || !owner.release || !owner.read32 || !owner.nowNs)
        return Status::NoOwner;
    Grant g{};
    if (!owner.acquire(owner.ctx, &g)) return Status::Denied;
    Beam current{};
    const Status status = panel::capture(owner, g, current);
    if (!owner.release(owner.ctx, g.generation)) return Status::Revoked;
    if (status == Status::Ready) out = current;
    return status;
}

// Observe 1–2 s apart during existing startup work. Any first hook query
// freezes the boot setting if the observation window has not finished.
inline Measurement sampleForStart(const Owner &owner) {
    using namespace panel;
    auto prior = __atomic_load_n(&choice, __ATOMIC_ACQUIRE);
    if (!(prior & kBound)) return discard(Status::WrongGop);
    if ((prior & kStarted) ||
        !__atomic_compare_exchange_n(&choice, &prior, kBound, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return discard(Status::AlreadyStarted);
    Beam current{};
    const auto status = readBeam(owner, current);
    if (status != Status::Ready) return discard(status);
    if (!first.generation || first.generation != current.generation || first.hz != current.hz) {
        first = current;
        return {Status::First, 0, 0, 0};
    }
    if (current.ns <= first.ns) return discard(Status::Clock);
    const auto m = measure(current.hz, current.frame - first.frame, current.ns - first.ns);
    if (m.status == Status::TooEarly) return m;
    if (m.status == Status::Expired) return discard(m.status);
    first = {};
    if (m.status != Status::Ready) return m;
    uint32_t empty = kBound;
    if (!__atomic_compare_exchange_n(&choice, &empty, kBound | current.hz, false,
                                     __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        return discard(Status::AlreadyStarted);
    return m;
}

inline unsigned rateForStart(unsigned boot) {
    // NativeLegacyDisplay::startVsync caches its interval. A late sample
    // must never change the separate registration and attribute queries.
    const auto flags = __atomic_fetch_or(&panel::choice, panel::kStarted, __ATOMIC_ACQ_REL);
    const auto hz = flags & ~(panel::kStarted | panel::kBound);
    return (flags & panel::kBound) && hz && boot && boot <= 240 ? hz : boot;
}
} // namespace yoga::dpu
