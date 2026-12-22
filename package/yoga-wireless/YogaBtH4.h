// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif
struct yoga_h4 {
    uint8_t bytes[4101];
    size_t used, target;
};
// Called only on the UART worker. Forward complete frames without inventing
// successful replies. Direction is true for controller-bound frames.
typedef int (*yoga_h4_emit)(void *, bool, const uint8_t *, size_t);
int yoga_h4_feed(struct yoga_h4 *, bool, const uint8_t *, size_t, yoga_h4_emit, void *);
#ifdef __cplusplus
}
#endif
