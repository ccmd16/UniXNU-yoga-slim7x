/* SPDX-License-Identifier: MIT */
/* Import the *test model*, not the donor guest kext or its platform adapters. */
#define main existing_snapintosh_donor_test
#include "test-snap-i2c-hid.c"
#undef main
#include "../package/yoga-input-lab/YogaOwnedInputSession.h"
#include "yoga-qtec-fixtures.h"
#include "../package/yoga-input-lab/YogaKeyboardWorker.h"
#include "../package/yoga-input-lab/YogaPointerWorker.h"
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
    bool fail_on_tx;
    bool deny_clocks, irq_held, lose_irq_on_tx, flip_irq_on_tx;
    unsigned reads;
    unsigned writes;
    unsigned commands;
    unsigned attention_calls,inject_at;
    int injected_level;
    bool flip_lease_on_sample;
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
    /* Neither inaccessible GPIO, a changed lease during revalidation,
     * nor a late drop after the RX length write is a recoverable idle. */
    for(unsigned test=0;test<4;test++) {
        setup(); model.owner=true; model.irq_held=true;
        uint8_t data[I2C_HID_MAX_INPUT]={0};
        struct yoga_snap_report fixture={0};
        CHECK(yoga_snap_probe_one(&permission,YOGA_SNAP_KEYBOARD,descriptor,sizeof(descriptor),&fixture)==YOGA_SNAP_OK);
        dev_push(&KBD,tab,sizeof(tab));
        model.inject_at=model.attention_calls+(test==0?1:test==3?3:2);
        model.injected_level=test<2?-1:0;
        model.flip_lease_on_sample=test==2;
        const unsigned w=model.writes,c=model.commands;
        uint32_t denial=0;
        CHECK(yoga_snap_read_one_diagnostic(&permission,YOGA_SNAP_KEYBOARD,&fixture,data,sizeof(data),&denial)==YOGA_SNAP_REFUSED_IO);
        CHECK(denial==(test==0?YOGA_DENY_INITIAL_GPIO:test==3?YOGA_DENY_POST_ARM_GPIO:YOGA_DENY_PREFLIGHT_GPIO));
        CHECK(model.commands==c && model.writes==w+(test==3) && !M.cancels && !M.aborts);
        model.flip_lease_on_sample=false;model.inject_at=0;
    }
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
    CHECK(yoga_keyboard_worker_poll(&shared_keyboard,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    CHECK(mp.sends==0 && mk.sends==1);
    CHECK(yoga_pointer_worker_poll(&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    CHECK(mp.sends==1 && !memcmp(mp.bytes,(const uint8_t[]){1,5,0xf9,1},4));
    const uint8_t wheel[]={6,1,0,0,0xff}, still[]={6,1,0,0,0}, clear[]={6,0,0,0,0};
    const uint8_t ptp[]={1,9,2,3,4,5,6,7};
    dev_push(&TPAD,wheel,sizeof(wheel));
    CHECK(yoga_pointer_worker_poll(&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    CHECK(mp.sends==2 && !memcmp(mp.bytes,(const uint8_t[]){1,0,0,0xff},4));
    dev_push(&TPAD,still,sizeof(still));
    CHECK(yoga_pointer_worker_poll(&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_FILTERED);
    dev_push(&TPAD,ptp,sizeof(ptp));
    CHECK(yoga_pointer_worker_poll(&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_FILTERED);
    CHECK(mp.sends==2 && mk.sends==1);
    dev_push(&TPAD,clear,sizeof(clear));
    CHECK(yoga_pointer_worker_poll(&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_FRAME);
    CHECK(mp.sends==3 && !memcmp(mp.bytes,(const uint8_t[]){0,0,0,0},4));
    dev_push(&TPAD,move,sizeof(move));model.owner=false;
    const unsigned writes=model.writes;
    CHECK(yoga_pointer_worker_poll(&shared_pointer,frame,sizeof(frame))==YOGA_INPUT_RETIRED);
    CHECK(mp.sends==3 && mp.stops==1 && model.writes==writes &&
          shared_pointer.input.retire_reason==(uint32_t)YOGA_IR_TRANSPORT+YOGA_SNAP_UNOWNED);
    yoga_keyboard_worker_stop(&shared_keyboard); /* serialized owner retires both on lease loss */
    CHECK(mk.stops==1 && model.writes==writes && !M.cancels && !M.aborts &&
          !M.illegal_writes && !TPAD.power_on && !TPAD.resets);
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
    puts("PASS: same shared GENI transport on second synthetic controller/addresses/descriptor registers");
    puts("PASS: one modeled lease, separate guarded workers; legacy pointer buttons, relative deltas, wheel, release and no duplicated movement");
    puts("PASS: production keyboard worker continues over 64 deassertions and publishes all 64 reports; publisher rejection retires once");
    puts("PASS: 32 disappearing-attention polls cause zero writes and accept the next real report; GPIO errors and unsafe states retire");
    puts("PASS: FIFO to exact QTEC Tab and pointer sink in model; no real OS publisher or board lease");
    puts("PASS: exact donor GENI, HID descriptor and keyboard/touchpad framing through Yoga ownership gate; no power, reset or IRQ writes");
    return 0;
}
