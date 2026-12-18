// SPDX-License-Identifier: MIT
#pragma once

// Serialized by NativeRamBlock::gate. Three 9-bit indices cover up to 512 GiB.
// All pages, including page tables, count against the wired memory budget.
struct YogaDataOverlay {
    static constexpr uint64_t pageSize = 4096;
    // Back the 4 GiB persistent Data journal on Yoga (6+ GiB RAM in XNU).
    uint64_t limit = 2048ULL * 1024 * 1024;
    struct Leaf { uint8_t *page[512]; };
    struct Branch { Leaf *leaf[512]; };
    Branch *root[512] = {};
    uint64_t resident = 0;
    bool reported = false;

    // Called under the same gate as transfer. Preserve the FIRST short I/O
    // class even when the journal rejects every subsequent operation.
    uint64_t healthAfter(uint64_t prior, bool complete, bool write, bool oom) const {
        uint64_t value=(prior & ~0xffffffULL) | (resident/pageSize);
        if (complete) return value;
        if (!(prior>>32)) {
            const unsigned reason=oom ? (resident>=limit?1:2) : (write?3:4);
            value|=uint64_t(reason)<<24;
        }
        return (prior>>32)==0xffffffffu ? value : value+(1ULL<<32);
    }

    template<class T> bool ensure(T *&ptr) {
        static_assert(sizeof(T) == pageSize, "expected one memory page");
        if (ptr) return true;
        if (resident >= limit) return false;
        ptr = static_cast<T *>(IOMallocZero(pageSize));
        if (!ptr) return false;
        resident += pageSize;
        return true;
    }

    template<class Seed, class Descriptor>
    uint64_t transfer(Seed &seed, Descriptor *buffer, bool write, uint64_t offset,
                      uint64_t length, bool &noMemory) {
        static const uint8_t zero[pageSize] = {};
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
            if (write && (!ensure(branch) || !ensure(branch->leaf[mid]))) {
                noMemory = true;
                break;
            }
            Leaf *leaf = branch ? branch->leaf[mid] : nullptr;
            uint8_t *page = leaf ? leaf->page[last] : nullptr;
            const uint8_t *base = page ? page : seed.find(index);
            if (write && !page) {
                if (resident >= limit || !(page = static_cast<uint8_t *>(IOMallocZero(pageSize)))) {
                    noMemory = true;
                    break;
                }
                if (base) memcpy(page, base, pageSize);
                leaf->page[last] = page;
                resident += pageSize;
            }
            const uint64_t got = write ? buffer->readBytes(done, page + skip, n)
                                       : buffer->writeBytes(done, (base ? base : zero) + skip, n);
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
                for (auto page : leaf->page) if (page) IOFree(page, pageSize);
                IOFree(leaf, pageSize);
            }
            IOFree(branch, pageSize);
            branch = nullptr;
        }
        resident = 0;
        reported = false;
    }
};
