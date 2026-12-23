# SPDX-License-Identifier: MIT
"""Overlap X1-85 shadow writeback and order IOSurface producer notifications.

The 7b8620cb cross-queue leases, committed writes, quarantine and public
completion semantics stay in NativeMetal. The new lane only schedules the
existing retirement body. Device identity and display policy remain external.
"""
from textwrap import indent

# NativeMetal-x1e-v59 + compat, prepare-frontend.py and X1ESurfaceFence.hpp
# (sqlsec/Snapdragon-Hackintosh c0d3d987) informed the separation of scheduled
# notification, shadow retirement and completion. See package/yoga-metal/LICENSE.sqlsec.
HELPERS = r"""
namespace nm_surface {
// Process-wide metrics. Wait duration excludes encoding and inline
// submission. Keep diagnostic opens off the submit and completion FIFOs.
enum Lane : unsigned { Candidates, AsyncDirect, Notifications, Waits, WaitUs, PeakUs, LaneCount };
struct Stats {
    std::atomic<uint32_t> totals[LaneCount]{};
    std::atomic<uint32_t> committed{0};
    void count(Lane lane) { totals[lane].fetch_add(1, std::memory_order_relaxed); }
    void wait_us(uint32_t us) {
        count(Waits);
        totals[WaitUs].fetch_add(us, std::memory_order_relaxed);
        auto peak = totals[PeakUs].load(std::memory_order_relaxed);
        while (us > peak && !totals[PeakUs].compare_exchange_weak(peak, us, std::memory_order_relaxed)) {}
    }
    bool due() {
        const auto n = committed.fetch_add(1, std::memory_order_relaxed) + 1u;
        return n == 1 || !(n % 64u);
    }
    template<class Send> void read(Send send) const {
        // Sample the consumer before the producer. No submit locks are
        // needed and the six counter loads precede any diagnostic IPC.
        uint32_t values[LaneCount];
        for (unsigned i=LaneCount; i; --i)
            values[i-1] = totals[i-1].load(std::memory_order_relaxed);
        for (unsigned i=0; i<LaneCount; ++i) send(i, values[i]);
    }
};
inline Stats stats;
struct SubmitDelay {
    using Clock = std::chrono::steady_clock;
    bool active;
    Clock::time_point begin;
    explicit SubmitDelay(bool wait) : active(wait), begin(wait ? Clock::now() : Clock::time_point{}) {}
    ~SubmitDelay() {
        if (active) {
            using namespace std::chrono;
            const auto us = duration_cast<microseconds>(Clock::now() - begin).count();
            stats.wait_us(static_cast<uint32_t>(std::min<uint64_t>(us, UINT32_MAX)));
        }
    }
};

// Direct GPU writes need no shadow encoder or MTLSharedEvent. Keep the
// original synchronous path for explicit present/capture, unretired
// segments, or work which may depend on the caller's own callback.
inline bool direct_tail(bool candidate, bool currentFence, bool completedSegments,
                        bool presentation, bool capture, bool segmented,
                        bool coalesced, bool cpuCopy, bool waits, bool shadow) {
    return candidate && currentFence && completedSegments && !presentation &&
           !capture && !segmented && !coalesced && !cpuCopy && !waits && !shadow;
}
inline bool submit_only(bool ws, bool direct, bool capture, bool present,
                        bool shadow, bool waits, bool segments, bool custom,
                        bool reentry) {
    return ws && direct && !capture && !present && !shadow && !waits &&
           !segments && !custom && !reentry;
}

// Private to one submitted CB. The completion worker and scheduled handler
// can share a successful observation of exactly the same hardware fence.
// An error or missing identity always leaves an independent wait available.
struct Observation {
    const uint64_t fence;
    std::mutex lock;
    std::condition_variable signal;
    enum { Cold, Running, Retired, Failed } state = Cold;

    explicit Observation(uint64_t value) : fence(value) {}

    template<typename Wait>
    int32_t observe(uint64_t value, uint64_t budget, Wait wait) {
        if (!value || value != fence || !budget) return wait(budget);
        std::unique_lock<std::mutex> hold(lock);
        if (state == Cold) {
            state = Running;
            hold.unlock();
            const int32_t rc = wait(budget);
            hold.lock();
            state = rc == 0 ? Retired : Failed;
            hold.unlock();
            signal.notify_all();
            return rc;
        }
        if (state == Running) {
            using namespace std::chrono;
            const auto start = steady_clock::now();
            const auto allowance = nanoseconds(std::min<uint64_t>(budget / 2, 4000000));
            signal.wait_for(hold, allowance, [this]() { return state != Running; });
            const uint64_t elapsed = duration_cast<nanoseconds>(steady_clock::now() - start).count();
            budget = elapsed < budget ? budget - elapsed : 1;
        }
        if (state == Retired) return 0;
        hold.unlock();
        return wait(budget);
    }
};

// Keep a conservative dependency set for one submission FIFO. Accessed
// only with the queue's existing submit token. Cross-queue access remains
// protected by NativeMetal's reservation and direct-access lease engine.
struct Pending {
    std::vector<NMV2PhysRange> ranges;
    bool unknown = false;

    void reset() { ranges.clear(); unknown = false; }

    void add(NMV2PhysRange r, uint64_t alloc) {
        if (!r.byteExtent || r.relOffset > alloc || r.byteExtent > alloc - r.relOffset ||
            ranges.size() >= 256 || (r.cpuBaseAddr && r.cpuBaseAddr < r.relOffset)) {
            unknown = true;
            return;
        }
        if (r.cpuBaseAddr) r.cpuBaseAddr -= r.relOffset;
        r.relOffset = 0;
        r.byteExtent = alloc;
        // The old identity covered a plane, not necessarily the allocation.
        r.vmObjQueried = 0;
        r.vmObjectId = r.vmObjectOffset = 0;
        ranges.push_back(r);
    }

    // Writes with CPU-side effects must drain before an event or empty
    // notification. A direct-only FIFO has its own GPU and completion order.
    bool drain_notification(bool empty, bool signal, bool direct) const {
        return unknown || ((signal || empty) && !ranges.empty()) ||
               (signal && !direct);
    }

    bool intersects(const NMV2PhysRange &r) const {
        if (unknown || !r.byteExtent) return true;
        for (const auto &written : ranges)
            if (nm_v2_phys_ranges_may_overlap(written, r)) return true;
        return false;
    }
};
} // namespace nm_surface
"""

