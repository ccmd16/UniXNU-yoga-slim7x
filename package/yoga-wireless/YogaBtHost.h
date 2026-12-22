// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <stddef.h>

// Read-only bootstrap ABI. No controller address, device ID or packet payload.
struct yoga_bt_state {
    uint32_t error, manufacturer;
    char firmware[96];
};
enum yoga_bt_query {
    BT_STATE = 1, BT_BOOT, BT_INIT, BT_UNSUPPORTED
};

// Eight-word cumulative log ABI. Only protocol fields, never peer identity.
// 0: bits 0..5 sysctl registration, state/boot/init/unsupported reads, ready
//    boot/init read. 6..11 TTY open attempt, open, close, ioctl, read, write.
//    12..14 accepted HCI command, delivered radio event, refused vendor command.
// 1: last error, stage (query/open/ioctl/read/write = 1..5) << 16 | errno.
// 2: last failed ioctl. 3: last command accepted by UART.
// 4/5: last command acknowledgement / last radio error, event:8 status:8
//      opcode:16 (LE subevent for LE Meta, zero for other non-command events).
// 6: bits 0..9 Inquiry, LE scan enable, Inquiry result, LE report, connect
//    request, connected, pairing request, authenticated, encrypted, SSP complete.
// 7: last locally rejected vendor opcode.
#ifdef __cplusplus
extern "C" {
#endif
void yoga_bt_read_state(struct yoga_bt_state *);
void yoga_bt_register(void);
void yoga_bt_host(uint32_t *);
void yoga_bt_mark(unsigned bit);
void yoga_bt_error(unsigned stage, int error, uint32_t ioctl);
void yoga_bt_frame(const uint8_t *p, size_t n, int local);
#ifdef __cplusplus
}
#endif
