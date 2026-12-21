/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
class IOService;
struct yoga_input_session;
struct yoga_legacy_pointer_report;
struct yoga_precision_event;

/* Native service candidate. All calls from the owning controller's work
 * loop; the publisher neither opens a bus nor claims an IRQ. Its source
 * cannot be armed merely by patching an IOHID personality property. */
void *yoga_event_pointer_start(void *,const yoga_input_session *);
bool yoga_event_pointer_deliver(void *,const yoga_legacy_pointer_report *);
void yoga_event_pointer_stop(void *);
extern "C" {
bool yoga_event_gesture(void *,const yoga_precision_event *);
void *yoga_event_keyboard_start(void *,const yoga_input_session *);
bool yoga_event_keyboard_deliver(void *,const yoga_input_session *);
// Called only on the owner work loop, while the keyboard is retained.
bool yoga_take_pending_leds(void *keyboard,uint8_t *bits);
void yoga_event_keyboard_stop(void *);
// SS0 owns enumeration, the provider and a dedicated serial work loop.
// Run all three calls on that loop. Close consumes the returned reference.
void *yoga_mouse_open(void *provider,void *loop,uint32_t vendor,uint32_t product,uint32_t version);
bool yoga_mouse_emit(void *device,uint32_t buttons,int32_t x,int32_t y);
void yoga_mouse_close(void *device);
}
