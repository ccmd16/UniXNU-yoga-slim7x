/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../package/yoga-input-lab/YogaPhysicalInput.h"
#include "../package/yoga-input-lab/YogaPrecisionTouchpad.h"

#include "yoga-qtec-fixtures.h"

struct sink {
    unsigned keys,moves,scrolls,last_usage,down;
    int dx,dy,wheel;
    unsigned buttons;
};
static void key(void *c,uint32_t page,uint32_t usage,uint32_t down) {
    struct sink *s=c;
    assert(page==7);
    ++s->keys;s->last_usage=usage;s->down=down;
}
static void pointer(void *c,int32_t x,int32_t y,uint32_t buttons) {
    struct sink *s=c;++s->moves;s->dx=x;s->dy=y;s->buttons=buttons;
}
static void scroll(void *c,int32_t v,int32_t h) {
    struct sink *s=c;assert(h==0);++s->scrolls;s->wheel=v;
}
static void precision_readiness(void) {
    struct yoga_physical_input pad={0};
    struct sink s={0};
    uint8_t combo[sizeof(qtec_mouse)+sizeof(qtec_ptp_model)];
    memcpy(combo,qtec_mouse,sizeof(qtec_mouse));
    memcpy(combo+sizeof(qtec_mouse),qtec_ptp_model,sizeof(qtec_ptp_model));
    assert(yoga_physical_bind_pointer(&pad,combo,sizeof(combo)));
    struct hid_ptp_layout layout={0};
    assert(yoga_ptp_bind(&layout,combo,sizeof(combo)));
    assert(layout.report_id==1 && layout.fingers==1);
    uint8_t precision[]={1,0x0f,100,0,200,0,1};
    assert(yoga_ptp_check(&layout,precision,sizeof(precision))==YOGA_PTP_CHECKED);
    assert(yoga_ptp_check(&layout,precision,sizeof(precision)-1)==YOGA_PTP_REJECTED);
    assert(yoga_ptp_check(&layout,precision,sizeof(precision)+1)==YOGA_PTP_REJECTED);
    precision[2]=0xff;precision[3]=0xff; /* beyond the qualified logical range */
    assert(yoga_ptp_check(&layout,precision,sizeof(precision))==YOGA_PTP_REJECTED);
    precision[2]=100;precision[3]=0;precision[6]=11;
    assert(yoga_ptp_check(&layout,precision,sizeof(precision))==YOGA_PTP_REJECTED);
    precision[0]=2;
    assert(yoga_ptp_check(&layout,precision,sizeof(precision))==YOGA_PTP_OTHER);
    precision[0]=1;precision[6]=1;
    assert(yoga_ptp_check(NULL,precision,sizeof(precision))==YOGA_PTP_UNQUALIFIED);
    uint8_t wire[]={9,0,1,0x0f,100,0,200,0,1};
    assert(yoga_physical_pointer(&pad,wire,sizeof(wire),pointer,scroll,&s)==HID_POINTER_OTHER_REPORT);
    assert(!s.moves && !s.scrolls);
    uint8_t mouse[]={7,0,6,1,5,0,0};
    assert(yoga_physical_pointer(&pad,mouse,sizeof(mouse),pointer,scroll,&s)==HID_POINTER_EVENTS);
    assert(s.moves==1 && s.dx==5 && s.buttons==1);
    yoga_physical_release(&pad,NULL,pointer,&s);
    assert(!pad.pointer_ready && !s.buttons);
    assert(!yoga_physical_bind_pointer(&pad,combo,sizeof(combo)-1)); /* invalid descriptor */
    unsigned changed=0;
    for(unsigned i=sizeof(qtec_mouse);i+1<sizeof(combo);++i)
        if(combo[i]==0x09 && combo[i+1]==0x52) {
            combo[i+1]=0x51; ++changed; /* valid descriptor, no Input Mode capability */
        }
    assert(changed==1 && yoga_physical_bind_pointer(&pad,combo,sizeof(combo)));
    layout=(struct hid_ptp_layout){0};
    assert(!yoga_ptp_bind(&layout,combo,sizeof(combo))); /* optional PTP does not affect legacy */
    assert(!layout.report_id);
    assert(yoga_ptp_check(&layout,precision,sizeof(precision))==YOGA_PTP_UNQUALIFIED);
    assert(yoga_physical_pointer(&pad,mouse,sizeof(mouse),pointer,scroll,&s)==HID_POINTER_EVENTS);
    puts("PASS: synthetic Yoga PTP readiness, bounded packet validation, no PTP cursor, legacy unchanged");
}
static void full_83ed_precision_shape(void) {
    uint8_t descriptor[sizeof(qtec_mouse)+sizeof(qtec_ptp_shape_83ed)];
    memcpy(descriptor,qtec_mouse,sizeof(qtec_mouse));
    memcpy(descriptor+sizeof(qtec_mouse),qtec_ptp_shape_83ed,sizeof(qtec_ptp_shape_83ed));
    struct hid_ptp_layout layout={0};
    struct yoga_physical_input legacy={0};
    assert(yoga_ptp_bind(&layout,descriptor,sizeof(descriptor)));
    assert(layout.fingers==3 && layout.has_confidence==1 && layout.report_bytes==20);
    assert(layout.contact_count.offset==136 && layout.contact_count.max==5);
    assert(layout.scan_time.offset==120 && layout.scan_time.max==65535);
    assert(layout.buttons==1 && layout.button[0].offset==144);
    assert(layout.input_mode.report_id==4 && layout.contact_max.report_id==2);
    assert(yoga_ptp_83ed(&layout));
    struct hid_ptp_layout bad=layout;
    bad.input_mode.field.offset=1; assert(!yoga_ptp_83ed(&bad));
    bad=layout;bad.input_mode.report_id=5; assert(!yoga_ptp_83ed(&bad));
    bad=layout;bad.finger[2].id.size=2; assert(!yoga_ptp_83ed(&bad));
    bad=layout;bad.surface_switch.report_id=4; assert(!yoga_ptp_83ed(&bad));
    for(unsigned i=0;i<3;++i) {
        const struct hid_ptp_finger *f=&layout.finger[i];
        assert(f->confidence.offset==40*i && f->tip.offset==40*i+1 &&
               f->id.offset==40*i+2 && f->id.size==3 && f->id.max==5 &&
               f->x.offset==40*i+8 && f->x.max==3141 &&
               f->y.offset==40*i+24 && f->y.max==1842);
    }
    assert(yoga_physical_bind_pointer(&legacy,descriptor,sizeof(descriptor)));
    uint8_t frame[20]={1,3,100,0,200,0,7,100,0,200,0,11,100,0,200,0,0x34,0x12,5,1};
    assert(yoga_ptp_check(&layout,frame,sizeof(frame))==YOGA_PTP_HYBRID_HEAD);
    frame[18]=3;
    assert(yoga_ptp_check(&layout,frame,sizeof(frame))==YOGA_PTP_CHECKED);
    frame[18]=0;frame[1]=15;frame[6]=19;frame[11]=0;
    assert(yoga_ptp_check(&layout,frame,sizeof(frame))==YOGA_PTP_ZERO_COUNT);
    frame[18]=4;frame[11]=23;
    assert(yoga_ptp_check(&layout,frame,sizeof(frame))==YOGA_PTP_HYBRID_HEAD);
    frame[18]=1;frame[6]=frame[1]; /* bytes beyond contact count are not exposed as contacts */
    assert(yoga_ptp_check(&layout,frame,sizeof(frame))==YOGA_PTP_CHECKED);
    frame[18]=3;
    assert(yoga_ptp_check(&layout,frame,sizeof(frame))==YOGA_PTP_REJECTED);
    frame[6]=19;frame[18]=6; /* above actual count limit even though compiled max is 10 */
    assert(yoga_ptp_check(&layout,frame,sizeof(frame))==YOGA_PTP_REJECTED);
    frame[18]=1;frame[1]=31; /* three-bit IDs 6 and 7 are outside declared 0..5 */
    assert(yoga_ptp_check(&layout,frame,sizeof(frame))==YOGA_PTP_REJECTED);
    frame[1]=27;
    assert(yoga_ptp_check(&layout,frame,sizeof(frame))==YOGA_PTP_REJECTED);
    frame[1]=23;
    assert(yoga_ptp_check(&layout,frame,sizeof(frame)-1)==YOGA_PTP_REJECTED);
    struct sink s={0};
    uint8_t wire[22]={22,0};
    memcpy(wire+2,frame,sizeof(frame));
    assert(yoga_physical_pointer(&legacy,wire,sizeof(wire),pointer,scroll,&s)==HID_POINTER_OTHER_REPORT);
    assert(!s.moves && !s.scrolls);
    puts("PASS: physical-shape 3-slot/5-contact PTP fixture; hybrid, zero, single, invalid; no events");
}
int main(void) {
    precision_readiness();
    full_83ed_precision_shape();
    struct yoga_physical_input in={0};
    struct sink s={0};
    uint8_t k[]={11,0,0x32,0x01,0,4,0,0,0,0,0};
    uint8_t m[]={7,0,6,1,0x88,0x7f,0xff};
    assert(yoga_physical_keys(&in,k,sizeof(k),key,&s)==HID_KBD_IGNORED);
    assert(yoga_physical_pointer(&in,m,sizeof(m),pointer,scroll,&s)==HID_POINTER_OTHER_REPORT);
    uint8_t bad[sizeof(qtec_kbd)];memcpy(bad,qtec_kbd,sizeof(bad));bad[7]=0x36;
    assert(!yoga_physical_bind_keyboard(&in,bad,sizeof(bad)));
    memcpy(bad,qtec_kbd,sizeof(bad));bad[12]=0xe6;
    assert(!yoga_physical_bind_keyboard(&in,bad,sizeof(bad)));
    assert(!yoga_physical_bind_keyboard(&in,qtec_kbd,sizeof(qtec_kbd)-1));
    assert(yoga_physical_bind_keyboard(&in,qtec_kbd,sizeof(qtec_kbd)));
    assert(!yoga_physical_bind_keyboard(&in,qtec_kbd,sizeof(qtec_kbd)));
    memcpy(bad,qtec_mouse,sizeof(qtec_mouse));bad[7]=1;
    assert(!yoga_physical_bind_pointer(&in,bad,sizeof(qtec_mouse)));
    assert(yoga_physical_bind_pointer(&in,qtec_mouse,sizeof(qtec_mouse)));

    assert(yoga_physical_keys(&in,k,sizeof(k),key,&s)==HID_KBD_EVENTS);
    assert(s.keys==2 && s.last_usage==4 && s.down);
    k[0]=9;
    assert(yoga_physical_keys(&in,k,sizeof(k),key,&s)==HID_KBD_IGNORED);
    k[0]=sizeof(k);k[2]=0x33;
    assert(yoga_physical_keys(&in,k,sizeof(k),key,&s)==HID_KBD_IGNORED);
    k[2]=0x32;k[4]=0xff;
    assert(yoga_physical_keys(&in,k,sizeof(k),key,&s)==HID_KBD_IGNORED);
    k[4]=0;k[5]=1;
    assert(yoga_physical_keys(&in,k,sizeof(k),key,&s)==HID_KBD_ROLLOVER_REPORT);
    assert(s.keys==2);
    k[3]=0; k[5]=0;
    for(unsigned slot=5;slot<sizeof(k);++slot) {
        for(unsigned error=2;error<=3;++error) {
            k[slot]=(uint8_t)error;
            assert(yoga_physical_keys(&in,k,sizeof(k),key,&s)==HID_KBD_IGNORED);
            assert(s.keys==2 && s.down && s.last_usage==4);
        }
        k[slot]=0;
    }
    assert(yoga_physical_keys(&in,k,sizeof(k),key,&s)==HID_KBD_EVENTS);
    assert(s.keys==4 && !s.down && s.last_usage==4);
    puts("PASS: keyboard error-array slots preserve state until a real release");

    assert(yoga_physical_pointer(&in,m,sizeof(m),pointer,scroll,&s)==HID_POINTER_EVENTS);
    assert(s.moves==1 && s.dx==-120 && s.dy==127 && s.buttons==1 && s.scrolls==1 && s.wheel==-1);
    m[2]=1;
    assert(yoga_physical_pointer(&in,m,sizeof(m),pointer,scroll,&s)==HID_POINTER_OTHER_REPORT);
    m[2]=6;m[3]=0x80;
    assert(yoga_physical_pointer(&in,m,sizeof(m),pointer,scroll,&s)==HID_POINTER_OTHER_REPORT);
    m[3]=1;
    assert(yoga_physical_pointer(&in,m,sizeof(m)-1,pointer,scroll,&s)==HID_POINTER_OTHER_REPORT);
    m[4]=0x80; /* signed -128 is outside the exact Windows-declared -127..127 */
    assert(yoga_physical_pointer(&in,m,sizeof(m),pointer,scroll,&s)==HID_POINTER_OTHER_REPORT);
    assert(s.moves==1 && s.scrolls==1);
    uint8_t padded[]={7,0,6,1,0,0,0,0xba,0xad,0xbe};
    assert(yoga_physical_pointer(&in,padded,sizeof(padded),pointer,scroll,&s)==HID_POINTER_EVENTS);
    assert(s.moves==1 && s.scrolls==1); /* padding is not a second event */
    padded[0]=10;
    assert(yoga_physical_pointer(&in,padded,sizeof(padded),pointer,scroll,&s)==HID_POINTER_OTHER_REPORT);
    yoga_physical_release(&in,key,pointer,&s);
    assert(!in.keyboard_ready && !in.pointer_ready && s.keys==4 && s.down==0 && s.moves==2 && !s.buttons);
    puts("PASS: actual Yoga keyboard/mouse capability shapes, strict wire-length and report-ID isolation, release");
}
