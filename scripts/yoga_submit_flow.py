# SPDX-License-Identifier: MIT
"""Overlap X1-85 shadow writeback and order IOSurface producer notifications.

The 7b8620cb cross-queue leases, committed writes, quarantine and public
completion semantics stay in NativeMetal. Only WindowServer may defer
copyback. A private FIFO hands completions to the real device executor.
"""
from textwrap import indent

# NativeMetal-x1e-v59 + compat, prepare-frontend.py and X1ESurfaceFence.hpp
# (sqlsec/Snapdragon-Hackintosh c0d3d987) informed the separation of scheduled
# notification, shadow retirement and completion. See package/yoga-metal/LICENSE.sqlsec.
HELPERS = r"""
namespace nm_surface {
// Process-wide metrics. Count measured blocking sections, including
// capture, mixed-submit, and segment fence waits. Exclude PM4 encoding.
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

// _hasEventWaits, segs, and deferred UBO copies describe work recorded
// *before* tail issue. Their waits, staging and any synchronous split
// writeback have already succeeded at this point. An actual tail fence
// (not the previous segment's fallback fence) is still mandatory.
inline bool async_tail(bool ws, bool issued, bool segmentsOk, bool capture,
                       bool coalesced, bool shadowedPresent, bool writer,
                       bool explicitShadow, bool known) {
    return ws && issued && segmentsOk && !capture && !coalesced &&
           !shadowedPresent && (writer || explicitShadow) && known;
}
inline bool compositor(const char *name) {
    return name && !std::strcmp(name, "WindowServer");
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

// A shadow cache scope covers both b3a8 planes. A full allocation rather
// than a per-plane range is required even if only one plane is modified.
struct Pending {
    std::vector<NMV2PhysRange> shadow, direct;
    bool opaque = false;

    void add(NMV2PhysRange r, uint64_t alloc) {
        if (!r.byteExtent || r.relOffset > alloc || r.byteExtent > alloc - r.relOffset ||
            (r.cpuBaseAddr && r.cpuBaseAddr < r.relOffset)) {
            opaque = true;
            return;
        }
        if (r.cpuBaseAddr) r.cpuBaseAddr -= r.relOffset;
        if (r.vmObjectId && r.vmObjectOffset >= r.relOffset)
            r.vmObjectOffset -= r.relOffset;
        else {
            r.vmObjQueried = 0;
            r.vmObjectId = r.vmObjectOffset = 0;
        }
        r.relOffset = 0;
        r.byteExtent = alloc;
        shadow.push_back(r);
    }
    bool intersects(const NMV2PhysRange &r) const {
        if (opaque || !r.byteExtent) return true;
        for (const auto &a : shadow)
            if (nm_v2_phys_ranges_may_overlap(a,r)) return true;
        for (const auto &a : direct)
            if (nm_v2_phys_ranges_may_overlap(a,r)) return true;
        return false;
    }
    bool conflicts(const Pending &other) const {
        // Direct GPU/GPU accesses alone stay ordered by the native leases
        // and hardware. Never serialize every frame on the previous frame.
        if ((opaque && !other.shadow.empty()) || (other.opaque && !shadow.empty())) return true;
        for (const auto &a : shadow) if (other.intersects(a)) return true;
        for (const auto &a : other.shadow) if (intersects(a)) return true;
        return false;
    }
};

// One instance per plugin process, shared across queues and device wrappers.
// Check and register in the SAME critical section before taking a lease;
// otherwise a second queue can pass the test while the first issues work.
// Never wait with a CB lock, a device lock, or a native reservation held.
struct Registry {
    std::mutex lock;
    std::condition_variable changed;
    using Ticket = std::shared_ptr<Pending>;
    std::vector<Ticket> active;

    bool enter(Pending &&mine, bool drain, uint64_t budget, Ticket &ticket, bool &waited) {
        std::unique_lock<std::mutex> hold(lock);
        auto ready = [&] {
            for (const auto &prev : active)
                if ((drain && !prev->shadow.empty()) || prev->conflicts(mine)) return false;
            return true;
        };
        if (!ready()) {
            waited = true;
            SubmitDelay blocked(true);
            using namespace std::chrono;
            if (!changed.wait_for(hold, nanoseconds(std::min<uint64_t>(budget,INT64_MAX)),ready))
                return false;
        }
        if (!mine.shadow.empty() || !mine.direct.empty() || mine.opaque) {
            ticket = std::make_shared<Pending>(std::move(mine));
            active.push_back(ticket);
        }
        return true;
    }
    void leave(const Ticket &ticket) {
        if (!ticket) return;
        {
            std::lock_guard<std::mutex> hold(lock);
            auto i = std::find(active.begin(),active.end(),ticket);
            if (i == active.end()) return;
            active.erase(i);
        }
        changed.notify_all();
    }
};
inline Registry idle;
} // namespace nm_surface
"""

