/* SPDX-License-Identifier: MIT */
#include "YogaSs0Host.h"
#include "xhci.c"

/* xHCI Supported Protocol, section 7.2. Finish validating the capability
 * chain before touching any PORTSC. The SS0 mapping is only 32 KiB. */
static int ss0_protocols(struct xhci *x,uint8_t protocol[256])
{
    uint32_t off=(xhci_rd32(x->base+0x10)>>16)*4, seen=0;
    for (unsigned n=0; off; ++n) {
        if (n>=64 || off<0x20 || off>0x7ffc) return -1;
        const uint32_t cap=xhci_rd32(x->base+off);
        if (cap==UINT32_MAX) return -1;
        const uint32_t next=((cap>>8)&255)*4;
        if ((cap&255)==2) {
            if (off>0x7ff0 || (next && next<16) ||
                xhci_rd32(x->base+off+4)!=0x20425355) return -1; /* "USB " */
            const uint32_t ports=xhci_rd32(x->base+off+8);
            const uint32_t start=ports&255, count=(ports>>8)&255, major=cap>>24;
            if (!start || !count || start+count-1>x->max_ports || !major) return -1;
            for (uint32_t p=start; p<start+count; ++p) {
                if (protocol[p]) return -1;
                protocol[p]=(uint8_t)major;
            }
            seen=1;
        }
        if (!next) break;
        off+=next;
    }
    /* X1E DWC3 without protocol records: HS is port 1, SS is port 2
     * (sqlsec c0d3d987 native-usb/X1EUsbXhci.cpp). Never guess other layouts. */
    if (!seen && x->max_ports<=2) protocol[1]=2;
    return 0;
}

uint32_t yoga_ss0_usb2(struct xhci *x)
{
    uint8_t protocol[256]={0};
    if (!x->max_ports || x->max_ports>255 || ss0_protocols(x,protocol)) return 0;
    struct xhci_event e;
    while (xhci_poll(x,&e)) {
        if (e.type!=TRB_PORT_STATUS_CHANGE) defer(x,&e);
    }
    for (uint32_t port=1; port<=x->max_ports; ++port) {
        if (protocol[port]!=2) continue;
        uint32_t sc=xhci_portsc(x,port);
        if (((sc>>10)&15)>3 || (sc&(P_PR|P_WPR|(1u<<3)))) continue;
        if (!(sc&P_PP)) {
            portsc_write(x,port,P_PP);
            continue; /* allow power to settle before the next scan */
        }
        if (!(sc&P_CCS) || !reset_port(x,port,P_PR,P_PRC)) continue;
        portsc_write(x,port,PORTSC_CHANGE);
        xhci_delay_us(50000);
        sc=xhci_portsc(x,port);
        const uint32_t speed=(sc>>10)&15;
        if ((sc&(P_CCS|P_PED|P_PP|P_PR|P_CSC))==(P_CCS|P_PED|P_PP) &&
            speed>=1 && speed<=3) return port;
    }
    return 0;
}

int yoga_ss0_address(struct xhci *x,struct xhci_device *d,uint32_t dw0,uint32_t dw1,uint32_t dw2)
{
    const uint32_t speed=(dw0>>20)&15, port=dw1>>16, route=dw0&0xfffff;
    const uint32_t tt=dw2&255, ttPort=dw2>>8;
    if (d->slot || !x->dcbaa || !port || port>x->max_ports || (dw1&65535) ||
        (dw0&0xfd000000u)!=(1u<<27) || !speed || speed>3 ||
        (x->context_size!=32 && x->context_size!=64)) return -1;
    if (tt) {
        if (!route || speed==3 || !ttPort || ttPort>15 || tt>x->max_slots || !x->dcbaa[tt])
            return -1;
    } else if (ttPort || (dw0&(1u<<25))) return -1;
    for (uint32_t path=route; path; path>>=4) if (!(path&15)) return -1;

    uint8_t *device=xhci_alloc(x,x->context_size*32,64);
    uint8_t *input=xhci_alloc(x,x->context_size*33,64);
    uint8_t *ep0=xhci_alloc(x,XHCI_EP_TRBS*XHCI_TRB_SIZE,64);
    if (!device || !input || !ep0) return -2;
    struct xhci_event reply;
    const int rc=command(x,0,TRB_ENABLE_SLOT<<10,&reply,1000);
    if (rc) {
        if (rc==-1) d->slot=UINT32_MAX; /* unknown owner after a timeout */
        return -3;
    }
    const uint32_t id=reply.control>>24;
    if (!id || id>x->max_slots || x->dcbaa[id]) {
        d->slot=UINT32_MAX;
        return -4;
    }
    memset(d,0,sizeof(*d));
    d->slot=id;
    d->port=port;
    d->speed=speed;
    d->packet0=speed==3 ? 64 : 8;
    d->device_context=device;
    d->input_context=input;
    ring_init(x,&d->ep[1],ep0,XHCI_EP_TRBS);
    ((uint32_t *)input)[1]=3;
    uint32_t *slot=(uint32_t *)input_slot(x,d,0);
    slot[0]=dw0; slot[1]=dw1; slot[2]=dw2;
    uint32_t *ep=(uint32_t *)input_slot(x,d,1);
    ep[1]=(3u<<1)|(4u<<3)|(d->packet0<<16);
    ep[2]=(uint32_t)dma_address(x,ep0)|1u;
    ep[3]=(uint32_t)(dma_address(x,ep0)>>32);
    ep[4]=8;
    x->dcbaa[id]=dma_address(x,device);
    barrier();
    if (command(x,dma_address(x,input),(TRB_ADDRESS_DEVICE<<10)|(id<<24),&reply,2000) ||
        (reply.control>>24)!=id) return -5;
    return 0;
}

