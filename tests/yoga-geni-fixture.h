/* SPDX-License-Identifier: MIT */
#pragma once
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
static uint8_t kd[30], md[30];
static void setup_qtec(void) {
    memcpy(kd,a16_eckb_hid_desc,sizeof(kd));
    memcpy(md,tpad_desc,sizeof(md));
    kd[4]=sizeof(qtec_kbd); kd[5]=0;
    md[4]=sizeof(qtec_mouse); md[5]=0;
    dev_init(&KBD,0x3a,kd,qtec_kbd,sizeof(qtec_kbd));
    dev_init(&TPAD,0x2c,md,qtec_mouse,sizeof(qtec_mouse));
    KBD.powered=TPAD.powered=1; TPAD.reg_desc=0x20;
}