GUARD = r"""    const bool wsX185 = st && st->_dev && st->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID &&
        nm_v2_is_window_server_proc() && nm_surface::compositor(getprogname());
    nm_surface::Registry::Ticket ticket;
    const auto admit = [&](nm_surface::Pending &&work, bool drain) {
        bool blocked = false;
        if (!nm_surface::idle.enter(std::move(work), drain, remainingWaitNs(), ticket, blocked)) {
            NMV2_LOCK(self) {
                if (!_error) _error = nm_make_error(NM_V2_ERR_TIMEOUT, @"surface overlap timeout");
            }
            hasExistingError = YES;
            commitRc = NM_V2_ERR_TIMEOUT;
        }
        if (blocked) yoga_ws_once(st->_acceleratorPort, 53u);
    };
    // A segment may run arbitrary CPU blits or wait on an event. Drain
    // earlier CPU writebacks, but do not register our tail until all these
    // operations have returned. No event dependency can wait on our ticket.
    if (wsX185 && !hasExistingError && segs.count) admit({}, true);
"""
REGISTER = r"""    if (wsX185 && !hasExistingError) {
        nm_surface::Pending work;
        for (const auto &d : tailDirectAccesses) {
            if (d.range.byteExtent) work.direct.push_back(d.range);
            else work.opaque = true;
        }
        for (NMV2ShadowSyncEntry *e in tailExplicitShadowSyncs) {
            NMV2IoSurfaceShadowRoot *r = e ? e->_root : nil;
            if (!r || !r->_iosurface) work.opaque = true;
            else work.add(r->_physRange, IOSurfaceGetAllocSize(r->_iosurface));
        }
        // Never stage an opaque CPU read, publish an empty notification,
        // or hand off a present across an unfinished shadow writeback.
        admit(std::move(work), tailDeferredUboCopies.count || hasAnyPresent ||
              !_hasGpuCommands || _hasTailSignalsAtCommit || coalescedFollowers.count);
    }
"""

