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
static struct xhci_device mouse;
static _Alignas(4096) uint8_t arena[65536];
static uint32_t writes,commands;
uint64_t xhci_now_us(void){static uint64_t time;return ++time;}
void yoga_ss0_delay_us(uint64_t us){(void)us;}
uint32_t yoga_ss0_rd32(uintptr_t p){(void)p;assert(0);return 0;}
void yoga_ss0_wr64(uintptr_t p,uint64_t v){
    assert(p==hc.ir0+ERDP && (v&8));++writes;
}
void yoga_ss0_wr32(uintptr_t p,uint32_t v){
    assert(p==hc.db || p==hc.db+4);
    if(p==hc.db){
        assert(!v && hc.cmd.index);
        const uint8_t *last=hc.cmd.base+16*(hc.cmd.index-1);
        const uint32_t kind=(((const uint32_t *)last)[3]>>10)&63;
        assert(kind==(commands?12:13));
        ++commands;
        write_trb(hc.event+16*hc.event_index,dma_address(&hc,last),
                  XHCI_SUCCESS<<24,(TRB_COMMAND_COMPLETION<<10)|1);
    }else assert(v==3);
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
    uint8_t *buf=xhci_alloc(&hc,8,64);
    assert(xhci_post(&hc,&mouse,3,buf,8)==1 && !xhci_reap(&hc,&mouse,3,8));
    assert(!xhci_post(&hc,&mouse,3,buf,8));
    write_trb(hc.event+16*hc.event_index,mouse.pending[3],(XHCI_SHORT_PACKET<<24)|5,
              (TRB_TRANSFER_EVENT<<10)|1);
    assert(xhci_reap(&hc,&mouse,3,8)==3 && !mouse.pending[3] && writes==3 && commands==2);
    return 0;
}
""")
    app = work / "mouse"
    subprocess.run([os.environ.get("CC","clang"),"-std=c11","-O2","-Wall","-Wextra",
                    "-Werror",work/"mouse.c","-o",app],check=True)
    subprocess.run([app],check=True,timeout=10)
print("PASS SS0 private xHCI EP0 update, interrupt IN ring, short report and one-pending rule")
