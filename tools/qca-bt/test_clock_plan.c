/* SPDX-License-Identifier: MIT */
#include "clock_plan.h"
#include <assert.h>
#include <stdio.h>
static void rejected(uint32_t baud,uint32_t version,uint32_t parent)
{
    struct yoga_bt_plan p={1,1,1,1,1,1,1};
    assert(!yoga_bt_plan_clock(baud,version,parent,&p));
    assert(!p.baud && !p.serial_hz && !p.source_hz && !p.m && !p.n && !p.oversampling && !p.divisor);
}
int main(void)
{
    struct yoga_bt_plan p;
    assert(yoga_bt_plan_clock(115200,0x20040000u,300000000u,&p));
    assert(p.serial_hz==7372800 && p.oversampling==32 && p.divisor==2);
    assert(yoga_bt_plan_clock(115200,0x20050000u,300000000u,&p));
    assert(p.serial_hz==7372800 && p.oversampling==16 && p.divisor==4);
    assert(yoga_bt_plan_clock(3200000,0x20050000u,300000000u,&p));
    assert(p.serial_hz==51200000 && p.oversampling==16 && p.divisor==1 && p.m==64 && p.n==375);
    rejected(3200000,0x20040000u,300000000u);
    rejected(3200000,0,300000000u);
    rejected(3200000,UINT32_MAX,300000000u);
    rejected(3200000,0x20050000u,200000000u);
    rejected(115201,0x20050000u,300000000u);
    assert(!yoga_bt_plan_clock(3200000,0x20050000u,300000000u,0));
    puts("PASS: exact GENI 115200/3.2 Mbaud arithmetic; old/unknown QUP and unknown parent fail closed");
}
