/* SPDX-License-Identifier: MIT */
/* Drive the production BOT and xHCI polling paths with an in-memory ring.
 * Suppress one completion to model a device that still owns its TRB. */
#include "usb_msc.h"
#include <assert.h>
#include <string.h>

static struct yoga_usb_msc m;
static uint32_t arena[4096], saved[4096];
static unsigned posted, timeout_at;

uint64_t xhci_now_us(void) {
    static uint64_t now;
    return now += 1000000;
}
void xhci_delay_us(uint64_t us) { (void)us; }
uint32_t xhci_rd32(uintptr_t reg) { (void)reg; assert(0); return 0; }
uint64_t xhci_rd64(uintptr_t reg) { (void)reg; assert(0); return 0; }
void xhci_wr64(uintptr_t reg, uint64_t value) {
    assert(reg == m.controller.ir0 + 0x18); /* event dequeue */
    (void)value;
}
void xhci_wr32(uintptr_t reg, uint32_t dci) {
    assert(reg == m.controller.db + 4 * m.device.slot);
    assert(dci == m.in_endpoint || dci == m.out_endpoint);
    if (++posted == timeout_at) return;
    const struct xhci_ring *ring = &m.device.ep[dci];
    assert(ring->index > 0);
    const uint8_t *slot = ring->base + (ring->index - 1) * XHCI_TRB_SIZE;
    struct xhci *x = &m.controller;
    uint32_t *event = (uint32_t *)(x->event + x->event_index * XHCI_TRB_SIZE);
    event[0] = (uint32_t)(slot - x->dma);
    event[1] = 0;
    event[2] = XHCI_SUCCESS << 24;
    event[3] = (32u << 10) | x->event_cycle;
    if (((const uint32_t *)slot)[2] == 13) {
        memcpy(m.status, "USBS", 4);
        memcpy(m.status + 4, m.command + 4, 4);
    }
}

static void prepare(void) {
    memset(&m, 0, sizeof(m));
    struct xhci *x = &m.controller;
    x->dma = (uint8_t *)arena;
    x->dma_size = sizeof(arena);
    x->event = xhci_alloc(x, XHCI_EVENT_TRBS * XHCI_TRB_SIZE, 64);
    x->event_cycle = 1;
    m.in_endpoint = 7;
    m.out_endpoint = 4;
    m.sectors = 64;
    const uint32_t endpoints[] = {m.in_endpoint, m.out_endpoint};
    for (unsigned i = 0; i < 2; ++i) {
        struct xhci_ring *ring = &m.device.ep[endpoints[i]];
        ring->base = xhci_alloc(x, XHCI_EP_TRBS * XHCI_TRB_SIZE, 64);
        ring->cycle = 1;
        ring->count = XHCI_EP_TRBS;
    }
    m.command = xhci_alloc(x, 64, 64);
    m.status = xhci_alloc(x, 64, 64);
    m.buffer = xhci_alloc(x, 4096, 64);
    posted = 0;
}

int main(void) {
    prepare();
    assert(!yoga_usb_msc_read(&m, 0, 8) && !yoga_usb_msc_write(&m, 0, 8));
    assert(!yoga_usb_msc_sync(&m) && posted == 8 && yoga_usb_msc_dma_idle(&m));
    m.in_endpoint = XHCI_MAX_DCI + 1;
    assert(!yoga_usb_msc_dma_idle(&m));
    m.in_endpoint = 7;
    m.out_endpoint = 0;
    assert(!yoga_usb_msc_dma_idle(&m));
    for (timeout_at = 1; timeout_at <= 3; ++timeout_at) {
        for (unsigned write = 0; write < 2; ++write) {
            prepare();
            assert((write ? yoga_usb_msc_write : yoga_usb_msc_read)(&m, 0, 8) == -1);
            const uint32_t ep = timeout_at == 1 || (timeout_at == 2 && write)
                              ? m.out_endpoint : m.in_endpoint;
            const uint64_t trb = m.device.pending[ep];
            assert(trb && posted == timeout_at && m.tag == 1);
            memcpy(saved, arena, sizeof(saved));
            assert(yoga_usb_msc_read(&m, 1, 1) == -1);
            assert(yoga_usb_msc_write(&m, 1, 1) == -1);
            assert(yoga_usb_msc_sync(&m) == -1);
            assert(m.device.pending[ep] == trb && posted == timeout_at && m.tag == 1);
            assert(!memcmp(saved, arena, sizeof(saved)));
        }
    }
}
