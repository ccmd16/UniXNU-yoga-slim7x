/* SPDX-License-Identifier: MIT */
/* Scoped GENI I2C/HID transport: no board address, register identity,
 * IOKit match, macOS version, class ABI, or security policy in this file.
 * The caller selects a reviewed board policy and supplies a live lease.
 * Compiles independently with the pinned common Snapintosh C headers. */
#include "ScopedGeniHidTransport.h"
#include <stddef.h>
#define SCOPED_GENI_TRIAL_MAX_US 350000u
struct guarded_bus {
    const struct scoped_geni_hid_lease *lease;
    const struct scoped_geni_hid_config *config;
    uint32_t saved_tx, saved_rx, expected_irq;
    uint16_t pointer;
    uint32_t expected_rx;
    uint8_t address, commands;
    uint32_t ticks;
    enum scoped_geni_hid_role target;
    bool reading, input_only;
    uint32_t control_word;
    bool control_sent;
    /* Nonzero only on a numbered 6-byte LED transaction. */
    uint16_t led_tail;
    bool led_armed, led_sent;
    struct scoped_geni_mode_gate mode;
    struct scoped_geni_key_query key_query;
    uint64_t start, last;
    bool denied;
    uint32_t *first_denial;
    /* Input: keep the proposed read length in software until the final
     * attention check. No physical write is issued for a cancelled poll. */
    bool pending_rx, attempted_write, vanished, cancelled_rx, quiet, deferred_query;
};