# Keep the built-in callback FIFO and completion independent. The compositor
# has a private RT worker, so this path must never wait for a *callback*,
# a CPU/shared-event signal or completion delivery. Only the issued CP fence.
ARM = r"""        if (wsX185 &&
            _queue && cbQ && _queue->_callbackQueue == cbQ && !coalescedFollowers.count &&
            _yogaDirectAtCommit && _scheduledHandlers.count && _pendingEventSignals.count &&
            !hasAnyPresent && !hasExistingError && !_error && commitRc == NM_V2_OK &&
            submittedFence && submittedFence == _fenceValue && _deviceState == st &&
            !tailReservationsHeld && !mergedTailShadowSyncs.count && !tailExplicitShadowSyncs.count &&
            !hasShadowedPresent && !hasDirectCaptureWrite && allSubmittedFencesRetired &&
            !segs.count && !_hasEventWaits && !waits.count) {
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
ROUTE = r"""    const bool wsSubmitted = wsX185 && tailCommitOk && submittedFence;
    const bool wsDirect = wsSubmitted && _yogaDirectAtCommit;
    if (wsDirect) {
        nm_surface::stats.count(nm_surface::Candidates);
        const auto port = st->_acceleratorPort;
        if (hasAnyPresent) yoga_ws_once(port, 47u);
        if (segs.count) yoga_ws_once(port, 48u);
        if (tailDeferredUboCopies.count) yoga_ws_once(port, 49u);
        if (_hasEventWaits || waits.count) yoga_ws_once(port, 50u);
        if (needSyncRetire) yoga_ws_once(port, 51u);
        if (coalescedFollowers.count) yoga_ws_once(port, 52u);
    }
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
    // Only WS has a private retire path. App commits keep 7b8620cb's
    // synchronous shadow writeback and unmodified completion machinery.
    // A direct access can acquire an unreported shadow root during submit.
    // If that happened, do not release the submit token ahead of writeback.
    const bool known = ticket && !ticket->opaque &&
        (!needSyncRetire || (tailReservationsHeld && !ticket->shadow.empty() &&
                             mergedTailShadowSyncs.count == tailExplicitShadowSyncs.count));
    if (nm_surface::async_tail(wsSubmitted, submittedFence == _fenceValue,
                               allSubmittedFencesRetired, hasDirectCaptureWrite,
                               coalescedFollowers.count, hasShadowedPresent, wsDirect,
                               needSyncRetire, known) && _queue && st->_completionQueue) {
        if (!_queue->_nmRetireLane) {
            dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
                DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
            _queue->_nmRetireLane = dispatch_queue_create("NativeMetal.surface-retire",attr);
            _queue->_nmDeliveryLane = dispatch_queue_create("NativeMetal.surface-order",attr);
            _queue->_nmDispatched = dispatch_group_create();
        }
        dispatch_semaphore_t ready = dispatch_semaphore_create(0);
        if (ready && _queue->_nmRetireLane && _queue->_nmDeliveryLane && _queue->_nmDispatched) {
            __block int32_t result = NM_V2_ERR_BACKEND;
            __block BOOL retired = NO;
            // Reserve FIFO position before dropping the submit token. The
            // native completion executor may itself hold earlier leases
            // needed by writeback, so only our private sender can wait.
            dispatch_group_async(_queue->_nmDispatched, _queue->_nmDeliveryLane, ^{
                dispatch_semaphore_wait(ready, DISPATCH_TIME_FOREVER);
                [st _dispatchCompletion:^{
                    [self _completeWithWaitCode:result
                                   fenceRetired:retired
                                    deviceState:st
                                tailShadowSyncs:nil
                           tailReservationsHeld:NO
                                   tailCommitOk:tailCommitOk
                              tailDirectLeaseId:0ULL];
                }];
            });
            if (wsDirect) {
                nm_surface::stats.count(nm_surface::AsyncDirect);
                yoga_ws_once(st->_acceleratorPort, 33u);
            }
            if (needSyncRetire) yoga_ws_once(st->_acceleratorPort, 54u);
            if (_hasEventWaits || waits.count) yoga_ws_once(st->_acceleratorPort, 55u);
            dispatch_async(_queue->_nmRetireLane, ^{
"""
ASYNC = r"""                // Publish only once the CPU writeback and native writer
                // accounting are both finished. Keep the real error code.
                if (wsDirect && committedDirectWriteId && allRetired && finalRc == NM_V2_OK) {
                    nm_surface::stats.count(nm_surface::Notifications);
                    yoga_ws_once(st->_acceleratorPort, 34u);
                }
                result = finalRc;
                retired = allRetired;
                nm_surface::idle.leave(ticket);
                dispatch_semaphore_signal(ready);
            });
            return;
        }
    }
    // Hand ownership back to the original path. For synchronous writeback
    // the ticket stays live through _finishCommittedShadowWrites below.
    if (!needSyncRetire) nm_surface::idle.leave(ticket);
    const bool pending = wsX185 && _queue && _queue->_nmDispatched &&
                         dispatch_group_wait(_queue->_nmDispatched, DISPATCH_TIME_NOW);
    if (pending && (needSyncRetire || !submittedFence || !st || !st->_dev || !st->_completionQueue)) {
        // A fallback cannot overtake our FIFO sender. This waits only for
        // the dispatch, never the public handler, event or present.
        nm_surface::SubmitDelay orderWait(true);
        dispatch_group_wait(_queue->_nmDispatched, DISPATCH_TIME_FOREVER);
    }
