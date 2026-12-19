/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "hid-keyboard.h"
#include "hid-pointer.h"

struct yoga_physical_input {
    bool keyboard_ready, pointer_ready;
    struct hid_kbd_state keys;
    struct hid_pointer_layout mouse;
    struct hid_pointer_state pointer;
};
/* Actual hardware descriptor required. No I²C I/O or input registration. */
bool yoga_physical_bind_keyboard(struct yoga_physical_input *, const uint8_t *, uint32_t);
bool yoga_physical_bind_keyboard_detail(struct yoga_physical_input *,const uint8_t *,uint32_t,
                                        bool *keyboard_leds);
bool yoga_physical_bind_pointer(struct yoga_physical_input *, const uint8_t *, uint32_t);
/* Wire frames include a two-byte little-endian length. Events go only to a
 * separately verified physical input publisher; never print report bytes. */
int yoga_physical_keys(struct yoga_physical_input *, const uint8_t *, uint32_t,
                       hid_kbd_emit_fn, void *);
int yoga_physical_pointer(struct yoga_physical_input *, const uint8_t *, uint32_t,
                          hid_pointer_move_fn, hid_pointer_scroll_fn, void *);
void yoga_physical_release(struct yoga_physical_input *, hid_kbd_emit_fn,
                           hid_pointer_move_fn, void *);
