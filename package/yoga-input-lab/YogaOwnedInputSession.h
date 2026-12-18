/* SPDX-License-Identifier: MIT */
#pragma once
#include "YogaSnapI2CProof.h"
#include "YogaPhysicalInput.h"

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
void yoga_input_stop(struct yoga_input_session *);
