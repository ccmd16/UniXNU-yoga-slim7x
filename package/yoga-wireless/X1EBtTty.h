// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from sqlsec/Snapdragon-Hackintosh c0d3d98. See NOTICE.bluetooth.
// X1EBtTty: Clean-room /dev/cu.BLTH BSD character device front end for macOS bluetoothd.

#ifndef X1E_BT_TTY_H
#define X1E_BT_TTY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define X1E_BT_TTY_FIFO_SIZE 16384u

struct x1e_bt_tty_stats {
    bool node_created;
    bool is_open;
    int boot_state;      // -1 pending, 0 ready, >0 errno
    uint32_t open_gen;
    uint32_t speed;
    uint32_t rx_len;
    uint32_t tx_len;
    uint64_t opens;
    uint64_t closes;
    uint64_t rx_pushed;
    uint64_t rx_dropped;
    uint64_t tx_popped;
    uint64_t ioctls;
    uint32_t last_unknown_ioctl;
};

int x1e_bt_tty_init(void (*wake_cb)(void *ctx),
                    void (*open_cb)(void *ctx, uint32_t open_gen),
                    void (*log_cb)(void *ctx, const char *fmt, ...) __attribute__((format(printf, 2, 3))),
                    void *ctx);

void x1e_bt_tty_set_ready(int err_errno, uint32_t baud);
bool x1e_bt_tty_is_open(void);
uint32_t x1e_bt_tty_open_gen(void);

size_t x1e_bt_tty_rx_space(void);
size_t x1e_bt_tty_rx_push(const uint8_t *data, size_t len);
size_t x1e_bt_tty_tx_pending(void);
size_t x1e_bt_tty_tx_pop(uint8_t *out, size_t max_len);

void x1e_bt_tty_get_stats(struct x1e_bt_tty_stats *out);

#ifdef __cplusplus
}
#endif

#endif // X1E_BT_TTY_H
