/* SPDX-License-Identifier: MIT */
#pragma once
#include "YogaKeyboardWorker.h"
#include "YogaPointerWorker.h"

/* Called on the controller work loop. The selected role also bounds the
 * address allowed by the board's write callback. Never advance after a
 * terminal result. Reserve the pointer slot after two keyboard reports.
 * Like SnapI2CHID step_running, allow at most four queued keyboard reports
 * only while the pointer is idle and the burst has time left. */
struct yoga_shared_poll {
    enum yoga_snap_hid_target selected;
    bool retired;
    uint8_t key_published;
    uint16_t ready_polls;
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
    pair->key_published = 0;
    pair->selected = YOGA_SNAP_KEYBOARD;
    enum yoga_input_poll key = YOGA_INPUT_RETIRED;
    if (keyboard->input.owner && keyboard->input.owner == pointer->input.owner &&
        keyboard->input.online && pointer->input.online) {
        const struct yoga_snap_lease *lease=keyboard->input.owner;
        uint64_t began=0;
        const bool recent=pair->ready_polls!=0;
        if(recent) --pair->ready_polls;
        for(unsigned i=0;i<4;++i) {
            if(i>=2) {
                if(!lease->micros) break;
                const uint64_t now=lease->micros(lease->owner);
                if(now<began || now-began>=1500u) break;
                pair->selected=YOGA_SNAP_TOUCHPAD;
                const int pending=yoga_poll_attention(&pointer->input);
                if(pending<0) goto retire;
                pair->selected=YOGA_SNAP_KEYBOARD;
                if(pending) break;
            }
            const uint32_t empty = keyboard->input.empty, malformed = keyboard->input.malformed;
            /* Cold idle must not hit the controller. After a withdrawal,
             * or while draining the device FIFO, qualify the bus first:
             * the transport samples the GPIO immediately before arming.
             * Neither branch ever launches from a cached assertion. */
            const bool prepare=recent || i!=0;
            const uint32_t lost=keyboard->input.withdrawn;
            const int ready=prepare ? 1 : yoga_poll_attention(&keyboard->input);
            if(!i && ready==1 && lease->micros) began=lease->micros(lease->owner);
            keyboard->input.keyboard_ready_poll=prepare;
            key=ready<0 ? YOGA_INPUT_RETIRED : ready==0 ? YOGA_INPUT_IDLE :
                yoga_keyboard_worker_poll(keyboard,wire,capacity);
            keyboard->input.keyboard_ready_poll=false;
            // Limit the additional read-only work. A one-sample glitch
            // buys eight future ticks. A verified make gives the physical
            // break up to 256 ticks, ending promptly on a real all-up.
            if(key==YOGA_INPUT_IDLE && lost!=keyboard->input.withdrawn &&
               pair->ready_polls<8) pair->ready_polls=8;
            if(key==YOGA_INPUT_FRAME) {
                ++pair->key_published;
                const struct hid_kbd_state *state=&keyboard->input.route.keys;
                bool down=state->modifiers || state->consumer;
                for(unsigned j=0;j<sizeof(state->keys)/sizeof(state->keys[0]);++j)
                    down=down || state->keys[j]!=0;
                pair->ready_polls=down ? 256 : 0;
            } else if(key!=YOGA_INPUT_FILTERED || keyboard->input.empty!=empty ||
                      keyboard->input.malformed!=malformed) {
                break;
            }
            // A transport-valid filtered report still drains one queued
            // item. Recheck attention before reading the next one, as for a
            // published report; an empty, malformed or withdrawn read ends it.
        }
        if(key!=YOGA_INPUT_RETIRED && pair->key_published) key=YOGA_INPUT_FRAME;
    } else {
        keyboard->input.retire_reason = YOGA_IR_LEASE;
    }
    if (key != YOGA_INPUT_RETIRED) {
        pair->selected = YOGA_SNAP_TOUCHPAD;
        if(pair->key_published && pointer->input.contacts && pointer->input.owner &&
           pointer->input.owner->micros) {
            const struct yoga_snap_lease *l=pointer->input.owner;
            // Suppress taps around actual typing. No key information is
            // exposed to the gesture engine, and buttons still work.
            pointer->last_key_us=l->micros(l->owner);
        }
        pointer->precision_packet=false;
        const int ready = yoga_poll_attention(&pointer->input);
        const enum yoga_input_poll touch = ready < 0 ? YOGA_INPUT_RETIRED : ready==0 ? YOGA_INPUT_IDLE :
            yoga_pointer_worker_poll(pointer, wire, capacity);
        if (touch != YOGA_INPUT_RETIRED && yoga_pointer_tick(pointer)) {
            if (touch == YOGA_INPUT_FRAME) ++pair->pointer_frames;
            return key; /* preserve keyboard-only frame accounting */
        }
    }
retire:
    pair->retired = true;
    yoga_pointer_worker_stop(pointer);
    yoga_keyboard_worker_stop(keyboard);
    return YOGA_INPUT_RETIRED;
}