static void deny(struct guarded_bus *b,enum scoped_geni_hid_denial stage) {
    b->denied=true;
    if(b->first_denial && !*b->first_denial) *b->first_denial=(uint32_t)stage;
}
static bool tool_owns(struct guarded_bus *b) {
    if (b->denied) return false;
    if (!b->lease->exclusive(b->lease->owner)) {
        deny(b, SCOPED_GENI_DENY_LEASE);
        return false;
    }
    /* A single live predicate may verify both the provider and its masked
     * interrupt, under the same lock. Do not take that lock and read the
     * same GIC registers twice in succession in that case. Never cache the
     * result across callbacks or skip an independent interrupt check. */
    if (b->expected_irq && b->lease->irq_quiesced!=b->lease->exclusive &&
        (!b->lease->irq_quiesced || !b->lease->irq_quiesced(b->lease->owner))) {
        deny(b, SCOPED_GENI_DENY_IRQ_LEASE);
        return false;
    }
    return true;
}
static bool checked_read(struct guarded_bus *b, uint32_t reg, uint32_t *value) {
    /* Preserve independent interrupt predicates and the generic
     * path. No ownership result is reused for a later access. */
    if (!b->denied && b->lease->read_live &&
        b->lease->irq_quiesced==b->lease->exclusive &&
        reg<GENI_WINDOW_BYTES && !(reg&3u) && (reg!=GENI_RX_FIFO || b->reading)) {
        const int status=b->lease->read_live(b->lease,reg,value);
        if (status==1) return true;
        deny(b,status<0 ? SCOPED_GENI_DENY_LEASE : SCOPED_GENI_DENY_READ_CALLBACK);
        return false;
    }
    if (!tool_owns(b) || reg >= GENI_WINDOW_BYTES || (reg & 3u) ||
        (reg == GENI_RX_FIFO && !b->reading)) {
        deny(b,SCOPED_GENI_DENY_GUARD_READ);
        return false;
    }
    if (!b->lease->read(b->lease->owner, reg, value)) {
        deny(b, SCOPED_GENI_DENY_READ_CALLBACK);
        return false;
    }
    return true;
}
static uint32_t donor_read(void *ctx, uint32_t reg) {
    uint32_t value;
    return checked_read(ctx, reg, &value) ? value : UINT32_MAX;
}
static bool whitelist_write(struct guarded_bus *b, uint32_t reg, uint32_t value) {
    if(b->key_query.id && reg!=GENI_M_IRQ_EN && reg!=GENI_M_IRQ_CLEAR)
        return b->target==SCOPED_GENI_KEYBOARD && !b->mode.id &&
            scoped_geni_key_step(&b->key_query,reg,value,(uint32_t)b->address<<GENI_I2C_ADDR_SHIFT,
                                 b->saved_tx,b->saved_rx);
    if(b->mode.id && reg!=GENI_M_IRQ_EN && reg!=GENI_M_IRQ_CLEAR)
        return b->target==SCOPED_GENI_TOUCHPAD &&
            scoped_geni_mode_step(&b->mode,reg,value,(uint32_t)b->address<<GENI_I2C_ADDR_SHIFT,
                                  b->saved_tx,b->saved_rx);
    switch(reg) {
        case GENI_M_IRQ_EN: return value==0 || value==b->expected_irq; /* virtual only */
        case GENI_M_IRQ_CLEAR: return b->commands && value && !(value & ~GENI_IRQ_EVENTS);
        case GENI_M_CMD_CTRL: return false; /* no CANCEL, ABORT, or recovery command */
        case GENI_M_CMD0: {
            const uint32_t kind=value >> GENI_OPCODE_SHIFT;
            const uint32_t device=(uint32_t)b->address << GENI_I2C_ADDR_SHIFT;
            if (b->control_word)
                return (!b->led_tail || b->led_armed) && !b->commands &&
                       value==((GENI_I2C_OP_WRITE<<GENI_OPCODE_SHIFT)|device);
            if (b->input_only)
                return !b->commands && kind==GENI_I2C_OP_READ &&
                       value==((kind<<GENI_OPCODE_SHIFT)|device);
            if (b->commands >= 4) return false;
            if(kind==GENI_I2C_OP_READ)
                return (b->commands & 1u) && value==((kind<<GENI_OPCODE_SHIFT)|device);
            return !(b->commands & 1u) && kind==GENI_I2C_OP_WRITE &&
                   value==((kind<<GENI_OPCODE_SHIFT)|device|GENI_I2C_STOP_STRETCH);
        }
        case GENI_I2C_TX_TRANS_LEN:
            if(b->led_tail) return !b->commands ? (!b->led_armed && value==6) :
                                                  (b->led_sent && value==b->saved_tx);
            return b->control_word ? (b->commands ? value==b->saved_tx : value==4) :
                                      ((!b->input_only && value==2) || value==b->saved_tx);
        case GENI_I2C_RX_TRANS_LEN: return (!b->control_word && value==b->expected_rx) || value==b->saved_rx;
        case GENI_TX_FIFO:
            if (b->led_tail) return b->commands==1 && !b->led_sent &&
                value==(b->control_sent ? b->led_tail : b->control_word);
            if (b->control_word) return b->commands==1 && !b->control_sent && value==b->control_word;
            return !b->input_only && (b->commands & 1u) && value==b->pointer;
        default: return false;
    }
}
static void donor_write(void *ctx,uint32_t reg,uint32_t value) {
    struct guarded_bus *b=ctx;
    if (!tool_owns(b) || !whitelist_write(b,reg,value)) {
        deny(b, reg == GENI_M_CMD_CTRL ? SCOPED_GENI_DENY_RECOVERY : SCOPED_GENI_DENY_WRITE_POLICY);
        return;
    }
    /* The donor's MASKED start requests zero and its stop restores the
     * saved value. Treat both requests as virtual; never write IRQ_EN. */
    uint32_t actual;
    if (!checked_read(b,GENI_M_IRQ_EN,&actual) || actual!=b->expected_irq) {
        deny(b,SCOPED_GENI_DENY_IRQ_CHANGED);
        return;
    }
    if (reg==GENI_M_IRQ_EN) return;
    if (b->led_tail && reg==GENI_I2C_TX_TRANS_LEN && !b->commands)
        b->led_armed=true;
    if (b->control_word && reg==GENI_TX_FIFO) {
        if (b->control_sent) b->led_sent=true;
        b->control_sent=true;
    }
    if (b->input_only && !b->commands && reg==GENI_I2C_RX_TRANS_LEN &&
        !b->pending_rx && value==b->expected_rx) {
        b->pending_rx=true;
        return;
    }
    /* The key-query gate has validated a seven-byte GET_REPORT header.
     * Defer even its length write until the command is ready to launch. */
    if (b->key_query.id && !b->commands && reg==GENI_I2C_TX_TRANS_LEN &&
        b->key_query.phase==1) return;
    if(reg==GENI_M_CMD0) {
        uint32_t clock;
        /* Own the controller first; hardware checks do not create a lease. */
        if(!checked_read(b,GENI_SER_M_CLK_CFG,&clock) || clock!=b->config->serial_timebase) {
            deny(b,SCOPED_GENI_DENY_CLOCK);
            return;
        }
        if (!b->lease->clocks(b->lease->owner)) {
            deny(b, SCOPED_GENI_DENY_CLOCK_SOURCE);
            return;
        }
        if (b->key_query.id && !b->commands) {
            /* Prefer an arriving physical report over the optional snapshot.
             * Only a fully virtual command can be abandoned as deferred. */
            if (b->key_query.phase!=2 || b->attempted_write || !b->lease->attention) {
                deny(b,SCOPED_GENI_DENY_WRITE_POLICY);
                return;
            }
            if (!tool_owns(b)) return;
            const int ready=b->lease->attention(b->lease->owner,b->target);
            if (!tool_owns(b)) return;
            if (ready==1) {
                b->deferred_query=true;
                b->first_denial=NULL; /* virtual donor unwind is not a refusal */
                b->denied=true;
                return;
            }
            if (ready!=0) {
                deny(b,SCOPED_GENI_DENY_PREFLIGHT_GPIO);
                return;
            }
            b->attempted_write=true;
            if (!b->lease->write(b->lease->owner,GENI_I2C_TX_TRANS_LEN,7)) {
                deny(b,SCOPED_GENI_DENY_WRITE_CALLBACK);
                return;
            }
            if (!checked_read(b,GENI_M_IRQ_EN,&actual) || actual!=b->expected_irq) {
                deny(b,SCOPED_GENI_DENY_IRQ_CHANGED);
                return;
            }
        }
        if (b->input_only) {
            /* On the native owner there is no separate interrupt predicate.
             * Let its single board operation bracket the RX store with two
             * qualified clock snapshots and two independent GPIO samples.
             * The donor still owns the command, FIFO, timeout and unwind. */
            if (b->target==SCOPED_GENI_KEYBOARD && b->lease->launch_keyboard_read &&
                b->lease->irq_quiesced==b->lease->exclusive) {
                if (!b->pending_rx || b->attempted_write || !tool_owns(b)) {
                    deny(b,SCOPED_GENI_DENY_WRITE_POLICY);
                    return;
                }
                const enum scoped_geni_key_launch rc=b->lease->launch_keyboard_read(
                    b->lease,value,b->expected_irq,b->expected_rx);
                if (rc==SCOPED_KEY_QUIET) {
                    b->quiet=true;
                    b->first_denial=NULL;
                    b->denied=true;
                    return;
                }
                b->attempted_write=true;
                if (rc!=SCOPED_KEY_LAUNCHED) {
                    b->cancelled_rx=rc==SCOPED_KEY_WITHDRAWN;
                    deny(b,b->cancelled_rx ? SCOPED_GENI_DENY_POST_ARM_GPIO : SCOPED_GENI_DENY_WRITE_CALLBACK);
                    return;
                }
                ++b->commands;
                b->pending_rx=false;
                b->reading=true;
                return;
            }
            /* Prepare the keyboard controller *before* looking for a short
             * active-low interval. The masked donor start and proposed RX
             * length above are virtual. No physical write on a quiet line.
             * Keep an independent arm check across the IRQ-mask read, and
             * the original withdrawal/rollback check after staging RX. */
            if (b->target==SCOPED_GENI_KEYBOARD) {
                if (!b->pending_rx || !tool_owns(b)) {
                    deny(b,SCOPED_GENI_DENY_WRITE_POLICY);
                    return;
                }
                const int first=b->lease->attention(b->lease->owner,b->target);
                if (!tool_owns(b)) return;
                if (first==0 && !b->attempted_write) {
                    b->quiet=true;
                    b->first_denial=NULL;
                    b->denied=true; /* inhibit all remaining donor callbacks */
                    return;
                }
                if (first!=1) {
                    deny(b,SCOPED_GENI_DENY_INITIAL_GPIO);
                    return;
                }
                if (!checked_read(b,GENI_M_IRQ_EN,&actual) || actual!=b->expected_irq) {
                    deny(b,SCOPED_GENI_DENY_IRQ_CHANGED);
                    return;
                }
            }
            const int attention=b->lease->attention(b->lease->owner,b->target);
            if (!b->pending_rx || attention!=1) {
                b->vanished=b->pending_rx && attention==0 && !b->attempted_write;
                deny(b,SCOPED_GENI_DENY_PREFLIGHT_GPIO);
                return;
            }
            /* Both operations use the original board whitelist. Never
             * launch if ownership, mask or address preconditions changed. */
            if (!tool_owns(b)) return;
            b->attempted_write=true;
            if (!b->lease->write(b->lease->owner,GENI_I2C_RX_TRANS_LEN,b->expected_rx)) {
                deny(b,SCOPED_GENI_DENY_ARM_READ_LENGTH);
                return;
            }
            if (!checked_read(b,GENI_M_IRQ_EN,&actual) || actual!=b->expected_irq) {
                deny(b,SCOPED_GENI_DENY_IRQ_CHANGED);
                return;
            }
            if (b->target==SCOPED_GENI_KEYBOARD && b->lease->commit_keyboard_read) {
                if (!tool_owns(b)) return;
                const int commit=b->lease->commit_keyboard_read(b->lease->owner,value,b->expected_irq);
                if (commit!=1) {
                    b->cancelled_rx=commit==0;
                    deny(b,commit==0 ? SCOPED_GENI_DENY_POST_ARM_GPIO : SCOPED_GENI_DENY_WRITE_CALLBACK);
                    return;
                }
                ++b->commands;
                b->pending_rx=false;
                b->reading=true;
                return;
            }
            const int armed_attention=b->lease->attention(b->lease->owner,b->target);
            if(armed_attention!=1) {
                // Suppress all remaining donor callbacks, including CMD0.
                // Only a known deassertion can be rolled back after return.
                b->cancelled_rx=armed_attention==0;
                deny(b,SCOPED_GENI_DENY_POST_ARM_GPIO);
                return;
            }
            b->pending_rx=false;
        }
        if (!tool_owns(b)) return;
        ++b->commands;
        b->reading=(value>>GENI_OPCODE_SHIFT)==GENI_I2C_OP_READ;
    }
    b->attempted_write=true;
    if (!b->lease->write(b->lease->owner,reg,value)) deny(b,SCOPED_GENI_DENY_WRITE_CALLBACK);
}
static uint64_t donor_time(void *ctx) {
    struct guarded_bus *b=ctx;
    if (!tool_owns(b)) {
        b->last += 500000u;
        return b->last;
    }
    uint64_t t=b->lease->micros(b->lease->owner);
    if (++b->ticks>100000u || t<b->start || t-b->start<b->last || t-b->start>=SCOPED_GENI_TRIAL_MAX_US) {
        deny(b,SCOPED_GENI_DENY_TIMEOUT_GUARD);
        /* Expedite bounded donor poll exit even after ownership was lost. */
        b->last+=500000u;
    } else b->last=t-b->start;
    return b->last;
}
static void donor_delay(void *ctx,uint32_t us) {
    struct guarded_bus *b=ctx;
    // The board only accepts bounded busy waits. The transport requests
    // wire time (698 us for a 30-byte descriptor at 400 kHz) and poll
    // intervals (185 us at 400 kHz). Never silently discard either one.
    while(us) {
        const uint32_t slice=us>100u ? 100u : us;
        const uint64_t elapsed=donor_time(b);
        if(b->denied) return;
        if(slice>=SCOPED_GENI_TRIAL_MAX_US-elapsed) {
            deny(b,SCOPED_GENI_DENY_TIMEOUT_GUARD);
            return;
        }
        b->lease->pause(b->lease->owner,slice);
        us-=slice;
    }
    // Detect a revoked lease or an overrun on the last slice as well,
    // before the next controller callback can sample the FIFO.
    (void)donor_time(b);
}
static bool pristine_before_donor(struct guarded_bus *b) {
    const struct { uint32_t reg, mask, value; } checks[] = {
        {GENI_FW_REVISION_RO, UINT32_MAX, b->config->fw_revision},
        {GENI_SER_M_CLK_CFG, UINT32_MAX, b->config->serial_timebase},
        {GENI_IOS, 3u, 3u}, /* SCL/SDA physically sampled high before our first command */
        {GENI_M_IRQ_EN, UINT32_MAX, b->expected_irq},
        {GENI_M_IRQ_STATUS, GENI_IRQ_EVENTS, 0},
        {GENI_STATUS, GENI_M_ACTIVE | GENI_S_ACTIVE, 0},
        {GENI_TX_FIFO_STATUS, GENI_TX_FIFO_WC_MASK, 0},
        {GENI_RX_FIFO_STATUS, GENI_RX_FIFO_WC_MASK, 0},
    };
    for (unsigned i=0; i<sizeof(checks)/sizeof(checks[0]); ++i) {
        uint32_t value;
        if (!checked_read(b, checks[i].reg, &value) || (value & checks[i].mask) != checks[i].value)
            return false;
    }
    uint32_t scl;
    if (!b->lease->clocks(b->lease->owner)) {
        if (b->first_denial && !*b->first_denial) *b->first_denial=SCOPED_GENI_DENY_CLOCK_SOURCE;
        return false;
    }
    return checked_read(b,GENI_I2C_TX_TRANS_LEN,&b->saved_tx) && b->saved_tx<=I2C_HID_MAX_INPUT &&
           checked_read(b,GENI_I2C_RX_TRANS_LEN,&b->saved_rx) && b->saved_rx<=I2C_HID_MAX_RDESC &&
           checked_read(b,GENI_I2C_SCL_COUNTERS,&scl) &&
           (b->expected_irq ? scl==b->config->retained_scl :
                (!(scl>>30) && ((scl>>20)&1023u) && ((scl>>10)&1023u) && (scl&1023u)));
}

