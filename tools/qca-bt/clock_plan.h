/* SPDX-License-Identifier: MIT */
#ifndef YOGA_QCA_BT_CLOCK_PLAN_H
#define YOGA_QCA_BT_CLOCK_PLAN_H
#include <stdbool.h>
#include <stdint.h>
/* Exact nominal rates for the board-specific UART. This is an offline plan
 * only; it neither selects a hardware clock nor authorizes the result to run. */
struct yoga_bt_plan {
    uint32_t baud, serial_hz, source_hz, m, n, oversampling, divisor;
};
bool yoga_bt_plan_clock(uint32_t baud,uint32_t proven_qup_version,uint32_t measured_parent_hz,
                        struct yoga_bt_plan *out);
#endif
