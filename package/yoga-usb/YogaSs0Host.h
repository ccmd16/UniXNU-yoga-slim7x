/* SPDX-License-Identifier: MIT */
#pragma once
/* Compile the proven ring/command machinery in a separate translation
 * unit with bounded, guarded SS0-only platform access. Do not link these
 * names into the live mass-storage driver's dispatch path. */
#define xhci_init yoga_ss0_init
#define xhci_stop yoga_ss0_stop
#define xhci_poll yoga_ss0_poll
#define xhci_wait_port yoga_ss0_wait_port
#define xhci_portsc yoga_ss0_portsc
#define xhci_address_device yoga_ss0_address_device
#define xhci_configure_endpoints yoga_ss0_configure_endpoints
#define xhci_release yoga_ss0_release
#define xhci_control yoga_ss0_control
#define xhci_post yoga_ss0_post
#define xhci_reap yoga_ss0_reap
#define xhci_send yoga_ss0_send
#define xhci_send_start yoga_ss0_send_start
#define xhci_sent yoga_ss0_sent
#define xhci_running yoga_ss0_running
#define xhci_alloc yoga_ss0_alloc
#define xhci_rd32 yoga_ss0_rd32
#define xhci_wr32 yoga_ss0_wr32
#define xhci_rd64 yoga_ss0_rd64
#define xhci_wr64 yoga_ss0_wr64
#define xhci_delay_us yoga_ss0_delay_us
#include "xhci.h"
#ifdef __cplusplus
extern "C" {
#endif
uint32_t yoga_ss0_usb2(struct xhci *);
/* Start with a zeroed device. A nonzero slot (even after failure) owns the
 * arena until disable succeeds or the controller has verifiably stopped. */
int yoga_ss0_address(struct xhci *,struct xhci_device *,uint32_t,uint32_t,uint32_t);
/* think is the two-bit wHubCharacteristics value, multi is the active TT mode. */
int yoga_ss0_hub(struct xhci *,struct xhci_device *,uint32_t,uint32_t,uint32_t);
int yoga_ss0_disable(struct xhci *,struct xhci_device *);
int yoga_ss0_interrupt(struct xhci *,struct xhci_device *,uint32_t,uint32_t,uint32_t,uint32_t);
int yoga_ss0_packet0(struct xhci *,struct xhci_device *,uint32_t);
#ifdef __cplusplus
}
#endif