static int donor_reg(struct guarded_bus *guard, struct geni_i2c *bus, uint16_t reg,
                     uint8_t *out, uint32_t size) {
    guard->pointer=reg;
    guard->expected_rx=size;
    uint8_t pointer[2]={(uint8_t)reg,(uint8_t)(reg>>8)};
    int status=geni_i2c_write(bus,guard->address,pointer,2,1);
    if(status!=GENI_I2C_OK || guard->denied) return status;
    return geni_i2c_read(bus,guard->address,out,size);
}

static enum scoped_geni_hid_result start_transfer(const struct scoped_geni_hid_config *config,
      const struct scoped_geni_hid_lease *lease,
      enum scoped_geni_hid_role target, struct guarded_bus *guard,
      struct geni_i2c *engine, bool input, uint32_t expected_rx, uint32_t *failure, uint32_t *first_denial) {
    if (!scoped_geni_hid_config_valid(config) ||
        (target==SCOPED_GENI_KEYBOARD && !config->key.address) ||
        (target==SCOPED_GENI_TOUCHPAD && !config->relative.address) || !lease || !lease->owner ||
        lease->controller_phys!=config->controller_phys || !lease->exclusive ||
        !lease->read || !lease->write || !lease->micros || !lease->pause || !lease->clocks ||
        (target!=SCOPED_GENI_KEYBOARD && target!=SCOPED_GENI_TOUCHPAD))
        return SCOPED_GENI_UNOWNED;
    if (!lease->exclusive(lease->owner)) {
        if (first_denial) *first_denial=SCOPED_GENI_DENY_LEASE;
        return SCOPED_GENI_UNOWNED;
    }
    *guard=(struct guarded_bus){ .lease=lease, .config=config, .target=target, .input_only=input, .expected_rx=expected_rx,
        .address=target==SCOPED_GENI_KEYBOARD?config->key.address:config->relative.address, .first_denial=first_denial, .start=lease->micros(lease->owner) };
    uint32_t irq;
    if (!checked_read(guard,GENI_M_IRQ_EN,&irq)) return SCOPED_GENI_REFUSED_IO;
    if (irq && irq!=config->retained_irq_mask) {
        if (first_denial) *first_denial=SCOPED_GENI_DENY_IRQ_CHANGED;
        return SCOPED_GENI_UNREADY;
    }
    if (irq && (!lease->irq_quiesced || !lease->irq_quiesced(lease->owner))) {
        if (first_denial) *first_denial=SCOPED_GENI_DENY_IRQ_LEASE;
        return SCOPED_GENI_UNREADY;
    }
    guard->expected_irq=irq;
    if(!pristine_before_donor(guard))return guard->denied?SCOPED_GENI_REFUSED_IO:SCOPED_GENI_UNREADY;
    if (input && !lease->attention) {
        deny(guard,SCOPED_GENI_DENY_INITIAL_GPIO);
        return SCOPED_GENI_REFUSED_IO;
    }
    if (input && target!=SCOPED_GENI_KEYBOARD) {
        const int attention=lease->attention ? lease->attention(lease->owner,target) : -1;
        if(attention<0) {
            deny(guard,SCOPED_GENI_DENY_INITIAL_GPIO);
            return SCOPED_GENI_REFUSED_IO;
        }
        if(attention==0) return SCOPED_GENI_NO_ATTENTION;
        if(attention!=1) {
            deny(guard,SCOPED_GENI_DENY_INITIAL_GPIO);
            return SCOPED_GENI_REFUSED_IO;
        }
    }

    struct geni_i2c_io io={guard,donor_read,donor_write,donor_time,donor_delay};
    *failure=geni_i2c_start(engine,&io,config->bus_hz,GENI_I2C_IRQ_MASKED);
    if (guard->denied) return SCOPED_GENI_REFUSED_IO;
    return *failure==GENI_I2C_OK?SCOPED_GENI_OK:SCOPED_GENI_UNREADY;
}

