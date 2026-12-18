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
}
void fixture_queue(int down,int paired) {
    const uint8_t key[]={0x32,0,0,down?0x2b:0,0,0,0,0,0};
    const uint8_t mouse[]={0x06,down?1:0,down?5:0,down?0xf9:0,0};
    if(paired!=2) dev_push(&KBD,key,sizeof(key));
    if(paired) dev_push(&TPAD,mouse,sizeof(mouse));
}
uint32_t fixture_line(int pointer) {return !(pointer?TPAD.qcount:KBD.qcount);}
uint32_t fixture_read(uint32_t off) {return io_read32(&M,off);}
void fixture_write(uint32_t off,uint32_t v) {
    CHECK(off!=GENI_M_IRQ_EN && off!=GENI_M_CMD_CTRL);
    io_write32(&M,off,v);
    CHECK(!M.illegal_writes);
}
uint64_t fixture_now(void) {return M.now_ns;}
void fixture_delay(unsigned us) {io_delay_us(&M,us);}
