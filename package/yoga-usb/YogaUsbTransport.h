// SPDX-License-Identifier: MIT
#pragma once

#include <IOKit/IOReturn.h>
#include <stdint.h>
#include "YogaHidReadiness.h"
#include "YogaPeripheralProbe.h"

bool yogaUsbStart(const char **reason);
bool yogaUsbRootRange(uint64_t *first, uint64_t *last, const char **reason);
IOReturn yogaUsbRead4k(uint8_t lun, uint64_t lba, uint32_t blocks, void *buffer);
bool yogaUsbLogOpen(uint64_t lba, uint32_t blocks, const uint8_t identity[16]);
bool yogaUsbLogLock(bool panic, bool queue = false);
void yogaUsbLogUnlock(bool panic);
bool yogaUsbLogRead(uint32_t block, uint8_t *bytes, uint32_t count);
bool yogaUsbLogWrite(uint32_t block, const uint8_t *bytes, uint32_t count);
bool yogaUsbLogSync();
// The sampler publishes this once only when yoga-hid-probe=1.
struct YogaHidProbe {
    enum Status { MapFailed, ReadFailed, Ready, ClocksNotReady } status;
    uint32_t firmware, clock, fifoDisabled;
    uint64_t esr;
    yoga::GeniReadiness readiness;
    uint32_t clockGate = 0;
    yoga::GeniTrialPrerequisites trial{};
};
const YogaHidProbe *yogaHidResult();
bool yogaUsbCensusResult(uint64_t &sample);
uint64_t yogaMediaCensus();
uint64_t yogaMediaFailures();
const yoga::UsbPortProbe *yogaPeripheralUsbResult(unsigned index);
void yogaSampleReport();
uint64_t yogaWriterProgress();
bool yogaCriticalPending();
void yogaSampleProgress(uint64_t report, uint8_t phase);
