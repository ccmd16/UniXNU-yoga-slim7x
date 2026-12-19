/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "hid-ptp.h"
#ifdef __cplusplus
extern "C" {
#endif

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
bool yoga_ptp_83ed(const struct hid_ptp_layout *);
void yoga_contact_init(struct hid_ptp_engine *,const struct hid_ptp_layout *);
int yoga_contact_report(struct hid_ptp_engine *,const uint8_t *,uint32_t,uint64_t,uint64_t,
                        const struct hid_ptp_sink *);
void yoga_contact_tick(struct hid_ptp_engine *,uint64_t,const struct hid_ptp_sink *);
int yoga_contact_busy(const struct hid_ptp_engine *);
void yoga_contact_reset(struct hid_ptp_engine *,uint64_t,const struct hid_ptp_sink *);
// Q16 motion is kept out of the legacy four-byte relative report.
struct yoga_precision_event {
    int32_t x,y;
    uint32_t buttons,phase;
};
typedef bool (*yoga_precision_emit)(void *,const struct yoga_precision_event *);
#ifdef __cplusplus
}
#endif
