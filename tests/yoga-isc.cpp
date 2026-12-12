// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdlib>
#include <cstdint>
#include <cstring>
static void *IOMallocZero(size_t n) { return calloc(1, n); }
static void IOFree(void *p, size_t) { free(p); }
#include "YogaIsc.h"

struct Buffer {
    uint8_t data[512] = {};
    size_t readBytes(size_t at, void *p, size_t n) { memcpy(p, data + at, n); return n; }
    size_t writeBytes(size_t at, const void *p, size_t n) { memcpy(data + at, p, n); return n; }
};

int main() {
    YogaIscSeed seed;
    YogaDataOverlay cow;
    bool oom = false;
    Buffer io;
    constexpr uint64_t first = 1 << 20, end = seed.bytes - first;
    assert(!seed.writable(first - 512, 512) && !seed.writable(end - 512, 1024));
    assert(seed.writable(end - 512, 512) && !seed.writable(first, UINT64_MAX));
    assert(!seed.find(seed.bytes / 4096));
    assert(cow.transfer(seed, &io, false, 512, 512, oom) == 512 && !memcmp(io.data, "EFI PART", 8));
    assert(cow.transfer(seed, &io, false, seed.bytes - 512, 512, oom) == 512 && !memcmp(io.data, "EFI PART", 8));
    assert(cow.transfer(seed, &io, false, first, 512, oom) == 512 && !memcmp(io.data + 32, "NXSB", 4));
    io.data[32] = 'X';
    assert(cow.transfer(seed, &io, true, first, 512, oom) == 512);
    io.data[32] = 0;
    assert(cow.transfer(seed, &io, false, first, 512, oom) == 512 && io.data[32] == 'X');
    assert(seed.find(first / 4096)[32] == 'N');
    cow.clear();
}
