// SPDX-License-Identifier: MIT
#pragma once
#include "YogaDataOverlay.h"
#include "YogaIscSeed.h"

// The empty GPT image is compiled into the kernel. Only writes to the APFS
// partition use a private RAM overlay. This is not SEP-backed storage.
struct YogaIscSeed {
    static constexpr uint64_t bytes = yogaIscBytes;
    static constexpr unsigned pages = sizeof(yogaIscIndex) / sizeof(yogaIscIndex[0]);
    static_assert(bytes == (2ULL << 30) + (2ULL << 20), "ISC geometry");
    static_assert(sizeof(yogaIscOffset) / sizeof(uint32_t) == pages + 1, "ISC offsets");
    static_assert(yogaIscOffset[pages] == sizeof(yogaIscData), "ISC encoded size");
    // Every caller holds windowLock until the returned bytes are copied.
    uint8_t scratch[4096];

    const uint8_t *find(uint64_t index) {
        unsigned left = 0, right = pages;
        while (left < right) {
            const unsigned mid = left + (right - left) / 2;
            if (yogaIscIndex[mid] < index) left = mid + 1;
            else right = mid;
        }
        if (left == pages || yogaIscIndex[left] != index) return nullptr;
        unsigned at = yogaIscOffset[left], pos = 0;
        const unsigned end = yogaIscOffset[left + 1];
        if (end > sizeof(yogaIscData)) return nullptr;
        while (at < end) {
            const unsigned ctrl = yogaIscData[at++];
            const unsigned n = (ctrl & 127) + 1;
            if (n > sizeof(scratch) - pos) return nullptr;
            if (ctrl & 128) {
                if (at == end) return nullptr;
                memset(scratch + pos, yogaIscData[at++], n);
            } else {
                if (n > end - at) return nullptr;
                memcpy(scratch + pos, yogaIscData + at, n);
                at += n;
            }
            pos += n;
        }
        return pos == sizeof(scratch) ? scratch : nullptr;
    }

    static bool writable(uint64_t offset, uint64_t length) {
        constexpr uint64_t margin = 1ULL << 20;
        return offset >= margin && offset < bytes - margin && length &&
               length <= bytes - margin - offset;
    }
};
