// SPDX-License-Identifier: MIT
#pragma once

// Serialized by NativeRamBlock::gate (or the volatile ISC window lock).
// A 9/9/9-bit radix covers 512 GiB. Charge all dynamically allocated
// tables, staging buffers and batches, including unused fragment slots.
struct YogaDataOverlay {
    static constexpr uint64_t pageSize = 4096;
    static constexpr unsigned chunk = 1024, perBatch = 127;
    uint64_t limit = 2048ULL * 1024 * 1024;
    // Keep one pointer per radix entry even when writes are widely
    // scattered. Each chain is local to this overlay and bounded to four.
    struct Fragment { Fragment *next; uint8_t bytes[chunk]; };
    struct Entry {
        Fragment *part[4] = {};
        unsigned count = 0;
        explicit Entry(Fragment *p) {
            while (p && count < 4) {
                part[count++] = p;
                p = p->next;
            }
        }
    };
    struct Leaf { Fragment *page[512]; };
    struct Branch { Leaf *leaf[512]; };
    Branch *root[512] = {};
    uint64_t resident = 0;
    bool reported = false;
    bool budgetHit = false;
    uint32_t capWriteErrors = 0;

    // Under the gate, count live representations separately from the
    // resident high water mark. Even 2 GiB of batches has < 2^21 slots.
    uint32_t sparsePages = 0, densePages = 0, activeChunks = 0;
    uint64_t shape() const {
        return sparsePages | (uint64_t(densePages) << 21) | (uint64_t(activeChunks) << 42);
    }

    // Called under the same gate as transfer. Preserve the FIRST short I/O
    // class even when the journal rejects every subsequent operation.
    uint64_t healthAfter(uint64_t prior, bool complete, bool write, bool oom) const {
        uint64_t value=(prior & ~0xffffffULL) | (resident/pageSize);
        if (complete) return value;
        if (!(prior>>32)) {
            const unsigned reason=oom ? ((budgetHit || resident>=limit)?1:2) : (write?3:4);
            value|=uint64_t(reason)<<24;
        }
        return (prior>>32)==0xffffffffu ? value : value+(1ULL<<32);
    }

    // Only throttle the diagnostic printf for a refused, zero-progress
    // volatile write. All errors still reach the caller and both counters.
    bool printFailure(bool write, uint64_t actual, bool oom) {
        if (!write || actual || !oom || !budgetHit) return true;
        if (capWriteErrors != 0xffffffffu) ++capWriteErrors;
        return capWriteErrors <= 4 || !(capWriteErrors & (capWriteErrors-1));
    }
    bool fits(uint64_t bytes) {
        if (resident <= limit && bytes <= limit-resident) return true;
        budgetHit = true;
        return false;
    }
    template<class T> bool ensure(T *&ptr) {
        static_assert(sizeof(T) == pageSize, "expected one memory page");
        if (ptr) return true;
        if (!fits(sizeof(T))) return false;
        ptr = static_cast<T *>(IOMallocZero(sizeof(T)));
        if (!ptr) return false;
        resident += sizeof(T);
        return true;
    }

    // Keep payloads out of the 4 KiB kalloc zone. No physical contiguity
    // request and no pointer tags. Fragments of any page are interchangeable.
    struct Batch {
        Batch *prev;
        Fragment data[perBatch];
    };
    static_assert(sizeof(Batch) == 32*pageSize, "batch accounting");
    Batch *head = nullptr;
    unsigned usedInHead = 0;
    Fragment *spare = nullptr;
    struct Scratch { uint8_t bytes[pageSize]; };
    Scratch *scratch = nullptr, *codec = nullptr;
    Fragment *take() {
        if (spare) {
            auto *p = spare;
            spare = p->next;
            p->next = nullptr;
            return p;
        }
        if (!head || usedInHead == perBatch) {
            if (!fits(sizeof(Batch))) return nullptr;
            auto *b = static_cast<Batch *>(IOMallocZero(sizeof(Batch)));
            if (!b) return nullptr;
            b->prev = head;
            head = b;
            usedInHead = 0;
            resident += sizeof(Batch);
        }
        return &head->data[usedInHead++];
    }
    void recycle(Fragment *p) {
        p->next = spare;
        spare = p;
    }

