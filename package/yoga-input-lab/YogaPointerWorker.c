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

static bool ready_to_emit(struct yoga_pointer_worker *w) {
    if(!w || w->retired || !w->device || !w->input.online || !w->emit ||
       w->input.retire_reason) return false;
    const struct yoga_snap_lease *l=w->input.owner;
    if(!l || !l->exclusive(l->owner)) {
        w->input.retire_reason=YOGA_IR_LEASE;
        return false;
    }
    return true;
}
static void emit_precision(struct yoga_pointer_worker *w,struct yoga_precision_event event) {
    if(!ready_to_emit(w)) return;
    if(!w->emit(w->device,&event)) { w->input.retire_reason=YOGA_IR_PUBLISH; return; }
    if(event.phase) ++w->wheel_events;
    else w->buttons=event.buttons;
    ++w->dispatched;
}
static void move_fixed(void *c,int32_t x,int32_t y,uint32_t buttons) {
    emit_precision(c,(struct yoga_precision_event){x,y,buttons,0});
}
static void scroll_fixed(void *c,int32_t v,int32_t h,uint32_t phase) {
    emit_precision(c,(struct yoga_precision_event){v,h,0,phase});
}
static struct hid_ptp_sink contact_sink(struct yoga_pointer_worker *w) {
    return (struct hid_ptp_sink){w,move_fixed,scroll_fixed,0};
}
static bool contact_packet(void *c,const uint8_t *p,uint32_t n) {
    struct yoga_pointer_worker *w=c;
    if(!p || n!=20 || !ready_to_emit(w)) return false;
    const struct yoga_snap_lease *l=w->input.owner;
    const uint64_t now=l->micros(l->owner);
    struct hid_ptp_engine *e=&w->gestures;
    const struct hid_ptp_sink sink=contact_sink(w);
    // A lost continuation must never join the next contact scan.
    if(e->pending_want && (now<w->partial_us || now-w->partial_us>30000u ||
       (!p[18] && (uint32_t)(p[16]|((uint32_t)p[17]<<8))!=e->pending.scan))) {
        e->pending_want=0;
        ++e->stats.hybrid_dropped;
    }
    if(!w->in_precision) {
        // The first contact replaces the legacy mouse stream. Release
        // that stream exactly once and forget the old comparison latch.
        if(w->buttons) move_fixed(w,0,0,0);
        w->input.route.pointer.buttons=0;
    }
    w->precision_packet=true;
    w->in_precision=true;
    if(w->input.retire_reason || yoga_contact_report(e,p,n,now,w->last_key_us,&sink)!=HID_PTP_FRAME)
        return false;
    if(e->pending_want) w->partial_us=now;
    w->secondary_taps=e->stats.secondary_taps;
    if(e->stats.max_fingers>w->max_contacts) w->max_contacts=e->stats.max_fingers;
    return !w->input.retire_reason;
}
bool yoga_pointer_arm(struct yoga_pointer_worker *w,yoga_precision_emit emit) {
    if(!w || !w->input.online || w->retired || !w->device || !emit ||
       w->input.target!=YOGA_SNAP_TOUCHPAD || !w->input.route.pointer_ready ||
       !w->input.owner || !w->input.owner->micros || w->input.contacts ||
       w->input.report.descriptor.max_input<22 || !yoga_ptp_83ed(&w->input.precision)) return false;
    yoga_contact_init(&w->gestures,&w->input.precision);
    w->emit=emit;
    w->input.contacts=contact_packet;
    return true;
}
bool yoga_pointer_tick(struct yoga_pointer_worker *w) {
    if(!w || w->retired || !w->input.online) return false;
    if(!w->in_precision || !yoga_contact_busy(&w->gestures)) return true;
    if(!ready_to_emit(w)) return false;
    const struct yoga_snap_lease *l=w->input.owner;
    const struct hid_ptp_sink sink=contact_sink(w);
    // Tap releases and scroll end must run when the interrupt is quiet too.
    yoga_contact_tick(&w->gestures,l->micros(l->owner),&sink);
    return !w->input.retire_reason;
}
void yoga_pointer_worker_stop(struct yoga_pointer_worker *w) {
    if (!w || w->retired) return;
    w->retired=true; /* no report emission or reentrant poll during stop */
    w->emit=0;
    w->gestures=(struct hid_ptp_engine){0};
    w->in_precision=w->precision_packet=false;
    w->last_key_us=w->partial_us=0;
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
    uint32_t previous_buttons=w->buttons;
    const uint32_t emitted=w->dispatched;
    w->precision_packet=false;
    clear_motion(w);
    const enum yoga_input_poll transport=yoga_input_poll_one(&w->input,data,cap);
    enum yoga_input_poll status=transport;
    if (transport==YOGA_INPUT_FRAME) {
        if(w->in_precision && !w->precision_packet) {
            // Legacy input has resumed. End pending momentum/tap first.
            const uint32_t current=w->input.route.pointer.buttons;
            const struct hid_ptp_sink s=contact_sink(w);
            yoga_contact_reset(&w->gestures,0,&s);
            // Reset released any held precision button. If the returning
            // mouse is holding the same bit, it needs a new down event.
            previous_buttons=w->buttons;
            w->buttons=current;
            w->in_precision=false;
        }
        if(w->precision_packet) {
            // Fixed-point events already reached the real service. Never
            // quantize them to an 8-bit packet or publish them twice.
            if(w->dispatched==emitted) status=YOGA_INPUT_FILTERED;
        } else if(w->input.retire_reason) {
            status=YOGA_INPUT_RETIRED;
        } else if (w->invalid_delta) {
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
