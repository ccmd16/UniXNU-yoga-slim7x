/* SPDX-License-Identifier: MIT */
#ifndef YOGA_SNAP_I2C_PROOF_H
#define YOGA_SNAP_I2C_PROOF_H
#include <stdbool.h>
#include <stdint.h>
#include "geni-i2c.h"
#include "hid-rdesc.h"
#include "i2c-hid.h"

#include "../ScopedGeniHid/ScopedGeniHidTransport.h"

/* Compatibility names for the existing Yoga object build and callers. */
#define yoga_snap_hid_target scoped_geni_hid_role
#define yoga_snap_lease scoped_geni_hid_lease
#define yoga_snap_result scoped_geni_hid_result
#define yoga_snap_denial_phase scoped_geni_hid_denial
#define yoga_snap_report scoped_geni_hid_report
#define YOGA_SNAP_KEYBOARD SCOPED_GENI_KEYBOARD
#define YOGA_SNAP_TOUCHPAD SCOPED_GENI_TOUCHPAD
#define YOGA_SNAP_OK SCOPED_GENI_OK
#define YOGA_SNAP_UNOWNED SCOPED_GENI_UNOWNED
#define YOGA_SNAP_UNREADY SCOPED_GENI_UNREADY
#define YOGA_SNAP_FAILED_TRANSFER SCOPED_GENI_FAILED_TRANSFER
#define YOGA_SNAP_INVALID_DESC SCOPED_GENI_INVALID_DESC
#define YOGA_SNAP_REFUSED_IO SCOPED_GENI_REFUSED_IO
#define YOGA_SNAP_NOT_QUIESCENT SCOPED_GENI_NOT_QUIESCENT
#define YOGA_SNAP_ALREADY_ATTEMPTED SCOPED_GENI_ALREADY_ATTEMPTED
#define YOGA_SNAP_NO_ATTENTION SCOPED_GENI_NO_ATTENTION
#define YOGA_SNAP_LED_DEFERRED SCOPED_GENI_LED_DEFERRED
#define YOGA_SNAP_MODE_DEFERRED SCOPED_GENI_MODE_DEFERRED
#define YOGA_QTEC_LED_ID 0x32u
#define YOGA_DENY_NONE SCOPED_GENI_DENY_NONE
#define YOGA_DENY_GUARD_READ SCOPED_GENI_DENY_GUARD_READ
#define YOGA_DENY_WRITE_POLICY SCOPED_GENI_DENY_WRITE_POLICY
#define YOGA_DENY_IRQ_CHANGED SCOPED_GENI_DENY_IRQ_CHANGED
#define YOGA_DENY_CLOCK SCOPED_GENI_DENY_CLOCK
#define YOGA_DENY_INITIAL_GPIO SCOPED_GENI_DENY_INITIAL_GPIO
#define YOGA_DENY_PREFLIGHT_GPIO SCOPED_GENI_DENY_PREFLIGHT_GPIO
#define YOGA_DENY_ARM_READ_LENGTH SCOPED_GENI_DENY_ARM_READ_LENGTH
#define YOGA_DENY_POST_ARM_GPIO SCOPED_GENI_DENY_POST_ARM_GPIO
#define YOGA_DENY_WRITE_CALLBACK SCOPED_GENI_DENY_WRITE_CALLBACK
#define YOGA_DENY_TIMEOUT_GUARD SCOPED_GENI_DENY_TIMEOUT_GUARD

/* Diagnostics never report key data, raw lengths or other report IDs. */
enum yoga_key_reply_error {
    YOGA_QUERY_NONE=0, YOGA_QUERY_EMPTY, YOGA_QUERY_LENGTH, YOGA_QUERY_ID,
    YOGA_QUERY_RESERVED, YOGA_QUERY_DESCRIPTOR
};
enum yoga_snap_result yoga_snap_keyboard_idle_state(const struct yoga_snap_lease *,
        const struct yoga_snap_report *,bool *,uint32_t *,enum yoga_key_reply_error *);
struct hid_ptp_layout;
enum yoga_snap_result yoga_snap_input_mode(const struct yoga_snap_lease *,
    const struct yoga_snap_report *,const struct hid_ptp_layout *,bool set,uint8_t *,uint32_t *);

enum yoga_snap_result
yoga_snap_write_leds(const struct yoga_snap_lease *,const struct yoga_snap_report *,
                     uint8_t bits,uint32_t *first_denial);
enum yoga_snap_result
yoga_snap_probe_one_diagnostic(const struct yoga_snap_lease *,enum yoga_snap_hid_target,
                     uint8_t *,uint32_t,struct yoga_snap_report *,uint32_t *);
enum yoga_snap_result
yoga_snap_probe_one(const struct yoga_snap_lease *lease, enum yoga_snap_hid_target target,
                    uint8_t *desc_buffer, uint32_t capacity, struct yoga_snap_report *result);
enum yoga_snap_result
yoga_snap_read_one_diagnostic(const struct yoga_snap_lease *, enum yoga_snap_hid_target,
                  const struct yoga_snap_report *, uint8_t *, uint32_t, uint32_t *first_denial);
enum yoga_snap_result
yoga_snap_read_one_detail(const struct yoga_snap_lease *, enum yoga_snap_hid_target,
                  const struct yoga_snap_report *, uint8_t *, uint32_t, uint32_t *first_denial,
                  enum scoped_geni_hid_idle *idle);
enum yoga_snap_result
yoga_snap_read_one(const struct yoga_snap_lease *, enum yoga_snap_hid_target,
                  const struct yoga_snap_report *, uint8_t *, uint32_t);

/* Native lab-facing entry. Allocate the work buffer in the provider, not the
 * kernel stack. State belongs to the one controller and must not be reset
 * during an active boot. It never claims reservation on its own or logs data. */
struct yoga_snap_trial { uint32_t attempted; };
struct yoga_snap_summary {
    enum yoga_snap_result outcome;
    uint32_t donor_status, descriptor_bytes, input_report_bytes;
};
enum yoga_snap_result
yoga_snap_keyboard_trial(struct yoga_snap_trial *state, const struct yoga_snap_lease *lease,
                         uint8_t *work, uint32_t capacity, struct yoga_snap_summary *summary);
#endif