static enum scoped_geni_hid_result end_transfer(struct guarded_bus *guard,struct geni_i2c *engine) {
    if (guard->denied) return SCOPED_GENI_REFUSED_IO;
    int stop=geni_i2c_stop(engine);
    if (guard->denied) return SCOPED_GENI_REFUSED_IO;
    const uint32_t restore_tx=guard->saved_tx, restore_rx=guard->saved_rx;
    if (stop!=GENI_I2C_OK || !pristine_before_donor(guard) ||
        guard->saved_tx!=restore_tx || guard->saved_rx!=restore_rx)
        return SCOPED_GENI_NOT_QUIESCENT;
    return SCOPED_GENI_OK;
}

enum scoped_geni_hid_result
scoped_geni_keyboard_leds(const struct scoped_geni_hid_config *config,
        const struct scoped_geni_hid_lease *lease,const struct scoped_geni_hid_report *report,
        uint8_t report_id,uint8_t bits,uint32_t *first_denial)
{
    if(first_denial) *first_denial=0;
    if(!config || !report || !report_id || (bits & ~0x1fu)) return SCOPED_GENI_INVALID_DESC;
    const struct i2c_hid_desc *d=&report->descriptor;
    const struct hid_rdesc_info *layout=&report->layout;
    const uint16_t reg=d->output_register;
    if(!reg || reg==UINT16_MAX || reg==config->key.hid_descriptor ||
       reg==d->rdesc_register || reg==d->input_register || reg==d->command_register ||
       reg==d->data_register || d->max_output<4 || d->max_output>I2C_HID_MAX_OUTPUT ||
       !layout->numbered || layout->napps>HID_RDESC_MAX_APPS ||
       layout->nreports>HID_RDESC_MAX_REPORTS ||
       hid_rdesc_report_bytes(layout,HID_REPORT_INPUT,report_id)!=9 ||
       hid_rdesc_report_bytes(layout,HID_REPORT_OUTPUT,report_id)!=2)
        return SCOPED_GENI_INVALID_DESC;
    bool keyboard=false, output=false;
    for(uint32_t i=0;i<layout->napps;++i)
        if(layout->apps[i].page==1 && layout->apps[i].usage==6) keyboard=true;
    for(uint32_t i=0;i<layout->nreports;++i) {
        const struct hid_report_shape *shape=&layout->reports[i];
        if(shape->type==HID_REPORT_OUTPUT && shape->id==report_id) {
            if(output || shape->bits<5 || shape->bits>8) return SCOPED_GENI_INVALID_DESC;
            output=true;
        }
    }
    if(!keyboard || !output) return SCOPED_GENI_INVALID_DESC;
    uint8_t packet[6];
    if(i2c_hid_encode_output(d,report_id,&bits,1,packet,sizeof(packet))!=sizeof(packet) ||
       (packet[0]|(packet[1]<<8))!=reg || packet[2]!=4 || packet[3] ||
       packet[4]!=report_id || packet[5]!=bits) return SCOPED_GENI_INVALID_DESC;

    struct guarded_bus guard;
    struct geni_i2c engine;
    uint32_t failure=0;
    enum scoped_geni_hid_result result=start_transfer(config,lease,SCOPED_GENI_KEYBOARD,
        &guard,&engine,false,0,&failure,first_denial);
    if(result!=SCOPED_GENI_OK) return result;
    /* start_transfer only virtualized the IRQ mask. There is no physical
     * state to restore on deferral. Never consume a queued input here. */
    if(!tool_owns(&guard)) return SCOPED_GENI_REFUSED_IO;
    const int attention=lease->attention ? lease->attention(lease->owner,guard.target) : -1;
    if(!tool_owns(&guard)) return SCOPED_GENI_REFUSED_IO;
    if(attention==1) return SCOPED_GENI_LED_DEFERRED;
    if(attention!=0) {
        deny(&guard,SCOPED_GENI_DENY_INITIAL_GPIO);
        return SCOPED_GENI_REFUSED_IO;
    }
    if(engine.tx_fifo_words<2) return SCOPED_GENI_UNREADY;
    guard.control_word=(4u<<16)|reg;
    guard.led_tail=(uint16_t)(report_id|((uint16_t)bits<<8));
    failure=geni_i2c_write(&engine,guard.address,packet,sizeof(packet),0);
    if(guard.denied) return SCOPED_GENI_REFUSED_IO;
    if(failure!=GENI_I2C_OK || guard.commands!=1 || !guard.control_sent || !guard.led_sent)
        return SCOPED_GENI_FAILED_TRANSFER;
    return end_transfer(&guard,&engine);
}

