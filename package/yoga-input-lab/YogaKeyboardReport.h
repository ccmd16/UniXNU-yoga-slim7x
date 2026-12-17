/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
#include "YogaOwnedInputSession.h"

static const uint8_t yoga_kbd_report_desc[] = {
    0x05,1, 0x09,6, 0xa1,1,
    0x05,7, 0x19,0xe0, 0x29,0xe7, 0x15,0, 0x25,1,
    0x75,1, 0x95,8, 0x81,2, 0x75,8, 0x95,1, 0x81,1,
    0x05,7, 0x19,0, 0x2a,0xff,0, 0x15,0, 0x26,0xff,0,
    0x75,8, 0x95,6, 0x81,0, 0xc0
};
/* One canonical eight-byte snapshot, not a sequence of fake keypresses.
 * Caller advances this only for a complete validated physical FIFO report.
 * Only the separate in-kernel IOHID sink may transport this buffer. */
static inline bool yoga_native_keyboard_report(const struct yoga_input_session *s, uint8_t out[8]) {
    if(!s || !out || !s->online || s->target!=YOGA_SNAP_KEYBOARD ||
       !s->route.keyboard_ready || s->route.pointer_ready || s->route.keys.consumer)
        return false;
    out[0]=s->route.keys.modifiers;
    out[1]=0;
    for(unsigned i=0;i<6;++i) out[i+2]=s->route.keys.keys[i];
    return true;
}
