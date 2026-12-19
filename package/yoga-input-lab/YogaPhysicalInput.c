/* SPDX-License-Identifier: MIT */
#include "YogaPhysicalInput.h"
#include "hid-rdesc.h"
#include "i2c-hid.h"

#define YOGA_KEY_ID 0x32u
#define YOGA_KEY_BYTES 9u
#define YOGA_MOUSE_ID 0x06u
#define YOGA_MOUSE_BYTES 5u

struct globals {
    uint32_t page, report, size, count, min, max;
};
struct locals {
    uint32_t min, max, mask, count, first;
    bool ranged, range_ended, on_page, bad_led_order;
};

static bool key_layout(const uint8_t *d, uint32_t len,bool *keyboard_leds) {
    struct hid_rdesc_info info;
    if (hid_rdesc_parse(d,len,&info)!=HID_RDESC_OK ||
        hid_rdesc_report_bytes(&info,HID_REPORT_INPUT,YOGA_KEY_ID)!=YOGA_KEY_BYTES)
        return false;
    struct globals g={0}, stack[16];
    struct locals local={.on_page=true};
    unsigned depth=0, sp=0, field=0;
    bool in_keyboard=false;
    unsigned led_bits=0;
    bool led_ok=hid_rdesc_report_bytes(&info,HID_REPORT_OUTPUT,YOGA_KEY_ID)==2;
    for (unsigned i=0; i<len;) {
        const unsigned pre=d[i++], typ=(pre>>2)&3u, tag=pre>>4;
        if (pre==0xfe) return false;
        const unsigned z=pre&3u, size=z==3?4:z;
        if (size>len-i) return false;
        uint32_t v=0;
        for (unsigned j=0; j<size; ++j) v|=(uint32_t)d[i++]<<(8*j);
        if (typ==1) {
            switch(tag) {
            case 0:g.page=v;break;
            case 1:g.min=v;break;
            case 2:g.max=v;break;
            case 7:g.size=v;break;
            case 8:g.report=v;break;
            case 9:g.count=v;break;
            case 10:if(sp==16) return false; stack[sp++]=g;break;
            case 11:if(!sp) return false; g=stack[--sp];break;
            default:break;
            }
        } else if (typ==2) {
            if(tag==0) {
                if (!local.count) local.first=v;
                ++local.count;
                if (v!=led_bits+local.count) local.bad_led_order=true;
                if (v<0xe0u || v>0xe7u || v!=0xdfu+local.count) local.on_page=false;
                else local.mask|=1u<<(v-0xe0u);
            } else if(tag==1) {local.min=v;local.ranged=true;}
            else if(tag==2) {local.max=v;local.range_ended=true;}
            else if(tag==10) return false;  /* do not resolve alternate usages */
        } else if (typ==0) {
            if(tag==10) {
                if (!depth) in_keyboard=v==1 && g.page==1 && local.count==1 && local.first==6;
                ++depth;
            } else if(tag==12) {
                if (!depth) return false;
                if (!--depth) in_keyboard=false;
            } else if(tag==9 && g.report==YOGA_KEY_ID && led_ok) {
                /* An Output of the right length may be vendor data. Only
                 * accept ordered LED usages 1..5 then optional padding.
                 * Unsupported output must never suppress keyboard input. */
                if(!in_keyboard || !g.size || !g.count || g.size>8 || g.count>8 ||
                   g.size*g.count>8-led_bits) led_ok=false;
                else if(v&1u) led_ok=led_bits>=5;
                else {
                    const bool range=local.ranged && local.range_ended && !local.count &&
                        local.min==led_bits+1 && local.max==led_bits+g.count;
                    const bool list=!local.ranged && !local.range_ended &&
                        local.count==g.count && !local.bad_led_order;
                    led_ok=v==2 && g.page==8 && g.size==1 && !g.min && g.max==1 &&
                           led_bits+g.count<=5 && (range || list);
                }
                if(led_ok) led_bits+=g.size*g.count;
            } else if(tag==8 && g.report==YOGA_KEY_ID) {
                if(!in_keyboard) return false;
                if(field==0) {
                    const bool consecutive=local.ranged && local.range_ended &&
                         local.min==0xe0 && local.max==0xe7 && !local.count;
                    const bool explicit_list=!local.ranged && !local.range_ended &&
                         local.count==8 && local.first==0xe0 && local.on_page && local.mask==255;
                    /* Explicit list must be exactly E0..E7 in ascending item order. */
                    if (!(consecutive || explicit_list) || g.page!=7 || g.min ||
                        g.max!=1 || g.size!=1 || g.count!=8 || v!=2) return false;
                } else if(field==1) {
                    if (g.size>8 || g.count>8 || g.size*g.count!=8 || !(v&1u)) return false;
                } else if(field==2) {
                    if (v!=0 || g.page!=7 || g.min || g.max<0x65 || g.max>255 ||
                        g.size!=8 || g.count!=6 || local.count || !local.ranged ||
                        !local.range_ended || local.min || local.max<0x65) return false;
                } else return false;
                ++field;
            }
            local=(struct locals){.on_page=true};
        }
    }
    if(depth || sp || field!=3) return false;
    if(keyboard_leds) *keyboard_leds=led_ok && led_bits>=5;
    return true;
}