/* Invoked only by the compiled board adapter below the descriptor gate.
 * A GET has one repeated start. A SET writes exactly one byte, 03.
 * Never touch the output register, firmware, power state or vendor features.
 * No follow-up GET, reinitialization or cleanup transfer after a bus fault. */
static inline enum scoped_geni_hid_result
scoped_geni_touchpad_mode(const struct scoped_geni_hid_config *config,
        const struct scoped_geni_hid_lease *lease,const struct scoped_geni_hid_report *report,
        uint8_t id,bool set,uint8_t *mode,uint32_t *first_denial) {
    if(first_denial) *first_denial=0;
    if(!config || !report || !id || id>=15 || !mode) return SCOPED_GENI_INVALID_DESC;
    const struct i2c_hid_desc *d=&report->descriptor;
    const struct hid_rdesc_info *l=&report->layout;
    const uint16_t regs[]={d->command_register,d->data_register};
    for(unsigned i=0;i<2;++i) {
        if(!regs[i] || regs[i]==UINT16_MAX)
            return i?SCOPED_GENI_MODE_DATA_RESERVED:SCOPED_GENI_MODE_COMMAND_RESERVED;
        if(regs[i]==config->relative.hid_descriptor || regs[i]==d->rdesc_register ||
           regs[i]==d->input_register || regs[i]==d->output_register)
            return i?SCOPED_GENI_MODE_DATA_ALIAS:SCOPED_GENI_MODE_COMMAND_ALIAS;
    }
    if(regs[0]==regs[1]) return SCOPED_GENI_MODE_REGISTER;
    if(!l->numbered || l->napps>HID_RDESC_MAX_APPS ||
       l->nreports>HID_RDESC_MAX_REPORTS ||
       hid_rdesc_report_bytes(l,HID_REPORT_FEATURE,id)!=2) return SCOPED_GENI_MODE_SHAPE;
    bool ptp=false, cfg=false, feature=false;
    for(uint32_t i=0;i<l->napps;++i) if(l->apps[i].page==13) {
        ptp|=l->apps[i].usage==5;
        cfg|=l->apps[i].usage==14;
    }
    for(uint32_t i=0;i<l->nreports;++i) {
        const struct hid_report_shape *s=&l->reports[i];
        if(s->type==HID_REPORT_FEATURE && s->id==id) {
            if(feature || s->bits!=8) return SCOPED_GENI_MODE_SHAPE;
            feature=true;
        }
    }
    if(!feature) return SCOPED_GENI_MODE_SHAPE;
    if(!ptp || !cfg) return SCOPED_GENI_MODE_COLLECTION;
    uint8_t packet[10]={0}, response[4]={0};
    const uint8_t touch=3;
    const uint32_t n=set ?
        i2c_hid_encode_set_report(d,I2C_HID_TYPE_FEATURE,id,&touch,1,packet,sizeof(packet)):
        i2c_hid_encode_get_report(d,I2C_HID_TYPE_FEATURE,id,packet,sizeof(packet));
    if(n!=(set?10u:6u)) return SCOPED_GENI_INVALID_DESC;
    struct guarded_bus g;
    struct geni_i2c bus;
    uint32_t failure=0;
    enum scoped_geni_hid_result r=start_transfer(config,lease,SCOPED_GENI_TOUCHPAD,
                                                &g,&bus,false,4,&failure,first_denial);
    if(r!=SCOPED_GENI_OK) return r;
    if(!tool_owns(&g)) return SCOPED_GENI_REFUSED_IO;
    const int a=lease->attention ? lease->attention(lease->owner,g.target):-1;
    if(!tool_owns(&g)) return SCOPED_GENI_REFUSED_IO;
    if(a==1) return SCOPED_GENI_MODE_DEFERRED;
    if(a!=0) {
        deny(&g,SCOPED_GENI_DENY_INITIAL_GPIO);
        return SCOPED_GENI_REFUSED_IO;
    }
    if(bus.tx_fifo_words<(n+3u)/4u) return SCOPED_GENI_UNREADY;
    g.mode=(struct scoped_geni_mode_gate){regs[0],regs[1],id,0,set};
    failure=geni_i2c_write(&bus,g.address,packet,n,!set);
    if(g.denied) return SCOPED_GENI_REFUSED_IO;
    if(failure!=GENI_I2C_OK || g.commands!=1 || g.mode.phase!=(set?6:4))
        return SCOPED_GENI_FAILED_TRANSFER;
    if(!set) {
        failure=geni_i2c_read(&bus,g.address,response,sizeof(response));
        if(g.denied) return SCOPED_GENI_REFUSED_IO;
        if(failure!=GENI_I2C_OK || g.commands!=2 || g.mode.phase!=6)
            return SCOPED_GENI_FAILED_TRANSFER;
    }
    r=end_transfer(&g,&bus);
    if(r!=SCOPED_GENI_OK) return r;
    if(g.mode.phase!=8) return SCOPED_GENI_FAILED_TRANSFER;
    // A complete transaction does not imply a valid GET_REPORT response.
    // Do not conflate missing/invalid framing with a valid nonstandard mode.
    if(!set) {
        if(response[0]!=4 || response[1] || response[2]!=id)
            return SCOPED_GENI_MODE_BAD_REPLY;
        *mode=response[3];
    }
    return SCOPED_GENI_OK;
}

