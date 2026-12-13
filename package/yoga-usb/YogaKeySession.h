// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stddef.h>
#include <stdint.h>

// Development software-compatibility AppleKeyStore protocol derived from
// UniXNU/AppleKeyStoreState (commit 58e5461 / 309cf58).
//
// Answers state queries truthfully for a development board without a Secure
// Enclave: no hardware keybag, unlocked (sls=0 on macOS), unlocked since boot,
// and deterministic software key wrap/unwrap keyed from IOPlatformUUID so
// keychain items persist across boots. Offers NO hardware key protection.
struct YogaKeySession {
    enum Result {
        Success,
        System,
        LockState,
        DeviceState,
        Generation,
        Wrap,
        Unwrap,
        BagUuid,
        Invalid,
        Unsupported,
        NotReady,
    };

    static constexpr uint32_t kSelHandshake = 0;
    static constexpr uint32_t kSelLockState = 7;
    static constexpr uint32_t kSelWrapKey = 10;
    static constexpr uint32_t kSelUnwrapKey = 11;
    static constexpr uint32_t kSelGetSystem = 14;
    static constexpr uint32_t kSelDeviceState = 17;
    static constexpr uint32_t kSelBagUuid = 23;
    static constexpr uint32_t kSelExtendedDeviceState = 35;
    static constexpr uint32_t kSelGeneration = 40;
    static constexpr uint32_t kSelCacheFlow = 160;

    static constexpr uint64_t kUnlockedSinceBoot = 4;
    static constexpr uint32_t kStateFlags = 4;
    // macOS expects sls=0 (unlocked); sls=3 is iPadOS-only "no passcode" and
    // makes macOS coreauthd reject authentication with an empty-passcode error.
    static constexpr uint32_t kDefaultLockState = 0;
    static constexpr uint64_t kSystemHandle = 0;
    static constexpr size_t kTagBytes = 8;
    static constexpr size_t kMaxKeyBytes = 256;

    // Per-user macOS session keybags use negative uid handles (< -3; -3 is
    // device_keybag_handle, 0 is system). Return NotFound so LocalAuthentication
    // verifies macOS user passwords through OpenDirectory.
    static bool isPerUserHandle(uint32_t in, uint64_t handle) {
        return in == 1 && static_cast<int32_t>(handle) < -3;
    }

    bool connected = false;

    Result request(uint32_t selector, uint32_t in, uint32_t out,
                   bool hasInput, bool hasOutput, bool hasPayload) {
        if ((in && !hasInput) || (out && !hasOutput)) return Invalid;
        if (selector == kSelHandshake) {
            if (hasPayload || in || out) return Invalid;
            __atomic_store_n(&connected, true, __ATOMIC_RELEASE);
            return Success;
        }
        if (!__atomic_load_n(&connected, __ATOMIC_ACQUIRE)) return NotReady;
        switch (selector) {
        case 4: case 5: case 9: case 12: case 13: case 26: case 27:
        case 55: case 100: case 101: case 102: case kSelCacheFlow:
            return Success;
        case kSelGetSystem:
            return out >= 1 && hasOutput ? System : Invalid;
        case kSelLockState:
            return in >= 1 && out >= 1 && hasInput && hasOutput ? LockState : Invalid;
        case kSelDeviceState:
        case kSelExtendedDeviceState:
            return in <= 1 && !out ? DeviceState : Invalid;
        case kSelGeneration:
            return in == 2 && out == 1 && hasInput && hasOutput ? Generation : Invalid;
        case kSelWrapKey:
            return in == 2 && out == 1 && hasInput && hasOutput ? Wrap : Invalid;
        case kSelUnwrapKey:
            return in == 2 && !out && hasInput ? Unwrap : Invalid;
        case kSelBagUuid:
            return !out ? BagUuid : Invalid;
        default:
            return Unsupported;
        }
    }

    // Self-contained SHA-256 so software key wrap does not depend on when
    // kernel crypto providers register.
    class Sha256 {
        uint32_t h[8] = {
            0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
        };
        uint8_t buffer[64] = {};
        uint64_t total = 0;
        size_t fill = 0;