GUARD = r"""    // Never hold a CB or reservation lock while draining. A submit with
    // CPU work, a segmented/opaque source or an explicit presentation
    // boundary conservatively waits. Disjoint GPU work can go to the CP.
    bool pendingRetire = false;
    if (_queue && _queue->_nmRetiring) {
        auto &deps = _queue->_nmRetireRanges;
        if (dispatch_group_wait(_queue->_nmRetiring, DISPATCH_TIME_NOW)) {
            bool drain = deps.unknown || hasExistingError || segs.count ||
                         tailDeferredUboCopies.count || hasAnyPresent ||
                         hasDirectCaptureWrite || coalescedFollowers.count ||
                         deps.drain_notification(!_hasGpuCommands, _hasTailSignalsAtCommit, _yogaDirectAtCommit);
            for (const auto &direct : tailDirectAccesses) {
                if (drain || deps.intersects(direct.range)) { drain = true; break; }
            }
            for (NMV2ShadowSyncEntry *entry in tailExplicitShadowSyncs) {
                if (drain || !entry || !entry->_root || deps.intersects(entry->_root->_physRange)) {
                    drain = true;
                    break;
                }
            }
            if (drain) {
                const auto until = dispatch_time(DISPATCH_TIME_NOW, (int64_t)remainingWaitNs());
                if (dispatch_group_wait(_queue->_nmRetiring, until)) {
                    NMV2_LOCK(self) {
                        if (!_error) _error = nm_make_error(NM_V2_ERR_TIMEOUT, @"shadow retirement timeout");
                    }
                    hasExistingError = YES;
                    commitRc = NM_V2_ERR_TIMEOUT;
                } else {
                    deps.reset();
                }
            } else {
                pendingRetire = true;
            }
        } else {
            deps.reset();
        }
    }
"""

