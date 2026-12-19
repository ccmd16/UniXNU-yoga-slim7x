/* SPDX-License-Identifier: MIT */
#pragma once
#include "ScopedGeniHidConfig.h"
#include "geni-i2c.h"
#include "i2c-hid.h"
#include "hid-rdesc.h"

/* The caller must supply a proven exclusive lease and safe read/write
 * functions for exactly its authorized controller register window. The
 * interface deliberately cannot map, enable, poll, configure, or claim a
 * physical controller by itself. No built-in kernel caller is linked. */
enum scoped_geni_hid_role {
    SCOPED_GENI_KEYBOARD=1,
    SCOPED_GENI_TOUCHPAD=2
};
struct scoped_geni_hid_lease {
    void *owner;
    uint64_t controller_phys;
    bool (*exclusive)(void *owner);
    bool (*read)(void *owner, uint32_t offset, uint32_t *value);
    bool (*write)(void *owner, uint32_t offset, uint32_t value);
    uint64_t (*micros)(void *owner);
    /* Synchronous waits, each 1..100 us. Revalidate the lease between slices. */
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
    int (*attention)(void *owner, enum scoped_geni_hid_role target);
};

enum scoped_geni_hid_result {
    SCOPED_GENI_OK=0, SCOPED_GENI_UNOWNED, SCOPED_GENI_UNREADY,
    SCOPED_GENI_FAILED_TRANSFER, SCOPED_GENI_INVALID_DESC, SCOPED_GENI_REFUSED_IO,
    SCOPED_GENI_NOT_QUIESCENT, SCOPED_GENI_ALREADY_ATTEMPTED, SCOPED_GENI_NO_ATTENTION,
    SCOPED_GENI_LED_DEFERRED
};
/* Successful idle outcomes have no refusal; report where GPIO went inactive. */
enum scoped_geni_hid_idle {
    SCOPED_GENI_IDLE_NONE=0, SCOPED_GENI_IDLE_START, SCOPED_GENI_IDLE_BEFORE_LENGTH,
    SCOPED_GENI_IDLE_RESTORED_LENGTH
};
struct scoped_geni_hid_report {
    struct i2c_hid_desc descriptor;
    struct hid_rdesc_info layout;
    uint32_t donor_failure;
};
/* A separate one-command transaction; no arbitrary bytes or target. */
enum scoped_geni_hid_result
scoped_geni_keyboard_control(const struct scoped_geni_hid_config *,const struct scoped_geni_hid_lease *,
                             const struct i2c_hid_desc *, bool reset, uint32_t *first_denial);
/* Only a board-authorized, numbered keyboard LED output. DEFERRED means
 * input had priority, with no command or transfer-length write issued. */
enum scoped_geni_hid_result
scoped_geni_keyboard_leds(const struct scoped_geni_hid_config *,const struct scoped_geni_hid_lease *,
                         const struct scoped_geni_hid_report *,uint8_t report_id,
                         uint8_t bits,uint32_t *first_denial);
/* Same operation with a caller-owned first-failure code. No report ABI change. */
enum scoped_geni_hid_result
scoped_geni_hid_probe_diagnostic(const struct scoped_geni_hid_config *,const struct scoped_geni_hid_lease *,
                      enum scoped_geni_hid_role,uint8_t *,uint32_t,struct scoped_geni_hid_report *,uint32_t *);
enum scoped_geni_hid_result
scoped_geni_hid_probe(const struct scoped_geni_hid_config *,const struct scoped_geni_hid_lease *,
                      enum scoped_geni_hid_role,uint8_t *,uint32_t,struct scoped_geni_hid_report *);
enum scoped_geni_hid_result
scoped_geni_hid_read(const struct scoped_geni_hid_config *,const struct scoped_geni_hid_lease *,
                     enum scoped_geni_hid_role,const struct scoped_geni_hid_report *,uint8_t *,uint32_t,uint32_t *);

enum scoped_geni_hid_result
scoped_geni_hid_read_detail(const struct scoped_geni_hid_config *,const struct scoped_geni_hid_lease *,
                     enum scoped_geni_hid_role,const struct scoped_geni_hid_report *,uint8_t *,uint32_t,
                     uint32_t *first_denial,enum scoped_geni_hid_idle *idle);

/* One descriptor probe per invocation: two register-address/read pairs,
 * no SET_POWER, RESET, feature/output report, HID publish or background run.
 * Do not use before exclusive native ownership has been established. */

/* One attention-gated plain input read. No pointer write, RESET, SET_POWER,
 * features or output reports. Consume the buffer only on OK. Validated
 * descriptor and caller-owned serialized work loop required. */
/* Optional first refusal phase only. No register payload, address, key,
 * cursor coordinates or report bytes are retained. */
enum scoped_geni_hid_denial {
    SCOPED_GENI_DENY_NONE=0,SCOPED_GENI_DENY_GUARD_READ,SCOPED_GENI_DENY_WRITE_POLICY,SCOPED_GENI_DENY_IRQ_CHANGED,
    SCOPED_GENI_DENY_CLOCK,SCOPED_GENI_DENY_INITIAL_GPIO,SCOPED_GENI_DENY_PREFLIGHT_GPIO,
    SCOPED_GENI_DENY_ARM_READ_LENGTH,SCOPED_GENI_DENY_POST_ARM_GPIO,SCOPED_GENI_DENY_WRITE_CALLBACK,
    SCOPED_GENI_DENY_TIMEOUT_GUARD,
    SCOPED_GENI_DENY_LEASE, SCOPED_GENI_DENY_IRQ_LEASE,
    SCOPED_GENI_DENY_READ_CALLBACK, SCOPED_GENI_DENY_RECOVERY,
    SCOPED_GENI_DENY_REVALIDATION, SCOPED_GENI_DENY_CLOCK_SOURCE
};