// HID-over-I2C, SET_POWER(ON) or logical RESET only. Both use a
// four-byte, little-endian command sent with STOP. Never a GENI reset.
enum scoped_geni_hid_result
scoped_geni_keyboard_control(const struct scoped_geni_hid_config *config,
        const struct scoped_geni_hid_lease *lease,const struct i2c_hid_desc *d,
        bool reset,uint32_t *first_denial)
{
    if(first_denial) *first_denial=0;
    if(!config || !d || !d->command_register || d->command_register==UINT16_MAX ||
       d->command_register==config->key.hid_descriptor || d->command_register==d->rdesc_register ||
       d->command_register==d->input_register || d->command_register==d->data_register ||
       d->command_register==d->output_register) return SCOPED_GENI_INVALID_DESC;
    uint8_t cmd[4];
    const uint32_t n=reset ? i2c_hid_encode_reset(d,cmd,sizeof(cmd)) :
        i2c_hid_encode_set_power(d,I2C_HID_POWER_ON,cmd,sizeof(cmd));
    const uint32_t opcode=reset ? I2C_HID_OP_RESET : I2C_HID_OP_SET_POWER;
    if(n!=4 || cmd[2] || cmd[3]!=opcode || (cmd[0]|(cmd[1]<<8))!=d->command_register)
        return SCOPED_GENI_INVALID_DESC;
    struct guarded_bus guard;
    struct geni_i2c engine;
    uint32_t failure=0;
    enum scoped_geni_hid_result result=start_transfer(config,lease,SCOPED_GENI_KEYBOARD,
        &guard,&engine,false,0,&failure,first_denial);
    if(result!=SCOPED_GENI_OK) return result;
    guard.control_word=(opcode<<24)|d->command_register;
    failure=geni_i2c_write(&engine,guard.address,cmd,n,0);
    result=end_transfer(&guard,&engine);
    if(result!=SCOPED_GENI_OK) return result;
    return failure==GENI_I2C_OK && guard.commands==1 && guard.control_sent ?
           SCOPED_GENI_OK : SCOPED_GENI_FAILED_TRANSFER;
}

