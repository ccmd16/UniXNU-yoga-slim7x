// SPDX-License-Identifier: MIT
#pragma once
#include "YogaDp3ReadPort.h"

namespace yoga::dpu::dp3 {
// A counter delta between two validated reads is evidence of hardware frame
// boundaries. It does not identify the fetched buffer or acknowledge a swap.
// frames and samples cover the current uninterrupted observation span only.
// gaps counts discarded spans / failed observations since owner registration.
struct Snapshot {
    uint32_t status, frames, milliHz, samples, gaps;
};

namespace monitor {
struct History {
    Snapshot report;
    panel::Timing timing;
    uint64_t ownerGeneration, previousNs, startNs;
    uint32_t displayGeneration, hz, previousFrame, previousLine, startFrame;

    void discard(Status status) {
        const auto gaps = report.gaps;
        report = {uint32_t(status), 0, 0, 0, gaps + (gaps != UINT32_MAX)};
    }
    void accept(const Beam &b, uint32_t generation) {
        if (!b.hz) return discard(Status::Waiting); // calibration still owns this interval
        if (report.samples && (displayGeneration != generation ||
            ownerGeneration != b.generation || hz != b.hz || !timing.same(b.timing)))
            discard(Status::Revoked);
        if (!report.samples) {
            ownerGeneration = b.generation;
            displayGeneration = generation;
            hz = b.hz;
            timing = b.timing;
            startNs = previousNs = b.ns;
            startFrame = previousFrame = b.frame;
            previousLine = b.line;
            report.status = uint32_t(Status::First);
            report.samples = 1;
            return;
        }
        if (b.ns <= previousNs) return discard(Status::Clock);
        const uint64_t elapsed = b.ns - previousNs;
        if (elapsed > 2 * panel::kSecond) return discard(Status::Expired);
        const uint32_t delta = b.frame - previousFrame; // allow 32-bit rollover
        if (!delta && b.line < previousLine) return discard(Status::Unstable);
        // Bound every step, including subsecond observations. Allow one
        // frame of quantization and 1 ms of skew across the two reads.
        const uint64_t expected = elapsed * hz, actual = uint64_t(delta) * panel::kSecond;
        const uint64_t error = actual > expected ? actual - expected : expected - actual;
        if (error > panel::kSecond + uint64_t(hz) * 1000000u)
            return discard(Status::RateMismatch);
        const auto m = panel::measure(hz, b.frame - startFrame, b.ns - startNs);
        if (m.status == Status::Ready) {
            startNs = b.ns;
            startFrame = b.frame;
            report.milliHz = m.milliHz;
        } else if (m.status != Status::TooEarly) {
            return discard(m.status);
        }
        previousNs = b.ns;
        previousFrame = b.frame;
        previousLine = b.line;
        report.status = uint32_t(report.milliHz ? Status::Ready : Status::TooEarly);
        report.frames = delta > UINT32_MAX - report.frames ? UINT32_MAX : report.frames + delta;
        if (report.samples != UINT32_MAX) ++report.samples;
    }
};

// One internal panel. All fields except state are protected for the entire
// pin/read/unpin sequence. No spinning, blocking, allocation or timer here.
// A logger or reentrant callback cannot see a partially updated report.
enum : uint32_t { Empty, Active, Held };
#if defined(KERNEL) || defined(YOGA_DISPLAY_LINK)
extern uint32_t state;
extern Service service;
extern uint64_t displayId, serial;
extern History history;
#else
inline uint32_t state;
inline Service service;
inline uint64_t displayId, serial;
inline History history;
#endif

inline bool enter(uint32_t &expected) {
    const auto observed = __atomic_load_n(&state, __ATOMIC_RELAXED);
    if (observed != expected) {
        expected = observed;
        return false;
    }
    return __atomic_compare_exchange_n(&state, &expected, uint32_t(Held), false,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
inline void leave(uint32_t next) {
    __atomic_store_n(&state, next, __ATOMIC_RELEASE);
}
} // namespace monitor

// Only the trusted platform owner of the bound panel may call this. It must
// supply nonblocking callbacks, keep their context alive until detach succeeds
// and invalidate its lease generation BEFORE changing routes, clocks or power.
// No registry properties, firmware addresses or user-provided pointers enter.
// A zero return means nothing was attached.
inline uint64_t attach(const Service &s, uint64_t id) {
    if (!id || !s.ctx || !s.pin || !s.readPinned || !s.nowNs || !s.unpin ||
        !(__atomic_load_n(&panel::choice, __ATOMIC_ACQUIRE) & panel::kBound))
        return 0;
    uint32_t expected = monitor::Empty;
    if (!monitor::enter(expected)) return 0;
    if (monitor::serial == UINT64_MAX) {
        monitor::leave(monitor::Empty);
        return 0;
    }
    const auto ticket = ++monitor::serial;
    monitor::service = s;
    monitor::displayId = id;
    monitor::history.report = {uint32_t(Status::Waiting), 0, 0, 0, 0};
    monitor::leave(monitor::Active);
    return ticket;
}

// Revoke pins first. If a sample is in flight, retry on the owner workloop
// after it completes. A stale ticket cannot tear down another registration.
inline bool detach(uint64_t ticket) {
    uint32_t expected = monitor::Active;
    if (!ticket || !monitor::enter(expected)) return false;
    if (ticket != monitor::serial) {
        monitor::leave(monitor::Active);
        return false;
    }
    monitor::service = {};
    monitor::displayId = 0;
    monitor::leave(monitor::Empty);
    return true;
}

// Borrow the registered read port under its existing lock. Do not consume
// the presenter's history or change the frozen startup refresh setting.
inline Status sampleTiming(uint64_t epoch,Beam &out) {
    uint32_t expected=monitor::Active;
    out={};
    if(!epoch || !monitor::enter(expected)) return Status::Busy;
    const auto status=ReadPort(monitor::service,monitor::displayId).beam(out);
    monitor::leave(monitor::Active);
    if(status!=Status::Ready || out.generation==epoch) return status;
    out={};
    return Status::Revoked;
}

// Called by the serialized presenter after the copy barrier. Sampling is
// independent of the frozen software refresh policy and buffer retirement.
inline void observe(uint32_t (*generation)()) {
    uint32_t expected = monitor::Active;
    if (!generation || !monitor::enter(expected)) return;
    const uint32_t before = generation();
    Beam beam{};
    const auto status = ReadPort(monitor::service, monitor::displayId).beam(beam);
    if (status != Status::Ready) monitor::history.discard(status);
    else if (before != generation()) monitor::history.discard(Status::Revoked);
    else monitor::history.accept(beam, before);
    monitor::leave(monitor::Active);
}

inline Snapshot snapshot(uint32_t generation) {
    uint32_t expected = monitor::Active;
    if (!monitor::enter(expected))
        return {uint32_t(expected == monitor::Empty ? Status::NoOwner : Status::Busy), 0, 0, 0, 0};
    auto result = monitor::history.report;
    if (result.samples && generation != monitor::history.displayGeneration)
        result = {uint32_t(Status::Revoked), 0, 0, 0, result.gaps};
    monitor::leave(monitor::Active);
    return result;
}
} // namespace yoga::dpu::dp3