# Keep the built-in callback FIFO and completion independent. The compositor
# has a private RT worker, so this path must never wait for a *callback*,
# a CPU/shared-event signal or completion delivery. Only the issued CP fence.
ARM = r"""        if (st && st->_dev && st->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID &&
            _queue && cbQ && _queue->_callbackQueue == cbQ && !coalescedFollowers.count &&
            _yogaDirectAtCommit && _scheduledHandlers.count && _pendingEventSignals.count &&
            !hasAnyPresent && !hasExistingError && !_error && commitRc == NM_V2_OK &&
            submittedFence && submittedFence == _fenceValue && _deviceState == st &&
            !tailReservationsHeld && !mergedTailShadowSyncs.count && !tailExplicitShadowSyncs.count &&
            !hasShadowedPresent && !hasDirectCaptureWrite && allSubmittedFencesRetired &&
            !segs.count && !_hasEventWaits && !waits.count &&
            (!pendingRetire || _queue->_nmRetireRanges.ranges.empty())) {
            for (NMV2PendingEventOp *op in _pendingEventSignals) {
                if (op && [op->_event isKindOfClass:[NMV2SharedEvent class]]) {
                    _nmNotification = std::make_shared<nm_surface::Observation>(submittedFence);
                    break;
                }
            }
        }
"""
NOTIFY = r"""        if (self->_nmNotification) {
            NMV2DeviceState *device = self->_deviceState;
            const int32_t status = (device && device->_dev)
                ? self->_nmNotification->observe(self->_fenceValue, nm_v2_fence_wait_timeout_ns(),
                    [&](uint64_t timeout) {
                        return nm_v2_wait_fence(device->_dev, self->_fenceValue, timeout);
                    }) : NM_V2_ERR_BACKEND;
            if (status != NM_V2_OK) {
                NMV2_LOCK(self) {
                    if (!self->_finished) {
                        self->_status = MTLCommandBufferStatusError;
                        if (!self->_error) self->_error = nm_make_error(status, @"surface notification failed");
                    }
                }
                nm_v2_oslog_err("surface_notification_wait rc=%d", (int)status);
            }
        }
"""
ROUTE = r"""    const bool wsSubmitted = tailCommitOk && submittedFence && st && st->_dev &&
        st->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID && nm_v2_is_window_server_proc();
    const bool wsDirect = wsSubmitted && _yogaDirectAtCommit;
    if (wsDirect) nm_surface::stats.count(nm_surface::Candidates);
    if (wsSubmitted && nm_surface::stats.due()) {
        // The queue reads current totals when it runs, in FIFO order.
        // Never capture a CB, a device state, a shadow root or a lease.
        static dispatch_queue_t const reporter =
            dispatch_queue_create("NativeMetal.surface-stats", DISPATCH_QUEUE_SERIAL);
        const auto port = st->_acceleratorPort;
        if (reporter && port && IOObjectRetain(port) == KERN_SUCCESS) {
            dispatch_async(reporter, ^{
                nm_surface::stats.read([port](unsigned lane, uint32_t value) {
                    yoga_ws_flow(port, lane, value);
                });
                IOObjectRelease(port);
            });
        }
    }
    const bool directTail = nm_surface::direct_tail(
        wsDirect, _fenceValue == submittedFence, allSubmittedFencesRetired,
        hasShadowedPresent || hasAnyPresent, hasDirectCaptureWrite, segs.count,
        coalescedFollowers.count, tailDeferredUboCopies.count,
        _hasEventWaits || waits.count, needSyncRetire || mergedTailShadowSyncs.count);
    const bool shadowTail = needSyncRetire && tailCommitOk && submittedFence && st && st->_dev &&
        st->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID &&
        allSubmittedFencesRetired && !coalescedFollowers.count && !segs.count &&
        !hasDirectCaptureWrite && !_hasEventWaits && !_hasTailSignalsAtCommit &&
        !tailDeferredUboCopies.count && mergedTailShadowSyncs.count &&
        !hasShadowedPresent && !hasAnyPresent;
    bool retireOffQueue = false;
    if ((directTail || shadowTail) && _queue && st->_completionQueue) {
        if (!_queue->_nmRetireLane) {
            dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
                DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
            _queue->_nmRetireLane = dispatch_queue_create("NativeMetal.surface-retire", attr);
            _queue->_nmRetiring = dispatch_group_create();
        }
        retireOffQueue = _queue->_nmRetireLane && _queue->_nmRetiring;
    }
    const bool directRetire = retireOffQueue && directTail;
    if (needSyncRetire || directRetire) {
"""

