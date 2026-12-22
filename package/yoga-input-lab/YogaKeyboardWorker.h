/* SPDX-License-Identifier: MIT */
#ifndef YOGA_KEYBOARD_WORKER_H
#define YOGA_KEYBOARD_WORKER_H
#include "YogaOwnedInputSession.h"

/* The actual platform provider uses a command gate / work loop and supplies
 * a validated lease for that one QUP controller. This serialized adapter
 * cannot acquire controller ownership, enable polling, or map any register.
 * This is a separate inert milestone; do not install an automatic caller. */
struct yoga_keyboard_publisher {
    void *provider;
    void *(*start)(void *provider, const struct yoga_input_session *);
    bool (*send)(void *device, const struct yoga_input_session *);
    void (*stop)(void *device);  /* emits all-clear before synchronous detach */
};

enum yoga_keyboard_worker_state { YOGA_KW_NEW, YOGA_KW_ATTACHING,
                                  YOGA_KW_ONLINE, YOGA_KW_RETIRED };
struct yoga_keyboard_worker {
    enum yoga_keyboard_worker_state state;
    struct yoga_input_session input;
    struct yoga_keyboard_publisher publisher;
    void *device;
    /* Work-loop local only. No key identities or event history. */
    uint64_t published_us, last_make_us;
    uint32_t max_read_us, max_hid_us;
    void (*published_make)(void);
    bool made_key;
};

enum yoga_snap_result yoga_keyboard_worker_start(
    struct yoga_keyboard_worker *, const struct yoga_snap_lease *,
    const struct yoga_keyboard_publisher *, uint8_t *, uint32_t);
enum yoga_input_poll yoga_keyboard_worker_poll(
    struct yoga_keyboard_worker *, uint8_t *, uint32_t);
enum yoga_input_poll yoga_keyboard_worker_poll_marker(struct yoga_keyboard_worker *,uint8_t *,
                                                       uint32_t,enum yoga_input_marker *);
void yoga_keyboard_worker_stop(struct yoga_keyboard_worker *);
#endif
