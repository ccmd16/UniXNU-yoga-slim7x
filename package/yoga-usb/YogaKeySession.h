// SPDX-License-Identifier: MIT
#pragma once
// Selector numbers from UniXNU/AppleKeyStoreState 309cf58 (macOS).
// There is no SEP or registered software keybag provider on this board.
// The client can establish a connection and report absence, never an
// unlocked state, a system handle, a key operation or an assertion.
struct YogaKeySession {
    enum Result { Connected, Invalid, Missing, Unsupported, NotReady };
    bool connected = false;

    Result request(uint32_t selector, uint32_t in, uint32_t out,
                   bool hasInput, bool hasOutput, bool hasPayload) {
        if ((in && !hasInput) || (out && !hasOutput)) return Invalid;
        if (!selector) {
            if (hasPayload || in || out) return Invalid;
            __atomic_store_n(&connected, true, __ATOMIC_RELEASE);
            return Connected;
        }
        if (!__atomic_load_n(&connected, __ATOMIC_ACQUIRE)) return NotReady;
        switch (selector) {
        case 14: // system bag
            return !in && out == 1 ? Missing : Invalid;
        case 7: // lock state
            return in == 1 && out == 1 ? Missing : Invalid;
        case 17: case 35: // device or session state
            return in <= 1 && !out ? Missing : Invalid;
        case 23: // bag UUID
            return in == 1 && !out ? Missing : Invalid;
        case 10: case 11:
            return NotReady;
        default:
            return Unsupported;
        }
    }
};

// Best-effort pacing of repeated opens from one caller. A collision can
// only reset a burst. No task references, sleeping locks or cached verdicts.
struct YogaOpenPacer {
    uint64_t slots[32] = {};
    bool burst(uint32_t pid, uint64_t us) {
        if (!pid) return false;
        uint64_t *slot = slots + pid % 32;
        // Full pid, low 28 bits of a one-second epoch, saturating count.
        const uint64_t key = (uint64_t(pid) << 32) | (((us / 1000000) & 0xfffffff) << 4);
        uint64_t old = __atomic_load_n(slot, __ATOMIC_RELAXED);
        for (unsigned i = 0; i < 4; ++i) {
            const unsigned n = (old >> 4) == (key >> 4) ? old & 15 : 0;
            const uint64_t next = key | (n == 15 ? 15 : n + 1);
            if (__atomic_compare_exchange_n(slot, &old, next, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                return n >= 8;
        }
        return false;
    }
};
