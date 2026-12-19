/* SPDX-License-Identifier: MIT */
#pragma once
#include "YogaOwnedInputSession.h"

#ifdef __cplusplus
extern "C" {
#endif

/* An ID-less report for the real relative mouse collection, not an
 * emulation of Precision Touchpad or gesture events. */
struct yoga_legacy_pointer_report { uint8_t bytes[4]; };

struct yoga_pointer_publisher {
    void *provider;
    void *(*start)(void *provider,const struct yoga_input_session *prepared);
    bool (*send)(void *device,const struct yoga_legacy_pointer_report *);
    void (*stop)(void *device);
};
struct yoga_pointer_worker {
    struct yoga_input_session input;
    struct yoga_pointer_publisher publisher;
    void *device;
    int32_t dx,dy,wheel;
    uint32_t buttons;
    bool attempted,retired,invalid_delta;
    struct hid_ptp_engine gestures;
    yoga_precision_emit emit;
    uint64_t last_key_us, partial_us;
    uint32_t dispatched, wheel_events, max_contacts, secondary_taps;
    bool precision_packet, in_precision;
};

/* All calls must be on the existing QUP0 owner's gate; never call from a
 * separate device's timer. This worker does not claim or configure any
 * resources, start a timer, retry a transaction or change HID power. The
 * owner must stop both endpoints on any unsafe transport/lease failure. */
enum yoga_snap_result yoga_pointer_worker_start(
    struct yoga_pointer_worker *, const struct yoga_snap_lease *,
    const struct yoga_pointer_publisher *, uint8_t *, uint32_t);
enum yoga_input_poll yoga_pointer_worker_poll(struct yoga_pointer_worker *,uint8_t *,uint32_t);
void yoga_pointer_worker_stop(struct yoga_pointer_worker *);
bool yoga_pointer_arm(struct yoga_pointer_worker *,yoga_precision_emit);
bool yoga_pointer_tick(struct yoga_pointer_worker *);

#ifdef __cplusplus
}
#endif