ASYNC = r"""        if (retireOffQueue) {
            auto &deps = _queue->_nmRetireRanges;
            // Track CPU writebacks over the entire surface, including the
            // alpha plane. Plain GPU-to-GPU uses stay ordered by the original
            // queue, leases and fences, without a second CPU wait here.
            for (NMV2ShadowSyncEntry *entry in mergedTailShadowSyncs) {
                NMV2IoSurfaceShadowRoot *root = entry ? entry->_root : nil;
                if (root && root->_iosurface)
                    deps.add(root->_physRange, IOSurfaceGetAllocSize(root->_iosurface));
                else
                    deps.unknown = true;
            }
            if (directRetire) nm_surface::stats.count(nm_surface::AsyncDirect);
            dispatch_group_async(_queue->_nmRetiring, _queue->_nmRetireLane, retireShadow);
            if (directRetire) yoga_ws_once(st->_acceleratorPort, 33u);
            return;
        }
        retireShadow();
"""

# Private commit ordering waits only for an issued fence. Do not change
# public waitUntilScheduled, capture IPC, or custom completion queues.
SUBMIT_ONLY = r"""            const bool wsDirectSubmit = isWs && _deviceState &&
                _deviceState->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID && _yogaDirectAtCommit;
            const bool onlySubmit = nm_surface::submit_only(
                wsDirectSubmit, _yogaDirectAtCommit, hasCapWrite, hasPresentAtCommit,
                _hasShadowAtCommit, _waitFlagAtCommit, _hasSegmentsAtCommit,
                [_queue completionQueue] != nil,
                tNMV2ActiveSubmitQueue || tNMV2ActiveCallbackQueue || [_queue _isOnSubmitQueue]);
            nm_surface::SubmitDelay delay(wsDirectSubmit && !_submitDoneAtomic.load(std::memory_order_acquire));
            if (onlySubmit) {
                if (!_submitDoneAtomic.load(std::memory_order_acquire)) {
                    [_waitCond lock];
                    while (!_submitDone) {
                        _waitCondWaiters += 1u;
                        [_waitCond wait];
                        _waitCondWaiters -= 1u;
                    }
                    [_waitCond unlock];
                }
            } else
                [self waitUntilScheduled];
"""

def once(source, anchor, replacement):
    if source.count(anchor) != 1:
        raise ValueError("review NativeMetal submit point " + anchor[:70])
    return source.replace(anchor, replacement, 1)


