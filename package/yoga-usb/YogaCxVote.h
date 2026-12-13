// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Linux gpucc-x1e80100.c (gpu_cx_gdsc) and gdsc.c (gdsc_toggle_logic).
// One board-qualified pulse. This is neither a GMU boot nor a power lease.
// Preserve the firmware retention and wait fields, never vote against
// another owner, and never touch GX, firmware, or ring registers.
struct YogaCxVote {
    static constexpr uint32_t baseline = 0x0022f801;
    // GDSCR bits 23..0 hold writable control/wait/retain fields; bits 31..24
    // hold hardware read-only PWR_ON and FSM state bits (observed 0x08 / 0x68
    // on X1E80100 hardware during #59).
    static constexpr uint32_t controlMask = 0x00ffffffu;
    static constexpr uint32_t physicalOff = 0x0000dff4;
    static constexpr uint32_t power = 1u << 31;
    static constexpr unsigned maxPoll = 2000;
    uint32_t before, initial, during, observed, after, finalStatus;
    uint32_t busClock, gmuClock;
    unsigned polls;

    template<class ReadVote, class ReadStatus, class WriteVote, class Delay, class OnConfirmed>
    const char *run(ReadVote vote, ReadStatus status, WriteVote write, Delay delay, OnConfirmed onConfirmed) {
        *this = {};
        before = vote();
        initial = status();
        if (before == ~0u || (before & controlMask) != baseline ||
            (before & power) != 0 || initial != physicalOff) return "skip-state";
        delay(1);
        if (status() != initial || vote() != before) return "skip-changing";

        write((before & controlMask) & ~1u);
        during = vote(); // flush the posted write
        const char *result = "vote-rejected";
        if (during != ~0u && (during & controlMask) == (baseline & ~1u)) {
            // Linux gdsc.c: wait ~8 XO cycles (1 us) after clearing SW_COLLAPSE
            // before polling gds_hw_ctrl bit 31.
            delay(1);
            result = "timeout";
            while (polls < maxPoll) {
                ++polls;
                observed = status();
                if (observed == ~0u) { result = "bad-status"; break; }
                if (observed & power) {
                    delay(1);
                    observed = status();
                    if (observed != ~0u && (observed & power)) {
                        result = "cx-confirmed";
                        during = vote();
                        onConfirmed(busClock, gmuClock);
                    } else {
                        result = "unstable";
                    }
                    break;
                }
                delay(1);
            }
        }

        // Withdraw just our vote even after a timeout. Do not overwrite
        // unrelated control bits or touch an unreadable page.
        const uint32_t current = vote();
        if (current == ~0u) return "restore-unreadable";
        if (!(current & 1u)) write((current & controlMask) | 1u);
        after = vote();
        delay(500); // votable GDSC discharge grace, no forced collapse
        finalStatus = status();
        if (after == ~0u || (after & controlMask) != baseline) return "restore-mismatch";
        if (finalStatus == ~0u) return "status-unreadable";
        return result;
    }

    template<class ReadVote, class ReadStatus, class WriteVote, class Delay>
    const char *run(ReadVote vote, ReadStatus status, WriteVote write, Delay delay) {
        return run(vote, status, write, delay, [](uint32_t &, uint32_t &) {});
    }
};

// Bounded X1E80100 Stage-3 GPU discovery, invoked ONLY while GPU_CX_GDSC is
// confirmed ON. Reads GCC GPU clocks and the GPUCC GMU clock tree, briefly
// enables gpu_cc_ahb_clk (0x911c) and gpu_cc_hlos1_vote_gpu_smmu_clk (0x7000)
// to read Adreno SMMU GR0 (0x03da0000) read-only, and restores any clock enable
// bits it set before CX vote withdrawal. Offsets verified against mainline
// Linux gcc-x1e80100.c, gpucc-x1e80100.c and hamoa.dtsi.
struct YogaGpuStage3 {
    static constexpr uint32_t kCbcrEnable = 1u << 0;
    static constexpr uint32_t kCbcrClkOff = 1u << 31;
    static constexpr uint32_t kSmrValid = 1u << 31;
    static constexpr unsigned kMaxSmrScan = 128;

    // GCC 0x00171000 page & 0x00152000 vote page (gcc-x1e80100.c)
    uint32_t gccCfgAhb, gccQmipAhb, gccMemnoc, gccDvm, gccDdrssAxi, gccPllVote;
    // GPUCC 0x03d90000..0x03d99fff read-only snapshot (gpucc-x1e80100.c)
    uint32_t gxGdscr;
    uint32_t pll1Mode, pll1Opmode, pll1L, pll1User;
    uint32_t gmuCmd, gmuCfg, hubCmd, hubCfg;
    uint32_t cxoAon, demet, cxo, hubCxInt, cxGmu;
    // Clock enable/restore transition for SMMU GR0 access
    uint32_t ahbBefore, ahbAfter, ahbRestored;
    uint32_t smmuClkBefore, smmuClkAfter, smmuClkRestored;
    unsigned smmuClkPolls;
    bool enabledAhb, enabledSmmuClk, clocksReady;
    // Adreno SMMU GR0 (0x03da0000) read-only observation
    bool smmuRead;
    uint32_t scr0, idr0, idr1, idr2, gfsr;
    uint32_t smrValidCount, smrFirstIdx, smrFirstVal, s2crFirstVal;

