/* SPDX-License-Identifier: MIT */
/* Test-only controller boundary. Link the pinned donor model, never hardware. */
#define main pinned_geni_model_tests
#include "test-snap-i2c-hid.c"
#undef main
#include "yoga-qtec-fixtures.h"

#include "yoga-geni-fixture.h"
void fixture_reset(void) {
    setup();
    M.irq_en=0x33c0007e;
    M.regs[GENI_I2C_SCL_COUNTERS/4]=0x702818;
    setup_qtec();
    kd[20]=0x8d;kd[21]=0x04;kd[22]=0x87;kd[23]=0x89;
    dev_init(&KBD,0x3a,kd,qtec_kbd,sizeof(qtec_kbd));
    KBD.powered=1;KBD.reg_desc=1;
}
void fixture_compact_keyboard(void) {
    /* The normal A16-shaped simulated input window is 64 bytes. Model
     * a second device with just the largest declared report plus prefix. */
    kd[10]=11;kd[11]=0;
    dev_init(&KBD,0x3a,kd,qtec_kbd,sizeof(qtec_kbd));
    KBD.powered=1;KBD.reg_desc=1;
}
void fixture_ptp(const char *option) {
    static uint8_t mixed[sizeof(qtec_mouse)+sizeof(qtec_ptp_shape_83ed)];
    memcpy(mixed,qtec_mouse,sizeof(qtec_mouse));
    memcpy(mixed+sizeof(qtec_mouse),qtec_ptp_shape_83ed,sizeof(qtec_ptp_shape_83ed));
    md[4]=(uint8_t)sizeof(mixed); md[5]=(uint8_t)(sizeof(mixed)>>8);
    md[10]=22;md[11]=0;
    if(!strcmp(option,"empty")) {
        // Alternate legal layout in this model only. Neither gate may
        // rely on the model's usual command/data register numbers.
        md[6]=0x21;md[7]=0;md[16]=0x22;md[17]=0;md[18]=0x23;md[19]=0;
    }
    dev_init(&TPAD,0x2c,md,mixed,sizeof(mixed));
    TPAD.powered=1;TPAD.reg_desc=0x20;TPAD.features=1;
    TPAD.mode_id=4;TPAD.feat_len[4]=2;TPAD.feat[4][0]=4;
    TPAD.mode=TPAD.feat[4][1]=!strcmp(option,"active")?3:0;
    TPAD.ignore_mode=!strcmp(option,"ignored");
    TPAD.no_get=!strcmp(option,"empty");
    TPAD.nack_set_id=!strcmp(option,"nack")?4:-1;
}
void fixture_ptp_verify(unsigned gets,unsigned sets,unsigned mode) {
    CHECK(TPAD.feature_gets[4]==gets && TPAD.feature_sets[4]==sets && TPAD.mode==mode);
    CHECK(TPAD.nreq==gets+sets && !TPAD.resets && !TPAD.power_on && !TPAD.outputs);
    CHECK(!KBD.resets && !KBD.outputs && !KBD.power_on);
    CHECK(!M.active && !M.txn && !M.rxn && M.irq_en==0x33c0007e);
}
static void contact_part(unsigned count,unsigned first,unsigned x,unsigned y,unsigned button,unsigned scan) {
    uint8_t b[20]={1};
    for(unsigned i=first;i<count && i<first+3;++i) {
        const unsigned k=(i-first)*5+1,h=x+200*i;
        b[k]=(uint8_t)(3u|(i<<2));
        b[k+1]=(uint8_t)h;b[k+2]=(uint8_t)(h>>8);
        b[k+3]=(uint8_t)y;b[k+4]=(uint8_t)(y>>8);
    }
    b[16]=(uint8_t)scan;b[17]=(uint8_t)(scan>>8);
    b[18]=first?0:(uint8_t)count;b[19]=(uint8_t)button;
    dev_push(&TPAD,b,sizeof(b));
}
void fixture_contacts(unsigned n,unsigned x,unsigned y,unsigned button,unsigned scan) {
    contact_part(n,0,x,y,button,scan);
}
void fixture_continuation(unsigned n,unsigned x,unsigned y,unsigned scan) {
    CHECK(n==4 || n==5);
    contact_part(n,3,x,y,0,scan);
}
void fixture_mouse_move(uint8_t dx) {
    const uint8_t mouse[]={0x06,0,dx,0,0};
    dev_push(&TPAD,mouse,sizeof(mouse));
}
void fixture_snapshot(unsigned kind) {
    const uint8_t state[]={kind==4?10:11,0,kind==3?0x33:0x32,0,kind==5,kind==1?0x2b:0,0,0,0,0,0};
    memcpy(KBD.get_report,state,sizeof(state));
    KBD.get_report_len=kind==2?0:sizeof(state);
}
void fixture_queue(int down,int paired) {
    const uint8_t key[]={0x32,0,0,down?0x2b:0,0,0,0,0,0};
    const uint8_t mouse[]={0x06,down?1:0,down?5:0,down?0xf9:0,0};
    if(paired!=2) dev_push(&KBD,key,sizeof(key));
    if(paired) dev_push(&TPAD,mouse,sizeof(mouse));
}
/* Only alter the simulated device's queue/ordering, never the donor driver. */
void fixture_reset_marker(int active) {KBD.sentinel=active;}
void fixture_enqueue_empty(int bogus) {
    const uint8_t dummy=0;
    CHECK(KBD.qcount==0);
    dev_push(&KBD,&dummy,0);
    CHECK(KBD.qcount==1);
    if(bogus) KBD.q[KBD.qhead][0]=KBD.q[KBD.qhead][1]=0xff;
}
uint32_t fixture_line(int pointer) {
    if(!pointer && KBD.sentinel && M.now_ns>=KBD.reset_done_ns) return 0;
    return !(pointer?TPAD.qcount:KBD.qcount);
}
void fixture_controls(void) {
    CHECK(KBD.power_on==2 && KBD.resets==1 && !KBD.power_sleep);
    CHECK(!TPAD.power_on && !TPAD.resets && !TPAD.power_sleep);
}
void fixture_led(unsigned count,unsigned mask) {
    CHECK(KBD.outputs==count && !TPAD.outputs && !KBD.resets && !KBD.power_on);
    CHECK(!M.active && !M.txn && !M.rxn && M.irq_en==0x33c0007e);
    /* The donor's KBD.leds only models its A16 report ID 0x36. Inspect
     * the actual wire bytes consumed by the modeled GENI engine instead. */
    CHECK(M.addr==0x3a && !M.stretch && M.done_bytes==6 &&
          le16(M.wbuf)==KBD.reg_output && le16(M.wbuf+2)==4 &&
          M.wbuf[4]==0x32 && M.wbuf[5]==mask);
}
uint32_t fixture_read(uint32_t off) {return io_read32(&M,off);}
void fixture_write(uint32_t off,uint32_t v) {
    CHECK(off!=GENI_M_IRQ_EN && off!=GENI_M_CMD_CTRL);
    io_write32(&M,off,v);
    CHECK(!M.illegal_writes);
}
uint64_t fixture_now(void) {return M.now_ns;}
void fixture_delay(unsigned us) {io_delay_us(&M,us);}
