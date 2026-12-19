/* SPDX-License-Identifier: MIT */
#include "YogaSnapI2CProof.h"
#include "YogaQupBoardConfig.h"
#include "YogaPrecisionTouchpad.h"
#include <stddef.h>

/* Build the shared gated algorithm once in this profile translation unit.
 * Existing packaging continues compiling this board glue, not a second copy. */
#include "../ScopedGeniHid/ScopedGeniHidTransport.c"

/* A fresh, synchronous all-up snapshot is evidence for a release.
 * An empty transport response, zero prefix or malformed frame is NOT.
 * Never expose the bytes to consumers or synthesize key-down events. */
enum yoga_snap_result yoga_snap_keyboard_idle_state(const struct yoga_snap_lease *lease,
        const struct yoga_snap_report *report, bool *all_up,uint32_t *denial,
        enum yoga_key_reply_error *issue) {
    if(denial) *denial=0;
    if(issue) *issue=YOGA_QUERY_DESCRIPTOR;
    if(!all_up || !report) return YOGA_SNAP_INVALID_DESC;
    *all_up=false;
    const struct i2c_hid_desc *d=&report->descriptor;
    const struct hid_rdesc_info *l=&report->layout;
    const uint8_t id=YOGA_QTEC_LED_ID; /* QTEC uses 32h for both input and LEDs. */
    if(d->vendor_id!=0x048d || d->product_id!=0x8987 || d->max_input<11 ||
       d->max_input>I2C_HID_MAX_INPUT || d->command_register==d->data_register ||
       !l->numbered || l->napps>HID_RDESC_MAX_APPS || l->nreports>HID_RDESC_MAX_REPORTS ||
       hid_rdesc_report_bytes(l,HID_REPORT_INPUT,id)!=9)
        return YOGA_SNAP_INVALID_DESC;
    bool keyboard=false;
    for(unsigned i=0;i<l->napps;++i)
        keyboard|=l->apps[i].page==1 && l->apps[i].usage==6;
    if(!keyboard) return YOGA_SNAP_INVALID_DESC;
    const uint16_t registers[]={d->command_register,d->data_register};
    for(unsigned i=0;i<2;++i) {
        const uint16_t r=registers[i];
        if(!r || r==UINT16_MAX || r==yoga_qup_board_config.key.hid_descriptor ||
           r==d->input_register || r==d->output_register || r==d->rdesc_register)
            return YOGA_SNAP_INVALID_DESC;
    }
    uint8_t request[7];
    if(i2c_hid_encode_get_report(d,I2C_HID_TYPE_INPUT,id,request,sizeof(request))!=7)
        return YOGA_SNAP_INVALID_DESC;
    if(issue) *issue=YOGA_QUERY_NONE;
    struct guarded_bus guard;
    struct geni_i2c bus;
    uint32_t failure=0;
    enum yoga_snap_result rc=start_transfer(&yoga_qup_board_config,lease,YOGA_SNAP_KEYBOARD,
                                            &guard,&bus,false,11,&failure,denial);
    if(rc!=YOGA_SNAP_OK) return rc;
    if(!tool_owns(&guard)) return YOGA_SNAP_REFUSED_IO;
    const int asserted=lease->attention?lease->attention(lease->owner,guard.target):-1;
    if(!tool_owns(&guard)) return YOGA_SNAP_REFUSED_IO;
    if(asserted==1) return SCOPED_GENI_QUERY_DEFERRED;
    if(asserted!=0) {
        deny(&guard,SCOPED_GENI_DENY_INITIAL_GPIO);
        return YOGA_SNAP_REFUSED_IO;
    }
    if(bus.tx_fifo_words<2) return YOGA_SNAP_UNREADY;
    guard.key_query=(struct scoped_geni_key_query){d->command_register,d->data_register,id,0};
    failure=geni_i2c_write(&bus,guard.address,request,7,1);
    if(guard.deferred_query && !guard.commands && !guard.attempted_write)
        return SCOPED_GENI_QUERY_DEFERRED;
    if(guard.denied) return YOGA_SNAP_REFUSED_IO;
    if(failure!=GENI_I2C_OK || guard.commands!=1 || guard.key_query.phase!=4)
        return YOGA_SNAP_FAILED_TRANSFER;
    uint8_t reply[11]={0};
    failure=geni_i2c_read(&bus,guard.address,reply,sizeof(reply));
    if(guard.denied) rc=YOGA_SNAP_REFUSED_IO;
    else if(failure!=GENI_I2C_OK || guard.commands!=2 || guard.key_query.phase!=6)
        rc=YOGA_SNAP_FAILED_TRANSFER;
    else {
        rc=end_transfer(&guard,&bus);
        if(rc==YOGA_SNAP_OK && guard.key_query.phase!=8) rc=YOGA_SNAP_FAILED_TRANSFER;
        if(rc==YOGA_SNAP_OK) {
            const unsigned len=reply[0]|((unsigned)reply[1]<<8);
            if(len!=11 || reply[2]!=id || reply[4]) {
                if(issue) *issue=(!len || len==2 || len==65535)?YOGA_QUERY_EMPTY:
                    len!=11?YOGA_QUERY_LENGTH:reply[2]!=id?YOGA_QUERY_ID:YOGA_QUERY_RESERVED;
                rc=SCOPED_GENI_QUERY_BAD_REPLY;
            } else {
                uint8_t any=0;
                for(unsigned i=3;i<11;++i) any|=reply[i];
                *all_up=any==0;
            }
        }
    }
    for(unsigned i=0;i<sizeof(reply);++i) ((volatile uint8_t *)reply)[i]=0;
    return rc;
}

