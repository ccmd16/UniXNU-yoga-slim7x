// SPDX-License-Identifier: MIT
#include "YogaXr10Scanout.h"
#include <assert.h>

int main()
{
    uint32_t src[] = {0x3ffu, 0x3ffu << 10, 0x3ffu << 20, 0,
                      0xffffffffu, 0, 0x40402004u, 0};
    uint32_t dst[] = {0, 0, 0, 1, 1, 0, 0, 0, 1, 1};
    uint32_t shadow[6] = {};
    auto copy = [&](bool valid) {
        return yoga::copyXr10Rows(dst, sizeof(dst), 20, src, sizeof(src), 16, 3, 2, shadow, valid);
    };
    assert(copy(false) == 24);
    assert(dst[0] == 0xff0000ff && dst[1] == 0xff00ff00 && dst[2] == 0xffff0000);
    assert(dst[5] == 0xffffffff && dst[6] == 0xff000000 && dst[7] == 0xff010201);
    assert(dst[3] == 1 && dst[4] == 1 && dst[8] == 1 && dst[9] == 1);
    assert(copy(true) == 0);
    src[6] = 0;
    assert(copy(true) == 4 && dst[7] == 0xff000000);
    assert(yoga::copyXr10Rows(dst, 31, 20, src, sizeof(src), 16, 3, 2, shadow, true) == UINT64_MAX);
    assert(yoga::copyXr10Rows(dst, sizeof(dst), 20, src, 27, 16, 3, 2, shadow, true) == UINT64_MAX);
    assert(yoga::copyXr10Rows(dst, sizeof(dst), UINT64_MAX - 3, src, sizeof(src), 16, 3, 2,
                             shadow, true) == UINT64_MAX);
    assert(yoga::copyXr10Rows(dst, sizeof(dst), 20, src, sizeof(src), 16, 3, 2, nullptr, true) == 24);
}