    template<class ReadGcc, class ReadGccVote, class ReadCc, class WriteCc, class ReadSmmu, class Delay>
    void run(ReadGcc rdGcc, ReadGccVote rdGccVote, ReadCc rdCc, WriteCc wrCc, ReadSmmu rdSmmu, Delay delay) {
        *this = {};
        smrFirstIdx = 0xffffffffu;

        // 1. Read-only GCC GPU branch & GPLL0 vote snapshot.
        gccCfgAhb   = rdGcc(0x004);
        gccQmipAhb  = rdGcc(0x008);
        gccMemnoc   = rdGcc(0x010);
        gccDvm      = rdGcc(0x018);
        gccDdrssAxi = rdGcc(0x15c); // X1E80100 offset (SM8550 was 0x154)
        gccPllVote  = rdGccVote();

        // 2. Read-only GPUCC clock tree & GX status snapshot.
        gxGdscr   = rdCc(0x905c);
        pll1Mode  = rdCc(0x1000);
        pll1Opmode= rdCc(0x1004);
        pll1L     = rdCc(0x1010);
        pll1User  = rdCc(0x1018);
        gmuCmd    = rdCc(0x9318);
        gmuCfg    = rdCc(0x931c);
        hubCmd    = rdCc(0x93ec);
        hubCfg    = rdCc(0x93f0);
        cxoAon    = rdCc(0x9004);
        demet     = rdCc(0x900c);
        cxo       = rdCc(0x9144);
        hubCxInt  = rdCc(0x9148);
        cxGmu     = rdCc(0x913c);

        // 3. Enable gpu_cc_ahb_clk (0x911c) and gpu_cc_hlos1_vote_gpu_smmu_clk (0x7000)
        //    if not already enabled, then poll CLK_OFF clear on the SMMU vote clock.
        ahbBefore     = rdCc(0x911c);
        smmuClkBefore = rdCc(0x7000);
        if (ahbBefore != ~0u && !(ahbBefore & kCbcrEnable)) {
            wrCc(0x911c, ahbBefore | kCbcrEnable);
            enabledAhb = true;
        }
        if (smmuClkBefore != ~0u && !(smmuClkBefore & kCbcrEnable)) {
            wrCc(0x7000, smmuClkBefore | kCbcrEnable);
            enabledSmmuClk = true;
        }
        smmuClkAfter = rdCc(0x7000);
        while (smmuClkAfter != ~0u && (smmuClkAfter & kCbcrClkOff) && smmuClkPolls < 50) {
            delay(10);
            ++smmuClkPolls;
            smmuClkAfter = rdCc(0x7000);
        }
        ahbAfter = rdCc(0x911c);
        clocksReady = smmuClkAfter != ~0u && !(smmuClkAfter & kCbcrClkOff);

        // 4. Read Adreno SMMU GR0 ONLY when the HLOS SMMU vote clock is confirmed ON.
        if (clocksReady) {
            scr0 = rdSmmu(0x000);
            idr0 = rdSmmu(0x020);
            idr1 = rdSmmu(0x024);
            idr2 = rdSmmu(0x028);
            gfsr = rdSmmu(0x048);
            if (idr0 != ~0u && idr1 != ~0u) {
                smmuRead = true;
                unsigned numSmr = idr0 & 0xffu;
                if (numSmr > kMaxSmrScan) numSmr = kMaxSmrScan;
                for (unsigned i = 0; i < numSmr; ++i) {
                    const uint32_t smr = rdSmmu(0x800u + 4u * i);
                    if (smr != ~0u && (smr & kSmrValid)) {
                        ++smrValidCount;
                        if (smrFirstIdx == 0xffffffffu) {
                            smrFirstIdx = i;
                            smrFirstVal = smr;
                            s2crFirstVal = rdSmmu(0xc00u + 4u * i);
                        }
                    }
                }
            }
        }

        // 5. Restore only the clock enable bits we set before CX vote withdrawal.
        if (enabledSmmuClk) {
            const uint32_t cur = rdCc(0x7000);
            if (cur != ~0u && (cur & kCbcrEnable)) wrCc(0x7000, cur & ~kCbcrEnable);
        }
        if (enabledAhb) {
            const uint32_t cur = rdCc(0x911c);
            if (cur != ~0u && (cur & kCbcrEnable)) wrCc(0x911c, cur & ~kCbcrEnable);
        }
        if (enabledSmmuClk || enabledAhb) delay(10);
        smmuClkRestored = rdCc(0x7000);
        ahbRestored = rdCc(0x911c);
    }
};