    // Four slots store raw bytes. One to three store a 64-byte map followed
    // by 16-byte literals. Codes are zero, repeat previous, literal, or
    // a reference to an earlier lane of THIS page. Index bytes grow down
    // from the end of the last fragment. No extra allocation or cross-page
    // lifetime. These bytes never reach the disk or the journal.
    struct Lane { uint64_t lo, hi; };
    static constexpr unsigned lane = sizeof(Lane), mapBytes = pageSize / lane / 4;
    static unsigned pack(const uint8_t *plain, uint8_t *out) {
        // Both inputs are regular kernel RAM. Copying by value avoids
        // type-punning and hundreds of out-of-line memcmp calls per page.
        Lane previous{};
        unsigned used = mapBytes, refs = 0;
        // The last 256 bytes of the codec buffer are scratch (never part
        // of a three-slot representation). Index 0 is also a valid guess.
        auto *recent = out + pageSize - pageSize/lane;
        memset(recent, 0, pageSize/lane);
        memset(out, 0, mapBytes);
        for (unsigned i = 0; i < pageSize/lane; ++i) {
            Lane value;
            __builtin_memcpy(&value, plain+i*lane, lane);
            unsigned kind = 0;
            if (!(value.lo | value.hi)) {
                previous = value;
                continue;
            }
            if (value.lo == previous.lo && value.hi == previous.hi) {
                kind = 1;
            } else {
                const unsigned slot = unsigned(((value.lo + (value.hi << 1)) *
                    0x9e3779b97f4a7c15ULL) >> 56);
                const unsigned prior = recent[slot];
                recent[slot] = uint8_t(i);
                Lane candidate;
                __builtin_memcpy(&candidate, plain+prior*lane, lane);
                if (prior < i && value.lo == candidate.lo && value.hi == candidate.hi) {
                    if (used + refs + 1 > 3*chunk) return 4;
                    kind = 3;
                    out[3*chunk-1-refs++] = uint8_t(prior);
                } else {
                    if (used + refs + lane > 3*chunk) return 4;
                    kind = 2;
                    __builtin_memcpy(out+used, &value, lane);
                    used += lane;
                }
            }
            out[i/4] |= uint8_t(kind << (2*(i%4)));
            previous = value;
        }
        const unsigned slots = (used + refs+chunk-1)/chunk;
        // Source is at the end of slot three. For one or two slots the
        // source and destination cannot overlap (at most 255 index bytes).
        if (refs && slots < 3) memcpy(out+slots*chunk-refs, out+3*chunk-refs, refs);
        memset(out+used, 0, slots*chunk-used-refs);
        return slots;
    }

    // codec is allocated before the first live entry. Reads never allocate.
    const uint8_t *unpack(const Entry &entry) {
        const unsigned n = entry.count;
        auto *plain = codec->bytes;
        if (n == 4) {
            for (unsigned i = 0; i < n; ++i)
                memcpy(plain+i*chunk, entry.part[i]->bytes, chunk);
            return plain;
        }
        unsigned at = mapBytes, end = n*chunk;
        Lane value{};
        for (unsigned i = 0; i < pageSize/lane; ++i) {
            const unsigned kind = (entry.part[0]->bytes[i/4] >> (2*(i%4))) & 3;
            if (!kind) value = {};
            else if (kind == 3) {
                if (end <= at) return nullptr;
                --end;
                const unsigned prior=entry.part[end/chunk]->bytes[end%chunk];
                if (prior >= i) return nullptr;
                __builtin_memcpy(&value, plain+prior*lane, lane);
            } else if (kind == 2 && at + lane <= end) {
                __builtin_memcpy(&value, entry.part[at/chunk]->bytes + at%chunk, lane);
                at += lane;
            } else if (kind != 1 || !i) return nullptr;
            __builtin_memcpy(plain+i*lane, &value, lane);
        }
        return plain;
    }

