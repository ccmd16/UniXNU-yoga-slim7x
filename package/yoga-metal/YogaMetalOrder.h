// SPDX-License-Identifier: MIT
// Adjacent IOSurface handoff adapted from sqlsec/Snapdragon-Hackintosh
// f22a67cb653c86ba1e45dcdea689a32fc0e01817, prepare-frontend.py.
// Copyright (c) 2026 sqlsec and the Snapdragon Hackintosh contributors
// See LICENSE.sqlsec in this directory.
#pragma once
#include <stdint.h>

namespace yoga::metal {
template<class Accesses>
inline bool writesSurface(const Accesses &accesses) {
    for (const auto &a : accesses) {
        if (a.isWrite && a.range.byteExtent &&
            (a.range.iosurfaceId || a.range.fallbackSurfPtr)) return true;
    }
    return false;
}

// One instance per MTLCommandQueue, serialized by its submit execution token.
// Never match across queues, gaps, failed submits, coalesced groups or wrap.
struct AdjacentWriter {
    uint64_t sequence, fence;
    uint64_t advance(uint64_t seq, uint64_t submitted, bool eligible,
                     bool writes, bool scheduled, bool empty) {
        const uint64_t prior = seq > 1 && sequence == seq - 1 ? fence : 0;
        sequence = fence = 0;
        if (!eligible || !seq || !submitted) return 0;
        if (writes && !scheduled) {
            sequence = seq;
            fence = submitted;
        }
        return !writes && scheduled && empty ? prior : 0;
    }
};

// Mixed buffers must stay on the worker. Before the compositor can publish
// their direct destination, give the worker a chance to issue its GPU fence.
// Events, segmented work and queue re-entry may depend on the caller itself.
inline bool needsSubmitWait(bool windowServer, bool asyncSafe, bool direct,
                            bool shadow, bool present, bool waits, bool signals,
                            bool segmented, bool mainThread, bool reentrant) {
    return windowServer && !asyncSafe && direct && shadow && !present &&
           !waits && !signals && !segmented && mainThread && !reentrant;
}
} // namespace yoga::metal
