/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../package/yoga-input-lab/YogaPhysicalInput.h"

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
int main(void) {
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
