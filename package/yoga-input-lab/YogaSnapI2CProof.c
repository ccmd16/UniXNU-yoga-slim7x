/* SPDX-License-Identifier: MIT */
#include "YogaSnapI2CProof.h"

#define YOGA_QUP0_SE0_PHYS 0x00b80000ULL
#define YOGA_HID_I2C_RATE 400000u

struct guarded_bus {
    const struct yoga_snap_lease *lease;
    uint32_t saved_tx;
    uint8_t address;
    bool denied;
};

static bool tool_owns(const struct guarded_bus *b) {
    return !b->denied && b->lease->exclusive(b->lease->owner);
}
static bool checked_read(struct guarded_bus *b, uint32_t reg, uint32_t *value) {
    if (!tool_owns(b) || reg >= GENI_WINDOW_BYTES || (reg & 3u) ||
        !b->lease->read(b->lease->owner, reg, value)) {
        b->denied=true;
        return false;
    }
    return true;
}
static uint32_t donor_read(void *ctx, uint32_t reg) {
    uint32_t value;
    return checked_read(ctx, reg, &value) ? value : UINT32_MAX;
}
static bool whitelist_write(const struct guarded_bus *b, uint32_t reg, uint32_t value) {
    switch(reg) {
        case GENI_M_IRQ_EN:  return value == 0;  /* never change firmware IRQ ownership */
        case GENI_M_IRQ_CLEAR: return !(value & ~GENI_IRQ_EVENTS);
        case GENI_M_CMD_CTRL: return value == GENI_CMD_ABORT || value == GENI_CMD_CANCEL;
        case GENI_M_CMD0: {
            const uint32_t kind=value >> GENI_OPCODE_SHIFT;
            const uint32_t device=(uint32_t)b->address << GENI_I2C_ADDR_SHIFT;
            if(kind==GENI_I2C_OP_READ)
                return value==((kind<<GENI_OPCODE_SHIFT)|device);
            return kind==GENI_I2C_OP_WRITE &&
                   value==((kind<<GENI_OPCODE_SHIFT)|device|GENI_I2C_STOP_STRETCH);
        }
        case GENI_I2C_TX_TRANS_LEN: return value==2 || value==b->saved_tx;
        case GENI_I2C_RX_TRANS_LEN: return value<=I2C_HID_MAX_RDESC;
        case GENI_TX_FIFO: return (value & 0xffff0000u)==0; /* just a two-byte register address */
        default: return false;
    }
}
static void donor_write(void *ctx,uint32_t reg,uint32_t value) {
    struct guarded_bus *b=ctx;
    if (!tool_owns(b) || !whitelist_write(b,reg,value)) {
        b->denied=true;
        return;
    }
    /* The donor may save/restore an interrupt-enable value of zero. Read it
     * again and do not emit a write at all, even when it matches. */
    if (reg==GENI_M_IRQ_EN) {
        uint32_t actual;
        if (!checked_read(b,reg,&actual) || actual!=0) b->denied=true;
        return;
    }
    if (!b->lease->write(b->lease->owner,reg,value)) b->denied=true;
}
static uint64_t donor_time(void *ctx) {
    const struct guarded_bus *b=ctx;
    return b->lease->micros(b->lease->owner);
}
static void donor_delay(void *ctx,uint32_t us) {
    const struct guarded_bus *b=ctx;
    b->lease->pause(b->lease->owner, us);
}
static bool pristine_before_donor(struct guarded_bus *b) {
    const struct { uint32_t reg, mask, value; } checks[] = {
        {GENI_M_IRQ_EN, UINT32_MAX, 0},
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
    uint32_t prior_rx;
    return checked_read(b,GENI_I2C_TX_TRANS_LEN,&b->saved_tx) && b->saved_tx<=I2C_HID_MAX_INPUT &&
           checked_read(b,GENI_I2C_RX_TRANS_LEN,&prior_rx) && prior_rx<=I2C_HID_MAX_RDESC;
}

static int donor_reg(struct geni_i2c *bus, uint8_t address, uint16_t reg, uint8_t *out, uint32_t size) {
    uint8_t pointer[2]={(uint8_t)reg,(uint8_t)(reg>>8)};
    int status=geni_i2c_write(bus,address,pointer,2,1);
    if(status!=GENI_I2C_OK) return status;
    return geni_i2c_read(bus,address,out,size);
}

enum yoga_snap_result
yoga_snap_probe_one(const struct yoga_snap_lease *lease, enum yoga_snap_hid_target target,
                    uint8_t *desc_buffer, uint32_t capacity, struct yoga_snap_report *out)
{
    if (!lease || !lease->owner || lease->controller_phys!=YOGA_QUP0_SE0_PHYS || !lease->exclusive ||
        !lease->read || !lease->write || !lease->micros || !lease->pause ||
        !desc_buffer || !capacity || !out ||
        (target!=YOGA_SNAP_KEYBOARD && target!=YOGA_SNAP_TOUCHPAD) || !lease->exclusive(lease->owner))
        return YOGA_SNAP_UNOWNED;
    struct guarded_bus guard={ .lease=lease, .address=target==YOGA_SNAP_KEYBOARD?0x3a:0x2c };
    if(!pristine_before_donor(&guard))return guard.denied?YOGA_SNAP_REFUSED_IO:YOGA_SNAP_UNREADY;

    struct geni_i2c_io io={&guard,donor_read,donor_write,donor_time,donor_delay};
    struct geni_i2c engine;
    enum yoga_snap_result result=YOGA_SNAP_FAILED_TRANSFER;
    uint8_t raw[I2C_HID_DESC_BYTES];
    out->donor_failure=geni_i2c_start(&engine,&io,YOGA_HID_I2C_RATE,GENI_I2C_IRQ_MASKED);
    if (guard.denied) return YOGA_SNAP_REFUSED_IO;
    if (out->donor_failure!=GENI_I2C_OK) return YOGA_SNAP_UNREADY;

    const uint16_t descriptor_reg=target==YOGA_SNAP_KEYBOARD?1:0x20;
    out->donor_failure=donor_reg(&engine,guard.address,descriptor_reg,raw,sizeof(raw));
    if (!guard.denied && out->donor_failure==GENI_I2C_OK) {
        result=YOGA_SNAP_INVALID_DESC;
        if(i2c_hid_parse_desc(raw,sizeof(raw),&out->descriptor)==I2C_HID_DESC_OK &&
           out->descriptor.rdesc_length<=capacity && out->descriptor.rdesc_register &&
           out->descriptor.rdesc_register!=out->descriptor.command_register) {
            out->donor_failure=donor_reg(&engine,guard.address,out->descriptor.rdesc_register,
                                        desc_buffer,out->descriptor.rdesc_length);
            if(out->donor_failure!=GENI_I2C_OK)result=YOGA_SNAP_FAILED_TRANSFER;
            else if(hid_rdesc_parse(desc_buffer,out->descriptor.rdesc_length,&out->layout)==HID_RDESC_OK) {
                uint32_t max=hid_rdesc_max_report_bytes(&out->layout,HID_REPORT_INPUT);
                if(max && max+2<=out->descriptor.max_input)result=YOGA_SNAP_OK;
            }
        }
    }
    if (guard.denied) return YOGA_SNAP_REFUSED_IO;
    int stop=geni_i2c_stop(&engine);
    if (guard.denied) return YOGA_SNAP_REFUSED_IO;
    if (stop!=GENI_I2C_OK && result==YOGA_SNAP_OK) return YOGA_SNAP_FAILED_TRANSFER;
    return result;
}
