// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside X1EApple80211.cpp. Numeric observations only, never
// identifiers, request bodies, signal strength, addresses or key material.
enum { Ioctl, Client, Scans, Reads, Records, Expired, Available, ScanDone,
       AssocDone, Posted, Joins, JoinError, JoinResult, ReadError,
       SetOff, SetOn, CapsReads, ScanError,
       PowerBsd, PowerClient, PowerDenied, PowerInvalid, PowerReads, PowerReadStatus,
       PowerWriteStatus, PowerEventStatus, PowerEvents, UiFields };
uint32_t ui[UiFields];

void countUi(unsigned i) { __atomic_fetch_add(ui+i, 1u, __ATOMIC_RELAXED); }
void setUi(unsigned i, unsigned v) { __atomic_store_n(ui+i, v, __ATOMIC_RELAXED); }

// Count both accepted requests and pre-dispatch refusals. Record only
// transport, buffer length and errno. Never look inside denied input.
uint32_t powerStatus(uint32_t bytes, int error) {
    return ((bytes > 65535u ? 65535u : bytes) << 8) | ((uint32_t(error)+1u) & 255u);
}

void powerResult(bool client, uint32_t bytes, int error, bool denied) {
    countUi(client ? PowerClient : PowerBsd);
    if (denied) countUi(PowerDenied);
    else if (error) countUi(PowerInvalid);
    setUi(PowerWriteStatus, powerStatus(bytes,error) | (client ? (1u << 24) : 0u));
}

void eventUi(unsigned code, int error) {
    switch (code) {
    case kEvPowerChanged:
        setUi(PowerEventStatus, error+1);
        if (!error) countUi(PowerEvents);
        break;
    case kEvDriverAvailable: setUi(Available, error+1); break;
    case kEvScanDone:
        setUi(ScanDone, error+1);
        if (!error) countUi(Posted);
        break;
    case kEvAssocDone: setUi(AssocDone, error+1); break;
    }
}

// A type-3 read of held results is synchronous. Only defer an event if
// a live request is being answered from cache to protect an ongoing join.
enum : unsigned { Idle, Cached, OnAir };
void resetCursor() { __atomic_store_n(&gScanCursor, 0u, __ATOMIC_RELEASE); }

void cached_scan_done(thread_call_param_t, thread_call_param_t) {
    unsigned cached = Cached;
    if (__atomic_compare_exchange_n(&gScanning, &cached, Idle, false, __ATOMIC_ACQ_REL,
                                   __ATOMIC_RELAXED) && yoga_wifi_ready())
        post_event(kEvScanDone, nullptr, 0);
}

int cachedScan() {
    resetCursor();
    if (!gCachedScan) return ENOMEM;
    unsigned idle = Idle;
    if (__atomic_compare_exchange_n(&gScanning, &idle, Cached, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_RELAXED)) {
        uint64_t at;
        clock_interval_to_deadline(2000, kMillisecondScale, &at);
        thread_call_enter_delayed(gCachedScan, at);
    }
    return 0;
}

int scanResult(apple80211req &rq, scan_result &out, nw_wifi_channel *channels) {
    if (!yoga_wifi_powered()) return ENETDOWN;
    // Ath12k owns the snapshot independently of the control socket.
    // The donor ABI accepts short prefixes. copy_out bounds the write.
    nw_bss_info b;
    const int count = nw_wifi_bss_count();
    unsigned cursor = __atomic_load_n(&gScanCursor, __ATOMIC_ACQUIRE);
    for (unsigned i = cursor; count > 0 && i < unsigned(count); ++i) {
        if (nw_wifi_bss_get(int(i), &b)) break;
        if (sheng_wifi_held_stale(b.age_ms)) {
            countUi(Expired);
            continue;
        }
        fill_result(out, b, rq.req_len, channels,
                    nw_wifi_channels_get(channels, NW_WIFI_CHANNELS_MAX, nullptr));
        if (rq.req_len > sizeof out) rq.req_len = sizeof out;
        int error = copy_out(rq, &out, sizeof out);
        if (!error)
            __atomic_compare_exchange_n(&gScanCursor, &cursor, i+1, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
        return error;
    }
    resetCursor();
    return EIO; // Apple80211 end of enumeration
}
