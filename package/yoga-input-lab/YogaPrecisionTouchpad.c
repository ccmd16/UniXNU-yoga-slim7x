/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The Snapintosh contributors.
 * See LICENSE.snapintosh-input. The pinned Snapintosh a33e9de layout parser
 * and the decode_frame section of hid-ptp/engine.c are identical Git blobs
 * to sqlsec/Snapdragon-Hackintosh b7eb8dd's native-input copies.
 * Compile only layout and frame decoding, not switch.c or the gesture engine. */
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

static int decode_frame(const struct hid_ptp_layout *l, const uint8_t *report, uint32_t len,
                   struct hid_ptp_frame *f)
{
    const uint8_t *body;
    uint32_t bytes;
    if (!l || !report || !len || !f)
        return HID_PTP_BAD_LENGTH;
    if (report[0] != l->report_id)
        return HID_PTP_OTHER_REPORT;
    if (len != l->report_bytes)
        return HID_PTP_BAD_LENGTH;
    body = report + 1;
    bytes = len - 1u;
    memset(f, 0, sizeof(*f));
    f->slots = l->fingers;
    for (uint32_t i = 0; i < l->fingers; i++) {
        const struct hid_ptp_finger *fi = &l->finger[i];
        struct hid_ptp_contact *c = &f->c[i];
        c->tip = hid_ptp_get(body, bytes, &fi->tip) != 0;
        c->confident = l->has_confidence ? hid_ptp_get(body, bytes, &fi->confidence) != 0 : 1;
        c->id = fi->id.size ? hid_ptp_get(body, bytes, &fi->id) : i;
        c->x = sget(body, bytes, &fi->x);
        c->y = sget(body, bytes, &fi->y);
    }
    f->count = hid_ptp_get(body, bytes, &l->contact_count);
    f->scan = hid_ptp_get(body, bytes, &l->scan_time);
    for (uint32_t b = 0; b < l->buttons && b < HID_PTP_MAX_BUTTONS; b++)
        if (l->button[b].size && hid_ptp_get(body, bytes, &l->button[b]))
            f->buttons |= 1u << b;
    return HID_PTP_FRAME;
}

enum { YOGA_PTP_ID = 0x01 };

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
    if(decode_frame(layout,report,bytes,&frame)!=HID_PTP_FRAME ||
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
