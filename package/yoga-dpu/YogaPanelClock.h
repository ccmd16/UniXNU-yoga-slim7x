// SPDX-License-Identifier: MIT
// Board timing for the LEN8AC2 panel. Register layout cross-checked with
// sqlsec/Snapdragon-Hackintosh f3b09b64, X1EDpuTiming.h and X1EGopDisplay.cpp.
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
    bool firmwareMode=false;
    uint32_t measuredHz=0; // only populated after this epoch's calibration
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
namespace panel {
constexpr uint32_t kMinMilliHz=45000, kMaxMilliHz=125000;
constexpr bool supported(uint32_t milliHz) {
    return milliHz>=kMinMilliHz && milliHz<=kMaxMilliHz;
}
// Elapsed time never proves an edge. Bound observed deltas using the
// measured clock, allowing two frames for phase, timer and sampling skew.
inline bool plausible(uint32_t frames,uint64_t us,uint32_t milliHz) {
    if(!supported(milliHz) || us>2000000) return false;
    const uint64_t expected=us*milliHz, actual=uint64_t(frames)*1000000000ull;
    return actual<=expected+2000000000ull && expected<=actual+2000000000ull;
}
constexpr unsigned delayMs(uint32_t milliHz,unsigned frames) {
    return (frames*1000000u+milliHz-1)/milliHz;
}
// Compare the two live samples to each other. The firmware owns all porch,
// pulse, fetch and clock programming. No EDID mode table is used here.
struct Timing {
    // DPU v5+ reports effective enable in INTF_STATUS, independent of
    // the programmed value at TIMING_ENGINE_EN (Linux dpu_hw_intf_get_status).
    uint32_t status, hs, period, start, end, linkTotal, linkStart, active;
    uint32_t hPeriod() const { return hs >> 16; }
    uint32_t lines() const {
        const auto h = hPeriod();
        // A fractional final line still occupies a counter value.
        return h ? period / h + (period % h != 0) : 0;
    }
    bool running() const {
        return (status & 1u) && status != UINT32_MAX && hs != UINT32_MAX &&
               (hs & 65535u) < hPeriod() && period != UINT32_MAX &&
               lines() >= 1840 && lines() <= UINT16_MAX;
    }
    bool panelActive() const {
        return running() && active == ((1840u << 16) | 2944u) &&
               linkTotal != UINT32_MAX && (linkTotal & 65535u) >= 2944 &&
               (linkTotal >> 16) >= 1840 &&
               ((linkTotal >> 16) == lines() || (linkTotal >> 16) == period / hPeriod()) &&
               start != UINT32_MAX &&
               end != UINT32_MAX && linkStart != UINT32_MAX;
    }
    bool same(const Timing &t) const {
        return !((status ^ t.status) & 1u) && hs == t.hs && period == t.period &&
               start == t.start && end == t.end && linkTotal == t.linkTotal &&
               linkStart == t.linkStart && active == t.active;
    }
    // Zero is an uncalibrated boot owner. Never infer a pixel clock from
    // the porch geometry or the WindowServer software timer.
    uint32_t target(const Grant &g) const {
        if (g.firmwareMode && !g.pixelHz) return g.measuredHz;
        const uint64_t pixels = uint64_t(linkTotal >> 16) * (linkTotal & 65535u);
        if (!pixels) return 0;
        const auto hz = (g.pixelHz + pixels / 2) / pixels;
        return hz>=kMinMilliHz/1000 && hz<=kMaxMilliHz/1000 ? uint32_t(hz) : 0;
    }
};
} // namespace panel

// A bracketed observation only. It cannot prove a flip completed.
struct Beam {
    uint64_t generation, ns;
    uint32_t frame, line, totalLines, firstActive, hz;
    panel::Timing timing;
    bool blank() const { return totalLines && line < firstActive; }
};

namespace panel {
constexpr uint32_t kStarted = 1u << 31, kBound = 1u << 30;
constexpr uint64_t kSecond = 1000000000ull;
constexpr uint32_t kMdpSpan = 0x3926c + sizeof(uint32_t); // through INTF_STATUS
constexpr uint32_t kEdpSpan = 0x428 + sizeof(uint32_t);   // through ACTIVE_HOR_VER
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
           g.stride == 11776 && (g.firmwareMode || g.pixelHz) &&
           g.mdpBytes >= kMdpSpan && g.edpBytes >= kEdpSpan;
}

struct Reader {
    const Owner &owner;
    uint64_t generation;
    bool failed;

    uint32_t read(Window window, uint32_t offset) {
        uint32_t value = 0;
        if (failed) return 0;
        // FRAME_COUNT can legitimately wrap through all ones. Reject a
        // disconnected bus even if only the second STATUS read fails.
        if (!owner.read32(owner.ctx, generation, window, offset, &value) ||
            (value == UINT32_MAX && !(window == Window::Mdp && offset == 0x390ac))) {
            failed = true;
            return 0;
        }
        return value;
    }
    uint32_t intf(uint32_t reg) { return read(Window::Mdp, 0x39000 + reg); }
    uint32_t edp(uint32_t reg) { return read(Window::Edp, reg); }
    Timing timing() {
        return {intf(0x26c), intf(8), intf(0x0c), intf(0x1c), intf(0x24),
                edp(0x41c), edp(0x420), edp(0x428)};
    }
};

