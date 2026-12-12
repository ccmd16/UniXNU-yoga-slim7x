// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdio>
static int budget = 100, allocated;
static void *IOMallocZero(size_t n) {
    if (!budget) return nullptr;
    --budget; ++allocated;
    return calloc(1, n);
}
static void IOFree(void *p, size_t) { --allocated; free(p); }
#include "YogaDataOverlay.h"
#include "YogaTelemetry.h"
struct Seed {
    uint64_t bytes = 64ULL << 30;
    uint8_t first[4096];
    const uint8_t *find(uint64_t i) { return i ? nullptr : first; }
};
struct Descriptor {
    uint8_t data[8192];
    uint64_t available = sizeof(data);
    uint64_t readBytes(uint64_t at, void *p, uint64_t n) {
        if (n > available - at) n = available - at;
        memcpy(p, data + at, n);
        return n;
    }
    uint64_t writeBytes(uint64_t at, const void *p, uint64_t n) {
        assert(at + n <= sizeof(data));
        memcpy(data + at, p, n);
        return n;
    }
};
int main() {
    Seed seed;
    memset(seed.first, 42, 4096);
    Descriptor b;
    YogaDataOverlay d;
    bool oom = false;
    auto io = [&](bool w, uint64_t pos, uint64_t n) {
        return d.transfer(seed, &b, w, pos, n, oom);
    };
    assert(io(false, 0, 8192) == 8192 && b.data[0] == 42 && !b.data[4096] && !allocated);
    memset(b.data, 8, 1024);
    assert(io(true, 3584, 1024) == 1024 && !oom);
    assert(io(false, 0, 8192) == 8192 && seed.first[3584] == 42);
    assert(b.data[3583] == 42 && b.data[3584] == 8 && b.data[4607] == 8 && !b.data[4608]);
    b.available = 17;
    assert(io(true, seed.bytes - 512, 512) == 17);
    assert(io(false, seed.bytes - 512, 512) == 512 && b.data[16] == 42 && !b.data[17]);
    assert(!io(true, seed.bytes - 1, 2) && !io(false, UINT64_MAX, 1));
    budget = 0;
    assert(!io(true, 12288, 512) && oom);
    d.clear();
    assert(!allocated && !d.resident);
    int dc;
    assert(!yogaTemperature(123, dc) && yogaTemperature(0x200000 | 605, dc) && dc == 605);
    assert(yogaTemperature(0x200fff, dc) && dc == -1 && !yogaTemperature(0x2007ff, dc));
    YogaCoreSample sample;
    sample.update(1, 100, 200);
    sample.update(100001, 270000100, 1920200);
    assert(sample.recent(100002) == 2700 && !sample.recent(2300000));
    sample.update(200001, 270000100, 1920200);
    assert(!sample.recent(200002));
    puts("Data COW and telemetry PASS");
}
