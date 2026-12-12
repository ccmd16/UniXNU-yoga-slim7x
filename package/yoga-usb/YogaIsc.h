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
    static_assert(sizeof(yogaIscPages) == pages * 4096ULL, "ISC sparse index");

    const uint8_t *find(uint64_t index) const {
        unsigned left = 0, right = pages;
        while (left < right) {
            const unsigned mid = left + (right - left) / 2;
            if (yogaIscIndex[mid] < index) left = mid + 1;
            else right = mid;
        }
        return left < pages && yogaIscIndex[left] == index ? yogaIscPages[left] : nullptr;
    }

    static bool writable(uint64_t offset, uint64_t length) {
        constexpr uint64_t margin = 1ULL << 20;
        return offset >= margin && offset < bytes - margin && length &&
               length <= bytes - margin - offset;
    }
};
