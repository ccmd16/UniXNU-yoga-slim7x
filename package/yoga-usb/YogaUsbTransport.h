// SPDX-License-Identifier: MIT
#pragma once

#include <IOKit/IOReturn.h>
#include <stdint.h>

bool yogaUsbStart(const char **reason);
bool yogaUsbRootRange(uint64_t *first, uint64_t *last, const char **reason);
IOReturn yogaUsbRead4k(uint8_t lun, uint64_t lba, uint32_t blocks, void *buffer);