"""

# Private commit ordering waits only for an issued fence. Do not change
# public waitUntilScheduled, capture IPC, or custom completion queues.
SUBMIT_ONLY = r"""            const bool wsDirectSubmit = isWs && nm_surface::compositor(getprogname()) && _deviceState &&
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
        if any(block not in source for block in (GUARD, REGISTER, ROUTE, ASYNC, NOTIFY, ARM, SUBMIT_ONLY)):
            raise ValueError("partial NativeMetal flow adapter")
        return
    marker = '#include "NativeMetalXR10.h"'
    source = once(source, marker, "#include <chrono>\n#include <condition_variable>\n#include <cstring>\n" + marker)
    marker = "@interface NMV2CommandQueue : NMV2Object <MTLCommandQueue> {"
    source = once(source, marker, HELPERS + "\n" + marker)
    marker = "    BOOL _submitExecuting;"
    source = once(source, marker, """    dispatch_queue_t _nmRetireLane, _nmDeliveryLane;
    dispatch_group_t _nmDispatched;
""" + marker)
    marker = "    BOOL _submitDone;"
    source = once(source, marker, "    std::shared_ptr<nm_surface::Observation> _nmNotification;\n" + marker)
    marker = "        NMV2ThreadPtrScope cbScope(&tNMV2ActiveScheduledCB, (__bridge const void *)self);"
    source = once(source, marker, marker + "\n" + NOTIFY)
    marker = "    // D2-P0.3 / D2-P0.4 / #510: Execute any earlier ordered segments"
    source = once(source, marker, GUARD + "\n" + marker)
    marker = "    if (!hasExistingError && st && st->_dev && _batch &&\n        (tailExplicitShadowSyncs.count"
    source = once(source, marker, REGISTER + "\n" + marker)
    marker = "        if (_scheduledHandlers.count == 0) {\n            _schedHandlersSealed = YES;"
    source = once(source, marker, ARM + marker)

    # Reuse the upstream retirement body and existing absolute timeout. No
    # ownership is transferred until both workers and the semaphore exist.
    # Leave the sync path intact, including its local lease resets.
    begin = "    if (needSyncRetire) {\n"
    end = "        if (st && st->_completionQueue) {\n            [st _dispatchCompletion:^{"
    i = source.index(begin)
    j = source.index(end, i)
    original = source[i+len(begin):j]
    wait = "            const int32_t wrc = nm_v2_wait_fence(st->_dev, submittedFence, remainingWaitNs());"
    body = once(original, wait, """            const int32_t wrc = self->_nmNotification
                ? self->_nmNotification->observe(submittedFence, remainingWaitNs(), [&](uint64_t left) {
                    return nm_v2_wait_fence(st->_dev, submittedFence, left);
                })
                : nm_v2_wait_fence(st->_dev, submittedFence, remainingWaitNs());""")
    body = once(body, "            tailDirectLeaseId = 0ULL;\n", "")
    body = once(body, "            tailReservationsHeld = NO;\n", "")
    body = once(body, "        if (tailDirectLeaseId != 0ULL && st) {", """        if (!st->_dev) {
            finalRc = NM_V2_ERR_BACKEND;
            allRetired = NO;
        }
        if (tailDirectLeaseId != 0ULL && st) {""")
    fallback = once(original, wait, "            nm_surface::SubmitDelay syncWait(wsX185);\n" + wait)
    source = (source[:i] + ROUTE + indent(body, "        ") + ASYNC + begin + fallback +
              "        nm_surface::idle.leave(ticket);\n" + source[j:])
    marker = "if (sDirectWaitEnabled && coalescedFollowers.count == 0"
    source = once(source, marker, "if (!pending && !_nmNotification && sDirectWaitEnabled && coalescedFollowers.count == 0")
    # Read-only and opaque GPU tails behind a pending completion must not
    # park rt-submit. Chain only the enqueue onto the same private sender.
    marker = "            [st _dispatchCompletion:^{"
    i = source.index(marker, source.index("            const BOOL armedDirectWait = canDirectWait;"))
    j = source.index("            }];\n        } else {", i)
    source = source[:i] + "            dispatch_block_t finishDirect = ^{" + source[i+len(marker):j] + """            };
            if (pending) {
                dispatch_group_async(_queue->_nmDispatched, _queue->_nmDeliveryLane, ^{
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

    # The Yoga display consumes color and resolve attachments via IOMFB.
    # No CAMetalDrawable is presented. Pass the role of this *write* from
    # the encoder, including a later change to the color store action.
    # A texture's declared usage alone does not identify a blit destination.
    marker = "nm_v2_is_ws_linear_iosurface_write(__unsafe_unretained NMV2Texture *tex)"
    source = once(source, marker, marker[:-1] + ", BOOL colorTarget)")
    marker = """static inline void nm_v2_append_texture_accesses(std::vector<NMV2CmdPhysAccess> &out,
                                                 __unsafe_unretained NMV2Texture *tex,
                                                 BOOL isWrite)"""
    source = once(source, marker, marker[:-1] + ", BOOL colorTarget = NO)")
    source = once(source, "isWrite && nm_v2_is_ws_linear_iosurface_write(tex);",
                  "isWrite && nm_v2_is_ws_linear_iosurface_write(tex, colorTarget);")
    for args in ("passAccesses, colorTextures[i], writesColor",
                 "passAccesses, resolveTextures[i], YES", "acc, rtex, YES", "acc, ctex, YES"):
        call = "nm_v2_append_texture_accesses(" + args
        source = source.replace(call + ");", call + ", YES);")

    # Keep upstream's capture handling for replayd, non-display writes
    # and all non-Yoga formats. Inspect the surface, not per-plane pitch
    # or base addresses (which can be implicit on macOS).
    marker = "    if (isWs && IOSurfaceIsInUse(base->_iosurface)) return NO;"
    source = once(source, marker, marker + """
    if (isWs && nm_surface::compositor(getprogname())) {
        NMV2DeviceState *st = nm_v2_state(base->_device);
        if (st && st->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID) {
            const bool b3a8 = fourcc == 0x62336138u;
            if (b3a8 && colorTarget && base->_layout == NM_LAYOUT_LINEAR &&
                !tex->_gpuReadOnly && !tex->_isImmutableGpuRo &&
                IOSurfaceGetWidth(base->_iosurface) == 2944 &&
                IOSurfaceGetHeight(base->_iosurface) == 1840 &&
                IOSurfaceGetPlaneCount(base->_iosurface) == 2) {
                yoga_ws_once(st->_acceleratorPort, 46u);
                return NO;
            }
            yoga_ws_once(st->_acceleratorPort, b3a8 ? 62u : 63u);
        }
    }""")

    # 7b8620cb already selects 96 MiB total on 20+ GiB UMA machines.
    # WindowServer can allocate and recycle up to 16 MiB per BO but the
    # pop path still hard-codes 4 MiB. Leave ordinary app reuse unchanged.
    marker = "    if (alignedBytes == 0ULL || alignedBytes > kNMV2TransientPoolMaxBoBytes) return nil;"
    source = once(source, marker, """    const uint64_t popLimit = nm_v2_is_window_server_proc()
        ? nm_v2_transient_pool_max_bo_bytes() : kNMV2TransientPoolMaxBoBytes;
    if (alignedBytes == 0ULL || alignedBytes > popLimit) return nil;""")

    # 155 timed only post-commit callbacks, missing fence waits on the
    # submitter itself and the shadow/UBO handoff path.
    marker = "            (void)nm_v2_wait_fence(st->_dev, capFence, nm_v2_fence_wait_timeout_ns());"
    source = once(source, marker, """            if (wsX185) yoga_ws_once(st->_acceleratorPort, 45u);
            nm_surface::SubmitDelay captureWait(wsX185);
""" + marker)
    marker = "                            segWaitRc = nm_v2_wait_fence(st->_dev, segFence, remainingWaitNs());"
    source = once(source, marker, "                            nm_surface::SubmitDelay splitWait(wsX185);\n" + marker)
    marker = "    if (runInline) {\n        NMV2DeviceState *st = commitSt;"
    source = once(source, marker, marker + """
        if (st && st->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID && nm_surface::compositor(getprogname()))
            yoga_ws_once(st->_acceleratorPort, 56u);""")
    path.write_bytes(source.encode())
