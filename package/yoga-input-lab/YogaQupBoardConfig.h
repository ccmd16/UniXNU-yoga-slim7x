/* SPDX-License-Identifier: MIT */
#pragma once
#include "../ScopedGeniHid/ScopedGeniHidConfig.h"

enum {
#define YOGA_QUP_FIELD(name,value) YOGA_BOARD_ ## name = value,
#include "../../configs/yoga_qup0_hid_board.def"
#undef YOGA_QUP_FIELD
};
static const struct scoped_geni_hid_config yoga_qup_board_config={
    YOGA_BOARD_QUP_MMIO,YOGA_BOARD_BUS_HZ,YOGA_BOARD_GENI_FW,YOGA_BOARD_GENI_DIVIDER,
    YOGA_BOARD_COMMON_IRQ_MASK,YOGA_BOARD_COMMON_IRQ_SCL,
    {YOGA_BOARD_KBD_ADDRESS,YOGA_BOARD_KBD_HID_DESC},
    {YOGA_BOARD_PTR_ADDRESS,YOGA_BOARD_PTR_HID_DESC},
};
