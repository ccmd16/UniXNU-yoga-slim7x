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
    /* yoga_key_attention_snapshot bits 48..63, saturating. Count only
     * published keyboard frames read after a pointer transfer. */
    uint16_t key_tail_frames;
    /* Mark which withdrawals happened after the last valid state.
     * A later report in the same callback supersedes prior losses. */
    uint32_t withdrawn_at_frame;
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

static inline bool yoga_key_held(const struct hid_kbd_state *state)
{
    if(state->modifiers || state->consumer) return true;
    for(unsigned i=0;i<sizeof(state->keys)/sizeof(state->keys[0]);++i)
        if(state->keys[i]) return true;
    return false;
}

/* One stack-local transaction per opportunity. No pending bus state or
 * authorization survives this call. An idle prepared poll cannot count
 * as a lost edge unless a real low was followed by a verified high. */
static inline enum yoga_input_poll yoga_service_keyboard(
    struct yoga_shared_poll *pair,struct yoga_keyboard_worker *keyboard,
    uint8_t *wire,uint32_t capacity,bool prepare)
{
    struct yoga_input_session *k=&keyboard->input;
    pair->selected=YOGA_SNAP_KEYBOARD;
    if(!prepare) {
        const int ready=yoga_poll_attention(k);
        if(ready!=1) return ready<0 ? YOGA_INPUT_RETIRED : YOGA_INPUT_IDLE;
    }
    const uint32_t lost=k->withdrawn;
    k->keyboard_ready_poll=prepare;
    const enum yoga_input_poll key=yoga_keyboard_worker_poll(keyboard,wire,capacity);
    k->keyboard_ready_poll=false;
    if(key==YOGA_INPUT_IDLE && lost!=k->withdrawn) pair->ready_polls=8;
    if(key==YOGA_INPUT_FRAME) {
        ++pair->key_published;
        pair->withdrawn_at_frame=k->withdrawn;
        pair->ready_polls=0;
    }
    return key;
}

static inline void yoga_note_typing(struct yoga_pointer_worker *pointer,
                                    const struct yoga_keyboard_worker *keyboard)
{
    if(pointer->input.contacts) pointer->last_key_us=keyboard->last_make_us;
}

static inline enum yoga_input_poll yoga_poll_pair(
    struct yoga_shared_poll *pair, struct yoga_keyboard_worker *keyboard,
    struct yoga_pointer_worker *pointer, uint8_t *wire, uint32_t capacity)
{
    if (pair->retired) return YOGA_INPUT_RETIRED;
    pair->key_published = 0;
    pair->selected = YOGA_SNAP_KEYBOARD;
    enum yoga_input_poll key = YOGA_INPUT_RETIRED;
    bool tail=false;
    if (keyboard->input.owner && keyboard->input.owner == pointer->input.owner &&
        keyboard->input.online && pointer->input.online) {
        const struct yoga_snap_lease *lease=keyboard->input.owner;
        const uint64_t began=lease->micros ? lease->micros(lease->owner) : 0;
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
            /* Cold idle skips GENI. Keep admission prepared for the full
             * physical hold, including long modifiers and overlapping keys.
             * Only a real new state ends that lifecycle. */
            const bool prepare=recent || i!=0 || yoga_key_held(&keyboard->input.route.keys);
            key=yoga_service_keyboard(pair,keyboard,wire,capacity,prepare);
            if(key==YOGA_INPUT_IDLE) {
                // An unused one of the two reserved keyboard slots may
                // follow a real pointer transfer. No retry after a fault,
                // malformed report, empty frame or exhausted burst.
                tail=i<2;
                break;
            }
            if(key!=YOGA_INPUT_FRAME && (key!=YOGA_INPUT_FILTERED ||
               keyboard->input.empty!=empty || keyboard->input.malformed!=malformed)) {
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
        if(pair->key_published) yoga_note_typing(pointer,keyboard);
        pointer->precision_packet=false;
        const int ready = yoga_poll_attention(&pointer->input);
        const enum yoga_input_poll touch = ready < 0 ? YOGA_INPUT_RETIRED : ready==0 ? YOGA_INPUT_IDLE :
            yoga_pointer_worker_poll(pointer, wire, capacity);
        if (touch != YOGA_INPUT_RETIRED && yoga_pointer_tick(pointer)) {
            if (touch == YOGA_INPUT_FRAME) ++pair->pointer_frames;
            // A pointer read can spend a full wire time on QUP0. Check
            // for input that arrived in that interval before mode/LED
            // work or yielding the owner. Revalidate the lease and sample.
            if(tail && (touch==YOGA_INPUT_FRAME || touch==YOGA_INPUT_FILTERED)) {
                const enum yoga_input_poll late=yoga_service_keyboard(pair,keyboard,wire,capacity,true);
                if(late==YOGA_INPUT_RETIRED) goto retire;
                if(late==YOGA_INPUT_FRAME) {
                    yoga_note_typing(pointer,keyboard);
                    if(pair->key_tail_frames<UINT16_MAX) ++pair->key_tail_frames;
                    key=YOGA_INPUT_FRAME;
                }
            }
            return key; /* preserve keyboard-only frame accounting */
        }
    }
retire:
    pair->retired = true;
    yoga_pointer_worker_stop(pointer);
    yoga_keyboard_worker_stop(keyboard);
    return YOGA_INPUT_RETIRED;
}
