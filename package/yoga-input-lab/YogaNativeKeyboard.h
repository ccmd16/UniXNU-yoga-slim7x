/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
class IOService;
extern "C" {
#else
#include <stdbool.h>
typedef struct IOService IOService;
#endif
struct yoga_input_session;

/* Private source-driver entry points; never published as a user client.
 * Call with the proven board provider on its serialized work loop. */
IOService *yoga_native_keyboard_start(IOService *provider, const struct yoga_input_session *prepared);
bool yoga_native_keyboard_deliver(IOService *device, const struct yoga_input_session *input);
void yoga_native_keyboard_stop(IOService *device);

#ifdef __cplusplus
}
#endif
