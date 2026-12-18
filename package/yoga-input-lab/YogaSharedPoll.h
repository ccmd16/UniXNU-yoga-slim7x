/* SPDX-License-Identifier: MIT */
#pragma once
#include "YogaKeyboardWorker.h"
#include "YogaPointerWorker.h"

/* Called on the controller work loop. The selected role also bounds the
 * address allowed by the board's write callback. Never advance after a
 * terminal result. One poll per enabled endpoint bounds work per tick. */
struct yoga_shared_poll {
    enum yoga_snap_hid_target selected;
    bool retired;
    bool key_published;
    uint32_t pointer_frames;
};

/* Fast idle path. Transfer admission samples the same line again under
 * the transport guard before any write. */
static inline int yoga_poll_attention(struct yoga_input_session *input)
{
    const struct yoga_snap_lease *lease = input->owner;
    if (!lease || !lease->exclusive || !lease->exclusive(lease->owner)) {
        input->retire_reason = YOGA_IR_LEASE;
        input->first_denial = SCOPED_GENI_DENY_LEASE;
        return -1;
    }
    const int state = lease->attention ? lease->attention(lease->owner, input->target) : -1;
    if (state == 0 || state == 1) return state;
    input->retire_reason = YOGA_IR_GPIO;
    input->first_denial = SCOPED_GENI_DENY_INITIAL_GPIO;
    return -1;
}

static inline enum yoga_input_poll yoga_poll_pair(
    struct yoga_shared_poll *pair, struct yoga_keyboard_worker *keyboard,
    struct yoga_pointer_worker *pointer, uint8_t *wire, uint32_t capacity)
{
    if (pair->retired) return YOGA_INPUT_RETIRED;
    pair->key_published = false;
    pair->selected = YOGA_SNAP_KEYBOARD;
    enum yoga_input_poll key = YOGA_INPUT_RETIRED;
    if (keyboard->input.owner && keyboard->input.owner == pointer->input.owner &&
        keyboard->input.online && pointer->input.online) {
        const int ready = yoga_poll_attention(&keyboard->input);
        if (ready == 0) key = YOGA_INPUT_IDLE;
        if (ready == 1) key = yoga_keyboard_worker_poll(keyboard, wire, capacity);
    } else {
        keyboard->input.retire_reason = YOGA_IR_LEASE;
    }
    if (key != YOGA_INPUT_RETIRED) {
        pair->key_published = key == YOGA_INPUT_FRAME;
        pair->selected = YOGA_SNAP_TOUCHPAD;
        const int ready = yoga_poll_attention(&pointer->input);
        if (ready == 0) return key;
        const enum yoga_input_poll touch = ready < 0 ? YOGA_INPUT_RETIRED :
            yoga_pointer_worker_poll(pointer, wire, capacity);
        if (touch != YOGA_INPUT_RETIRED) {
            if (touch == YOGA_INPUT_FRAME) ++pair->pointer_frames;
            return key; /* preserve keyboard-only frame accounting */
        }
    }
    pair->retired = true;
    yoga_pointer_worker_stop(pointer);
    yoga_keyboard_worker_stop(keyboard);
    return YOGA_INPUT_RETIRED;
}