int yoga_ss0_hub(struct xhci *x,struct xhci_device *d,uint32_t ports,uint32_t think,uint32_t multi)
{
    if (!d->slot || d->slot>x->max_slots || !d->device_context || !d->input_context ||
        (d->speed!=1 && d->speed!=3) || !ports || ports>255 || think>3 || multi>1) return -1;
    /* Linux xhci_update_hub_device: FS hubs keep their upstream translator
     * coordinates but have neither an MTT nor a think time of their own. */
    memset(d->input_context,0,x->context_size*33);
    ((uint32_t *)d->input_context)[1]=1;
    uint32_t *slot=(uint32_t *)input_slot(x,d,0);
    memcpy(slot,d->device_context,12);
    slot[0]=(slot[0]&~(1u<<25))|(1u<<26);
    slot[1]=(slot[1]&0xffffffu)|(ports<<24);
    slot[2]&=~(3u<<16);
    if (d->speed==3) {
        slot[0]|=multi<<25;
        slot[2]|=think<<16;
    }
    barrier();
    struct xhci_event reply;
    if (command(x,dma_address(x,d->input_context),
                (TRB_CONFIGURE_ENDPOINT<<10)|(d->slot<<24),&reply,500) ||
        (reply.control>>24)!=d->slot) return -2;
    return 0;
}

int yoga_ss0_disable(struct xhci *x,struct xhci_device *d)
{
    const uint32_t id=d->slot;
    if (!id) return 0;
    if (id>x->max_slots || !d->device_context ||
        x->dcbaa[id]!=dma_address(x,d->device_context)) return -1;
    struct xhci_event reply;
    if (command(x,0,(TRB_DISABLE_SLOT<<10)|(id<<24),&reply,1000) ||
        (reply.control>>24)!=id) return -2;
    barrier();
    x->dcbaa[id]=0;
    barrier();
    uint32_t keep=0;
    for (uint32_t n=0; n<x->deferred_count; ++n) {
        const struct xhci_event *e=&x->deferred[n];
        if (e->type==TRB_TRANSFER_EVENT && (e->control>>24)==id) continue;
        x->deferred[keep++]=*e;
    }
    x->deferred_count=keep;
    memset(d,0,sizeof(*d));
    return 0;
}

/* USB 2.0 full-speed devices start at eight bytes then supply bMaxPacketSize0. */
int yoga_ss0_packet0(struct xhci *x,struct xhci_device *d,uint32_t bytes)
{
    if (bytes == d->packet0) return 0;
    if (d->speed != 1 || (bytes != 16 && bytes != 32 && bytes != 64)) return -1;
    struct xhci_event reply;
    memset(d->input_context, 0, x->context_size * 33);
    ((uint32_t *)d->input_context)[1] = 2;
    uint32_t *ep = (uint32_t *)input_slot(x, d, 1);
    memcpy(ep, d->device_context + x->context_size, 32);
    ep[1] = (ep[1] & 0xffffu) | (bytes << 16);
    barrier();
    if (command(x, dma_address(x, d->input_context), (13u << 10) | (d->slot << 24), &reply, 500))
        return -1;
    d->packet0 = bytes;
    return 0;
}

/* One direct interrupt-IN endpoint. DCI, interval and ESIT are validated
 * by bootInterrupt. The storage-only bulk context uses different fields. */
int yoga_ss0_interrupt(struct xhci *x,struct xhci_device *d,uint32_t index,
                       uint32_t info0,uint32_t info1,uint32_t esit)
{
    struct xhci_event reply;
    if (index < 3 || !(index & 1) || index >= XHCI_MAX_DCI || !d->slot ||
        (info1 >> 16) < 3 || (info1 >> 16) > 64 ||
        (info1 & 0xffff) != ((7u << 3) | (3u << 1))) return -1;
    uint8_t *ring = xhci_alloc(x, XHCI_EP_TRBS * XHCI_TRB_SIZE, 64);
    if (!ring) return -2;
    ring_init(x, &d->ep[index], ring, XHCI_EP_TRBS);
    memset(d->input_context, 0, x->context_size * 33);
    ((uint32_t *)d->input_context)[1] = 1u | (1u << index);
    uint32_t *slot = (uint32_t *)input_slot(x, d, 0);
    memcpy(slot, d->device_context, 32);
    slot[0] = (slot[0] & 0x07ffffffu) | (index << 27);
    uint32_t *ep = (uint32_t *)input_slot(x, d, index);
    ep[0] = info0;
    ep[1] = info1;
    ep[2] = (uint32_t)dma_address(x, ring) | 1u;
    ep[3] = (uint32_t)(dma_address(x, ring) >> 32);
    ep[4] = esit;
    barrier();
    return command(x, dma_address(x, d->input_context),
                   (TRB_CONFIGURE_ENDPOINT << 10) | (d->slot << 24), &reply, 500);
}
