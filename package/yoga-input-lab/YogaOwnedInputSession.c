/* SPDX-License-Identifier: MIT */
#include "YogaOwnedInputSession.h"

static void wipe(uint8_t *p,uint32_t n) {
    volatile uint8_t *v=p;
    while(n--) *v++=0;
}
void yoga_input_stop(struct yoga_input_session *s) {
    if(!s) return;
    s->keyboard_leds=false;
    s->contacts=0;
    s->precision=(struct hid_ptp_layout){0};
    if(!s->online) return;
    s->online=false;
    s->prepared=false;
    const bool live=s->sink.online(s->sink.context);
    yoga_physical_release(&s->route,live?s->sink.key:0,live?s->sink.move:0,s->sink.context);
    s->owner=0;
    s->sink=(struct yoga_input_sink){0};
}

static bool sink_ready(enum yoga_snap_hid_target target,const struct yoga_input_sink *sink) {
    return sink && sink->online && sink->online(sink->context) &&
        (target==YOGA_SNAP_KEYBOARD ? sink->key!=0 :
         target==YOGA_SNAP_TOUCHPAD ? sink->move && sink->scroll : false);
}
enum yoga_snap_result yoga_input_prepare(struct yoga_input_session *s,
     const struct yoga_snap_lease *lease, enum yoga_snap_hid_target target, uint8_t *work, uint32_t cap) {
    if(!s || !lease || !lease->attention || !work || !cap || cap>I2C_HID_MAX_RDESC ||
        (target!=YOGA_SNAP_KEYBOARD && target!=YOGA_SNAP_TOUCHPAD)) return YOGA_SNAP_UNOWNED;
    if(s->attempted) return YOGA_SNAP_ALREADY_ATTEMPTED;
    s->attempted=true;
    s->target=target; /* retain endpoint on a failed probe, never the descriptor bytes */
    enum yoga_snap_result status=yoga_snap_probe_one_diagnostic(
        lease,target,work,cap,&s->report,&s->first_denial);
    if(status==YOGA_SNAP_OK) {
        const bool bound=target==YOGA_SNAP_KEYBOARD?
            yoga_physical_bind_keyboard_detail(&s->route,work,s->report.descriptor.rdesc_length,
                                               &s->keyboard_leds):
            yoga_physical_bind_pointer(&s->route,work,s->report.descriptor.rdesc_length);
        if(!bound) status=YOGA_SNAP_INVALID_DESC;
        else if(target==YOGA_SNAP_TOUCHPAD) {
            /* Parse now, before wiping the descriptor. No feature traffic
             * is permitted until both actual endpoint publishers are live. */
            (void)yoga_ptp_bind(&s->precision,work,s->report.descriptor.rdesc_length);
        }
    }
    wipe(work,cap);
    if(status==YOGA_SNAP_OK) {
        s->owner=lease;
        s->prepared=true;
    }
    return status;
}
bool yoga_input_connect(struct yoga_input_session *s,const struct yoga_input_sink *sink) {
    if(!s || !s->prepared || s->online || !s->owner ||
       !s->owner->exclusive(s->owner->owner) || !sink_ready(s->target,sink)) return false;
    s->sink=*sink;
    s->online=true;
    return true;
}
enum yoga_snap_result yoga_input_bind(struct yoga_input_session *s,
     const struct yoga_snap_lease *lease, enum yoga_snap_hid_target target,
     const struct yoga_input_sink *sink, uint8_t *work, uint32_t cap) {
    if(!sink_ready(target,sink)) return YOGA_SNAP_UNOWNED;
    const enum yoga_snap_result status=yoga_input_prepare(s,lease,target,work,cap);
    if(status!=YOGA_SNAP_OK) return status;
    return yoga_input_connect(s,sink)?YOGA_SNAP_OK:YOGA_SNAP_UNOWNED;
}

