/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "hid-ptp.h"

enum yoga_precision_report {
    YOGA_PTP_OTHER = 0,
    YOGA_PTP_UNQUALIFIED,
    YOGA_PTP_REJECTED,
    YOGA_PTP_CHECKED,
    YOGA_PTP_HYBRID_HEAD, /* declared contact count exceeds one report */
    YOGA_PTP_ZERO_COUNT  /* could be a continuation or an empty report */
};

/* Read-only qualification. The actual physical descriptor, not the host
 * fixture, establishes readiness. Never issues HID feature requests. */
bool yoga_ptp_bind(struct hid_ptp_layout *, const uint8_t *, uint32_t);
enum yoga_precision_report yoga_ptp_check(const struct hid_ptp_layout *, const uint8_t *, uint32_t);
