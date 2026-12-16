/* SPDX-License-Identifier: MIT */
/* Import the *test model*, not the donor guest kext or its platform adapters. */
#define main existing_snapintosh_donor_test
#include "test-snap-i2c-hid.c"
#undef main
#include "../package/yoga-input-lab/YogaSnapI2CProof.h"

struct lease_mock {
    bool owner;
    bool fail_on_tx;
    bool deny_clocks;
    unsigned reads;
    unsigned writes;
    unsigned commands;
};
static bool owns(void *v) { return ((const struct lease_mock *)v)->owner; }
static bool yoga_lab_read(void *v,uint32_t off,uint32_t *value) {
    struct lease_mock *o=v;
    CHECK(o->owner && off<GENI_WINDOW_BYTES);
    ++o->reads;*value=model_read(&M,off);return true;
}
static bool yoga_lab_write(void *v,uint32_t off,uint32_t value) {
    struct lease_mock *o=v;
    CHECK(o->owner && off!=GENI_M_IRQ_EN && off!=GENI_M_CMD_CTRL);
    ++o->writes;
    if(off==GENI_M_CMD0)++o->commands;
    if(off==GENI_TX_FIFO && o->fail_on_tx) {
        o->owner=false;
        return false;
    }
    model_write(&M,off,value); return true;
}
static bool clocks(void *v) { return !((const struct lease_mock *)v)->deny_clocks; }
static uint64_t mono(void *v) {(void)v;return M.now_ns/1000u;}
static void pause_fn(void *v,uint32_t us) {(void)v;advance_us(us);}
static void setup(void) {
    model_reset();
    M.irq_en=0;M.irq_status=0;
    M.regs[GENI_FW_REVISION_RO/4]=0x303; M.regs[GENI_SER_M_CLK_CFG/4]=0x21;
    /* The descriptor bytes are the original A16 captured keyboard fixture;
     * only the simulated transport address is changed to the Yoga value. */
    M.devs[0x15]=NULL;
    KBD.addr=0x3a;KBD.powered=1;KBD.reg_desc=1;
    M.devs[0x3a]=&KBD;
    add_touchpad(0x2c);
    TPAD.powered=1;TPAD.reg_desc=0x20;
}
int main(void) {
    CHECK(existing_snapintosh_donor_test()==0);
    uint8_t descriptor[4096];
    struct yoga_snap_report report;
    struct lease_mock model={.owner=true};
    struct yoga_snap_lease permission={&model,0x00b80000u,owns,yoga_lab_read,yoga_lab_write,mono,pause_fn,clocks};

    setup();
    permission.controller_phys=0x00b90000u;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_UNOWNED);
    CHECK(model.reads==0 && model.writes==0);
    permission.controller_phys=0x00b80000u;
    model.owner=false;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_UNOWNED);
    CHECK(model.reads==0 && model.writes==0);

    model.owner=true;
    model.deny_clocks=true;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_UNREADY);
    CHECK(model.writes==0);
    model.deny_clocks=false;
    M.regs[GENI_SER_M_CLK_CFG/4]=0x31;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_UNREADY);
    CHECK(model.writes==0);
    M.regs[GENI_SER_M_CLK_CFG/4]=0x21;
    M.irq_en=1;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_UNREADY);
    CHECK(model.writes==0 && M.mmio_writes==0);
    M.irq_en=0;
    M.irq_status=GENI_IRQ_NACK;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_TOUCHPAD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_UNREADY);
    CHECK(model.writes==0 && M.mmio_writes==0); /* forbidden stale recovery */

    setup();
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_OK);
    CHECK(report.descriptor.rdesc_length==sizeof(a16_eckb_report_desc) &&
          !memcmp(descriptor,a16_eckb_report_desc,sizeof(a16_eckb_report_desc)));
    CHECK(model.commands==4 && !KBD.power_on && !KBD.resets && !M.illegal_writes);
    CHECK(!M.irq_en && M.tx_len==M.regs[GENI_I2C_TX_TRANS_LEN/4] &&
          M.rx_len==M.regs[GENI_I2C_RX_TRANS_LEN/4]);

    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_TOUCHPAD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_OK);
    CHECK(report.descriptor.rdesc_length==sizeof(synthetic_tpad_report_desc));
    CHECK(model.commands==8 && !TPAD.power_on && !TPAD.resets && !M.illegal_writes);

    setup();
    struct yoga_snap_trial trial={0};
    struct yoga_snap_summary summary;
    const unsigned before=model.commands;
    memset(descriptor,0x42,sizeof(descriptor));
    CHECK(yoga_snap_keyboard_trial(&trial,&permission,descriptor,sizeof(descriptor),&summary)==YOGA_SNAP_OK);
    CHECK(summary.outcome==YOGA_SNAP_OK && summary.descriptor_bytes==sizeof(a16_eckb_report_desc));
    CHECK(summary.input_report_bytes>0 && model.commands==before+4);
    for(unsigned i=0; i<sizeof(descriptor); ++i) CHECK(descriptor[i]==0);
    CHECK(yoga_snap_keyboard_trial(&trial,&permission,descriptor,sizeof(descriptor),&summary)==YOGA_SNAP_ALREADY_ATTEMPTED);
    CHECK(model.commands==before+4);

    setup();
    M.stall_forever=1;
    const unsigned n=model.commands;
    const uint64_t start=M.now_ns;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_REFUSED_IO);
    CHECK(model.commands==n+1 && M.cancels==0 && M.aborts==0 && M.active &&
          M.now_ns-start<360000000ull);

    setup();
    model.fail_on_tx=true;
    unsigned commands=model.commands;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_REFUSED_IO);
    CHECK(model.commands==commands+1 && !model.owner && !M.illegal_writes);
    puts("PASS: exact donor GENI, HID descriptor and keyboard/touchpad framing through Yoga ownership gate; no power, reset or IRQ writes");
    return 0;
}
