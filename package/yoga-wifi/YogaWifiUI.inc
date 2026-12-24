// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside X1EApple80211.cpp. Numeric observations only, never
// identifiers, request bodies, signal strength, addresses or key material.
enum { Ioctl, Client, Scans, Reads, Records, Expired, Available, ScanDone,
       AssocDone, Posted, Joins, JoinError, JoinResult, ReadError,
       SetOff, SetOn, CapsReads, ScanError,
       PowerBsd, PowerClient, PowerDenied, PowerInvalid, PowerReads, PowerReadStatus,
       PowerWriteStatus, PowerEventStatus, PowerEvents,
       AirportReads, AirportNodes, CacheStatus, CachePosts, NssReads, NssValue, UiFields };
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
    case kEvScanCacheUpdated:
        setUi(CacheStatus, error+1);
        if (!error) countUi(CachePosts);
        break;
    case kEvScanDone:
        setUi(ScanDone, error+1);
        if (!error) countUi(Posted);
        break;
    case kEvAssocDone: setUi(AssocDone, error+1); break;
    }
}

// Apple80211 GETs before SCAN_REQ. The trace describes the handler's
// input and reply kind. It cannot assert that a user descriptor accepted it.
enum ReplyKind : unsigned { NoReply, Scalar, RawWord, VersionValue, ParentName, EmptyStats };
uint32_t preScanGets[5]{};
uint32_t setCount, scanHints;

void observeSet(int type) {
    __atomic_fetch_add(&setCount, 1u, __ATOMIC_RELAXED);
    // Background, clear cache, P2P, offload mode/request, AWDL piggyback,
    // suppression, scan control and abort. None is an alias for SET 10/86.
    static constexpr int commands[] = {47, kScanCacheClear, 93, 176, 193, 211, 267, 360, kAbortScan};
    for (unsigned i=0; i<sizeof(commands)/sizeof(commands[0]); ++i) {
        if (type == commands[i]) {
            __atomic_fetch_or(&scanHints, 1u << i, __ATOMIC_RELAXED);
            break;
        }
    }
}

void observeGet(unsigned index, uint32_t bytes, ReplyKind kind, int error) {
    const unsigned status = uint8_t(error + 1) | ((bytes < 4095 ? bytes : 4095) << 8) |
        (unsigned(error ? NoReply : kind) << 20);
    auto *p = &preScanGets[index];
    uint32_t old = __atomic_load_n(p, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(p, &old, status | ((old + (1u<<24)) & 0xff000000u),
                                        false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

// The radio exposes a regulatory country, not an Apple locale number.
// Only map unambiguous countries. Never program the regulatory domain.
unsigned stationLocale() {
    char cc[3];
    country(cc);
    if (cc[0]=='U' && cc[1]=='S') return 1; // FCC
    if (cc[0]=='J' && cc[1]=='P') return 3; // Japan
    if (cc[0]=='K' && cc[1]=='R') return 4; // Korea
    if (cc[0]=='I' && cc[1]=='D') return 7; // Indonesia
    return 0; // APPLE80211_LOCALE_UNKNOWN
}

int preScanReply(apple80211req &rq, const nw_wifi_status &st, uint8_t *zeroed, uint32_t capacity) {
    const unsigned bytes = rq.req_len;
    const int type = rq.req_type;
    // GET 353 is the current link's stream count, not MAX_NSS_FOR_AP
    // or a capability. apple80211_nss_data is version, u8 nss, padding.
    // Writing the second LE word zero-extends the measured byte.
    const uint32_t value = type == kMcs ? (st.state == NW_STA_UP ? st.mcs : 0u) :
                           type == kNss ? (st.state == NW_STA_UP ? st.nss : 0u) :
                           type == kLocale ? stationLocale() : 0u;
    // en0 is the physical station. It has role zero and no parent.
    // In particular do not report the donor's awdl0 role 6 or parent en0.
    const unsigned index = type == kVirtualRole ? 0 : type == kVirtualParent ? 1 :
                           type == kPowerDebug ? 2 : type == kLocale ? 3 : 4;
    const uint32_t pair[2] = {1, value};
    ReplyKind kind;
    int error = 0;
    if (!bytes) {
        kind = Scalar;
        rq.req_val = int32_t(value);
    } else {
        const void *src = zeroed;
        unsigned length;
        if (type == kVirtualParent) {
            kind = ParentName;
            length = 16;
        } else if (type == kPowerDebug) {
            // Caller-sized private record (1288 on Ventura, 2600 observed
            // on 27.3). No Apple debug counters are available from Ath12k.
            // Send an empty record, never the request bytes or GET 19.
            kind = EmptyStats;
            length = capacity;
        } else if (bytes <= sizeof value) {
            kind = RawWord;
            src = &value;
            length = sizeof value;
        } else {
            kind = VersionValue;
            src = pair;
            length = sizeof pair;
        }
        if (length < rq.req_len) rq.req_len = length;
        error = copy_out(rq, src, rq.req_len);
    }
    if (type == kNss) {
        countUi(NssReads);
        setUi(NssValue, (value << 8) | uint8_t(error+1));
    } else {
        observeGet(index, bytes, kind, error);
    }
    return error;
}

// A type-3 read of held results is synchronous. Only defer an event if
// a live request is being answered from cache to protect an ongoing join.
enum : unsigned { Idle, Cached, OnAir };
void resetCursor() { __atomic_store_n(&gScanCursor, 0u, __ATOMIC_RELEASE); }

// 26C5035r creates an initially unavailable device for each airportd.
// A capabilities read by some other client can precede that device.
// Replay only on the first successful GET19 of the new daemon, not on
// every poll. Neither the PID nor the process name goes into the log.
void announceToAirportd() {
    static int lastPid;
    const int pid = proc_selfpid();
    if (pid <= 0) return;
    if (__atomic_load_n(&lastPid, __ATOMIC_ACQUIRE) != pid) {
        char name[32] = {};
        proc_selfname(name, sizeof name);
        if (strcmp(name, "airportd")) return;
        if (__atomic_exchange_n(&lastPid, pid, __ATOMIC_ACQ_REL) != pid) {
            countUi(AirportNodes);
            x1e_a80211_driver_available();
            if (yoga_wifi_ready(true))
                post_event(kEvScanCacheUpdated, nullptr, 0);
        }
    }
    countUi(AirportReads);
}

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