inline Status capture(const Owner &owner, const Grant &g, Beam &out) {
    if (!valid(g)) return Status::BadGrant;
    Reader r{owner, g.generation, false};
    const auto start = owner.nowNs(owner.ctx);
    // EN is a programming register. A successful observation of live counters
    // can supersede its low bits, never an inaccessible MMIO window.
    const auto enable = r.intf(0xa8);
    if (r.failed) return Status::ReadFailed;
    if ((enable & 3u) != 3u && !g.countersMoving) return Status::CountersOff;
    const auto frame = r.intf(0xac);
    // Verify access to the DP3 AHB window without pinning a revision.
    (void)r.edp(0);
    if (r.failed) return Status::ReadFailed;
    const auto timing = r.timing();
    const auto line = r.intf(0xb0);
    const auto again = r.timing();
    const auto endFrame = r.intf(0xac);
    if (r.failed) return Status::ReadFailed;
    const auto end = owner.nowNs(owner.ctx);
    if (end < start || end - start > 1000000ull) return Status::Clock;
    if (frame != endFrame || !timing.same(again)) return Status::Unstable;
    if (!timing.panelActive()) return Status::Fingerprint;
    const auto hz = timing.target(g);
    if (!hz && (!g.firmwareMode || g.pixelHz)) return Status::RateMismatch;
    const auto total = timing.lines();
    if (line >= total) return Status::Unstable;
    // A wrapped or undocumented active start cannot attest vblank. Frame
    // progress and DMA ownership are verified independently of this hint.
    const auto firstLine = timing.start / timing.hPeriod();
    out = {g.generation, start + (end - start) / 2, frame, line, total,
           firstLine <= total - g.height ? firstLine : 0u, hz, timing};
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
    if (!frames || frames > 2*kMaxMilliHz/1000+1) return {Status::RateMismatch, 0, frames, elapsed};
    const auto mhz = uint32_t((1000000000000ull * frames + elapsed / 2) / elapsed);
    const auto target = hz * 1000u;
    // Integer frame quantization plus at most 1 ms of read skew.
    const bool valid = hz ? (mhz + 1200u >= target && mhz <= target + 1200u) : supported(mhz);
    return {valid ? Status::Ready : Status::RateMismatch, mhz, frames, elapsed};
}

// Call only for a stable, bracketed pair from one epoch. Near a limit,
// a 1020 ms sample can cross 45 or 128 edges at exactly 45 or 125 Hz.
// Use the measured beam phase to resolve that one-frame ambiguity. Do
// not round a genuinely out-of-range cadence up or down to the limit.
inline Measurement calibrate(const Beam &a,const Beam &b,uint32_t *timerMilliHz=nullptr) {
    if(b.ns<=a.ns) return {Status::Clock,0,0,0};
    auto m=measure(b.hz,b.frame-a.frame,b.ns-a.ns);
    if(timerMilliHz) *timerMilliHz=m.milliHz;
    const uint64_t lines=b.totalLines;
    if(b.hz || !m.milliHz || !lines ||
       lines>UINT16_MAX || a.totalLines!=lines || a.line>=lines || b.line>=lines) return m;
    // measure() bounds frames to 251 and elapsed to 2 s. Even at 65535
    // lines the scaled numerator fits in a uint64_t.
    const auto scans=m.frames*lines+b.line-a.line;
    const auto interval=m.elapsedNs*lines;
    const auto refined=uint32_t((scans*1000000000000ull+interval/2)/interval);
    // #141 crossed 91 edges plus 1715/1920 of a frame. Preserve the raw
    // 89124 mHz diagnostic but use the beam phase before rounding to Hz.
    if(supported(refined)) {
        if(timerMilliHz) *timerMilliHz=refined;
        if(m.status==Status::RateMismatch) return {Status::Ready,refined,m.frames,m.elapsedNs};
    }
    return m;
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
    if (!first.generation || first.generation != current.generation || first.hz != current.hz ||
        !first.timing.same(current.timing)) {
        first = current;
        return {Status::First, 0, 0, 0};
    }
    if (current.ns <= first.ns) return discard(Status::Clock);
    const auto m = calibrate(first,current);
    if (m.status == Status::TooEarly) return m;
    if (m.status == Status::Expired) return discard(m.status);
    first = {};
    if (m.status != Status::Ready) return m;
    uint32_t empty = kBound;
    const auto hz=current.hz ? current.hz : (m.milliHz+500u)/1000u;
    if (!__atomic_compare_exchange_n(&choice, &empty, kBound | hz, false,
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
