/* SPDX-License-Identifier: MIT */
#ifndef YOGA_SNAP_I2C_PROOF_H
#define YOGA_SNAP_I2C_PROOF_H
#include <stdbool.h>
#include <stdint.h>
#include "geni-i2c.h"
#include "hid-rdesc.h"
#include "i2c-hid.h"

/* The caller must supply a proven exclusive lease and safe read/write
 * functions for exactly the ACPI I2C1/Linux i2c0 register window. The
 * interface deliberately cannot map, enable, poll, configure, or claim a
 * physical controller by itself. No built-in kernel caller is linked. */
enum yoga_snap_hid_target {
    YOGA_SNAP_KEYBOARD=1,
    YOGA_SNAP_TOUCHPAD=2
};
struct yoga_snap_lease {
    void *owner;
    uint64_t controller_phys;
    bool (*exclusive)(void *owner);
    bool (*read)(void *owner, uint32_t offset, uint32_t *value);
    bool (*write)(void *owner, uint32_t offset, uint32_t value);
    uint64_t (*micros)(void *owner);
    void (*pause)(void *owner, uint32_t microseconds);
    /* Verify board GCC branch/vote state through protected reads; never enable a clock. */
    bool (*clocks)(void *owner);
    /* Required for the intact #94 common/error mask. The native platform
     * must already own this exact interrupt source and guarantee the
     * polled operation has no concurrent handler (e.g. source held in its
     * interrupt domain). Merely observing M_IRQ_EN is NOT proof. A false
     * or missing callback refuses all access on the nonzero path. */
    bool (*irq_quiesced)(void *owner);
    /* Provider's verified per-endpoint attention line sampler: 1
     * asserted, 0 inactive, negative unavailable. No GPIO writes. */
    int (*attention)(void *owner, enum yoga_snap_hid_target target);
};

enum yoga_snap_result {
    YOGA_SNAP_OK=0, YOGA_SNAP_UNOWNED, YOGA_SNAP_UNREADY,
    YOGA_SNAP_FAILED_TRANSFER, YOGA_SNAP_INVALID_DESC, YOGA_SNAP_REFUSED_IO,
    YOGA_SNAP_NOT_QUIESCENT, YOGA_SNAP_ALREADY_ATTEMPTED, YOGA_SNAP_NO_ATTENTION
};
struct yoga_snap_report {
    struct i2c_hid_desc descriptor;
    struct hid_rdesc_info layout;
    uint32_t donor_failure;
};
/* One descriptor probe per invocation: two register-address/read pairs,
 * no SET_POWER, RESET, feature/output report, HID publish or background run.
 * Do not use before exclusive native ownership has been established. */
enum yoga_snap_result
yoga_snap_probe_one(const struct yoga_snap_lease *lease, enum yoga_snap_hid_target target,
                    uint8_t *desc_buffer, uint32_t capacity, struct yoga_snap_report *result);
/* One attention-gated plain input read. No pointer write, RESET, SET_POWER,
 * features or output reports. Consume the buffer only on OK. Validated
 * descriptor and caller-owned serialized work loop required. */
/* Optional first refusal phase only. No register payload, address, key,
 * cursor coordinates or report bytes are retained. */
enum yoga_snap_denial_phase {
    YOGA_DENY_NONE=0,YOGA_DENY_GUARD_READ,YOGA_DENY_WRITE_POLICY,YOGA_DENY_IRQ_CHANGED,
    YOGA_DENY_CLOCK,YOGA_DENY_INITIAL_GPIO,YOGA_DENY_PREFLIGHT_GPIO,
    YOGA_DENY_ARM_READ_LENGTH,YOGA_DENY_POST_ARM_GPIO,YOGA_DENY_WRITE_CALLBACK,
    YOGA_DENY_TIMEOUT_GUARD
};
enum yoga_snap_result
yoga_snap_read_one_diagnostic(const struct yoga_snap_lease *, enum yoga_snap_hid_target,
                  const struct yoga_snap_report *, uint8_t *, uint32_t, uint32_t *first_denial);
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
