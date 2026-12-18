/* SPDX-License-Identifier: MIT */
#include "clock_plan.h"
bool yoga_bt_plan_clock(uint32_t baud,uint32_t version,uint32_t parent,struct yoga_bt_plan *out)
{
    if(!out) return false;
    *out=(struct yoga_bt_plan){0};
    if(parent!=UINT32_C(300000000) || (version>>28)!=2u) return false;
    /* Public same-board donor uses 16x on GENI 2.5+ and 32x before that.
     * Keep this plan isolated until the specific native controller/version,
     * its clock parent and the ordinary firmware handoff have been proven. */
    const uint32_t factor=version>=UINT32_C(0x20050000)?16u:32u;
    uint32_t m,n,div;
    switch(baud) {
    case 115200u: m=384;n=15625;div=factor==16u?4u:2u;break;
    case 3200000u: m=64;n=375;div=1;break;
    default:return false;
    }
    const uint64_t numerator=(uint64_t)parent*m;
    if(numerator%n) return false;
    const uint64_t serial=numerator/n;
    if(serial>UINT32_MAX || (uint64_t)baud*factor*div!=serial) return false;
    *out=(struct yoga_bt_plan){baud,(uint32_t)serial,parent,m,n,factor,div};
    return true;
}