bool yoga_physical_bind_keyboard(struct yoga_physical_input *state,const uint8_t *d,uint32_t len) {
    return yoga_physical_bind_keyboard_detail(state,d,len,0);
}

bool yoga_physical_bind_keyboard_detail(struct yoga_physical_input *state,const uint8_t *d,
                                        uint32_t len,bool *keyboard_leds) {
    /* The caller must release current held keys before rebinding or detaching. */
    if(keyboard_leds) *keyboard_leds=false;
    if(!state || state->keyboard_ready || !d || !len || len>I2C_HID_MAX_RDESC ||
       !key_layout(d,len,keyboard_leds)) return false;
    state->keys=(struct hid_kbd_state){0};
    state->keyboard_ready=true;
    return true;
}

bool yoga_physical_bind_pointer(struct yoga_physical_input *state,const uint8_t *d,uint32_t len) {
    if(!state || state->pointer_ready || !d || !len || len>I2C_HID_MAX_RDESC) return false;
    struct hid_pointer_layout l;
    if(hid_pointer_layout(d,len,&l)!=HID_POINTER_OK || l.report_id!=YOGA_MOUSE_ID ||
       l.report_bytes!=YOGA_MOUSE_BYTES || l.buttons!=3 || l.buttons_offset!=0 ||
       l.x.offset!=8 || l.y.offset!=16 || l.wheel.offset!=24 || l.pan.size ||
       l.x.size!=8 || l.y.size!=8 || l.wheel.size!=8 ||
       !l.x.is_signed || !l.y.is_signed || !l.wheel.is_signed) return false;
    state->mouse=l;
    state->pointer=(struct hid_pointer_state){0};
    state->pointer_ready=true;
    return true;
}

static const uint8_t *numbered(const uint8_t *wire,uint32_t got,uint32_t bytes,uint8_t id) {
    /* A polled I2C-HID transfer may read the device's whole advertised
     * input window. Its prefix, not transfer count or padding, is the length. */
    if(!wire || got<bytes+2u || got>I2C_HID_MAX_INPUT ||
       wire[0]!=bytes+2u || wire[1]!=0 || wire[2]!=id) return 0;
    return wire+2;
}

int yoga_physical_keys(struct yoga_physical_input *state, const uint8_t *wire,uint32_t got,
                      hid_kbd_emit_fn emit,void *ctx) {
    const uint8_t *payload=numbered(wire,got,YOGA_KEY_BYTES,YOGA_KEY_ID);
    if(!state || !state->keyboard_ready || !emit || !payload || payload[2]) return HID_KBD_IGNORED;
    // HID POSTFail and ErrorUndefined are invalid snapshots, not empty
    // key slots. Retain held state until an actual valid report replaces it.
    for(unsigned i=3;i<YOGA_KEY_BYTES;++i)
        if(payload[i]==2u || payload[i]==3u) return HID_KBD_IGNORED;
    uint8_t donor[YOGA_KEY_BYTES]={HID_KBD_REPORT_KEYS};
    for(unsigned i=1;i<YOGA_KEY_BYTES;++i) donor[i]=payload[i];
    return hid_kbd_translate(&state->keys,donor,sizeof(donor),emit,ctx);
}

int yoga_physical_pointer(struct yoga_physical_input *state,const uint8_t *wire,uint32_t got,
                          hid_pointer_move_fn move,hid_pointer_scroll_fn scroll,void *ctx) {
    const uint8_t *payload=numbered(wire,got,YOGA_MOUSE_BYTES,YOGA_MOUSE_ID);
    if(!state || !state->pointer_ready || !move || !scroll || !payload || (payload[1]&0xf8u) ||
       payload[2]==0x80u || payload[3]==0x80u || payload[4]==0x80u)
        return HID_POINTER_OTHER_REPORT;
    return hid_pointer_translate(&state->mouse,&state->pointer,payload,YOGA_MOUSE_BYTES,move,scroll,ctx);
}

void yoga_physical_release(struct yoga_physical_input *state,hid_kbd_emit_fn emit,
                           hid_pointer_move_fn move,void *ctx) {
    if(!state) return;
    if(state->keyboard_ready && emit) hid_kbd_release_all(&state->keys,emit,ctx);
    if(state->pointer_ready && state->pointer.buttons && move) move(ctx,0,0,0);
    *state=(struct yoga_physical_input){0};
}
