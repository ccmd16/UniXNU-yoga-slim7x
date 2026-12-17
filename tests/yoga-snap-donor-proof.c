/* SPDX-License-Identifier: MIT */
/* Import the *test model*, not the donor guest kext or its platform adapters. */
#define main existing_snapintosh_donor_test
#include "test-snap-i2c-hid.c"
#undef main
#include "../package/yoga-input-lab/YogaOwnedInputSession.h"
#include "yoga-qtec-fixtures.h"

struct lease_mock {
    bool owner;
    bool fail_on_tx;
    bool deny_clocks, irq_held, lose_irq_on_tx, flip_irq_on_tx;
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
    model_write(&M,off,value);
    if(off==GENI_TX_FIFO && o->lose_irq_on_tx) o->irq_held=false;
    if(off==GENI_TX_FIFO && o->flip_irq_on_tx) M.irq_en|=1;
    return true;
}
static bool clocks(void *v) { return !((const struct lease_mock *)v)->deny_clocks; }
static bool irq_held(void *v) { return ((const struct lease_mock *)v)->irq_held; }
static int yoga_attention(void *v,enum yoga_snap_hid_target target) {
    if (!((const struct lease_mock *)v)->owner) return -1;
    return (target==YOGA_SNAP_KEYBOARD?KBD.qcount:TPAD.qcount)!=0;
}
struct stream_sink {
    bool live;
    unsigned keys, moves, scrolls, down, last_usage, buttons;
    int dx,dy,wheel;
};
static bool stream_online(void *v) { return ((const struct stream_sink *)v)->live; }
static void stream_key(void *v,uint32_t page,uint32_t use,uint32_t down) {
    struct stream_sink *s=v;
    CHECK(s->live && page==7 && use==0x2b);
    ++s->keys; s->last_usage=use; s->down=down;
}
static void stream_move(void *v,int32_t x,int32_t y,uint32_t buttons) {
    struct stream_sink *s=v; CHECK(s->live);
    ++s->moves; s->dx=x; s->dy=y; s->buttons=buttons;
}
static void stream_scroll(void *v,int32_t wheel,int32_t horizontal) {
    struct stream_sink *s=v; CHECK(s->live && horizontal==0);
    ++s->scrolls; s->wheel=wheel;
}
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
    struct yoga_snap_lease permission={&model,0x00b80000u,owns,yoga_lab_read,yoga_lab_write,mono,pause_fn,clocks,irq_held,yoga_attention};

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
    M.irq_en=0x33c0007e;
    M.regs[GENI_I2C_SCL_COUNTERS/4]=0x702818;
    const unsigned before94=model.commands, writes94=model.writes;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_UNREADY);
    CHECK(model.writes==writes94 && model.commands==before94);
    model.irq_held=true;
    permission.irq_quiesced=NULL;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_UNREADY);
    CHECK(model.writes==writes94 && model.commands==before94);
    permission.irq_quiesced=irq_held;
    M.irq_en ^= 1;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_UNREADY);
    CHECK(model.writes==writes94 && model.commands==before94);
    M.irq_en ^= 1;
    M.regs[GENI_I2C_SCL_COUNTERS/4]^=1;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_UNREADY);
    CHECK(model.writes==writes94 && model.commands==before94);
    M.regs[GENI_I2C_SCL_COUNTERS/4]^=1;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_OK);
    CHECK(M.irq_en==0x33c0007e && model.commands==before94+4 && !M.illegal_writes &&
          !KBD.power_on && !KBD.resets && !M.cancels && !M.aborts);
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_TOUCHPAD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_OK);
    CHECK(M.irq_en==0x33c0007e && model.commands==before94+8 && !M.illegal_writes &&
          !TPAD.power_on && !TPAD.resets && !M.cancels && !M.aborts);
    model.lose_irq_on_tx=true;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_REFUSED_IO);
    CHECK(!model.irq_held && model.commands==before94+9 &&
          M.irq_en==0x33c0007e && !M.cancels && !M.aborts);
    setup();
    M.irq_en=0x33c0007e;
    M.regs[GENI_I2C_SCL_COUNTERS/4]=0x702818;
    model.irq_held=true; model.lose_irq_on_tx=false; model.flip_irq_on_tx=true;
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_REFUSED_IO);
    CHECK(model.commands==before94+10 && M.irq_en==0x33c0007f && !M.cancels && !M.aborts);
    model.flip_irq_on_tx=false;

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
    setup();
    M.irq_en=0x33c0007e;
    M.regs[GENI_I2C_SCL_COUNTERS/4]=0x702818;
    model.owner=true;model.fail_on_tx=false;model.irq_held=true;
    uint8_t kd[30], md[30];
    memcpy(kd,a16_eckb_hid_desc,sizeof(kd));
    memcpy(md,tpad_desc,sizeof(md));
    kd[4]=sizeof(qtec_kbd); kd[5]=0;
    md[4]=sizeof(qtec_mouse); md[5]=0;
    dev_init(&KBD,0x3a,kd,qtec_kbd,sizeof(qtec_kbd));
    dev_init(&TPAD,0x2c,md,qtec_mouse,sizeof(qtec_mouse));
    KBD.powered=TPAD.powered=1; TPAD.reg_desc=0x20;
    struct yoga_input_session keys={0}, touch={0};
    struct stream_sink report_sink={0};
    struct yoga_input_sink sink={&report_sink,stream_online,stream_key,stream_move,stream_scroll};
    const unsigned stream_start=model.commands;
    CHECK(yoga_input_bind(&keys,&permission,YOGA_SNAP_KEYBOARD,&sink,descriptor,sizeof(descriptor))==YOGA_SNAP_UNOWNED);
    CHECK(model.commands==stream_start);
    report_sink.live=true;
    CHECK(yoga_input_prepare(&keys,&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor))==YOGA_SNAP_OK);
    CHECK(keys.prepared && !keys.online && model.commands==stream_start+4);
    model.owner=false;
    CHECK(!yoga_input_connect(&keys,&sink));
    model.owner=true;
    CHECK(yoga_input_connect(&keys,&sink));
    CHECK(!yoga_input_connect(&keys,&sink));
    CHECK(yoga_input_bind(&touch,&permission,YOGA_SNAP_TOUCHPAD,&sink,descriptor,sizeof(descriptor))==YOGA_SNAP_OK);
    CHECK(model.commands==stream_start+8 && M.irq_en==0x33c0007e);
    uint8_t frame[I2C_HID_MAX_INPUT];
    const uint8_t tab[]={0x32,0,0,0x2b,0,0,0,0,0};
    const uint8_t cancel[]={0x32,0,0,0,0,0,0,0,0};
    const uint8_t media[]={0x33,0xcd,0};
    const uint8_t move[]={0x06,1,5,0xf9,1};
    CHECK(yoga_input_poll_one(&keys,frame,sizeof(frame))==YOGA_INPUT_IDLE);
    CHECK(model.commands==stream_start+8 && !report_sink.keys);
    dev_push(&KBD,tab,sizeof(tab));
    CHECK(yoga_input_poll_one(&keys,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    CHECK(model.commands==stream_start+9 && KBD.plain_reads==1 && report_sink.keys==1 &&
          report_sink.last_usage==0x2b && report_sink.down==1);
    for(unsigned i=0;i<keys.report.descriptor.max_input;++i)CHECK(!frame[i]);
    dev_push(&KBD,media,sizeof(media));
    CHECK(yoga_input_poll_one(&keys,frame,sizeof(frame))==YOGA_INPUT_FILTERED);
    CHECK(report_sink.keys==1 && report_sink.down==1);
    dev_push(&TPAD,move,sizeof(move));
    CHECK(yoga_input_poll_one(&touch,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    CHECK(TPAD.plain_reads==1 && report_sink.moves==1 && report_sink.scrolls==1 &&
          report_sink.dx==5 && report_sink.dy==-7 && report_sink.wheel==1 && report_sink.buttons==1);
    dev_push(&KBD,cancel,sizeof(cancel));
    CHECK(yoga_input_poll_one(&keys,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    CHECK(report_sink.keys==2 && report_sink.down==0);
    dev_push(&KBD,tab,sizeof(tab));
    CHECK(yoga_input_poll_one(&keys,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    CHECK(report_sink.keys==3 && report_sink.down==1);
    model.irq_held=false;
    const unsigned retire=model.commands;
    CHECK(yoga_input_poll_one(&keys,frame,sizeof(frame))==YOGA_INPUT_RETIRED);
    CHECK(report_sink.keys==4 && report_sink.down==0);
    CHECK(yoga_input_poll_one(&touch,frame,sizeof(frame))==YOGA_INPUT_RETIRED);
    CHECK(report_sink.moves==2 && report_sink.buttons==0);
    CHECK(yoga_input_poll_one(&keys,frame,sizeof(frame))==YOGA_INPUT_RETIRED);
    CHECK(model.commands==retire && M.irq_en==0x33c0007e &&
          !KBD.power_on && !TPAD.power_on && !KBD.resets && !TPAD.resets &&
          !M.cancels && !M.aborts && !M.illegal_writes);
    puts("PASS: FIFO to exact QTEC Tab and pointer sink in model; no real OS publisher or board lease");
    puts("PASS: exact donor GENI, HID descriptor and keyboard/touchpad framing through Yoga ownership gate; no power, reset or IRQ writes");
    return 0;
}
