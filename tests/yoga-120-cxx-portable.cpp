// SPDX-License-Identifier: MIT
#include "YogaXr10Scanout.h"
#include "YogaPeripheralProbe.h"
extern "C" unsigned compile_yoga_gop_arm64e(bool any, bool global, bool timer, bool ready)
{
    return static_cast<unsigned>(yoga::xr10GopFence(any,global,timer,[&] { return ready; }));
}
unsigned compile_yoga_usb_arm64e(bool (*read)(unsigned,uint32_t &))
{
    return yoga::readPeripheralUsb(read).enabled;
}
