// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

namespace yoga {
// Numeric heartbeat fields. Collect the independent counters even while the
// publisher lock is busy or the panic path interrupts its owner.
struct GpuSample {
    uint32_t power[4];        // HFI ACK: GX kHz, peak kB/s. CP cycles and sample us, low words
    uint32_t dcvs[7];         // flags, busy %, peak dC, cap kHz, peak ACK kHz, changes, failures
    uint32_t tm[6];           // TSENS3 flags, channel mask, observed peak dC, age ms, accepted, rejected
    uint32_t oppMs[11];       // confirmed votes only, not measured PLL residency
    uint32_t registration[7]; // bring-up stage/status, GPU service state, Metal stage/status/kext, accelerator state
    uint32_t selftest[3];     // stage, status, fence (kernel only)
    uint32_t plugin[3];       // init milestone bits, WindowServer milestone bits, MetalPluginName reads
    uint32_t client[4];       // mounts returned, mounts refused, successful waits, failed waits (userspace only)
    bool publisherReady;
    bool publisherSample;
    uint32_t submission[5];   // userspace accepted, refused, last successful fence/status, WindowServer accepted
    uint32_t fence[7];        // HW/SW valid bits, issued, HW done, SW retired, completed jobs, recovery/fault epochs
    uint32_t recovery[8];     // hangs, recovered, failed, last hung fence/status, cleared SMMU faults, last FSR/FSYNR0
    uint32_t hardware[7];     // IRQ attach status, IRQs, CP error IRQs, CP status/HW fault, restart entries/reset sequences
};
} // namespace yoga

extern "C" bool yoga_gpu_sample(yoga::GpuSample *);
extern "C" void yoga_adreno_sample(yoga::GpuSample *);
