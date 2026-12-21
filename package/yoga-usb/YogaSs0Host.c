/* SPDX-License-Identifier: MIT */
#include "YogaSs0Host.h"
#include "xhci.c"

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
