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
struct yoga_snap_lease {
    void *owner;
    uint64_t controller_phys;
    bool (*exclusive)(void *owner);
    bool (*read)(void *owner, uint32_t offset, uint32_t *value);
    bool (*write)(void *owner, uint32_t offset, uint32_t value);
    uint64_t (*micros)(void *owner);
    void (*pause)(void *owner, uint32_t microseconds);
};

enum yoga_snap_hid_target {
    YOGA_SNAP_KEYBOARD=1,
    YOGA_SNAP_TOUCHPAD=2
};

enum yoga_snap_result {
    YOGA_SNAP_OK=0, YOGA_SNAP_UNOWNED, YOGA_SNAP_UNREADY,
    YOGA_SNAP_FAILED_TRANSFER, YOGA_SNAP_INVALID_DESC, YOGA_SNAP_REFUSED_IO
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
#endif
