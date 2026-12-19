/* SPDX-License-Identifier: MIT */
/* Import the *test model*, not the donor guest kext or its platform adapters. */
#define main existing_snapintosh_donor_test
#include "test-snap-i2c-hid.c"
#undef main
#include "../package/yoga-input-lab/YogaOwnedInputSession.h"
#include "yoga-qtec-fixtures.h"
#include "../package/yoga-input-lab/YogaKeyboardWorker.h"
#include "../package/yoga-input-lab/YogaSharedPoll.h"
struct mock_pointer { unsigned sends,stops; uint8_t bytes[4]; };
static void *pointer_start(void *p,const struct yoga_input_session *s) {
    CHECK(s->prepared && !s->online && s->target==YOGA_SNAP_TOUCHPAD && s->route.pointer_ready);
    return p;
}
static bool pointer_send(void *p,const struct yoga_legacy_pointer_report *r) {
    struct mock_pointer *m=p;
    memcpy(m->bytes,r->bytes,sizeof(m->bytes)); ++m->sends;
    return true;
}
static void pointer_stop(void *p) {
    struct mock_pointer *m=p;
    ++m->stops;
    memset(m->bytes,0,sizeof(m->bytes));
}
struct mock_pub { unsigned sends, stops; bool reject; };
static void *publisher_start(void *p,const struct yoga_input_session *s) {
    CHECK(s->prepared && !s->online && s->target==YOGA_SNAP_KEYBOARD);
    return p;
}
static bool publisher_send(void *p,const struct yoga_input_session *s) {
    struct mock_pub *m=p;
    CHECK(s->online && s->route.keyboard_ready);
    m->sends++;
    return !m->reject;
}
static void publisher_stop(void *p) { ((struct mock_pub *)p)->stops++; }

