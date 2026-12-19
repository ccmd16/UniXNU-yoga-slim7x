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
            const unsigned reason=oom ? ((resident>=limit || limit-resident<sizeof(Batch))?1:2) : (write?3:4);
            value|=uint64_t(reason)<<24;
        }
        return (prior>>32)==0xffffffffu ? value : value+(1ULL<<32);
    }

    template<class T> bool ensure(T *&ptr) {
        static_assert(sizeof(T) == pageSize, "expected one memory page");
        if (ptr) return true;
        if (resident > limit || pageSize > limit-resident) return false;
        ptr = static_cast<T *>(IOMallocZero(pageSize));
        if (!ptr) return false;
        resident += pageSize;
        return true;
    }

    // One pool per gated overlay, never a physical-contiguity request.
    // Keep payloads out of the 4 KiB kalloc zone and charge every byte,
    // including the header. Pages need no alignment for descriptor copies.
    struct Batch {
        Batch *prev;
        unsigned used;
        alignas(8) uint8_t data[31][pageSize];
        uint8_t padding[pageSize - 16];
    };
    static_assert(sizeof(Batch) == 32*pageSize, "batch accounting");
    Batch *head = nullptr;
    uint8_t *spare = nullptr;
    struct Scratch { uint8_t bytes[pageSize]; };
    Scratch *scratch = nullptr;
    uint8_t *take() {
        if (spare) {
            auto *p = spare;
            memcpy(&spare, p, sizeof(spare));
            return p;
        }
        if (!head || head->used == 31) {
            if (resident > limit || sizeof(Batch) > limit-resident) return nullptr;
            auto *b = static_cast<Batch *>(IOMallocZero(sizeof(Batch)));
            if (!b) return nullptr;
            b->prev = head;
            head = b;
            resident += sizeof(Batch);
        }
        return head->data[head->used++];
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
            Leaf *leaf = branch ? branch->leaf[mid] : nullptr;
            uint8_t *page = leaf ? leaf->page[last] : nullptr;
            const uint8_t *base = page ? page : seed.find(index);
            if (!base) base = zero;
            uint64_t got;
            if (!write) {
                got = buffer->writeBytes(done, base + skip, n);
            } else {
                // Stage to preserve the original tail on short descriptor I/O.
                if (!ensure(scratch)) { noMemory = true; break; }
                auto *buf = scratch->bytes;
                got = buffer->readBytes(done, buf + skip, n);
                if (!got || got > n) break;
                if (skip) memcpy(buf, base, skip);
                if (skip+got < pageSize)
                    memcpy(buf+skip+got, base+skip+got, pageSize-skip-got);
                if (memcmp(buf, zero, pageSize) == 0 && !seed.find(index)) {
                    if (page) {
                        memcpy(page, &spare, sizeof(spare));
                        spare = page;
                        leaf->page[last] = nullptr;
                    }
                } else {
                    if (!page) {
                        if (!ensure(branch) || !ensure(branch->leaf[mid]) || !(page = take())) {
                            noMemory = true;
                            break;
                        }
                        branch->leaf[mid]->page[last] = page;
                    }
                    memcpy(page, buf, pageSize);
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
                IOFree(leaf, pageSize);
            }
            IOFree(branch, pageSize);
            branch = nullptr;
        }
        while (head) {
            auto *b = head;
            head = b->prev;
            IOFree(b, sizeof(Batch));
        }
        spare = nullptr;
        if (scratch) IOFree(scratch, sizeof(Scratch));
        scratch = nullptr;
        resident = 0;
        reported = false;
    }
};
