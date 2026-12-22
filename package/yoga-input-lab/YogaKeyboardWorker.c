/* SPDX-License-Identifier: MIT */
#include "YogaKeyboardWorker.h"

static bool canonical_sink_online(void *owner) {
    const struct yoga_keyboard_worker *w=owner;
    return w && w->device &&
           (w->state==YOGA_KW_ATTACHING || w->state==YOGA_KW_ONLINE);
}
static void collect_only(void *owner, uint32_t page, uint32_t usage, uint32_t down) {
    /* The physical route already applied this event to its canonical state.
     * The native publisher sends one full report after polling that frame,
     * never one injected event per decoded transition. */
    /* Match SnapI2CHID/keyboard.cpp: a release, a modifier or a
     * duplicate snapshot must not renew the touchpad typing guard. */
    struct yoga_keyboard_worker *w=owner;
    if(down && page==HID_KBD_PAGE_KEYBOARD && (usage<0xe0u || usage>0xe7u))
        w->made_key=true;
}
void yoga_keyboard_worker_stop(struct yoga_keyboard_worker *w) {
    if(!w || w->state==YOGA_KW_RETIRED) return;
    w->state=YOGA_KW_RETIRED;  /* no reentrant poll during synchronous stop */
    yoga_input_stop(&w->input);
    w->input.owner=0;
    w->input.prepared=false;
    void *device=w->device;
    w->device=0;
    if(device) w->publisher.stop(device);
    w->published_make=0;
    w->publisher=(struct yoga_keyboard_publisher){0};
}
enum yoga_snap_result yoga_keyboard_worker_start(
     struct yoga_keyboard_worker *w, const struct yoga_snap_lease *lease,
     const struct yoga_keyboard_publisher *p, uint8_t *work, uint32_t cap) {
    if(!w || !lease || !lease->owner || !lease->exclusive ||
       !p || !p->provider || !p->start || !p->send || !p->stop)
        return YOGA_SNAP_UNOWNED;
    if(w->state!=YOGA_KW_NEW) return YOGA_SNAP_ALREADY_ATTEMPTED;
    if(!lease->exclusive(lease->owner)) return YOGA_SNAP_UNOWNED;
    w->state=YOGA_KW_ATTACHING;
    w->publisher=*p;
    /* Reads one actual descriptor through the acquired controller lease
     * and verifies the keyboard layout before creating an IOHID child. */
    enum yoga_snap_result status=yoga_input_prepare(
        &w->input,lease,YOGA_SNAP_KEYBOARD,work,cap);
    if(status!=YOGA_SNAP_OK) { yoga_keyboard_worker_stop(w); return status; }
    void *created=p->start(p->provider,&w->input);
    if(w->state!=YOGA_KW_ATTACHING) {
        if(created) p->stop(created);
        return YOGA_SNAP_UNOWNED;
    }
    w->device=created;
    if(!w->device || !yoga_input_connect(&w->input,
            &(const struct yoga_input_sink){w,canonical_sink_online,collect_only,0,0})) {
        yoga_keyboard_worker_stop(w);
        return YOGA_SNAP_UNOWNED;
    }
    w->state=YOGA_KW_ONLINE;
    return YOGA_SNAP_OK;
}
enum yoga_input_poll yoga_keyboard_worker_poll(
      struct yoga_keyboard_worker *w,uint8_t *bytes,uint32_t cap) {
    return yoga_keyboard_worker_poll_marker(w,bytes,cap,0);
}
enum yoga_input_poll yoga_keyboard_worker_poll_marker(
      struct yoga_keyboard_worker *w,uint8_t *bytes,uint32_t cap,enum yoga_input_marker *marker) {
    if(marker) *marker=YOGA_MARK_NONE;
    if(!w || w->state!=YOGA_KW_ONLINE) return YOGA_INPUT_RETIRED;
    w->made_key=false;
    const struct yoga_snap_lease *lease=w->input.owner;
    const uint64_t began=lease && lease->micros ? lease->micros(lease->owner) : 0;
    const enum yoga_input_poll status=yoga_input_poll_marker(&w->input,bytes,cap,marker);
    if(status==YOGA_INPUT_FRAME) {
        const uint64_t ready=w->input.owner && w->input.owner->micros ?
            w->input.owner->micros(w->input.owner->owner) : 0;
        if(!w->input.owner || !w->input.owner->exclusive(w->input.owner->owner))
            w->input.retire_reason=YOGA_IR_LEASE;
        else if(!w->publisher.send(w->device,&w->input))
            w->input.retire_reason=YOGA_IR_PUBLISH;
        else if(w->input.owner && w->input.owner->micros) {
            w->published_us=w->input.owner->micros(w->input.owner->owner);
            if(began && ready>=began && ready-began<=UINT32_MAX && ready-began>w->max_read_us)
                w->max_read_us=(uint32_t)(ready-began);
            if(ready && w->published_us>=ready && w->published_us-ready<=UINT32_MAX &&
               w->published_us-ready>w->max_hid_us)
                w->max_hid_us=(uint32_t)(w->published_us-ready);
            if(w->made_key) {
                w->last_make_us=w->published_us;
                if(w->published_make) w->published_make();
            }
        }
        yoga_input_bump(w->input.retire_reason?&w->input.counters.dropped:&w->input.counters.emitted);
    }
    if(status==YOGA_INPUT_RETIRED || w->input.retire_reason) {
        yoga_keyboard_worker_stop(w);
        return YOGA_INPUT_RETIRED;
    }
    return w->state==YOGA_KW_ONLINE?status:YOGA_INPUT_RETIRED;
}