enum yoga_input_poll yoga_input_poll_one(struct yoga_input_session *s,uint8_t *wire,uint32_t cap) {
    return yoga_input_poll_marker(s,wire,cap,0);
}
enum yoga_input_poll yoga_input_poll_marker(struct yoga_input_session *s,uint8_t *wire,uint32_t cap,
                                           enum yoga_input_marker *marker) {
    if(marker) *marker=YOGA_MARK_NONE;
    if(!s || !s->online) return YOGA_INPUT_RETIRED;
    if(!wire || cap<s->report.descriptor.max_input || !s->sink.online(s->sink.context)) {
        s->retire_reason=(!wire || cap<s->report.descriptor.max_input) ? YOGA_IR_BUFFER : YOGA_IR_SINK;
        yoga_input_stop(s);
        return YOGA_INPUT_RETIRED;
    }
    const uint32_t n=s->report.descriptor.max_input;
    enum scoped_geni_hid_idle idle;
    enum yoga_snap_result status=yoga_snap_read_one_detail(s->owner,s->target,&s->report,wire,cap,&s->first_denial,&idle);
    if(status!=YOGA_SNAP_OK) {
        wipe(wire,n);
        if(status==YOGA_SNAP_NO_ATTENTION) {
            if(s->target==YOGA_SNAP_KEYBOARD && s->keyboard_ready_poll &&
               idle==SCOPED_GENI_IDLE_START) return YOGA_INPUT_IDLE;
            ++s->withdrawn;
            if(idle==SCOPED_GENI_IDLE_START) ++s->withdrawn_at_start;
            if(idle==SCOPED_GENI_IDLE_BEFORE_LENGTH) ++s->withdrawn_before_length;
            if(idle==SCOPED_GENI_IDLE_RESTORED_LENGTH) ++s->withdrawn_restored_length;
            return YOGA_INPUT_IDLE;
        }
        s->retire_reason=(uint32_t)YOGA_IR_TRANSPORT+(uint32_t)status;
        yoga_input_stop(s);
        return YOGA_INPUT_RETIRED;
    }
    if(marker && n>=2) {
        const uint32_t length=(uint32_t)wire[0]|((uint32_t)wire[1]<<8);
        if(!length) *marker=YOGA_MARK_RESET;
        else if(length==2 || length==65535) *marker=YOGA_MARK_EMPTY;
    }
    enum yoga_input_poll verdict=YOGA_INPUT_FILTERED;
    struct i2c_hid_input frame;
    const int kind=i2c_hid_classify_input(&s->report.layout,wire,n,&frame);
    if(kind==I2C_HID_IN_EMPTY) ++s->empty;
    else if(kind!=I2C_HID_IN_REPORT) ++s->malformed;
    else {
        yoga_input_bump(&s->counters.accepted);
        if(s->sink.online(s->sink.context)) {
            if (s->target==YOGA_SNAP_KEYBOARD) {
                const int r=yoga_physical_keys(&s->route,wire,n,s->sink.key,s->sink.context);
                if(r==HID_KBD_EVENTS) verdict=YOGA_INPUT_FRAME;
                else ++s->ignored;
            } else {
                const enum yoga_precision_report kind=
                    yoga_ptp_check(&s->precision,frame.report,frame.report_bytes);
                switch(kind) {
                case YOGA_PTP_CHECKED: yoga_input_bump(&s->precision_checked); break;
                case YOGA_PTP_REJECTED: yoga_input_bump(&s->precision_rejected); break;
                case YOGA_PTP_UNQUALIFIED: yoga_input_bump(&s->precision_unqualified); break;
                case YOGA_PTP_HYBRID_HEAD: yoga_input_bump(&s->precision_hybrid_head); break;
                case YOGA_PTP_ZERO_COUNT: yoga_input_bump(&s->precision_zero_count); break;
                case YOGA_PTP_OTHER: {
                    const int r=yoga_physical_pointer(&s->route,wire,n,s->sink.move,s->sink.scroll,s->sink.context);
                    if(r==HID_POINTER_EVENTS) verdict=YOGA_INPUT_FRAME;
                    break;
                }
                }
                if(s->contacts && (kind==YOGA_PTP_CHECKED || kind==YOGA_PTP_HYBRID_HEAD ||
                                   kind==YOGA_PTP_ZERO_COUNT)) {
                    if(s->contacts(s->sink.context,frame.report,frame.report_bytes))
                        verdict=YOGA_INPUT_FRAME;
                    else {
                        if(!s->retire_reason) s->retire_reason=YOGA_IR_PUBLISH;
                        verdict=YOGA_INPUT_RETIRED;
                    }
                }
            }
        }
        if(verdict==YOGA_INPUT_FRAME) yoga_input_bump(&s->counters.decoded);
    }
    wipe(wire,n);
    return verdict;
}
