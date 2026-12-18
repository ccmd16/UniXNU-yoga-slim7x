/* SPDX-License-Identifier: MIT */
#pragma once
class IOService;
struct yoga_input_session;
struct yoga_legacy_pointer_report;

/* Native service candidate. All calls from the owning controller's work
 * loop; the publisher neither opens a bus nor claims an IRQ. Its source
 * cannot be armed merely by patching an IOHID personality property. */
void *yoga_event_pointer_start(void *,const yoga_input_session *);
bool yoga_event_pointer_deliver(void *,const yoga_legacy_pointer_report *);
void yoga_event_pointer_stop(void *);
extern "C" {
void *yoga_event_keyboard_start(void *,const yoga_input_session *);
bool yoga_event_keyboard_deliver(void *,const yoga_input_session *);
void yoga_event_keyboard_stop(void *);
}