struct lease_mock {
    bool owner;
    bool fail_on_tx, fail_led_tail;
    bool deny_clocks, irq_held, lose_irq_on_tx, flip_irq_on_tx;
    unsigned reads;
    unsigned writes;
    unsigned commands;
    unsigned attention_calls,inject_at;
    int injected_level;
    bool flip_lease_on_sample, fail_read;
};
static bool owns(void *v) { return ((const struct lease_mock *)v)->owner; }
static bool yoga_lab_read(void *v,uint32_t off,uint32_t *value) {
    struct lease_mock *o=v;
    CHECK(o->owner && off<GENI_WINDOW_BYTES);
    ++o->reads;
    if (o->fail_read) return false;
    *value=model_read(&M,off);
    return true;
}
static bool yoga_lab_write(void *v,uint32_t off,uint32_t value) {
    struct lease_mock *o=v;
    CHECK(o->owner && off!=GENI_M_IRQ_EN && off!=GENI_M_CMD_CTRL);
    ++o->writes;
    if(off==GENI_M_CMD0)++o->commands;
    if(off==GENI_TX_FIFO && (o->fail_on_tx || (o->fail_led_tail && M.tx_len==6 && M.txn==1))) {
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
    struct lease_mock *o=v;
    if (!o->owner) return -1;
    if (++o->attention_calls==o->inject_at) {
        if(o->flip_lease_on_sample) o->owner=false;
        return o->injected_level;
    }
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
#include "yoga-geni-fixture.h"
static void led_tests(void) {
    uint8_t descriptor[4096];
    struct yoga_snap_report report;
    struct lease_mock model={.owner=true};
    struct yoga_snap_lease bus={&model,0x00b80000u,owns,yoga_lab_read,yoga_lab_write,
                                mono,pause_fn,clocks,irq_held,yoga_attention,NULL,NULL,NULL};
    setup(); setup_qtec();
    kd[20]=0x8d; kd[21]=4; kd[22]=0x87; kd[23]=0x89;
    dev_init(&KBD,0x3a,kd,qtec_kbd,sizeof(qtec_kbd));
    KBD.powered=1; KBD.reg_desc=1;
    CHECK(yoga_snap_probe_one(&bus,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&report)==YOGA_SNAP_OK);
    struct yoga_physical_input route={0};
    bool led=false;
    CHECK(yoga_physical_bind_keyboard_detail(&route,descriptor,sizeof(qtec_kbd),&led) && led);
    /* Identical report ID and size, but a non-LED usage page. */
    CHECK(descriptor[30]==5 && descriptor[31]==8);
    descriptor[31]=9;
    route=(struct yoga_physical_input){0};
    CHECK(yoga_physical_bind_keyboard_detail(&route,descriptor,sizeof(qtec_kbd),&led) && !led);
    const unsigned reads=model.reads,writes=model.writes,commands=model.commands;
    uint32_t denial=0;
    struct yoga_snap_report bad=report;
    bad.descriptor.product_id++;
    CHECK(yoga_snap_write_leds(&bus,&bad,2,&denial)==YOGA_SNAP_INVALID_DESC);
    bad=report; bad.descriptor.output_register=bad.descriptor.command_register;
    CHECK(yoga_snap_write_leds(&bus,&bad,2,&denial)==YOGA_SNAP_INVALID_DESC);
    bad=report; bad.descriptor.max_output=3;
    CHECK(yoga_snap_write_leds(&bus,&bad,2,&denial)==YOGA_SNAP_INVALID_DESC);
    bad=report;
    for(unsigned i=0;i<bad.layout.nreports;++i)
        if(bad.layout.reports[i].type==HID_REPORT_OUTPUT) bad.layout.reports[i].id=0x36;
    CHECK(yoga_snap_write_leds(&bus,&bad,2,&denial)==YOGA_SNAP_INVALID_DESC);
    CHECK(yoga_snap_write_leds(&bus,&report,0x20,&denial)==YOGA_SNAP_INVALID_DESC);
    CHECK(model.reads==reads && model.writes==writes && !denial);
    model.deny_clocks=true;
    CHECK(yoga_snap_write_leds(&bus,&report,2,&denial)==YOGA_SNAP_UNREADY);
    CHECK(denial==SCOPED_GENI_DENY_CLOCK_SOURCE && model.writes==writes);
    model.deny_clocks=false;
    M.irq_en=0x33c0007e; M.regs[GENI_I2C_SCL_COUNTERS/4]=0x702818;
    CHECK(yoga_snap_write_leds(&bus,&report,2,&denial)==YOGA_SNAP_UNREADY);
    CHECK(denial==SCOPED_GENI_DENY_IRQ_LEASE && model.writes==writes);
    model.irq_held=true; model.fail_led_tail=true;
    CHECK(yoga_snap_write_leds(&bus,&report,2,&denial)==YOGA_SNAP_REFUSED_IO);
    CHECK(denial==YOGA_DENY_WRITE_CALLBACK && !model.owner && model.commands==commands+1);
    CHECK(!KBD.outputs && !TPAD.outputs && M.active && M.txn==1);
    puts("PASS keyboard LED identity, shape, page, register, clock, IRQ and revoked second FIFO word");
}
int main(void) {
    CHECK(existing_snapintosh_donor_test()==0);
    led_tests();
    uint8_t descriptor[4096];
    struct yoga_snap_report report;
    struct lease_mock model={.owner=true};
    struct yoga_snap_lease permission={&model,0x00b80000u,owns,yoga_lab_read,yoga_lab_write,mono,pause_fn,clocks,irq_held,yoga_attention,NULL,NULL,NULL};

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
    setup_qtec();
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
    /* Attention was asserted at entry and vanished at command admission.
     * The donor proposed an RX length but not one physical write escaped.
     * Repeated polls are distinct workloop ticks, never an in-call retry. */
    const unsigned before_race=model.writes;
    for (unsigned i=0;i<32;i++) {
        model.inject_at=model.attention_calls+2; model.injected_level=0;
        CHECK(yoga_input_poll_one(&keys,frame,sizeof(frame))==YOGA_INPUT_IDLE);
        CHECK(keys.online && !keys.retire_reason && model.writes==before_race &&
              model.commands==stream_start+8 && !KBD.plain_reads);
    }
    model.inject_at=0;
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
    /* Real adapter over a simulated endpoint. Build the fixture from 83ED
     * capability metadata, not a captured report or raw report descriptor. */
    setup(); setup_qtec();
    model.owner=true; model.irq_held=true;
    uint8_t mixed[sizeof(qtec_mouse)+sizeof(qtec_ptp_shape_83ed)];
    memcpy(mixed,qtec_mouse,sizeof(qtec_mouse));
    memcpy(mixed+sizeof(qtec_mouse),qtec_ptp_shape_83ed,sizeof(qtec_ptp_shape_83ed));
    uint8_t mixed_hid_desc[sizeof(md)];
    memcpy(mixed_hid_desc,md,sizeof(md));
    mixed_hid_desc[4]=(uint8_t)sizeof(mixed); mixed_hid_desc[5]=sizeof(mixed)>>8;
    mixed_hid_desc[10]=22; mixed_hid_desc[11]=0;
    dev_init(&TPAD,0x2c,mixed_hid_desc,mixed,sizeof(mixed));
    TPAD.powered=1; TPAD.reg_desc=0x20;
    report_sink=(struct stream_sink){.live=true};
    struct yoga_input_session mixed_pad={0};
    CHECK(yoga_input_bind(&mixed_pad,&permission,YOGA_SNAP_TOUCHPAD,&sink,descriptor,sizeof(descriptor))==YOGA_SNAP_OK);
    CHECK(mixed_pad.precision.report_id==1);
    CHECK(yoga_ptp_snapshot(&mixed_pad)==(1ull<<60));
    uint8_t physical_ptp[20]={1,3,100,0,200,0,7,110,0,210,0,11,120,0,220,0,0x34,0x12,5,1};
    dev_push(&TPAD,physical_ptp,sizeof(physical_ptp));
    CHECK(yoga_input_poll_one(&mixed_pad,frame,sizeof(frame))==YOGA_INPUT_FILTERED);
    physical_ptp[18]=0;physical_ptp[1]=15;physical_ptp[6]=19;physical_ptp[11]=0;
    dev_push(&TPAD,physical_ptp,sizeof(physical_ptp));
    CHECK(yoga_input_poll_one(&mixed_pad,frame,sizeof(frame))==YOGA_INPUT_FILTERED);
    physical_ptp[18]=1;
    dev_push(&TPAD,physical_ptp,sizeof(physical_ptp));
    CHECK(yoga_input_poll_one(&mixed_pad,frame,sizeof(frame))==YOGA_INPUT_FILTERED);
    physical_ptp[2]=0xff;physical_ptp[3]=0xff;
    dev_push(&TPAD,physical_ptp,sizeof(physical_ptp));
    CHECK(yoga_input_poll_one(&mixed_pad,frame,sizeof(frame))==YOGA_INPUT_FILTERED);
    CHECK(mixed_pad.precision_hybrid_head==1 && mixed_pad.precision_zero_count==1 &&
          mixed_pad.precision_checked==1 && mixed_pad.precision_rejected==1 &&
          mixed_pad.counters.accepted==4 && !mixed_pad.counters.decoded &&
          !report_sink.moves && !report_sink.scrolls);
    for(unsigned i=0;i<mixed_pad.report.descriptor.max_input;++i) CHECK(!frame[i]);
    dev_push(&TPAD,move,sizeof(move));
    CHECK(yoga_input_poll_one(&mixed_pad,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    CHECK(mixed_pad.counters.decoded==1 && report_sink.moves==1 && report_sink.scrolls==1);
    yoga_input_stop(&mixed_pad);
    const uint64_t counts=1ull|(1ull<<12)|(1ull<<36)|(1ull<<48);
    CHECK(!mixed_pad.precision.report_id && yoga_ptp_snapshot(&mixed_pad)==counts);
    mixed_pad.precision_checked=YOGA_INPUT_COUNT_MAX;
    CHECK(yoga_ptp_snapshot(&mixed_pad)==(counts|4095ull));
    CHECK(!TPAD.power_on && !TPAD.resets && !M.illegal_writes);
    puts("PASS: same gated session distinguishes 0x01 hybrid/zero/single/rejected without dispatch; 0x06 still publishes");

    /* Inaccessible GPIO and loss of ownership are always terminal. */
    for(unsigned test=0;test<4;test++) {
        setup(); model.owner=true; model.irq_held=true;
        uint8_t data[I2C_HID_MAX_INPUT]={0};
        struct yoga_snap_report fixture={0};
        CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&fixture)==YOGA_SNAP_OK);
        dev_push(&KBD,tab,sizeof(tab));
        model.inject_at=model.attention_calls+(test==0?1:test==3?3:2);
        model.injected_level=test==2?0:-1;
        model.flip_lease_on_sample=test==2;
        const unsigned w=model.writes,c=model.commands;
        uint32_t denial=0;
        CHECK(yoga_snap_read_one_diagnostic(&permission,YOGA_SNAP_KEYBOARD,&fixture,data,sizeof(data),&denial)==YOGA_SNAP_REFUSED_IO);
        CHECK(denial==(test==0?YOGA_DENY_INITIAL_GPIO:test==3?YOGA_DENY_POST_ARM_GPIO:test==2?SCOPED_GENI_DENY_LEASE:YOGA_DENY_PREFLIGHT_GPIO));
        CHECK(model.commands==c && model.writes==w+(test==3) && !M.cancels && !M.aborts);
        model.flip_lease_on_sample=false;model.inject_at=0;
    }
    setup();
    model.owner=true;
    struct yoga_snap_report fault_report={0};
    CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&fault_report)==YOGA_SNAP_OK);
    uint32_t first=0;
    model.owner=false;
    CHECK(yoga_snap_read_one_diagnostic(&permission,YOGA_SNAP_KEYBOARD,&fault_report,frame,sizeof(frame),&first)==YOGA_SNAP_UNOWNED);
    CHECK(first==SCOPED_GENI_DENY_LEASE);
    model.owner=true;
    const uint32_t saved_mask=M.irq_en;
    M.irq_en=0x33c0007e;
    model.irq_held=false;
    CHECK(yoga_snap_read_one_diagnostic(&permission,YOGA_SNAP_KEYBOARD,&fault_report,frame,sizeof(frame),&first)==YOGA_SNAP_UNREADY);
    CHECK(first==SCOPED_GENI_DENY_IRQ_LEASE);
    M.irq_en=saved_mask;
    model.irq_held=true;
    model.fail_read=true;
    const unsigned reads_before=model.reads, writes_before=model.writes;
    CHECK(yoga_snap_read_one_diagnostic(&permission,YOGA_SNAP_KEYBOARD,&fault_report,frame,sizeof(frame),&first)==YOGA_SNAP_REFUSED_IO);
    CHECK(first==SCOPED_GENI_DENY_READ_CALLBACK && model.reads==reads_before+1 && model.writes==writes_before);
    model.fail_read=false;
    model.deny_clocks=true;
    CHECK(yoga_snap_read_one_diagnostic(&permission,YOGA_SNAP_KEYBOARD,&fault_report,frame,sizeof(frame),&first)==YOGA_SNAP_UNREADY);
    CHECK(first==SCOPED_GENI_DENY_CLOCK_SOURCE && model.writes==writes_before);
    model.deny_clocks=false;
    dev_push(&KBD,tab,sizeof(tab));
    M.stall_forever=1;
    CHECK(yoga_snap_read_one_diagnostic(&permission,YOGA_SNAP_KEYBOARD,&fault_report,frame,sizeof(frame),&first)==YOGA_SNAP_REFUSED_IO);
    CHECK(first==SCOPED_GENI_DENY_RECOVERY && !M.cancels && !M.aborts);

    /* Exercise the same owner-facing keyboard worker used by the real
     * timer, not just the lower FIFO/session model. Clean no-I/O polls
     * preserve the published endpoint. Publisher failure is still terminal. */
    setup();model.owner=true;model.irq_held=true;
    dev_init(&KBD,0x3a,kd,qtec_kbd,sizeof(qtec_kbd));KBD.powered=true;
    struct yoga_keyboard_worker real={0};
    struct mock_pub m={0};
    struct yoga_keyboard_publisher publisher={&m,publisher_start,publisher_send,publisher_stop};
    CHECK(yoga_keyboard_worker_start(&real,&permission,&publisher,descriptor,sizeof(descriptor))==YOGA_SNAP_OK);
    for(unsigned i=0;i<64;i++) {
        dev_push(&KBD,(i&1)?cancel:tab,sizeof(tab));
        model.inject_at=model.attention_calls+2;model.injected_level=0;
        const unsigned old_writes=model.writes;
        CHECK(yoga_keyboard_worker_poll(&real,frame,sizeof(frame))==YOGA_INPUT_IDLE);
        CHECK(model.writes==old_writes && m.sends==i && !m.stops && !real.input.retire_reason);
        model.inject_at=0;
        CHECK(yoga_keyboard_worker_poll(&real,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    }
    CHECK(real.state==YOGA_KW_ONLINE && m.sends==64 && !m.stops && !M.illegal_writes);
    dev_push(&KBD,tab,sizeof(tab));m.reject=true;
    CHECK(yoga_keyboard_worker_poll(&real,frame,sizeof(frame))==YOGA_INPUT_RETIRED);
    CHECK(m.sends==65 && m.stops==1 && real.input.retire_reason==YOGA_IR_PUBLISH);
    CHECK(yoga_keyboard_worker_poll(&real,frame,sizeof(frame))==YOGA_INPUT_RETIRED);
    CHECK(m.sends==65 && m.stops==1 && !M.cancels && !M.aborts);
    /* Bind both actual serialized workers to the one controller lease.
     * Inbound mouse compatibility only: no PTP, pan or cross-route report. */
    setup();model.owner=true;model.irq_held=true;
    dev_init(&KBD,0x3a,kd,qtec_kbd,sizeof(qtec_kbd));
    dev_init(&TPAD,0x2c,md,qtec_mouse,sizeof(qtec_mouse));
    KBD.powered=TPAD.powered=1;TPAD.reg_desc=0x20;
    struct yoga_keyboard_worker shared_keyboard={0};
    struct yoga_pointer_worker shared_pointer={0};
    struct mock_pub mk={0};
    struct mock_pointer mp={0};
    const struct yoga_keyboard_publisher pk={&mk,publisher_start,publisher_send,publisher_stop};
    const struct yoga_pointer_publisher pm={&mp,pointer_start,pointer_send,pointer_stop};
    CHECK(yoga_keyboard_worker_start(&shared_keyboard,&permission,&pk,descriptor,sizeof(descriptor))==YOGA_SNAP_OK);
    const unsigned before_pointer=model.writes;
    model.inject_at=model.attention_calls+1;model.injected_level=-1;
    CHECK(yoga_pointer_worker_start(&shared_pointer,&permission,&pm,descriptor,sizeof(descriptor))==YOGA_SNAP_UNOWNED);
    CHECK(!shared_pointer.attempted && model.writes==before_pointer);
    model.inject_at=0;
    CHECK(yoga_pointer_worker_start(&shared_pointer,&permission,&pm,descriptor,sizeof(descriptor))==YOGA_SNAP_OK);
    CHECK(shared_keyboard.input.owner==shared_pointer.input.owner);
    dev_push(&KBD,tab,sizeof(tab)); dev_push(&TPAD,move,sizeof(move));
    struct yoga_shared_poll pair={0};
    CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    CHECK(pair.pointer_frames==1 && mk.sends==1);
    CHECK(mp.sends==1 && !memcmp(mp.bytes,(const uint8_t[]){1,5,0xf9,1},4));
    const uint8_t wheel[]={6,1,0,0,0xff}, still[]={6,1,0,0,0}, clear[]={6,0,0,0,0};
    const uint8_t ptp[]={1,9,2,3,4,5,6,7};
    dev_push(&TPAD,wheel,sizeof(wheel));
    CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_IDLE);
    CHECK(mp.sends==2 && !memcmp(mp.bytes,(const uint8_t[]){1,0,0,0xff},4));
    dev_push(&TPAD,still,sizeof(still));
    CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_IDLE);
    dev_push(&TPAD,ptp,sizeof(ptp));
    CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_IDLE);
    CHECK(mp.sends==2 && mk.sends==1);
    dev_push(&TPAD,clear,sizeof(clear));
    CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_IDLE);
    CHECK(mp.sends==3 && !memcmp(mp.bytes,(const uint8_t[]){0,0,0,0},4));
    CHECK(pair.pointer_frames==3);
    for (unsigned i=0; i<64; ++i) {
        dev_push(&KBD,(i&1)?tab:cancel,sizeof(tab));
        dev_push(&TPAD,(i&1)?clear:move,sizeof(move));
        CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_FRAME);
        CHECK(mk.sends==i+2 && mp.sends==i+4 && pair.pointer_frames==mp.sends);
        CHECK(mp.bytes[0]==((i&1)?0:1) && !mk.stops && !mp.stops);
    }
    // Snapshot 2498: a keyboard attention pulse ends between length and CMD0.
    // Neither endpoint should retire or consume a queued key on cancellation.
    dev_push(&KBD,tab,sizeof(tab));
    const unsigned before_cmd=model.commands, prior_rx=M.rx_len;
    for(unsigned i=0;i<32;++i) {
        // A warm poll defers its first level sample until the controller
        // is qualified. Inject the same post-RX, pre-CMD0 withdrawal.
        model.inject_at=model.attention_calls+
            ((pair.ready_polls || yoga_key_held(&shared_keyboard.input.route.keys)) ? 3 : 4);
        model.injected_level=0;
        CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_IDLE);
        CHECK(!pair.retired && !shared_keyboard.input.first_denial &&
              model.commands==before_cmd && M.rx_len==prior_rx && !M.cancels && !M.aborts);
    }
    model.inject_at=0;
    CHECK(shared_keyboard.input.withdrawn==32 && shared_keyboard.input.withdrawn_restored_length==32 &&
          !shared_keyboard.input.withdrawn_at_start && !shared_keyboard.input.withdrawn_before_length);
    CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    CHECK(model.commands==before_cmd+1 && !pair.retired);
    puts("PASS: late GPIO cancellation restores RX, no command, next Tab delivered");
    // Run the real paired scheduler with a transport-valid rollover in front of
    // an actual all-clear report. The pointer must still get its turn.
    const unsigned sent_keys=mk.sends, sent_pointer=mp.sends;
    const unsigned ignored=shared_keyboard.input.ignored;
    const uint8_t rollover[]={0x32,0,0,1,0,0,0,0,0};
    dev_push(&KBD,rollover,sizeof(rollover));
    dev_push(&KBD,cancel,sizeof(cancel));
    dev_push(&TPAD,move,sizeof(move));
    CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    CHECK(pair.key_published==1 && mk.sends==sent_keys+1 && mp.sends==sent_pointer+1);
    CHECK(shared_keyboard.input.ignored==ignored+1 && mp.bytes[0]==1);
    dev_push(&TPAD,still,sizeof(still)); // no synthetic release on silence
    CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_IDLE);
    CHECK(!pair.key_published && mk.sends==sent_keys+1 && mp.sends==sent_pointer+1);
    puts("PASS: rollover keyboard report drains before a real release, pointer still runs");
    const unsigned idle_reads=model.reads, idle_writes=model.writes;
    CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_IDLE);
    CHECK(model.reads==idle_reads && model.writes==idle_writes);
    puts("PASS: 64 paired polls, Tab transitions with pointer movement and release, idle skips controller I/O");
    dev_push(&KBD,tab,sizeof(tab));
    dev_push(&TPAD,move,sizeof(move));
    model.fail_read=true;
    const unsigned reads=model.reads, samples=model.attention_calls;
    const unsigned writes=model.writes;
    CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_RETIRED);
    CHECK(yoga_poll_pair(&pair,&shared_keyboard,&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_RETIRED);
    CHECK(model.reads==reads+1 && model.attention_calls==samples+1 && pair.selected==YOGA_SNAP_KEYBOARD);
    model.fail_read=false;
    CHECK(mp.sends==sent_pointer+1 && mp.stops==1 && model.writes==writes &&
          shared_keyboard.input.first_denial==SCOPED_GENI_DENY_READ_CALLBACK);

    CHECK(mk.stops==1 && model.writes==writes && !M.cancels && !M.aborts &&
          !M.illegal_writes && !TPAD.power_on && !TPAD.resets);
    // A pointer fault following a published Tab must not erase that delivery.
    setup();
    dev_init(&KBD,0x3a,kd,qtec_kbd,sizeof(qtec_kbd));
    dev_init(&TPAD,0x2c,md,qtec_mouse,sizeof(qtec_mouse));
    KBD.powered=TPAD.powered=1;
    TPAD.reg_desc=0x20;
    struct yoga_keyboard_worker late_keyboard={0};
    struct yoga_pointer_worker late_pointer={0};
    struct yoga_shared_poll late={0};
    CHECK(yoga_keyboard_worker_start(&late_keyboard,&permission,&pk,descriptor,sizeof(descriptor))==YOGA_SNAP_OK);
    CHECK(yoga_pointer_worker_start(&late_pointer,&permission,&pm,descriptor,sizeof(descriptor))==YOGA_SNAP_OK);
    dev_push(&KBD,tab,sizeof(tab));
    model.inject_at=model.attention_calls+6; /* keyboard gate + three checks, drain recheck, pointer gate */
    model.injected_level=-1;
    CHECK(yoga_poll_pair(&late,&late_keyboard,&late_pointer,frame,sizeof(frame))==YOGA_INPUT_RETIRED);
    CHECK(late.retired && late.key_published && late.selected==YOGA_SNAP_TOUCHPAD);
    CHECK(late_pointer.input.first_denial==SCOPED_GENI_DENY_INITIAL_GPIO);
    CHECK(mk.sends==sent_keys+2 && mk.stops==2 && mp.stops==2);
    model.inject_at=0;
    // An intentionally non-Yoga board wiring. Neither generic transport
    // function may sneak back to the Yoga I2C address/descriptor constants.
    setup();model.owner=true;model.irq_held=true;
    struct scoped_geni_hid_config alternate={0x12345000,400000,0x303,0x21,0,0,{0x31,0x05},{0x35,0x22}};
    M.devs[0x3a]=M.devs[0x2c]=NULL;
    KBD.addr=0x31;TPAD.addr=0x35;
    KBD.reg_desc=0x05;TPAD.reg_desc=0x22;
    M.devs[0x31]=&KBD;M.devs[0x35]=&TPAD;
    struct yoga_snap_lease alternate_lease=permission;
    struct yoga_snap_report alternate_key={0},alternate_ptr={0};
    const unsigned before_wrong=model.commands;
    CHECK(scoped_geni_hid_probe(&alternate,&alternate_lease,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&alternate_key)==YOGA_SNAP_UNOWNED);
    CHECK(model.commands==before_wrong);
    alternate_lease.controller_phys=alternate.controller_phys;
    struct scoped_geni_hid_config duplicated=alternate;duplicated.relative.address=duplicated.key.address;
    CHECK(scoped_geni_hid_probe(&duplicated,&alternate_lease,YOGA_SNAP_TOUCHPAD,descriptor,sizeof(descriptor),&alternate_ptr)==YOGA_SNAP_UNOWNED);
    CHECK(model.commands==before_wrong);
    CHECK(scoped_geni_hid_probe(&alternate,&alternate_lease,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&alternate_key)==YOGA_SNAP_OK);
    CHECK(scoped_geni_hid_probe(&alternate,&alternate_lease,YOGA_SNAP_TOUCHPAD,descriptor,sizeof(descriptor),&alternate_ptr)==YOGA_SNAP_OK);
    CHECK(model.commands==before_wrong+8);
    dev_push(&KBD,tab,sizeof(tab));dev_push(&TPAD,move,sizeof(move));
    CHECK(scoped_geni_hid_read(&alternate,&alternate_lease,YOGA_SNAP_KEYBOARD,&alternate_key,frame,sizeof(frame),NULL)==YOGA_SNAP_OK);
    CHECK(scoped_geni_hid_read(&alternate,&alternate_lease,YOGA_SNAP_TOUCHPAD,&alternate_ptr,frame,sizeof(frame),NULL)==YOGA_SNAP_OK);
    CHECK(model.commands==before_wrong+10 && !M.illegal_writes && !M.cancels && !M.aborts);
    struct scoped_geni_hid_config single=alternate;
    single.relative=(struct scoped_geni_endpoint){0};
    const unsigned missing_reads=model.reads, missing_writes=model.writes;
    CHECK(scoped_geni_hid_probe(&single,&alternate_lease,YOGA_SNAP_TOUCHPAD,descriptor,sizeof(descriptor),&alternate_ptr)==YOGA_SNAP_UNOWNED);
    CHECK(scoped_geni_hid_read(&single,&alternate_lease,YOGA_SNAP_TOUCHPAD,&alternate_ptr,frame,sizeof(frame),NULL)==YOGA_SNAP_UNOWNED);
    CHECK(model.reads==missing_reads && model.writes==missing_writes);
    CHECK(scoped_geni_hid_probe(&single,&alternate_lease,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&alternate_key)==YOGA_SNAP_OK);
    single=alternate;
    single.key=(struct scoped_geni_endpoint){0};
    CHECK(scoped_geni_hid_probe(&single,&alternate_lease,YOGA_SNAP_TOUCHPAD,descriptor,sizeof(descriptor),&alternate_ptr)==YOGA_SNAP_OK);
    single.key.address=0x31;
    CHECK(!scoped_geni_hid_config_valid(&single));
    puts("PASS: single endpoint, absent target zero I/O, shared poll retirement, first refusal diagnostics");
    puts("PASS: same shared GENI transport on second synthetic controller/addresses/descriptor registers");
    puts("PASS: one modeled lease, separate guarded workers; legacy pointer buttons, relative deltas, wheel, release and no duplicated movement");
    puts("PASS: production keyboard worker continues over 64 deassertions and publishes all 64 reports; publisher rejection retires once");
    puts("PASS: 32 disappearing-attention polls cause zero writes and accept the next real report; GPIO errors and unsafe states retire");
    puts("PASS: FIFO to exact QTEC Tab and pointer sink in model; no real OS publisher or board lease");
    puts("PASS: exact donor GENI, HID descriptor and keyboard/touchpad framing through Yoga ownership gate; no power, reset or IRQ writes");
    return 0;
}
