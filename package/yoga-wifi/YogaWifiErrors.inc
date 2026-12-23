// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by X1EWifi.cpp. Store direction, request number and errno only.
// Never pass an Apple80211 buffer or an address into the recorder.
uint32_t stationDetail[5]{};
uint32_t closeCount, transportEvent;
enum ControlEvent : unsigned {
    AttachError=1, ReceiveError, SendError, SocketClosed, FailedConnectClose, StaleOwner
};

// The disconnect callback supplies no exit status. Preserve the preceding
// transport failure for this owner, without attributing the close to it.
void controlEvent(ControlEvent event, int error=0, unsigned preceding=0) {
    const unsigned flags = __atomic_load_n(stationDetail, __ATOMIC_ACQUIRE);
    const unsigned word = (event << 24) | (flags << 16) | (preceding << 8) | unsigned(error);
    __atomic_store_n(&transportEvent, word, __ATOMIC_RELEASE);
}

void controlFailure(ControlClient *client, ControlEvent event, int error) {
    __atomic_store_n(&client->lastFailure, (event << 8) | unsigned(error), __ATOMIC_RELAXED);
    controlEvent(event, error);
}

// Keep up to 64 distinct errors. en0 may precede the station
// worker, so neither updates nor snapshots take its control socket lock.
// Each slot packs a request ordinal, 16-bit hit count and 24-bit key.
uint64_t failures[64]{};
// Separate sets keep both refused requests and the donor's accepted but
// unimplemented SETs visible even after the GET table has rolled over.
using SetTable = uint64_t[32];
SetTable setFailures{}, ignoredSets{};
uint32_t errorSequence;
uint32_t failureWord(uint64_t entry) {
    const unsigned hits = (entry >> 24) & 0xffffu;
    return (uint32_t(entry) << 8) | (hits > 255 ? 255 : hits);
}

// Real errors outrank ENOENT in both views and when choosing an eviction.
// Within each group prefer recent events, or hit count then recency.
uint64_t failureRank(uint64_t entry, bool byHits=false) {
    const uint64_t priority = entry && uint8_t(entry) != ENOENT;
    const uint64_t hits = byHits ? (entry >> 24) & 0xffffu : 0;
    return (priority << 40) | (hits << 24) | (entry >> 40);
}

void failureSummary(uint32_t *out) {
    uint64_t latest[3]{}, common[3]{};
    for (auto &slot : failures) {
        const auto value = __atomic_load_n(&slot, __ATOMIC_RELAXED);
        if (!value) continue;
        uint64_t recent = value, frequent = value;
        for (int i=0; i<3; i++) {
            if (failureRank(recent) > failureRank(latest[i])) {
                auto old = latest[i]; latest[i] = recent; recent = old;
            }
            if (failureRank(frequent,true) > failureRank(common[i],true)) {
                auto old = common[i]; common[i] = frequent; frequent = old;
            }
        }
    }
    for (unsigned i=0; i<3; i++) {
        out[i] = failureWord(latest[i]);
        out[i+3] = failureWord(common[i]);
    }
    out[6] = __atomic_load_n(&closeCount, __ATOMIC_RELAXED);
    out[7] = __atomic_load_n(&transportEvent, __ATOMIC_ACQUIRE);
}

void recentSets(const SetTable &table, uint32_t *out) {
    uint64_t latest[3]{};
    for (const auto &slot : table) {
        uint64_t word = __atomic_load_n(&slot, __ATOMIC_RELAXED);
        for (auto &entry : latest) {
            if (word > entry) {
                const auto previous = entry;
                entry = word;
                word = previous;
            }
        }
    }
    for (unsigned i=0; i<3; ++i) out[i] = failureWord(latest[i]);
}

template <size_t N>
void recordOutcome(uint64_t (&table)[N], bool set, int32_t type, int error) {
    // Out-of-range types use a reserved number instead of aliasing a real GET.
    const uint32_t code = uint32_t(type) < 0x7fffu ? uint32_t(type) : 0x7fffu;
    const uint32_t key = (uint32_t(set) << 23) | (code << 8) | uint8_t(error);
    for (;;) {
        auto *slot = table;
        uint64_t old = UINT64_MAX;
        unsigned hits = 1;
        for (auto &s : table) {
            const auto value = __atomic_load_n(&s, __ATOMIC_RELAXED);
            if (!value || (value & 0xffffffu) == key) {
                slot = &s;
                old = value;
                hits += (value >> 24) & 0xffffu;
                break;
            }
            if (failureRank(value) < failureRank(old)) { slot = &s; old = value; }
        }
        if (error == ENOENT && old && uint8_t(old) != ENOENT) return;
        const auto stamp = uint64_t(__atomic_add_fetch(&errorSequence, 1u, __ATOMIC_RELAXED)) << 40;
        const auto next = stamp | (uint64_t(hits < 65536 ? hits : 65535) << 24) | key;
        if (__atomic_compare_exchange_n(slot, &old, next, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
    }
}

void recordFailure(bool set, int32_t type, int error) {
    recordOutcome(failures, set, type, error);
    if (set) recordOutcome(setFailures, true, type, error);
}
