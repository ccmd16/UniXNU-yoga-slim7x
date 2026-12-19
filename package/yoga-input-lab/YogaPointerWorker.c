/* SPDX-License-Identifier: MIT */
#include "YogaPointerWorker.h"

static bool publisher_online(void *p) {
    const struct yoga_pointer_worker *w=p;
    return w->device && !w->retired;
}
static bool valid_delta(int32_t v) { return v>=-127 && v<=127; }
static void collect_move(void *p,int32_t x,int32_t y,uint32_t buttons) {
    struct yoga_pointer_worker *w=p;
    if (!valid_delta(x) || !valid_delta(y) || buttons>7) {
        w->invalid_delta=true;
        return;
    }
    w->dx=x;w->dy=y;w->buttons=buttons;
}
static void collect_scroll(void *p,int32_t wheel,int32_t pan) {
    struct yoga_pointer_worker *w=p;
    if (!valid_delta(wheel) || pan) {
        w->invalid_delta=true;
        return;
    }
    w->wheel=wheel;
}
static void clear_motion(struct yoga_pointer_worker *w) {
    w->dx=w->dy=w->wheel=0;
    w->invalid_delta=false;
}
void yoga_pointer_worker_stop(struct yoga_pointer_worker *w) {
    if (!w || w->retired) return;
    w->retired=true; /* no report emission or reentrant poll during stop */
    yoga_input_stop(&w->input);
    w->input.owner=0;
    w->input.prepared=false;
    void *device=w->device;
    w->device=0;
    clear_motion(w);w->buttons=0;
    if (device) w->publisher.stop(device); /* publish all-clear, synchronously detach */
    w->publisher=(struct yoga_pointer_publisher){0};
}
enum yoga_snap_result yoga_pointer_worker_start(
    struct yoga_pointer_worker *w,const struct yoga_snap_lease *lease,
    const struct yoga_pointer_publisher *p,uint8_t *work,uint32_t cap) {
    if (!w || !lease || !lease->owner || !lease->exclusive || !p ||
        !p->provider || !p->start || !p->send || !p->stop) return YOGA_SNAP_UNOWNED;
    if (w->attempted || w->retired) return YOGA_SNAP_ALREADY_ATTEMPTED;
    if (!lease->exclusive(lease->owner) || !lease->attention ||
        lease->attention(lease->owner,YOGA_SNAP_TOUCHPAD)<0) return YOGA_SNAP_UNOWNED;
    w->attempted=true;
    w->publisher=*p;
    const enum yoga_snap_result status=yoga_input_prepare(
        &w->input,lease,YOGA_SNAP_TOUCHPAD,work,cap);
    if (status!=YOGA_SNAP_OK) {yoga_pointer_worker_stop(w);return status;}
    void *created=p->start(p->provider,&w->input);
    if (w->retired) {
        if (created) p->stop(created);
        return YOGA_SNAP_UNOWNED;
    }
    w->device=created;
    const struct yoga_input_sink callbacks={w,publisher_online,0,collect_move,collect_scroll};
    if (!w->device || !yoga_input_connect(&w->input,&callbacks)) {
        yoga_pointer_worker_stop(w);
        return YOGA_SNAP_UNOWNED;
    }
    return YOGA_SNAP_OK;
}
enum yoga_input_poll yoga_pointer_worker_poll(struct yoga_pointer_worker *w,uint8_t *data,uint32_t cap) {
    if (!w || w->retired || !w->input.online) return YOGA_INPUT_RETIRED;
    const uint32_t previous_buttons=w->buttons;
    clear_motion(w);
    const enum yoga_input_poll transport=yoga_input_poll_one(&w->input,data,cap);
    enum yoga_input_poll status=transport;
    if (transport==YOGA_INPUT_FRAME) {
        if (w->invalid_delta) {
            w->input.retire_reason=YOGA_IR_BUFFER;
        } else if (!(w->dx || w->dy || w->wheel || previous_buttons!=w->buttons)) {
            status=YOGA_INPUT_FILTERED;
        } else if (!w->input.owner || !w->input.owner->exclusive(w->input.owner->owner)) {
            w->input.retire_reason=YOGA_IR_LEASE;
        } else {
            struct yoga_legacy_pointer_report report={{(uint8_t)w->buttons,(uint8_t)w->dx,
                                                      (uint8_t)w->dy,(uint8_t)w->wheel}};
            if (!w->publisher.send(w->device,&report)) w->input.retire_reason=YOGA_IR_PUBLISH;
            volatile uint8_t *wipe=report.bytes;
            for (unsigned i=0;i<sizeof(report.bytes);i++) wipe[i]=0;
        }
        yoga_input_bump((w->input.retire_reason || status==YOGA_INPUT_FILTERED)?
                        &w->input.counters.dropped:&w->input.counters.emitted);
    }
    clear_motion(w);
    if (transport==YOGA_INPUT_RETIRED || w->input.retire_reason || w->retired) {
        yoga_pointer_worker_stop(w);
        return YOGA_INPUT_RETIRED;
    }
    return status;
}
