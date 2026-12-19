// SPDX-License-Identifier: MIT
// Appended to the pinned NativeAdrenoPublish.cpp, where g.lock serializes
// submission, recovery and the completion of cache maintenance. Keep the
// hardware fence queries unchanged for IRQ watches and other GPU clients.
//
// True is a coherent snapshot, not permission to display. Compare its software
// prefix to the request's original fence with signed modular arithmetic. Drop
// the request if either epoch changes. Never consume outputs on false.
static bool yoga_adreno_snapshot(uint32_t *submitted, uint32_t *retired,
                                 uint32_t *epoch, uint32_t *fault,
                                 const uint64_t *key, uint64_t *generation) {
    if (!submitted || !retired || !epoch || !fault || !g.published ||
        !g.lock || !g.submit || !g.ring || !IOLockTryLock(g.lock)) return false;

    uint32_t issued=0, prefix=0, rings[2]={};
    bool known=!g.submit->poisoned() && !g.ring->poisoned() &&
        g.submit->softwareFenceStatus(&issued, &prefix, rings);
    thread_call_t kick=nullptr;
    // A missed interrupt must not hold a ready frame until the 500 ms
    // hangcheck. Reuse the normal asynchronous pass only if the CP is
    // strictly ahead. A pass already doing unlocked maintenance will
    // publish its own result. Never wait for it from the display workloop.
    // Only the fence timer can request a missed-IRQ pass. The per-frame
    // identity reads are side-effect free, including under unrelated work.
    if (known && !generation && issued != prefix && !g.retire_in_flight) {
        uint32_t hardwareIssued=0, hardwarePrefix=0;
        known=g.submit->fenceProgress(&hardwareIssued, &hardwarePrefix, nullptr);
        if (known && int32_t(hardwarePrefix-prefix)>0) {
            if (g.wake_lock && g.fence_call) kick=g.fence_call;
            else known=false;
        }
    }
    if (known) {
        *submitted=issued;
        *retired=prefix;
        *epoch=g.submit->recoveryEpoch();
        *fault=g.fault_epoch;
        // recordSurfaceWrites runs as part of the same serialized submission.
        // Take the generation AND the prefix before releasing g.lock. Never
        // try to resolve an IOSurface or pin a page under the submit lock.
        if (generation)
            *generation=key?g.submit->querySurfaceGen(key[0],key[1],key[2],key[3]):0;
    }
    IOLockUnlock(g.lock);
    // Like native_adreno_gpu_interrupt, the pass belongs to the singleton
    // publisher. It is allocated once and lives for the system's lifetime.
    if (kick) (void)thread_call_enter(kick);
    return known;
}

extern "C" bool yoga_adreno_retirement(uint32_t *submitted, uint32_t *retired,
                                       uint32_t *epoch, uint32_t *fault) {
    return yoga_adreno_snapshot(submitted,retired,epoch,fault,nullptr,nullptr);
}

extern "C" bool yoga_adreno_capture(const uint64_t *key, uint32_t *prefix, uint64_t *generation) {
    if (!prefix || !generation) return false;
    return yoga_adreno_snapshot(prefix,prefix+1,prefix+2,prefix+3,key,generation);
}
