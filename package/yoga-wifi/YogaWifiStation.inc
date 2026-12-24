// SPDX-License-Identifier: BSD-2-Clause-Patent
// Inside X1EWifi.cpp. gControlLock serializes framework power commands
// with worker retries. No socket sends or Apple events under that lock.
bool powerWanted = true, powerApplied, enableQueued, interfaceAnnounced;
unsigned enableTries;
uint64_t nextEnable;

// The Ath12k worker calls scan_done both after taking a BSS snapshot and
// after a cancelled or timed-out request. Only the former increments scans.
// Never turn an acknowledgement into a fresh 60-second result lease.
uint32_t observedScans;
bool scanAck;
void evScanDone() {
    uint32_t serial = nw_wifi_stats.scans;
    if (serial == observedScans) scanAck = true;
    observedScans = serial;
}

void stationPublish(unsigned index, uint32_t value) {
    __atomic_store_n(&stationDetail[index], value, __ATOMIC_RELEASE);
}

void resetDiscovery() {
    if (!gControlClient) return;
    gControlClient->scanGeneration = gControlClient->scanDeadline = 0;
    gControlClient->expires = 0;
    gControlClient->completed = false;
    gControlClient->probes = 0;
    gControlClient->nextProbe = 0;
}

// nw_wifi_power() only queues a request. Submit a real ON at the API
// boundary when possible so the next nw_wifi_step() can apply it. A pending
// teardown must drain first. GET 19 only reports the confirmed state.
void queueEnable(uint64_t now) {
    nw_wifi_power(1);
    enableQueued = true;
    ++powerRequests;
    nextEnable = now + (1000u << enableTries++);
}

void stationPower(bool on) {
    IOLockLock(gControlLock);
    powerWanted = on;
    // An earlier ON may be awaiting the worker. Repeated ONs cannot
    // discard the receipt for that request and enqueue another one.
    if (!on || (!powerApplied && !enableQueued)) {
        enableTries = 0;
        enableQueued = false;
        nextEnable = 0;
        resetDiscovery();
        if (!on) {
            __atomic_store_n(&powerApplied, false, __ATOMIC_RELEASE);
            nw_wifi_power(0); // cancels pending UI work too
        } else if ((__atomic_load_n(&stationDetail[0], __ATOMIC_ACQUIRE) & 2u) &&
                   !nw_wifi_teardown_pending()) {
            queueEnable(pNowMs());
        }
    }
    IOLockUnlock(gControlLock);
}

// Only count datagrams delivered to the current owner. INFO is answered
// even while powered off. SCAN can fail after SCAN_REQUEST was delivered.
int ctlSend(void *, uint64_t session, const void *bytes, size_t length) {
    int result = controlSocketSend(session, bytes, length);
    nw_control_view v;
    if (result || nw_control_decode(bytes, length, &v)) return result;
    const auto &h = v.header;
    IOLockLock(gControlLock);
    auto *c = gControlClient;
    if (c && c->session == session && h.session == session) {
        // Each byte is 0 if unseen, otherwise NW_CONTROL_* status + 1.
        const uint32_t code = uint32_t(h.status + 1);
        unsigned shift = 32;
        switch (h.operation) {
        case NW_CONTROL_INFO:
            c->info = !h.status;
            if (!c->info) c->announced = false;
            shift = 0;
            break;
        case NW_CONTROL_SCAN_REQUEST:
            ++scanRequests;
            break;
        case NW_CONTROL_SCAN:
            shift = 8;
            break;
        case NW_CONTROL_SCAN_STARTED:
            if (powerApplied && !h.status && h.generation) {
                c->scanGeneration = h.generation;
                c->scanDeadline = 0;
            }
            break;
        case NW_CONTROL_JOIN_REQUEST:
        case NW_CONTROL_DISCONNECT_REQUEST:
        case NW_CONTROL_POWER_REQUEST:
            c->scanGeneration = 0;
            break;
        case NW_CONTROL_SCAN_DONE:
            shift = 16;
            if (powerApplied && c->info && c->scanGeneration && c->scanGeneration == h.generation) {
                c->completed = !h.status;
                if (h.status) scanAck = true;
                c->scanGeneration = 0;
            }
            break;
        }
        if (shift < 32)
            controlCodes = (controlCodes & ~(255u << shift)) | (code << shift);
    }
    IOLockUnlock(gControlLock);
    return result;
}

