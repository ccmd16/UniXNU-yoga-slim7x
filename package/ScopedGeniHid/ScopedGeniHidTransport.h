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
/* Only WITHDRAWN permits physical RX length rollback.
 * A fault never authorizes a retry, cleanup or release. */
enum scoped_geni_key_launch {
    SCOPED_KEY_LAUNCH_FAULT=-1, SCOPED_KEY_QUIET, SCOPED_KEY_LAUNCHED, SCOPED_KEY_WITHDRAWN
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
     * or missing callback refuses all access on the nonzero path. Use
     * the same function as exclusive only if every call verifies both
     * conditions. The transport can then combine adjacent checks. */
    bool (*irq_quiesced)(void *owner);
    /* Provider's verified per-endpoint attention line sampler: 1
     * asserted, 0 inactive, negative unavailable. No GPIO writes. */
    int (*attention)(void *owner, enum scoped_geni_hid_role target);
    /* Split predicates retain the original, already staged CMD0 gate. */
    int (*commit_keyboard_read)(void *owner, uint32_t cmd, uint32_t irq_mask);
    /* Optional synchronous board boundary for one already validated READ.
     * Inline both the RX length and CMD0 under the same policy as write().
     * Sample readiness before staging and again after clock and mask checks.
     * QUIET has no writes. WITHDRAWN permits only verified length rollback. */
    enum scoped_geni_key_launch (*launch_keyboard_read)(const struct scoped_geni_hid_lease *,
        uint32_t cmd,uint32_t irq_mask,uint32_t rx_length);
    /* Optional indivisible software path. Require a fresh exclusive
     * check and the ordinary register whitelist on every invocation.
     * 1 success, 0 refused MMIO, negative for revoked ownership. */
    int (*read_live)(const struct scoped_geni_hid_lease *,uint32_t offset,uint32_t *out);
};

enum scoped_geni_hid_result {
    SCOPED_GENI_OK=0, SCOPED_GENI_UNOWNED, SCOPED_GENI_UNREADY,
    SCOPED_GENI_FAILED_TRANSFER, SCOPED_GENI_INVALID_DESC, SCOPED_GENI_REFUSED_IO,
    SCOPED_GENI_NOT_QUIESCENT, SCOPED_GENI_ALREADY_ATTEMPTED, SCOPED_GENI_NO_ATTENTION,
    SCOPED_GENI_LED_DEFERRED, SCOPED_GENI_MODE_DEFERRED,
    /* Nonterminal mode diagnoses only. REGISTER/SHAPE/COLLECTION are
     * rejected before any I/O. A bad response is reported only after a
     * successful, quiescent transfer. No feature contents are logged. */
    SCOPED_GENI_MODE_REGISTER, SCOPED_GENI_MODE_SHAPE,
    SCOPED_GENI_MODE_COLLECTION, SCOPED_GENI_MODE_BAD_REPLY,
    SCOPED_GENI_QUERY_DEFERRED, SCOPED_GENI_QUERY_BAD_REPLY,
    SCOPED_GENI_MODE_COMMAND_RESERVED, SCOPED_GENI_MODE_DATA_RESERVED,
    SCOPED_GENI_MODE_COMMAND_ALIAS, SCOPED_GENI_MODE_DATA_ALIAS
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
/* GET_REPORT(Input) for a numbered eight-byte keyboard state. The two
 * independent guards validate the entire extended-ID request and restore
 * the original transfer lengths. No arbitrary payload or feature selector. */
struct scoped_geni_key_query {
    uint16_t command, data;
    uint8_t id, phase;
};
static inline bool scoped_geni_key_step(struct scoped_geni_key_query *g,
        uint32_t reg,uint32_t value,uint32_t dev,uint32_t tx,uint32_t rx) {
    if(!g || g->id<15 || !g->command || !g->data || g->command==g->data) return false;
    switch(g->phase) {
    case 0: if(reg!=GENI_I2C_TX_TRANS_LEN || value!=7) return false; break;
    case 1: if(reg!=GENI_M_CMD0 || value!=((GENI_I2C_OP_WRITE<<GENI_OPCODE_SHIFT)|
                     dev|GENI_I2C_STOP_STRETCH)) return false;
            break;
    case 2: if(reg!=GENI_TX_FIFO || value!=(0x021f0000u|g->command)) return false;
            break;
    case 3: if(reg!=GENI_TX_FIFO || value!=(((uint32_t)g->data<<8)|g->id)) return false;
            break;
    case 4: if(reg!=GENI_I2C_RX_TRANS_LEN || value!=11) return false; break;
    case 5: if(reg!=GENI_M_CMD0 || value!=((GENI_I2C_OP_READ<<GENI_OPCODE_SHIFT)|dev))
                return false;
            break;
    case 6: if(reg!=GENI_I2C_TX_TRANS_LEN || value!=tx) return false; break;
    case 7: if(reg!=GENI_I2C_RX_TRANS_LEN || value!=rx) return false; break;
    default:return false;
    }
    ++g->phase;
    return true;
}

/* Standard I2C-HID Input Mode. A gate belongs to ONE previously parsed
 * touchpad feature transaction. No other feature, value, bus, or register
 * can be selected by the command stream. The native boundary uses its own
 * gate with the descriptor and lengths it retained at acquisition. */
struct scoped_geni_mode_gate {
    uint16_t command, data;
    uint8_t id, phase;
    bool set;
};
static inline bool scoped_geni_mode_step(struct scoped_geni_mode_gate *g,
        uint32_t reg,uint32_t value,uint32_t dev,uint32_t tx,uint32_t rx) {
    if(!g || !g->id || g->id>=15 || !g->command || !g->data || g->data==g->command)
        return false;
    const bool set=g->set;
    switch(g->phase) {
    case 0:
        if(reg!=GENI_I2C_TX_TRANS_LEN || value!=(set?10u:6u)) return false;
        break;
    case 1:
        if(reg!=GENI_M_CMD0 || value!=((GENI_I2C_OP_WRITE<<GENI_OPCODE_SHIFT)|
              dev|(set?0u:GENI_I2C_STOP_STRETCH))) return false;
        break;
    case 2:
        if(reg!=GENI_TX_FIFO || value!=((set?0x03300000u:0x02300000u)|
              ((uint32_t)g->id<<16)|g->command)) return false;
        break;
    case 3:
        if(reg!=GENI_TX_FIFO || value!=((set?0x00040000u:0u)|g->data)) return false;
        break;
    case 4:
        if(set) {
            if(reg!=GENI_TX_FIFO || value!=(0x300u|g->id)) return false;
            g->phase=6;
            return true;
        }
        if(reg!=GENI_I2C_RX_TRANS_LEN || value!=4) return false;
        break;
    case 5:
        if(set || reg!=GENI_M_CMD0 || value!=((GENI_I2C_OP_READ<<GENI_OPCODE_SHIFT)|dev))
            return false;
        break;
    case 6: if(reg!=GENI_I2C_TX_TRANS_LEN || value!=tx) return false; break;
    case 7: if(reg!=GENI_I2C_RX_TRANS_LEN || value!=rx) return false; break;
    default: return false;
    }
    ++g->phase;
    return true;
}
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