enum scoped_geni_hid_result
scoped_geni_hid_probe(const struct scoped_geni_hid_config *config,
                    const struct scoped_geni_hid_lease *lease, enum scoped_geni_hid_role target,
                    uint8_t *desc_buffer, uint32_t capacity, struct scoped_geni_hid_report *out)
{
    return scoped_geni_hid_probe_diagnostic(config,lease,target,desc_buffer,capacity,out,NULL);
}

enum scoped_geni_hid_result
scoped_geni_hid_probe_diagnostic(const struct scoped_geni_hid_config *config,
                    const struct scoped_geni_hid_lease *lease, enum scoped_geni_hid_role target,
                    uint8_t *desc_buffer, uint32_t capacity, struct scoped_geni_hid_report *out,
                    uint32_t *first_denial)
{
    if(first_denial) *first_denial=0;
    if(!desc_buffer || !capacity || !out) return SCOPED_GENI_UNOWNED;
    struct guarded_bus guard;
    struct geni_i2c engine;
    enum scoped_geni_hid_result result=start_transfer(config,lease,target,&guard,&engine,false,0,&out->donor_failure,first_denial);
    if (result!=SCOPED_GENI_OK) return result;
    result=SCOPED_GENI_FAILED_TRANSFER;
    uint8_t raw[I2C_HID_DESC_BYTES];

    const uint16_t descriptor_reg=target==SCOPED_GENI_KEYBOARD?config->key.hid_descriptor:config->relative.hid_descriptor;
    out->donor_failure=donor_reg(&guard,&engine,descriptor_reg,raw,sizeof(raw));
    if (!guard.denied && out->donor_failure==GENI_I2C_OK) {
        result=SCOPED_GENI_INVALID_DESC;
        if(i2c_hid_parse_desc(raw,sizeof(raw),&out->descriptor)==I2C_HID_DESC_OK &&
           out->descriptor.rdesc_length<=capacity && out->descriptor.rdesc_register &&
           out->descriptor.rdesc_register!=out->descriptor.command_register) {
            out->donor_failure=donor_reg(&guard,&engine,out->descriptor.rdesc_register,
                                        desc_buffer,out->descriptor.rdesc_length);
            if(out->donor_failure!=GENI_I2C_OK)result=SCOPED_GENI_FAILED_TRANSFER;
            else if(hid_rdesc_parse(desc_buffer,out->descriptor.rdesc_length,&out->layout)==HID_RDESC_OK) {
                uint32_t max=hid_rdesc_max_report_bytes(&out->layout,HID_REPORT_INPUT);
                if(max && max+2<=out->descriptor.max_input)result=SCOPED_GENI_OK;
            }
        }
    }
    enum scoped_geni_hid_result stopped=end_transfer(&guard,&engine);
    return stopped==SCOPED_GENI_OK?result:stopped;
}

