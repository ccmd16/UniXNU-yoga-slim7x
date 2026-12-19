/* SPDX-License-Identifier: MIT */
#pragma once
#include "YogaSnapI2CProof.h"
#include "YogaPhysicalInput.h"
#include "YogaPrecisionTouchpad.h"

struct yoga_input_sink {
    void *context;
    bool (*online)(void *context); /* already registered physical IOKit endpoint */
    hid_kbd_emit_fn key;
    hid_pointer_move_fn move;
    hid_pointer_scroll_fn scroll;
};
/* One provider-owned session per endpoint. The provider supplies a serialized
 * work loop and one real controller lease shared by both sessions, not one
 * lease per device. All functions are synchronous; sink lifetime must exceed
 * stop(). After a read/ownership fault, retire this session until next attach. */
struct yoga_input_counts {
    uint16_t accepted, decoded, emitted, dropped;
};
enum { YOGA_INPUT_COUNT_MAX = 0x3fff };
static inline void yoga_input_bump(uint16_t *n) {
    if(*n<YOGA_INPUT_COUNT_MAX) ++*n;
}
struct yoga_input_session {
    struct yoga_snap_report report;
    struct yoga_physical_input route;
    const struct yoga_snap_lease *owner;
    struct yoga_input_sink sink;
    enum yoga_snap_hid_target target;
    /* Aggregate terminal cause only: no input bytes or usage identifiers. */
    uint32_t retire_reason, first_denial;
    uint32_t withdrawn, empty, malformed, ignored;
    uint32_t withdrawn_at_start, withdrawn_before_length, withdrawn_restored_length;
    bool attempted, prepared, online;
    /* Publisher objects also read these booleans directly. Keep every old
     * member and its trailing pointer-aligned padding before this extension.
     * Count only; never retain a report in this work-loop diagnostic tail. */
    struct yoga_input_counts counters __attribute__((aligned(__alignof__(struct yoga_input_sink))));
    /* Input-only PTP qualification must not enlarge the by-value route
     * inside the publisher's historical prefix, or change legacy routing. */
    struct hid_ptp_layout precision;
    /* Optional keyboard Output confirmation, outside the historic prefix. */
    bool keyboard_leds;
    /* Set only around a synchronous, controller-first keyboard poll.
     * An inactive first level in that mode was never an asserted IRQ. */
    bool keyboard_ready_poll;
    uint16_t precision_checked, precision_rejected, precision_unqualified;
    uint16_t precision_hybrid_head, precision_zero_count;
    /* Installed only by a retained paired pointer worker. The callback
     * must consume the checked packet before the transport scratch wipe. */
    bool (*contacts)(void *,const uint8_t *,uint32_t);
};
enum yoga_input_retire {
    YOGA_IR_NONE=0, YOGA_IR_BUFFER=1, YOGA_IR_SINK, YOGA_IR_LEASE,
    YOGA_IR_PUBLISH, YOGA_IR_GPIO, YOGA_IR_INACTIVE, YOGA_IR_TIMER,
    YOGA_IR_TRANSPORT=16  /* add enum yoga_snap_result */
};
enum yoga_input_poll {
    YOGA_INPUT_IDLE=0, YOGA_INPUT_FRAME, YOGA_INPUT_FILTERED, YOGA_INPUT_RETIRED
};
/* Descriptor has to come from the actual endpoint. No stored fixture or
 * Windows probe information is used as the live device's descriptor. */
/* Two stages for a physical publisher: read/verify real descriptor before
 * exposing the IOService, then connect exactly that previously bound route. */
enum yoga_snap_result yoga_input_prepare(struct yoga_input_session *,
     const struct yoga_snap_lease *, enum yoga_snap_hid_target, uint8_t *work, uint32_t capacity);
bool yoga_input_connect(struct yoga_input_session *,const struct yoga_input_sink *);
enum yoga_snap_result yoga_input_bind(struct yoga_input_session *,
     const struct yoga_snap_lease *, enum yoga_snap_hid_target,
     const struct yoga_input_sink *, uint8_t *work, uint32_t capacity);
enum yoga_input_poll yoga_input_poll_one(struct yoga_input_session *, uint8_t *wire, uint32_t capacity);
/* RESET and empty markers carry no input data. Expose only their class;
 * the usual validated publisher consumes any actual report from this read. */
enum yoga_input_marker { YOGA_MARK_NONE=0, YOGA_MARK_RESET, YOGA_MARK_EMPTY };
enum yoga_input_poll yoga_input_poll_marker(struct yoga_input_session *, uint8_t *, uint32_t,
                                            enum yoga_input_marker *);
/* Snapshot on the owning work loop; a sampler only sees the packed atomic value.
 * Four 14-bit saturating counters; endpoint state 0=unseen, 1=prepared,
 * 2=online, 3=stopped; terminal reason 63 means out of representable range. */
static inline uint64_t yoga_input_counts_snapshot(const struct yoga_input_session *s) {
    const uint32_t state=s->online?2u:s->prepared?1u:s->attempted?3u:0u;
    const uint32_t why=s->retire_reason<63u?s->retire_reason:63u;
    return (uint64_t)s->counters.accepted|((uint64_t)s->counters.decoded<<14)|
        ((uint64_t)s->counters.emitted<<28)|((uint64_t)s->counters.dropped<<42)|
        ((uint64_t)state<<56)|((uint64_t)why<<58);
}
/* Optional PTP decoder evidence only. Five 12-bit saturated counts, low
 * first: checked, rejected, unqualified, hybrid head, zero count. Bit 60
 * says the live descriptor is currently qualified. Never native events. */
static inline uint64_t yoga_ptp_snapshot_field(uint16_t n) {
    return n<=4095u?n:4095u;
}
static inline uint64_t yoga_ptp_snapshot(const struct yoga_input_session *s) {
    return yoga_ptp_snapshot_field(s->precision_checked) |
        (yoga_ptp_snapshot_field(s->precision_rejected)<<12) |
        (yoga_ptp_snapshot_field(s->precision_unqualified)<<24) |
        (yoga_ptp_snapshot_field(s->precision_hybrid_head)<<36) |
        (yoga_ptp_snapshot_field(s->precision_zero_count)<<48) |
        ((uint64_t)(s->precision.report_id!=0)<<60);
}
void yoga_input_stop(struct yoga_input_session *);
