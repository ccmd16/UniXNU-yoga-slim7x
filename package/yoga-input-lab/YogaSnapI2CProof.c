/* SPDX-License-Identifier: MIT */
#include "YogaSnapI2CProof.h"
#include "YogaQupBoardConfig.h"
#include <stddef.h>

/* Build the shared gated algorithm once in this profile translation unit.
 * Existing packaging continues compiling this board glue, not a second copy. */
#include "../ScopedGeniHid/ScopedGeniHidTransport.c"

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