// RX_TRANS_LEN only stages a length. No command has started. Restore
// exactly that register under the original lease and verify both snapshots.
// Never retry the read, acknowledge IRQs or touch an active controller.
static bool cancel_staged_rx(const struct guarded_bus *g) {
    struct guarded_bus check=*g;
    check.denied=false;
    if (!g->input_only || !g->pending_rx || !g->attempted_write || g->commands ||
        !pristine_before_donor(&check) || check.saved_tx!=g->saved_tx ||
        check.saved_rx!=g->expected_rx) return false;
    if (g->expected_rx!=g->saved_rx) {
        uint32_t irq;
        if (!checked_read(&check,GENI_M_IRQ_EN,&irq) || irq!=g->expected_irq ||
            !tool_owns(&check) ||
            !g->lease->write(g->lease->owner,GENI_I2C_RX_TRANS_LEN,g->saved_rx))
            return false;
    }
    return pristine_before_donor(&check) && check.saved_tx==g->saved_tx &&
           check.saved_rx==g->saved_rx;
}

enum scoped_geni_hid_result
scoped_geni_hid_read_detail(const struct scoped_geni_hid_config *config,
                   const struct scoped_geni_hid_lease *lease, enum scoped_geni_hid_role target,
                   const struct scoped_geni_hid_report *report, uint8_t *wire, uint32_t capacity,
                   uint32_t *first_denial, enum scoped_geni_hid_idle *idle) {
    if(first_denial) *first_denial=0;
    if(idle) *idle=SCOPED_GENI_IDLE_NONE;
    if (!report || !wire || !report->descriptor.input_register ||
        report->descriptor.max_input<3 || report->descriptor.max_input>I2C_HID_MAX_INPUT ||
        report->descriptor.max_input>capacity) return SCOPED_GENI_INVALID_DESC;
    struct guarded_bus guard;
    struct geni_i2c engine;
    uint32_t failure;
    enum scoped_geni_hid_result started=start_transfer(config,lease,target,&guard,&engine,true,
                                                  report->descriptor.max_input,&failure,first_denial);
    if (started!=SCOPED_GENI_OK) {
        if(idle && started==SCOPED_GENI_NO_ATTENTION) *idle=SCOPED_GENI_IDLE_START;
        return started;
    }
    failure=geni_i2c_read(&engine,guard.address,wire,report->descriptor.max_input);
    if (guard.quiet && !guard.commands && !guard.attempted_write) {
        if (idle) *idle=SCOPED_GENI_IDLE_START;
        return SCOPED_GENI_NO_ATTENTION;
    }
    if (guard.cancelled_rx) {
        if (!cancel_staged_rx(&guard)) return SCOPED_GENI_REFUSED_IO;
        if (first_denial) *first_denial=0;
        if (idle) *idle=SCOPED_GENI_IDLE_RESTORED_LENGTH;
        return SCOPED_GENI_NO_ATTENTION;
    }
    if (guard.vanished && !guard.commands && !guard.attempted_write) {
        /* Only a deasserted GPIO before any physical write can be idle.
         * Recheck ownership and a pristine bus from the original snapshot;
         * never clear an interrupt, restore uncertain hardware or retry here.
         * The donor instance/virtual IRQ mask are entirely stack local. */
        const uint32_t tx=guard.saved_tx, rx=guard.saved_rx;
        guard.denied=false;
        if (first_denial) *first_denial=0;
        if (pristine_before_donor(&guard) && guard.saved_tx==tx && guard.saved_rx==rx) {
            if (idle) *idle=SCOPED_GENI_IDLE_BEFORE_LENGTH;
            return SCOPED_GENI_NO_ATTENTION;
        }
        deny(&guard, SCOPED_GENI_DENY_REVALIDATION);
        return SCOPED_GENI_REFUSED_IO;
    }
    enum scoped_geni_hid_result stopped=end_transfer(&guard,&engine);
    if (stopped!=SCOPED_GENI_OK) return stopped;
    return failure==GENI_I2C_OK?SCOPED_GENI_OK:SCOPED_GENI_FAILED_TRANSFER;
}

enum scoped_geni_hid_result
scoped_geni_hid_read(const struct scoped_geni_hid_config *config,
                     const struct scoped_geni_hid_lease *lease, enum scoped_geni_hid_role target,
                     const struct scoped_geni_hid_report *report, uint8_t *wire, uint32_t capacity,
                     uint32_t *first_denial) {
    return scoped_geni_hid_read_detail(config,lease,target,report,wire,capacity,first_denial,0);
}