    // Acquire the full delta before changing any exposed bytes. If a grow
    // fails, return just the new fragments and leave the previous page valid.
    bool replace(Fragment *&first, Entry &entry, bool restoreSeed) {
        const unsigned old = entry.count;
        const unsigned slots = restoreSeed ? 0 : pack(scratch->bytes, codec->bytes);
        for (unsigned i = old; i < slots; ++i) {
            if (!(entry.part[i] = take())) {
                while (i > old) recycle(entry.part[--i]);
                return false;
            }
        }
        const auto *payload = slots == 4 ? scratch->bytes : codec->bytes;
        for (unsigned i = 0; i < slots; ++i) {
            memcpy(entry.part[i]->bytes, payload+i*chunk, chunk);
            entry.part[i]->next = i+1 < slots ? entry.part[i+1] : nullptr;
        }
        first = slots ? entry.part[0] : nullptr;
        for (unsigned i = slots; i < old; ++i) recycle(entry.part[i]);
        if (old) --(old == 4 ? densePages : sparsePages);
        if (slots) ++(slots == 4 ? densePages : sparsePages);
        activeChunks = activeChunks - old + slots;
        return true;
    }

    template<class Seed, class Descriptor>
    uint64_t transfer(Seed &seed, Descriptor *buffer, bool write, uint64_t offset,
                      uint64_t length, bool &noMemory) {
        static const uint8_t zero[pageSize] = {};
        budgetHit = false;
        if (offset >= seed.bytes || length > seed.bytes - offset ||
            seed.bytes > (1ULL << 39)) return 0;
        uint64_t done = 0;
        while (done < length) {
            const uint64_t pos = offset + done, index = pos / pageSize;
            const unsigned skip = pos % pageSize;
            uint64_t n = pageSize - skip;
            if (n > length - done) n = length - done;
            Branch *&branch = root[index >> 18];
            const unsigned mid = (index >> 9) & 511, last = index & 511;
            Leaf *leaf = branch ? branch->leaf[mid] : nullptr;
            Entry entry(leaf ? leaf->page[last] : nullptr);
            uint64_t got;
            if (!write) {
                const uint8_t *base = entry.count ? unpack(entry) : seed.find(index);
                if (entry.count && !base) break;
                got = buffer->writeBytes(done, (base ? base : zero) + skip, n);
            } else {
                if (!ensure(scratch)) { noMemory = true; break; }
                auto *buf = scratch->bytes;
                got = buffer->readBytes(done, buf + skip, n);
                if (!got || got > n) break;
                const uint8_t *original = seed.find(index);
                if (!original) original = zero;
                // A short descriptor write can replace less than one sector.
                if (got != pageSize) {
                    const uint8_t *base = entry.count ? unpack(entry) : original;
                    if (!base) break;
                    if (skip) memcpy(buf, base, skip);
                    if (skip+got < pageSize)
                        memcpy(buf+skip+got, base+skip+got, pageSize-skip-got);
                }
                // Only exact equality exposes the immutable seed again. An
                // explicit zero over a nonzero seed must keep a live override.
                const bool restore = !memcmp(buf, original, pageSize);
                if (!restore || entry.count) {
                    if (!ensure(branch) || !ensure(branch->leaf[mid]) || !ensure(codec) ||
                        !replace(branch->leaf[mid]->page[last], entry, restore)) {
                        noMemory = true;
                        break;
                    }
                }
            }
            if (got > n) break;
            done += got;
            if (got != n) break;
        }
        return done;
    }

    void clear() {
        for (auto &branch : root) {
            if (!branch) continue;
            for (auto leaf : branch->leaf) {
                if (!leaf) continue;
                IOFree(leaf, sizeof(Leaf));
            }
            IOFree(branch, sizeof(Branch));
            branch = nullptr;
        }
        while (head) {
            auto *b = head;
            head = b->prev;
            IOFree(b, sizeof(Batch));
        }
        spare = nullptr;
        usedInHead = 0;
        if (scratch) IOFree(scratch, sizeof(Scratch));
        if (codec) IOFree(codec, sizeof(Scratch));
        scratch = codec = nullptr;
        activeChunks = sparsePages = densePages = 0;
        resident = 0;
        reported = false;
        budgetHit = false;
        capWriteErrors = 0;
    }
};
