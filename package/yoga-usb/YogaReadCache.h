// SPDX-License-Identifier: MIT
#pragma once

// Caller holds the transport lock. The signed window reader still verifies
// every requested block, including cache hits, before returning it to APFS.
struct YogaReadCache {
    static constexpr unsigned slots = 1024;
    uint8_t *data;
    uint64_t tags[slots]; // absolute 4 KiB LBA plus one
    uint64_t next[8];
    unsigned cursor;
    uint64_t hits, fetched, commands, speculative;

    template<class Fetch>
    uint32_t read(uint64_t block, uint32_t count, uint64_t limit, uint8_t *out,
                  const uint8_t *dma, Fetch fetch) {
        if (!count || block >= limit || count > limit - block) return 0;
        unsigned lane = 0;
        while (lane < 8 && next[lane] != block) ++lane;
        const bool forward = lane < 8;
        if (!forward) lane = cursor++ % 8;
        uint32_t done = 0;
        while (done < count) {
            const uint64_t at = block + done;
            const unsigned slot = at % slots;
            if (data && tags[slot] == at + 1) {
                __builtin_memcpy(out + done * 4096ULL, data + slot * 4096, 4096);
                ++done;
                __atomic_fetch_add(&hits, 1, __ATOMIC_RELAXED);
                continue;
            }
            const uint32_t need = count - done < 16 ? count - done : 16;
            uint32_t n = need;
            if (data && forward && need < 16) {
                while (n < 16 && n < limit - at && tags[(at + n) % slots] != at + n + 1) ++n;
            }
            __atomic_fetch_add(&commands, 1, __ATOMIC_RELAXED);
            if (!fetch(at, n)) return done;
            __atomic_fetch_add(&fetched, n, __ATOMIC_RELAXED);
            __atomic_fetch_add(&speculative, n - need, __ATOMIC_RELAXED);
            __builtin_memcpy(out + done * 4096ULL, dma, need * 4096);
            // Keep small demand blocks and the unused tail. Avoid a second
            // copy of large one-pass reads which would evict metadata.
            if (data) {
                for (unsigned j = need <= 4 ? 0 : need; j < n; ++j) {
                    unsigned index = (at + j) % slots;
                    __builtin_memcpy(data + index * 4096, dma + j * 4096, 4096);
                    tags[index] = at + j + 1;
                }
            }
            done += need;
        }
        next[lane] = block + done;
        return done;
    }
};
