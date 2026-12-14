// SPDX-License-Identifier: MIT
#pragma once

// Dedicated, contiguous exFAT file. Blocks 0 and 1048575 are immutable anchors.
// A record is committed by its header, after the payload has reached media.
// Never reuse space or quietly reset a damaged or foreign journal.
bool yogaJournalOpen(bool &enabled);
bool yogaJournalIO(bool write, uint32_t block, uint8_t *data, uint32_t count);

struct YogaDataJournal {
    struct Header {
        uint8_t magic[8];
        uint32_t index, length;
        uint64_t offset;
        uint8_t seed[32], digest[32];
    };
    static_assert(sizeof(Header) == 88, "journal format");
    static constexpr unsigned end = 1048575, chunk = 65536, allocation = chunk + 8192;
    uint8_t *stage = nullptr;
    uint32_t cursor = 1;
    bool enabled = false, failed = false;

    struct Span {
        uint8_t *p;
        uint64_t readBytes(uint64_t at, void *to, uint64_t n) {
            memcpy(to, p + at, n);
            return n;
        }
        uint64_t writeBytes(uint64_t at, const void *from, uint64_t n) {
            memcpy(p + at, from, n);
            return n;
        }
    };

    void hash(const Header &h, uint8_t out[32]) {
        SHA256_CTX ctx;
        SHA256_Init(&ctx);
        SHA256_Update(&ctx, &h, sizeof(h) - sizeof(h.digest));
        SHA256_Update(&ctx, stage + 4096, h.length);
        SHA256_Final(out, &ctx);
    }

    template<class Seed>
    bool open(Seed &disk, YogaDataOverlay &cow, const uint8_t id[32]) {
        if (!yogaJournalOpen(enabled)) return false;
        if (!enabled) return true;
        stage = static_cast<uint8_t *>(IOMallocZero(allocation));
        if (!stage) return false;
        bool oom = false;
        Span bytes{stage + 4096};
        while (cursor < end) {
            if (!yogaJournalIO(false, cursor, stage, 1)) return false;
            unsigned i = 0;
            while (i < 4096 && !stage[i]) ++i;
            if (i == 4096) break;
            Header h;
            memcpy(&h, stage, sizeof(h));
            if (memcmp(h.magic, "YOGACOW1", 8) || h.index != cursor ||
                memcmp(h.seed, id, 32) || !h.length || h.length > chunk ||
                h.offset >= disk.bytes || h.length > disk.bytes - h.offset ||
                (h.offset | h.length) % 512) return false;
            const unsigned pages = (h.length + 4095) / 4096;
            if (pages >= end - cursor || !yogaJournalIO(false, cursor + 1, bytes.p, pages)) return false;
            uint8_t digest[32];
            hash(h, digest);
            if (memcmp(digest, h.digest, 32) ||
                cow.transfer(disk, &bytes, true, h.offset, h.length, oom) != h.length) return false;
            cursor += 1 + pages;
        }
        return true;
    }

    // NativeRamBlock::gate serializes both the RAM view and the journal.
    // Poison the disk on any failed write. Never serve uncommitted RAM bytes.
    template<class Seed, class Descriptor>
    uint64_t transfer(Seed &disk, YogaDataOverlay &cow, const uint8_t id[32],
                      Descriptor *buf, bool write, uint64_t pos, uint64_t len, bool &oom) {
        if (failed) return 0;
        if (!enabled || !write) return cow.transfer(disk, buf, write, pos, len, oom);
        failed = true;
        if (!len || (pos | len) % 512 || pos >= disk.bytes || len > disk.bytes - pos ||
            (len + 4095) / 4096 + (len + chunk - 1) / chunk > end - cursor) return 0;
        if (cow.transfer(disk, buf, true, pos, len, oom) != len) return 0;
        Span bytes{stage + 4096};
        for (uint64_t at = 0; at < len;) {
            Header h = {};
            memcpy(h.magic, "YOGACOW1", 8);
            h.index = cursor;
            h.offset = pos + at;
            h.length = len - at > chunk ? chunk : static_cast<uint32_t>(len - at);
            memcpy(h.seed, id, 32);
            const unsigned pages = (h.length + 4095) / 4096;
            memset(stage, 0, 8192 + pages * 4096);
            if (cow.transfer(disk, &bytes, false, h.offset, h.length, oom) != h.length) return 0;
            // After a crash there may be uncommitted payload beyond the
            // first empty block. Seal its tail before resuming shorter writes.
            // Include the zero tail in the same durable write where possible.
            unsigned batch = pages;
            if (cursor + 1 + pages < end) {
                if (pages < chunk / 4096) ++batch;
                else if (!yogaJournalIO(true, cursor + 1 + pages, stage, 1)) return 0;
            }
            hash(h, h.digest);
            memcpy(stage, &h, sizeof(h));
            if (!yogaJournalIO(true, cursor + 1, bytes.p, batch) ||
                !yogaJournalIO(true, cursor, stage, 1)) return 0;
            cursor += pages + 1;
            at += h.length;
        }
        failed = false;
        return len;
    }

    void clear() {
        if (stage) IOFree(stage, allocation);
        stage = nullptr;
    }
};
