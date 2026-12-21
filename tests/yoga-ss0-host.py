#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the actual private SS0 command and event rings with an in-memory peer."""
from pathlib import Path
import os
import platform
import subprocess
import tempfile

usb = Path(__file__).resolve().parents[1] / "package/yoga-usb"
with tempfile.TemporaryDirectory() as folder:
    work = Path(folder)
    for name in ("YogaSs0Host.c","YogaSs0Host.h","xhci.c","xhci.h"):
        source = (usb/name).read_text()
        if platform.machine().lower() not in ("arm64","aarch64"):
            source = source.replace('"dsb sy"', '""')
        (work/name).write_bytes(source.encode())
    (work/"mouse.c").write_text(r"""
#include <assert.h>
#include "YogaSs0Host.c"
static struct xhci hc;
static struct xhci_device mouse,hub,fs;
static _Alignas(4096) uint8_t arena[65536];
static uint32_t writes,commands;
static uint64_t now;
static uint32_t cap[0x200/4],sc[3],usb2,portWrites,nextSlot,fail,wrongSlot;
uint64_t xhci_now_us(void){return ++now;}
void yoga_ss0_delay_us(uint64_t us){now+=us;}
uint32_t yoga_ss0_rd32(uintptr_t p){
    if(p>=hc.base && p-hc.base<sizeof(cap)) return cap[(p-hc.base)/4];
    assert(p==hc.op+PORTSC(usb2)); /* never access the SS companion */
    return sc[usb2];
}
void yoga_ss0_wr64(uintptr_t p,uint64_t v){
    assert(p==hc.ir0+ERDP && (v&8));++writes;
}
void yoga_ss0_wr32(uintptr_t p,uint32_t v){
    if(p==hc.op+PORTSC(usb2)){
        ++portWrites;
        assert(!(v&(P_PED|P_WPR)));
        sc[usb2]|=v&P_PP;
        sc[usb2]&=~(v&PORTSC_CHANGE);
        if(v&P_PR) sc[usb2]|=P_PED|P_PRC|(3u<<10);
        return;
    }
    if(p==hc.db){
        assert(!v && hc.cmd.index);
        const uint8_t *last=hc.cmd.base+16*(hc.cmd.index-1);
        const uint32_t control=((const uint32_t *)last)[3],kind=(control>>10)&63;
        if(commands<2) assert(kind==(commands?12:13));
        assert(kind>=9 && kind<=13);
        uint32_t id=kind==TRB_ENABLE_SLOT ? nextSlot : control>>24;
        ++commands;
        if(fail==kind && kind==TRB_ENABLE_SLOT) return; /* timeout */
        if(wrongSlot==kind) ++id;
        write_trb(hc.event+16*hc.event_index,dma_address(&hc,last),
                  (fail==kind ? 5u : XHCI_SUCCESS)<<24,
                  (id<<24)|(TRB_COMMAND_COMPLETION<<10)|hc.event_cycle);
    }else if(v==1){
        assert(p==hc.db+4*hub.slot && mouse.pending[3]);
        uint8_t *event=hc.event+16*hc.event_index;
        write_trb(event,mouse.pending[3],(XHCI_SHORT_PACKET<<24)|5,
                  (mouse.slot<<24)|(3u<<16)|(TRB_TRANSFER_EVENT<<10)|1);
        uint8_t *last=hub.ep[1].base+16*(hub.ep[1].index-1);
        write_trb(event+16,dma_address(&hc,last),XHCI_SUCCESS<<24,
                  (hub.slot<<24)|(1u<<16)|(TRB_TRANSFER_EVENT<<10)|1);
    }else assert(v==3 && p==hc.db+4*mouse.slot);
}
static void ports(void){
    hc.base=0x10000;hc.op=hc.base+0x20;hc.max_ports=2;
    usb2=2;
    cap[4]=0x40u<<16;
    cap[0x40]=0x03000402;cap[0x41]=0x20425355;cap[0x42]=0x101;
    cap[0x44]=0x02000002;cap[0x45]=0x20425355;cap[0x46]=0x102;
    assert(!yoga_ss0_usb2(&hc) && portWrites==1 && sc[2]==P_PP);
    sc[2]|=P_CCS;
    assert(yoga_ss0_usb2(&hc)==2 && portWrites==4);
    cap[0x46]=0x101;
    assert(!yoga_ss0_usb2(&hc) && portWrites==4); /* overlapping protocols */
    cap[4]=0x2000u<<16;
    assert(!yoga_ss0_usb2(&hc) && portWrites==4);
    cap[4]=0;usb2=1;
    sc[1]=P_CCS|P_PP|(4u<<10);
    assert(!yoga_ss0_usb2(&hc) && portWrites==4);
    sc[1]=P_CCS|P_PP;
    assert(yoga_ss0_usb2(&hc)==1 && portWrites==7);
}
static void topology(uint8_t *buf){
    memset(&mouse,0,sizeof(mouse));
    hc.max_slots=5;hc.dcbaa=(uint64_t *)xhci_alloc(&hc,64,64);
    const uint32_t hs=(1u<<27)|(3u<<20),root=1u<<16,tt=1|(4u<<8);
    const uint32_t full=(1u<<27)|(1u<<25)|(1u<<20)|4;
    nextSlot=1;
    assert(yoga_ss0_address(&hc,&hub,hs,0,0)<0);
    assert(yoga_ss0_address(&hc,&hub,hs,root,tt)<0);
    assert(yoga_ss0_address(&hc,&hub,full,root,tt)<0);
    assert(commands==2 && !hub.slot);
    assert(!yoga_ss0_address(&hc,&hub,hs,root,0));
    assert(hub.slot==1 && hub.packet0==64 && hc.dcbaa[1]==dma_address(&hc,hub.device_context));
    memcpy(hub.device_context,input_slot(&hc,&hub,0),32);
    ((uint32_t*)hub.device_context)[3]=0x18000001;
    assert(yoga_ss0_hub(&hc,&hub,0,1,1)<0);
    assert(yoga_ss0_hub(&hc,&hub,7,4,1)<0);
    assert(!yoga_ss0_hub(&hc,&hub,7,2,1));
    uint32_t *slot=(uint32_t *)input_slot(&hc,&hub,0);
    assert(((uint32_t *)hub.input_context)[1]==1 && slot[0]==(hs|(3u<<25)));
    assert(slot[1]==(root|(7u<<24)) && slot[2]==(2u<<16) && !slot[3]);
    nextSlot=2;
    assert(!yoga_ss0_address(&hc,&fs,full,root,tt));
    assert(fs.packet0==8 && fs.speed==1);
    memcpy(fs.device_context,input_slot(&hc,&fs,0),32);
    assert(!yoga_ss0_hub(&hc,&fs,3,1,0));
    slot=(uint32_t *)input_slot(&hc,&fs,0);
    assert(!(slot[0]&(1u<<25)) && (slot[0]&(1u<<26)) && slot[2]==tt);
    const uint32_t low=(1u<<27)|(1u<<25)|(2u<<20)|0x34;
    nextSlot=3;
    const uint64_t mark=hc.dma_used;
    assert(!yoga_ss0_address(&hc,&mouse,low,root,tt));
    assert(mouse.packet0==8 && mouse.speed==2 && mouse.port==1);
    slot=(uint32_t *)input_slot(&hc,&mouse,0);
    assert(slot[0]==low && slot[1]==root && slot[2]==tt);
    memcpy(mouse.device_context,slot,32);
    assert(!yoga_ss0_interrupt(&hc,&mouse,3,6<<16,0x8003e,0x80008));
    assert(xhci_post(&hc,&mouse,3,buf,8)==1);
    assert(xhci_control(&hc,&hub,0xa3,0,0,4,buf+64,4,500)==4);
    assert(hc.deferred_count==1 && mouse.pending[3]);
    assert(xhci_reap(&hc,&mouse,3,8)==3 && !hc.deferred_count);
    assert(xhci_post(&hc,&mouse,3,buf,8)==1);
    assert(xhci_control(&hc,&hub,0xa3,0,0,4,buf+64,4,500)==4);
    fail=TRB_DISABLE_SLOT;
    assert(yoga_ss0_disable(&hc,&mouse)<0 && hc.dcbaa[3] && mouse.pending[3]);
    fail=0;wrongSlot=TRB_DISABLE_SLOT;
    assert(yoga_ss0_disable(&hc,&mouse)<0 && hc.dcbaa[3] && mouse.slot==3);
    wrongSlot=0;
    assert(!yoga_ss0_disable(&hc,&mouse) && !mouse.slot && !hc.dcbaa[3]);
    assert(!hc.deferred_count && !mouse.pending[3] && hc.dcbaa[1] && hc.dcbaa[2]);
    hc.dma_used=mark;
    fail=TRB_ADDRESS_DEVICE;
    assert(yoga_ss0_address(&hc,&mouse,low,root,tt)<0 && mouse.slot==3 && hc.dcbaa[3]);
    assert(!yoga_ss0_disable(&hc,&mouse));
    assert(!yoga_ss0_disable(&hc,&fs) && !yoga_ss0_disable(&hc,&hub));
    fail=TRB_ENABLE_SLOT;
    assert(yoga_ss0_address(&hc,&mouse,hs,root,0)<0 && mouse.slot==UINT32_MAX);
    assert(yoga_ss0_disable(&hc,&mouse)<0);
}
int main(void){
    hc.dma=arena;hc.dma_bus_base=0x90000000;hc.dma_size=sizeof(arena);
    hc.db=0x1000;hc.ir0=0x2000;hc.context_size=64;
    hc.event=xhci_alloc(&hc,1024,64);hc.event_cycle=1;
    ring_init(&hc,&hc.cmd,xhci_alloc(&hc,1024,64),64);
    mouse.input_context=xhci_alloc(&hc,64*33,64);
    mouse.device_context=xhci_alloc(&hc,64*32,64);
    mouse.packet0=8;mouse.slot=1;mouse.speed=1;
    assert(yoga_ss0_packet0(&hc,&mouse,33)<0);
    assert(!yoga_ss0_packet0(&hc,&mouse,64));
    assert(mouse.packet0==64 && ((uint32_t*)input_slot(&hc,&mouse,1))[1]==64u<<16);
    uint32_t info=0x8003eu;
    assert(yoga_ss0_interrupt(&hc,&mouse,2,6<<16,info,0x80008)<0);
    assert(!yoga_ss0_interrupt(&hc,&mouse,3,6<<16,info,0x80008));
    uint32_t *ep=(uint32_t *)input_slot(&hc,&mouse,3);
    assert(ep[0]==6<<16 && ep[1]==info && (ep[2]&1) && ep[4]==0x80008);
    uint8_t *buf=xhci_alloc(&hc,128,64);
    assert(xhci_post(&hc,&mouse,3,buf,8)==1 && !xhci_reap(&hc,&mouse,3,8));
    assert(!xhci_post(&hc,&mouse,3,buf,8));
    write_trb(hc.event+16*hc.event_index,mouse.pending[3],(XHCI_SHORT_PACKET<<24)|5,
              (TRB_TRANSFER_EVENT<<10)|1);
    assert(xhci_reap(&hc,&mouse,3,8)==3 && !mouse.pending[3] && writes==3 && commands==2);
    ports();
    topology(buf);
    return 0;
}
""")
    app = work / "mouse"
    subprocess.run([os.environ.get("CC","clang"),"-std=c11","-O2","-Wall","-Wextra",
                    "-Werror",work/"mouse.c","-o",app],check=True)
    subprocess.run([app],check=True,timeout=10)
print("PASS SS0 USB2 selection, HS/FS hubs and TT, EP0, deferred mouse IN, disable and reuse")