def patch(nm):
    path = nm / "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm"
    source = path.read_text()
    if HELPERS in source:
        if any(block not in source for block in (GUARD, ROUTE, ASYNC, NOTIFY, ARM, SUBMIT_ONLY)):
            raise ValueError("partial NativeMetal flow adapter")
        return
    marker = '#include "NativeMetalXR10.h"'
    source = once(source, marker, "#include <chrono>\n#include <condition_variable>\n" + marker)
    marker = "@interface NMV2CommandQueue : NMV2Object <MTLCommandQueue> {"
    source = once(source, marker, HELPERS + "\n" + marker)
    marker = "    BOOL _submitExecuting;"
    source = once(source, marker, """    dispatch_queue_t _nmRetireLane;
    dispatch_group_t _nmRetiring;
    nm_surface::Pending _nmRetireRanges;
""" + marker)
    marker = "    BOOL _submitDone;"
    source = once(source, marker, "    std::shared_ptr<nm_surface::Observation> _nmNotification;\n" + marker)
    marker = "        NMV2ThreadPtrScope cbScope(&tNMV2ActiveScheduledCB, (__bridge const void *)self);"
    source = once(source, marker, marker + "\n" + NOTIFY)
    marker = "    // D2-P0.3 / D2-P0.4 / #510: Execute any earlier ordered segments"
    source = once(source, marker, GUARD + "\n" + marker)
    marker = "        if (_scheduledHandlers.count == 0) {\n            _schedHandlersSealed = YES;"
    source = once(source, marker, ARM + marker)
    # Preserve the pinned implementation for both routes. Capture the
    # submitted values by copy, including the original absolute timeout.
    begin = "    if (needSyncRetire) {\n"
    end = "    } else if (submittedFence != 0 && st && st->_dev) {"
    i = source.index(begin) + len(begin)
    j = source.index(end, i)
    original = source[i:j]
    marker = "            const int32_t wrc = nm_v2_wait_fence(st->_dev, submittedFence, remainingWaitNs());"
    original = once(original, marker, """            const int32_t wrc = self->_nmNotification
                ? self->_nmNotification->observe(submittedFence, remainingWaitNs(), [&](uint64_t left) {
                    return nm_v2_wait_fence(st->_dev, submittedFence, left);
                })
                : nm_v2_wait_fence(st->_dev, submittedFence, remainingWaitNs());""")
    marker = "                      committedDirectWriteId:committedDirectWriteId];"
    original = once(original, marker, marker + """
            // The existing finish operation removes the committed writer
            // and wakes IOSurface consumers on _shadowCond. Keep its fault
            // and quarantine handling, and count only confirmed visibility.
            if (directRetire && committedDirectWriteId && allRetired && finalRc == NM_V2_OK) {
                nm_surface::stats.count(nm_surface::Notifications);
                yoga_ws_once(st->_acceleratorPort, 34u);
            }""")
    body = once(original, "            tailDirectLeaseId = 0ULL;\n", "")
    body = once(body, "            tailReservationsHeld = NO;\n", "")
    retire = "        dispatch_block_t retireShadow = ^{\n" + indent(body, "    ") + "        };\n"
    source = source[:i-len(begin)] + ROUTE + retire + ASYNC + source[j:]
    marker = "if (sDirectWaitEnabled && coalescedFollowers.count == 0"
    source = once(source, marker, "if (!pendingRetire && !_nmNotification && sDirectWaitEnabled && coalescedFollowers.count == 0")
    marker = "                const int32_t wrc = nm_v2_wait_fence(st->_dev, submittedFence, remainingWaitNs());\n                const BOOL tailRetired"
    i = source.index("            const BOOL armedDirectWait = canDirectWait;")
    start = "            [st _dispatchCompletion:^{"
    i = source.index(start, i)
    j = source.index("            }];\n        } else {", i)
    body = once(source[i+len(start):j], marker, """                const int32_t wrc = self->_nmNotification
                    ? self->_nmNotification->observe(submittedFence, remainingWaitNs(), [&](uint64_t left) {
                        return nm_v2_wait_fence(st->_dev, submittedFence, left);
                    })
                    : nm_v2_wait_fence(st->_dev, submittedFence, remainingWaitNs());
                const BOOL tailRetired""")
    # Queue only the completion enqueue, never a blocking completion waiter.
    # A following direct submit can issue immediately without overtaking a
    # pending writeback on its own FIFO. No worker waits for a handler.
    source = source[:i] + "            dispatch_block_t finishDirect = ^{" + body + """            };
            if (pendingRetire) {
                dispatch_group_async(_queue->_nmRetiring, _queue->_nmRetireLane, ^{
                    [st _dispatchCompletion:finishDirect];
                });
            } else {
                [st _dispatchCompletion:finishDirect];
            }
""" + source[j+len("            }];\n"):]
    marker = "            [self waitUntilScheduled];\n        } else if (isWs && hasExtIosWrite"
    source = once(source, marker, SUBMIT_ONLY + "        } else if (isWs && hasExtIosWrite")
    marker = "    if (!_submitDoneAtomic.load(std::memory_order_acquire)) {\n        [self _ensureSubmittedIfOnSubmitQueue];"
    source = once(source, marker, """    if (!_submitDoneAtomic.load(std::memory_order_acquire)) {
        nm_surface::SubmitDelay delay(isWs && _deviceState &&
            _deviceState->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID && _yogaDirectAtCommit);
        [self _ensureSubmittedIfOnSubmitQueue];""")
    path.write_bytes(source.encode())