// Run after nw_wifi_step. ready() alone sets IDLE, even after a failed
// enable. Require an actual drained request and the registered channel set.
void stationStep(uint64_t now, nw_wifi_status &st) {
    IOLockLock(gControlLock);
    nw_wifi_status_get(&st);
    const bool primary = nw_wifi_stats.stage == 4 && st.channels;
    bool pending = nw_wifi_teardown_pending();
    const bool wasOn = powerApplied;
    bool applied = wasOn;
    if (enableQueued && !pending) {
        enableQueued = false;
        applied = st.state != NW_STA_OFF;
    }
    if (!primary || !powerWanted || st.state == NW_STA_OFF) {
        applied = false;
    }
    if (wasOn && !applied) {
        resetDiscovery();
        enableTries = 0;
        nextEnable = now + 1000;
    }
    if (primary && powerWanted && !applied && !pending && now >= nextEnable && enableTries < 6) {
        queueEnable(now);
        pending = true;
        wifiWake();
    }
    auto *c = gControlClient;
    bool ready = c && c->info && applied;
    // A failed/cancelled scan may supply only an Ath12k acknowledgement.
    // Allow time for a late SCAN_DONE (normal six-GHz sweep >12s), but
    // never let a missing completion permanently suppress further probes.
    if (ready && c->scanGeneration) {
        if (!c->scanDeadline) c->scanDeadline = now + 40000;
        if (now >= c->scanDeadline && st.state == NW_STA_IDLE) {
            c->scanGeneration = 0;
            scanAck = true;
        }
    }
    const bool completed = ready && c->completed;
    const bool ack = scanAck;
    scanAck = false;
    if (completed) {
        // Retain the last good snapshot across failed refreshes. Start the
        // next sweep before the 60 s Apple age limit, allowing a full band
        // scan on either side. Only successful completions reset the budget.
        c->completed = false;
        c->probes = 0;
        c->expires = now + 60000;
        c->nextProbe = now + 35000;
    }
    if (ready && !pending && !c->scanGeneration && st.state == NW_STA_IDLE &&
        now >= c->nextProbe && c->probes < 4) {
        // A full scan can outlast the 12 s UI timeout. Do not submit a
        // second request over the first or disturb an in-progress join.
        int r = nw_wifi_scan(nullptr, 0);
        if (!r) wifiWake();
        ++c->probes;
        c->nextProbe = now + 20000;
        controlCodes = (controlCodes & 0xffffffu) | (uint32_t(-r) << 24);
        if (r == -100) { // Linux -ENETDOWN: radio.enabled differs from IDLE
            applied = ready = false;
            resetDiscovery();
            if (nextEnable < now + 1000) nextEnable = now + 1000;
        }
    }
    __atomic_store_n(&powerApplied, applied, __ATOMIC_RELEASE);
    // Driver presence and RF power are different states. A new control
    // owner can come up after airportd's initial OFF. Announce the link
    // to the station even in that case, without forcing the radio on.
    const bool first = primary && !pending && gEthAttached && !interfaceAnnounced;
    const bool newOwner = primary && c && c->info && !c->announced;
    if (first) interfaceAnnounced = true;
    if (newOwner) c->announced = true;
    // The authorized network retains age zero in nw_wifi_bss_get().
    const bool scanned = ready && c->expires && (now < c->expires || st.state == NW_STA_UP);
    stationPublish(0, (powerWanted ? 1u : 0u) | (primary ? 2u : 0u) |
                      (applied ? 4u : 0u) | (c && c->info ? 8u : 0u) |
                      (c && c->scanGeneration ? 16u : 0u) | (scanned ? 32u : 0u) |
                      (pending ? 64u : 0u));
    stationPublish(1, powerRequests);
    stationPublish(2, scanRequests);
    stationPublish(3, controlCodes);
    stationPublish(4, nw_wifi_stats.bss_seen);
    publish(8, (c ? 1u : 0u) | (__atomic_load_n(&gMsiAttached, __ATOMIC_ACQUIRE) ? 2u : 0u));
    publish(0, ready && st.state == NW_STA_UP ? 7u : scanned ? 6u : 5u);
    IOLockUnlock(gControlLock);
    // Coalesce an adoption retry with this tick's own availability and
    // cache notifications. No KEV or re-entry into the user client under lock.
    if (gEthAttached) yoga_wifi_announce(first || newOwner, scanned && !completed);
    // Listeners which came up after initial OFF also need the actual
    // radio state. Announce once per INFO owner, never synthesize ON.
    if ((wasOn != applied || newOwner) && gEthAttached) x1e_a80211_power_changed();
    if (completed) x1e_a80211_scan_done();
    else if (ack) yoga_wifi_scan_ack();
}