enum yoga_snap_result yoga_snap_input_mode(const struct yoga_snap_lease *lease,
        const struct yoga_snap_report *r,const struct hid_ptp_layout *l,
        bool set,uint8_t *mode,uint32_t *denial) {
    if(!yoga_ptp_83ed(l) || !r || r->descriptor.max_input<22 ||
       r->descriptor.max_input>I2C_HID_MAX_INPUT ||
       r->layout.nreports>HID_RDESC_MAX_REPORTS ||
       hid_rdesc_report_bytes(&r->layout,HID_REPORT_INPUT,1)!=20 ||
       hid_rdesc_report_bytes(&r->layout,HID_REPORT_INPUT,6)!=5)
        return YOGA_SNAP_INVALID_DESC;
    return scoped_geni_touchpad_mode(&yoga_qup_board_config,lease,r,4,set,mode,denial);
}

enum yoga_snap_result
yoga_snap_write_leds(const struct yoga_snap_lease *lease,const struct yoga_snap_report *report,
                     uint8_t bits,uint32_t *first_denial) {
    if(first_denial) *first_denial=0;
    /* 83ED QTEC0001 keyboard TLC, HID Usage Page 8, usages 1..5.
     * Do not reuse the A16 fixture's VID/PID or report ID. */
    if(!report || report->descriptor.vendor_id!=0x048du ||
       report->descriptor.product_id!=0x8987u) return YOGA_SNAP_INVALID_DESC;
    return scoped_geni_keyboard_leds(&yoga_qup_board_config,lease,report,
                                    YOGA_QTEC_LED_ID,bits,first_denial);
}

enum yoga_snap_result
yoga_snap_probe_one_diagnostic(const struct yoga_snap_lease *lease,enum yoga_snap_hid_target target,
                    uint8_t *desc,uint32_t cap,struct yoga_snap_report *out,uint32_t *phase) {
    return scoped_geni_hid_probe_diagnostic(&yoga_qup_board_config,lease,target,desc,cap,out,phase);
}

enum yoga_snap_result
yoga_snap_probe_one(const struct yoga_snap_lease *lease,enum yoga_snap_hid_target target,
                    uint8_t *desc,uint32_t cap,struct yoga_snap_report *out) {
    return scoped_geni_hid_probe(&yoga_qup_board_config,lease,target,desc,cap,out);
}

enum yoga_snap_result
yoga_snap_read_one_diagnostic(const struct yoga_snap_lease *lease,enum yoga_snap_hid_target target,
                   const struct yoga_snap_report *r,uint8_t *wire,uint32_t cap,uint32_t *phase) {
    return scoped_geni_hid_read(&yoga_qup_board_config,lease,target,r,wire,cap,phase);
}

enum yoga_snap_result
yoga_snap_read_one_detail(const struct yoga_snap_lease *lease,enum yoga_snap_hid_target target,
                   const struct yoga_snap_report *r,uint8_t *wire,uint32_t cap,uint32_t *phase,
                   enum scoped_geni_hid_idle *idle) {
    return scoped_geni_hid_read_detail(&yoga_qup_board_config,lease,target,r,wire,cap,phase,idle);
}

enum yoga_snap_result
yoga_snap_read_one(const struct yoga_snap_lease *lease, enum yoga_snap_hid_target target,
                   const struct yoga_snap_report *report, uint8_t *wire, uint32_t capacity) {
    return scoped_geni_hid_read(&yoga_qup_board_config,lease,target,report,wire,capacity,NULL);
}

enum yoga_snap_result
yoga_snap_keyboard_trial(struct yoga_snap_trial *state, const struct yoga_snap_lease *lease,
                         uint8_t *work, uint32_t capacity, struct yoga_snap_summary *summary) {
    if(!state || !lease || !lease->owner || !lease->exclusive || !lease->exclusive(lease->owner)
       || !work || !capacity || capacity>I2C_HID_MAX_RDESC || !summary) return YOGA_SNAP_UNOWNED;
    if(__atomic_exchange_n(&state->attempted,1u,__ATOMIC_ACQ_REL)) return YOGA_SNAP_ALREADY_ATTEMPTED;
    struct yoga_snap_report report={0};
    summary->descriptor_bytes=summary->input_report_bytes=0;
    summary->outcome=yoga_snap_probe_one(lease,YOGA_SNAP_KEYBOARD,work,capacity,&report);
    summary->donor_status=report.donor_failure;
    if(summary->outcome==YOGA_SNAP_OK) {
        summary->descriptor_bytes=report.descriptor.rdesc_length;
        summary->input_report_bytes=hid_rdesc_max_report_bytes(&report.layout,HID_REPORT_INPUT);
    }
    volatile uint8_t *wipe=work;
    for(uint32_t i=0;i<capacity;++i) wipe[i]=0;
    return summary->outcome;
}