        static uint32_t rotate(uint32_t v, unsigned n) {
            return (v >> n) | (v << (32 - n));
        }

        void block(const uint8_t *p) {
            static const uint32_t k[64] = {
                0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
                0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
                0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
                0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
                0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
                0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
                0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
                0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
            };
            uint32_t w[64];
            for (unsigned i = 0; i < 16; ++i) {
                w[i] = (uint32_t(p[i * 4]) << 24) | (uint32_t(p[i * 4 + 1]) << 16) |
                       (uint32_t(p[i * 4 + 2]) << 8) | uint32_t(p[i * 4 + 3]);
            }
            for (unsigned i = 16; i < 64; ++i) {
                const uint32_t s0 = rotate(w[i - 15], 7) ^ rotate(w[i - 15], 18) ^ (w[i - 15] >> 3);
                const uint32_t s1 = rotate(w[i - 2], 17) ^ rotate(w[i - 2], 19) ^ (w[i - 2] >> 10);
                w[i] = w[i - 16] + s0 + w[i - 7] + s1;
            }
            uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
            uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
            for (unsigned i = 0; i < 64; ++i) {
                const uint32_t s1 = rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25);
                const uint32_t ch = (e & f) ^ ((~e) & g);
                const uint32_t t1 = hh + s1 + ch + k[i] + w[i];
                const uint32_t s0 = rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22);
                const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
                const uint32_t t2 = s0 + maj;
                hh = g; g = f; f = e; e = d + t1;
                d = c; c = b; b = a; a = t1 + t2;
            }
            h[0] += a; h[1] += b; h[2] += c; h[3] += d;
            h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
        }

    public:
        void update(const uint8_t *data, size_t n) {
            total += n;
            while (n) {
                const size_t take = (64 - fill) < n ? (64 - fill) : n;
                for (size_t i = 0; i < take; ++i) buffer[fill + i] = data[i];
                fill += take;
                data += take;
                n -= take;
                if (fill == 64) {
                    block(buffer);
                    fill = 0;
                }
            }
        }

        void final(uint8_t out[32]) {
            const uint64_t bits = total * 8;
            buffer[fill++] = 0x80;
            if (fill > 56) {
                for (size_t i = fill; i < 64; ++i) buffer[i] = 0;
                block(buffer);
                fill = 0;
            }
            for (size_t i = fill; i < 56; ++i) buffer[i] = 0;
            for (unsigned i = 0; i < 8; ++i) buffer[56 + i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
            block(buffer);
            for (unsigned i = 0; i < 8; ++i) {
                out[i * 4] = static_cast<uint8_t>(h[i] >> 24);
                out[i * 4 + 1] = static_cast<uint8_t>(h[i] >> 16);
                out[i * 4 + 2] = static_cast<uint8_t>(h[i] >> 8);
                out[i * 4 + 3] = static_cast<uint8_t>(h[i]);
            }
        }
    };

    static void deriveDeviceKey(const uint8_t *identity, size_t n, uint8_t out[32]) {
        static const uint8_t domain[] = "YogaSoftwareAKS-v1";
        Sha256 hash;
        hash.update(domain, sizeof(domain) - 1);
        hash.update(identity, n);
        hash.final(out);
    }

    static void wrapTag(const uint8_t key[32], const uint8_t *plain, size_t n, uint8_t tag[kTagBytes]) {
        const uint8_t label = 'T';
        uint8_t digest[32];
        Sha256 hash;
        hash.update(key, 32);
        hash.update(&label, 1);
        hash.update(plain, n);
        hash.final(digest);
        for (size_t i = 0; i < kTagBytes; ++i) tag[i] = digest[i];
    }

    static void wrapStream(const uint8_t key[32], const uint8_t tag[kTagBytes],
                           const uint8_t *in, uint8_t *out, size_t n) {
        const uint8_t label = 'S';
        for (size_t at = 0; at < n; at += 32) {
            const uint8_t counter[4] = {
                static_cast<uint8_t>(at >> 5), static_cast<uint8_t>(at >> 13),
                static_cast<uint8_t>(at >> 21), static_cast<uint8_t>(at >> 29),
            };
            uint8_t digest[32];
            Sha256 hash;
            hash.update(key, 32);
            hash.update(&label, 1);
            hash.update(tag, kTagBytes);
            hash.update(counter, 4);
            hash.final(digest);
            for (size_t i = 0; i < 32 && at + i < n; ++i) out[at + i] = in[at + i] ^ digest[i];
        }
    }

    static void wrapKey(const uint8_t key[32], const uint8_t *plain, size_t n, uint8_t *blob) {
        wrapTag(key, plain, n, blob);
        wrapStream(key, blob, plain, blob + kTagBytes, n);
    }

    static bool unwrapKey(const uint8_t key[32], const uint8_t *blob, size_t n, uint8_t *plain) {
        if (n <= kTagBytes || n > kTagBytes + kMaxKeyBytes) return false;
        n -= kTagBytes;
        wrapStream(key, blob, blob + kTagBytes, plain, n);
        uint8_t tag[kTagBytes];
        wrapTag(key, plain, n, tag);
        uint8_t diff = 0;
        for (size_t i = 0; i < kTagBytes; ++i) diff |= static_cast<uint8_t>(tag[i] ^ blob[i]);
        return diff == 0;
    }

    static void bagUuid(const uint8_t key[32], uint8_t out[16]) {
        const uint8_t label = 'U';
        uint8_t digest[32];
        Sha256 hash;
        hash.update(key, 32);
        hash.update(&label, 1);
        hash.final(digest);
        for (unsigned i = 0; i < 16; ++i) out[i] = digest[i];
    }

    static size_t encodeDeviceState(uint8_t *out, size_t capacity, uint32_t lockState = kDefaultLockState) {
        struct Entry { const char *key; uint64_t value; };
        const Entry entries[] = {
            {"ss", kStateFlags}, {"sls", lockState}, {"sb", 0}, {"sfa", 0}, {"sgs", 0},
            {"sas", 0}, {"sgpe", 0}, {"srcd", 0}, {"sms", 0}, {"ses", 0}, {"bh", 0},
        };
        auto derInt = [](uint64_t v, uint8_t buf[9]) -> size_t {
            uint8_t raw[8];
            for (int i = 0; i < 8; ++i) raw[i] = static_cast<uint8_t>(v >> (56 - 8 * i));
            size_t start = 0;
            while (start < 7 && raw[start] == 0) ++start;
            size_t n = 0;
            if (raw[start] & 0x80) buf[n++] = 0;
            while (start < 8) buf[n++] = raw[start++];
            return n;
        };
        auto keyLen = [](const char *s) -> size_t {
            size_t n = 0;
            while (s[n]) ++n;
            return n;
        };
        size_t total = 0;
        for (const Entry &e : entries) {
            uint8_t c[9];
            total += 2 + (2 + keyLen(e.key)) + (2 + derInt(e.value, c));
        }
        size_t pos = 0;
        bool ok = true;
        auto put = [&](uint8_t b) {
            if (pos < capacity) out[pos++] = b;
            else ok = false;
        };
        auto putLen = [&](size_t l) {
            if (l < 0x80) put(static_cast<uint8_t>(l));
            else { put(0x81); put(static_cast<uint8_t>(l)); }
        };
        put(0x31);
        putLen(total);
        for (const Entry &e : entries) {
            uint8_t c[9];
            const size_t kl = keyLen(e.key), il = derInt(e.value, c);
            put(0x30);
            putLen((2 + kl) + (2 + il));
            put(0x0c);
            put(static_cast<uint8_t>(kl));
            for (size_t i = 0; i < kl; ++i) put(static_cast<uint8_t>(e.key[i]));
            put(0x02);
            put(static_cast<uint8_t>(il));
            for (size_t i = 0; i < il; ++i) put(c[i]);
        }
        return ok ? pos : 0;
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
