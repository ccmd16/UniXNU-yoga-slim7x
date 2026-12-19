/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The Snapintosh contributors.
 * See LICENSE.snapintosh-input. The pinned Snapintosh a33e9de layout parser
 * and pointer/tap/scroll engine match the Yoga upstream native-input
 * sources. Use our guarded Input Mode transaction, not donor bus I/O. */
#include "YogaPrecisionTouchpad.h"
#include "i2c-hid.h"
#include <string.h>

/* Other profiles and the host harness can also link the full donor. */
#define hid_ptp_layout(...) yoga_donor_ptp_layout(__VA_ARGS__)
#define hid_ptp_layout_name yoga_donor_ptp_layout_name
#define hid_ptp_get yoga_donor_ptp_get
#define hid_ptp_put yoga_donor_ptp_put
/* Keep upstream layout.c untouched; only its local symbols are namespaced.
 * These helpers only access in-memory descriptor/report bytes. */
int yoga_donor_ptp_layout(const uint8_t *, uint32_t, struct hid_ptp_layout *);
const char *yoga_donor_ptp_layout_name(int);
uint32_t yoga_donor_ptp_get(const uint8_t *, uint32_t, const struct hid_ptp_field *);
void yoga_donor_ptp_put(uint8_t *, uint32_t, const struct hid_ptp_field *, uint32_t);
#include "hid-ptp/layout.c"

// Same bounded, allocation-free physical motion engine as the donor.
// Its public entry points are namespaced to coexist with donor host tests.
#define hid_ptp_decode yoga_contact_decode
#define hid_ptp_engine_init yoga_contact_init
#define hid_ptp_engine_report yoga_contact_report
#define hid_ptp_engine_tick yoga_contact_tick
#define hid_ptp_engine_busy yoga_contact_busy
#define hid_ptp_engine_reset yoga_contact_reset
int yoga_contact_decode(const struct hid_ptp_layout *,const uint8_t *,uint32_t,struct hid_ptp_frame *);
#include "hid-ptp/engine.c"

enum { YOGA_PTP_ID = 0x01 };

// Shape from this board's HID capability metadata. The actual descriptor
// must match at attach, including the isolated Input Mode feature. Do not
// infer permission to write a report from a vendor ID or a report ID alone.
bool yoga_ptp_83ed(const struct hid_ptp_layout *l) {
    if(!l || l->report_id!=1 || l->report_bytes!=20 || l->fingers!=3 ||
       !l->has_confidence || l->buttons!=1 || l->button[0].offset!=144 ||
       l->button[0].size!=1 || l->contact_count.offset!=136 ||
       l->contact_count.size!=8 || l->contact_count.min!=0 || l->contact_count.max!=5 ||
       l->scan_time.offset!=120 || l->scan_time.size!=16 ||
       l->width_um!=133000 || l->height_um!=78000 ||
       l->input_mode.report_id!=4 || l->input_mode.report_bytes!=2 ||
       l->input_mode.field.offset || l->input_mode.field.size!=8 ||
       l->input_mode.field.min || l->input_mode.field.max!=10 ||
       l->surface_switch.report_id==4 || l->button_switch.report_id==4) return false;
    for(unsigned i=0;i<3;++i) {
        const struct hid_ptp_finger *f=&l->finger[i];
        const uint32_t off=i*40;
        if(f->confidence.offset!=off || f->confidence.size!=1 ||
           f->tip.offset!=off+1 || f->tip.size!=1 ||
           f->id.offset!=off+2 || f->id.size!=3 || f->id.min || f->id.max!=5 ||
           f->x.offset!=off+8 || f->x.size!=16 || f->x.min || f->x.max!=3141 ||
           f->y.offset!=off+24 || f->y.size!=16 || f->y.min || f->y.max!=1842) return false;
    }
    return true;
}

bool yoga_ptp_bind(struct hid_ptp_layout *layout,const uint8_t *descriptor,uint32_t bytes)
{
    if(!layout) return false;
    memset(layout,0,sizeof(*layout));
    if(!descriptor || !bytes || bytes>I2C_HID_MAX_RDESC ||
       yoga_donor_ptp_layout(descriptor,bytes,layout)!=HID_PTP_OK ||
       layout->report_id!=YOGA_PTP_ID ||
       layout->report_bytes<2 || layout->report_bytes>I2C_HID_MAX_INPUT-2 ||
       !layout->fingers || layout->fingers>HID_PTP_MAX_FINGERS) {
        memset(layout,0,sizeof(*layout));
        return false;
    }
    return true;
}

enum yoga_precision_report yoga_ptp_check(const struct hid_ptp_layout *layout,
                                         const uint8_t *report,uint32_t bytes)
{
    if(!report || !bytes || report[0]!=YOGA_PTP_ID) return YOGA_PTP_OTHER;
    if(!layout || layout->report_id!=YOGA_PTP_ID) return YOGA_PTP_UNQUALIFIED;
    if(bytes!=layout->report_bytes || bytes<2 || bytes>I2C_HID_MAX_INPUT-2 ||
       !layout->fingers || layout->fingers>HID_PTP_MAX_FINGERS) return YOGA_PTP_REJECTED;

    struct hid_ptp_frame frame;
    if(yoga_contact_decode(layout,report,bytes,&frame)!=HID_PTP_FRAME ||
       frame.count>HID_PTP_MAX_CONTACTS ||
       (layout->contact_count.size &&
        (layout->contact_count.min<0 || layout->contact_count.max<0 ||
         frame.count<(uint32_t)layout->contact_count.min ||
         frame.count>(uint32_t)layout->contact_count.max))) return YOGA_PTP_REJECTED;
    const uint32_t described=layout->contact_count.size && frame.count &&
                             frame.count<frame.slots ? frame.count:frame.slots;
    for(uint32_t i=0;i<described;++i) {
        const struct hid_ptp_contact *c=&frame.c[i];
        const struct hid_ptp_finger *f=&layout->finger[i];
        if(!c->tip) continue;
        if(c->x<f->x.min || c->x>f->x.max || c->y<f->y.min || c->y>f->y.max ||
           (f->id.size && (f->id.min<0 || f->id.max<0 ||
            c->id<(uint32_t)f->id.min || c->id>(uint32_t)f->id.max)))
            return YOGA_PTP_REJECTED;
        for(uint32_t j=0;j<i;++j)
            if(frame.c[j].tip && frame.c[j].id==c->id) return YOGA_PTP_REJECTED;
    }
    /* Classification only: no merging or retaining identifiers or coordinates.
     * Never consider a zero-count packet matched to a prior scan here. */
    if(layout->contact_count.size) {
        if(!frame.count) return YOGA_PTP_ZERO_COUNT;
        if(frame.count>frame.slots) return YOGA_PTP_HYBRID_HEAD;
    }
    return YOGA_PTP_CHECKED;
}
