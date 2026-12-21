// SPDX-License-Identifier: MIT
#pragma once
// Native EL1 Adreno X1-85 (X1E-78-100, gen70500 / a7xx) bounded GPU bring-up
// probe. Reuses the Yoga Slim 7x hardware-verified sequence from Snapintosh-X1E
// (yoga-gpu-stage3.h, yoga-gpu-hfi.h, yoga-gpu-sqe.h) adapted to EL1 MMIO and
// separate kernel-virtual / DMA-physical addresses. The live path retains
// the GMU queues for one subsequent owner.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "YogaGpuDcvs.h"

struct YogaGpuDmaArena {
    uint8_t *cb1TablesVa = nullptr;
    uint64_t cb1TablesPa = 0;
    uint32_t cb1TablesBytes = 0;

    uint8_t *gmuMiscVa = nullptr;  // 64 KiB contiguous: dummy/debug/hfi/log (16 KiB each)
    uint64_t gmuMiscPa = 0;

    uint8_t *icacheVa = nullptr;   // 0x00FFC000 B (16 MiB - 16 KiB), page-mapped into CB1
    uint32_t icacheBytes = 0;

    uint8_t *cb0TablesVa = nullptr;
    uint64_t cb0TablesPa = 0;
    uint32_t cb0TablesBytes = 0;

    uint8_t *sqeVa = nullptr;      // 128 KiB contiguous
    uint64_t sqePa = 0;

    uint8_t *rb0Va = nullptr;      // 32 KiB contiguous (8192 dwords)
    uint64_t rb0Pa = 0;

    uint8_t *memptrsVa = nullptr;  // 4 KiB contiguous
    uint64_t memptrsPa = 0;

    uint8_t *trapVa = nullptr;     // 4 KiB contiguous
    uint64_t trapPa = 0;

    uint8_t *rtVa = nullptr;       // 64 KiB contiguous (64x64 BGRA8 offscreen RT)
    uint64_t rtPa = 0;
};

struct YogaGpuBringupReport {
    struct Fault {
        uint8_t step = 0;    // 1=clk, 2=smmu, 3=gmu, 4=cmddb/hfi/gx, 5=cb0/sqe/a2d, 6=quiesce
        uint8_t region = 0;  // 1=cc, 2=smmu, 3=gpu, 4=cmddb
        uint8_t isWrite = 0;
        uint32_t off = 0;
        uint64_t esr = 0;
    };

    const char *phase = "not-run";
    uint32_t lastStep = 0;
    uint32_t faultCount = 0;
    Fault faults[6] = {};

    uint32_t clkBefore[8] = {};
    uint32_t clkAfter[8] = {};
    uint32_t clkReadyMask = 0;

    uint32_t smmuScr0 = 0, smmuIdr0 = 0, smmuIdr1 = 0, smmuIdr2 = 0, smmuGfsr = 0;
    uint32_t smmuValidSmr = 0, cb1TablesUsed = 0, cb0TablesUsed = 0;
    uint32_t smmuScr0After = 0, smr5Rb = 0, s2cr5Rb = 0, cb1SctlrRb = 0;
    uint32_t smr0Rb = 0, s2cr0Rb = 0, cb0SctlrRb = 0;

    uint32_t itcmWords = 0, dtcmWords = 0, icacheBytesLoaded = 0, coreFwVer = 0;
    uint32_t fwInitResult = 0, hfiStatus = 0;
    uint32_t g2hInfo = 0, cb1Fsr = 0, cb1FarLo = 0, cb1FarHi = 0, cb1Fsynr0 = 0;
    uint32_t gmuLog[4] = {};

    uint32_t cmdDbMagic = 0, cmdDbFoundMask = 0;
    uint32_t gxVote0 = 0, gxVote1 = 0, cxVote0 = 0, cxVote1 = 0;
    uint32_t hfiStepMask = 0;
    int32_t hfiLastErr = 0;
    uint32_t lastSequence = 0, maxOpp = 1;
    uint32_t ackGxKHz = 0, ackBwKBps = 0;
    bool a7xxBw = false;
    uint32_t oobG2h = 0, gxPwrStatus = 0xffffffffu, rbbmStatus = 0;

    uint32_t sqeFenceGot = 0, sqeRptr = 0, sqeWptr = 0, sqeRbbm = 0, sqeInt = 0, sqeHwf = 0;
    uint32_t cb0Fsr = 0;
    uint32_t a2dFenceGot = 0, a2dPx0 = 0, a2dPxMid = 0;
    bool gmuReady = false, hfiReady = false, gxOn = false, sqeFenceOk = false, a2dOk = false;

    void recordFault(uint8_t step, uint8_t region, uint8_t isWrite, uint32_t off, uint64_t esr) {
        if (faultCount < 6u) {
            faults[faultCount] = {step, region, isWrite, off, esr};
        }
        ++faultCount;
    }
};

struct YogaGpuBringup {
    // X1E80100 LOW_SVS_D1. Firmware acknowledgment is not a clock measurement.
    static constexpr uint32_t kGxKHz = yoga::dcvs::opp[1].khz, kBwKBps = yoga::dcvs::bandwidth[1];
    static constexpr uint32_t kClkOffsets[8] = {
        0x9004u,  // gpu_cc_cxo_aon_clk
        0x911cu,  // gpu_cc_ahb_clk
        0x913cu,  // gpu_cc_cx_gmu_clk
        0x9144u,  // gpu_cc_cxo_clk
        0x93e8u,  // gpu_cc_hub_aon_clk
        0x9148u,  // gpu_cc_hub_cx_int_clk
        0x9150u,  // gpu_cc_memnoc_gfx_clk
        0x7000u,  // gpu_cc_hlos1_vote_gpu_smmu_clk
    };

    static constexpr uint32_t kGmuIcacheVa = 0x00004000u;
    static constexpr uint32_t kGmuIcacheSize = 0x00ffc000u;
    static constexpr uint32_t kGmuDummyVa = 0x60000000u;
    static constexpr uint32_t kGmuDebugVa = 0x60004000u;
    static constexpr uint32_t kGmuHfiVa = 0x60008000u;
    static constexpr uint32_t kGmuLogVa = 0x6000c000u;

    static constexpr uint32_t kCb0SqeVa = 0x00010000u;
    static constexpr uint32_t kCb0Rb0Va = 0x00040000u;
    static constexpr uint32_t kCb0MemptrsVa = 0x00050000u;
    static constexpr uint32_t kCb0TrapVa = 0x00060000u;
    static constexpr uint32_t kCb0RtVa = 0x00100000u;
    static constexpr uint32_t kRb0Dwords = 8192u;

    static constexpr uint32_t kCxMiscTcmRetOff = 0xe0e4u;  // 0x03D9E000 + 4 * 0x39
    static constexpr uint32_t kGen70500GmuChipId = 0x07050001u;

    // GMU dword offsets (0x03D00000 + 4 * dw)
    static constexpr uint32_t kGmuItcmStart = 0x1b400u;
    static constexpr uint32_t kGmuDtcmStart = 0x1c400u;
    static constexpr uint32_t kGmuIcacheCfg = 0x1f400u;
    static constexpr uint32_t kGmuDcacheCfg = 0x1f401u;
    static constexpr uint32_t kGmuSysBusCfg = 0x1f40fu;
    static constexpr uint32_t kGmuCm3SysReset = 0x1f800u;
    static constexpr uint32_t kGmuCm3BootCfg = 0x1f801u;
    static constexpr uint32_t kGmuFwInitRes = 0x1f81cu;
    static constexpr uint32_t kGmuCm3Cfg = 0x1f82du;
    static constexpr uint32_t kGmuSptpracPwr = 0x1f8d0u;
    static constexpr uint32_t kGmuHfiStatus = 0x1f980u;
    static constexpr uint32_t kGmuHfiQtblInfo = 0x1f984u;
    static constexpr uint32_t kGmuHfiQtblAddr = 0x1f985u;
    static constexpr uint32_t kGmuHfiCtrlInit = 0x1f986u;
    static constexpr uint32_t kGmuG2hIrqClr = 0x1f991u;
    static constexpr uint32_t kGmuG2hIrqInfo = 0x1f992u;
    static constexpr uint32_t kGmuG2hIrqMask = 0x1f993u;
    static constexpr uint32_t kGmuH2gIntrSet = 0x1f994u;
    static constexpr uint32_t kGmuGeneral8 = 0x1f9cdu;
    static constexpr uint32_t kGmuGeneral9 = 0x1f9ceu;
    static constexpr uint32_t kGmuGeneral10 = 0x1f9cfu;

    // A7xx GX dword offsets
    static constexpr uint32_t kRbbmGbifQos = 0x00011u;
    static constexpr uint32_t kRbbmGbifHalt = 0x00016u;
    static constexpr uint32_t kRbbmHangIntCntl = 0x0001fu;
    static constexpr uint32_t kRbbmIntClearCmd = 0x00037u;
    static constexpr uint32_t kRbbmInt0Status = 0x00201u;
    static constexpr uint32_t kRbbmStatus = 0x00210u;
    static constexpr uint32_t kRbbmPerfctrCntl = 0x00500u;
    static constexpr uint32_t kRbbmBusyMasked = 0x0050bu;
    static constexpr uint32_t kCpRbBase = 0x00800u;
    static constexpr uint32_t kCpRbCntl = 0x00802u;
    static constexpr uint32_t kCpRbRptrAddr = 0x00804u;
    static constexpr uint32_t kCpRbRptr = 0x00806u;
    static constexpr uint32_t kCpRbWptr = 0x00807u;
    static constexpr uint32_t kCpSqeCntl = 0x00808u;
    static constexpr uint32_t kCpHwFault = 0x00821u;
    static constexpr uint32_t kCpSqeInstrBase = 0x00830u;
    static constexpr uint32_t kCpAprivCntl = 0x00844u;
    static constexpr uint32_t kCpAhbCntl = 0x0098du;
    static constexpr uint32_t kCpBvRbRptrAddr = 0x00a98u;
    static constexpr uint32_t kCpBvAprivCntl = 0x00ad0u;
    static constexpr uint32_t kCpLpacAprivCntl = 0x00b31u;
    static constexpr uint32_t kUcheWriteThruBase = 0x00e07u;
    static constexpr uint32_t kUcheTrapBase = 0x00e09u;
    static constexpr uint32_t kUcheGmemMin = 0x00e0bu;
    static constexpr uint32_t kUcheGmemMax = 0x00e0du;
    static constexpr uint32_t kUcheCacheWays = 0x00e17u;
    static constexpr uint32_t kUcheClientPf = 0x00e19u;
    static constexpr uint32_t kUcheGbifGxCfg = 0x00e3au;
    static constexpr uint32_t kUcheCmdqCfg = 0x00e3cu;
    static constexpr uint32_t kGbifHalt = 0x03c45u;
    static constexpr uint32_t kGrasA2dBltCntl = 0x08400u;
    static constexpr uint32_t kGrasA2dDestTl = 0x08405u;
    static constexpr uint32_t kRbA2dBltCntl = 0x08c00u;
    static constexpr uint32_t kRbA2dDstInfo = 0x08c17u;
    static constexpr uint32_t kRbA2dClearDw0 = 0x08c2cu;
    static constexpr uint32_t kSpA2dOutputInfo = 0x0a9bfu;
    static constexpr uint32_t kTpl1A2dBltCntl = 0x0b2d2u;
    static constexpr uint32_t kRbbmSecvidTrust = 0x0f400u;
    static constexpr uint32_t kRbbmTsbBase = 0x0f800u;
    static constexpr uint32_t kRbbmTsbSize = 0x0f802u;
    static constexpr uint32_t kRbbmTsbCntl = 0x0f803u;

    static constexpr uint64_t kPrivRw = (1ULL << 11) | (1ULL << 10) | (2ULL << 8);
    static constexpr uint64_t kUnprivRw = kPrivRw | (1ULL << 6);
    static constexpr uint64_t kUnprivRo = kUnprivRw | (1ULL << 7);

    struct LpaeTable {
        uint8_t *poolVa = nullptr;
        uint64_t poolPa = 0;
        uint32_t used = 0;
        uint32_t limit = 0;
        uint32_t rootOff = 0;

        bool init(uint8_t *va, uint64_t pa, uint32_t bytes) {
            if (!va || !pa || (pa & 4095u) || bytes < 16384u) return false;
            poolVa = va;
            poolPa = pa;
            used = 0;
            limit = bytes & ~4095u;
            uint32_t off = 0;
            if (!allocPage(off)) return false;
            rootOff = off;
            return true;
        }

        bool allocPage(uint32_t &off) {
            if (used + 4096u > limit) return false;
            off = used;
            used += 4096u;
            memset(poolVa + off, 0, 4096u);
            return true;
        }

        uint64_t rootPa() const { return poolPa + rootOff; }

        bool mapPage(uint32_t va, uint64_t pa, uint64_t attrs) {
            if (!pa || (va & 4095u) || (pa & 4095u) || pa >= (1ULL << 40)) return false;
            auto *l1 = reinterpret_cast<uint64_t *>(poolVa + rootOff);
            const unsigned i1 = (va >> 30) & 3u;
            if (!(l1[i1] & 3u)) {
                uint32_t off = 0;
                if (!allocPage(off)) return false;
                l1[i1] = (poolPa + off) | 3ULL;
            }
            const uint64_t l2Pa = l1[i1] & ~0xfffULL;
            if (l2Pa < poolPa || l2Pa - poolPa >= used) return false;
            auto *l2 = reinterpret_cast<uint64_t *>(poolVa + (l2Pa - poolPa));
            const unsigned i2 = (va >> 21) & 0x1ffu;
            if (!(l2[i2] & 3u)) {
                uint32_t off = 0;
                if (!allocPage(off)) return false;
                l2[i2] = (poolPa + off) | 3ULL;
            }
            const uint64_t l3Pa = l2[i2] & ~0xfffULL;
            if (l3Pa < poolPa || l3Pa - poolPa >= used) return false;
            auto *l3 = reinterpret_cast<uint64_t *>(poolVa + (l3Pa - poolPa));
            const unsigned i3 = (va >> 12) & 0x1ffu;
            l3[i3] = pa | attrs | 3ULL;
            return true;
        }

        bool mapContiguous(uint32_t va, uint64_t pa, uint32_t size, uint64_t attrs) {
            if (size & 4095u) return false;
            for (uint32_t off = 0; off < size; off += 4096u) {
                if (!mapPage(va + off, pa + off, attrs)) return false;
            }
            return true;
        }
    };

    struct CmdDbEntry {
        uint32_t addr = 0;
        uint16_t len = 0;
        uint8_t aux[64] = {};
        bool found = false;
    };

    static uint32_t le32(const uint8_t *p) {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    }

    static uint32_t pm4OddParity(uint32_t v) {
        return (~static_cast<uint32_t>(__builtin_popcount(v))) & 1u;
    }

    static uint32_t pkt4(uint32_t regDw, uint32_t cnt) {
        return 0x40000000u | (cnt & 0x7fu) | (pm4OddParity(cnt) << 7) |
               ((regDw & 0x3ffffu) << 8) | (pm4OddParity(regDw) << 27);
    }

    static uint32_t pkt7(uint32_t op, uint32_t cnt) {
        return 0x70000000u | (cnt & 0x7fffu) | (pm4OddParity(cnt) << 15) |
               ((op & 0x7fu) << 16) | (pm4OddParity(op) << 23);
    }

    template <typename ReadCmdDb>
    static bool lookupCmdDb(ReadCmdDb readCmdDb, const char *key, CmdDbEntry &out, uint32_t &magicOut) {
        out = {};
        const uint32_t magic = readCmdDb(4u);
        magicOut = magic;
        if (magic != 0x0c0330dbu) return false;
        constexpr uint32_t dataBase = 8u + 16u * 8u + 8u;
        for (unsigned s = 0; s < 8u; ++s) {
            const uint32_t rh = 8u + 16u * s;
            const uint32_t w0 = readCmdDb(rh);
            const uint32_t w1 = readCmdDb(rh + 4u);
            const uint16_t slvId = uint16_t(w0 & 0xffffu);
            const uint16_t hdrOff = uint16_t(w0 >> 16);
            const uint16_t datOff = uint16_t(w1 & 0xffffu);
            const uint16_t cnt = uint16_t(w1 >> 16);
            if (!slvId) break;
            for (unsigned i = 0; i < cnt; ++i) {
                const uint32_t ent = dataBase + hdrOff + 24u * i;
                if (ent + 24u > 0x20000u) break;
                const uint32_t id0 = readCmdDb(ent);
                const uint32_t id1 = readCmdDb(ent + 4u);
                char name[9];
                name[0] = char(id0 & 0xffu);
                name[1] = char((id0 >> 8) & 0xffu);
                name[2] = char((id0 >> 16) & 0xffu);
                name[3] = char((id0 >> 24) & 0xffu);
                name[4] = char(id1 & 0xffu);
                name[5] = char((id1 >> 8) & 0xffu);
                name[6] = char((id1 >> 16) & 0xffu);
                name[7] = char((id1 >> 24) & 0xffu);
                name[8] = '\0';
                bool match = true;
                for (unsigned k = 0; k < 8u; ++k) {
                    if (name[k] != key[k]) {
                        match = false;
                        break;
                    }
                    if (key[k] == '\0') break;
                }
                if (!match) continue;
                const uint32_t addr = readCmdDb(ent + 16u);
                const uint32_t loff = readCmdDb(ent + 20u);
                const uint16_t len = uint16_t(loff & 0xffffu);
                const uint16_t off = uint16_t(loff >> 16);
                out.addr = addr;
                out.len = len > sizeof(out.aux) ? uint16_t(sizeof(out.aux)) : len;
                for (unsigned b = 0; b < out.len; b += 4u) {
                    const uint32_t at = dataBase + datOff + off + b;
                    if (at + 4u > 0x20000u) break;
                    const uint32_t v = readCmdDb(at);
                    for (unsigned j = 0; j < 4u && b + j < out.len; ++j)
                        out.aux[b + j] = uint8_t((v >> (8u * j)) & 0xffu);
                }
                out.found = true;
                return true;
            }
        }
        return false;
    }

    static uint32_t arcIndex(const CmdDbEntry &e, uint16_t level, bool clamp) {
        const uint32_t cnt = e.len / 2u;
        uint32_t lastNz = 0;
        for (uint32_t i = 0; i < cnt; ++i) {
            const uint16_t v = uint16_t(uint32_t(e.aux[2u * i]) | (uint32_t(e.aux[2u * i + 1u]) << 8));
            if (v) lastNz = i;
            if (v >= level) return i;
        }
        return clamp ? lastNz : 0u;
    }

    static uint32_t arcVote(const CmdDbEntry &pri, const CmdDbEntry &sec, uint16_t level) {
        const uint32_t pidx = arcIndex(pri, level, false);
        const uint16_t plvl = uint16_t(uint32_t(pri.aux[2u * pidx]) | (uint32_t(pri.aux[2u * pidx + 1u]) << 8));
        const uint32_t sidx = arcIndex(sec, plvl, true);
        return (uint32_t(plvl) << 16) | (sidx << 8) | pidx;
    }

    static uint32_t bcmCmd(bool commit, bool valid, uint32_t voteX, uint32_t voteY) {
        uint32_t v = 0;
        if (commit) v |= (1u << 30);
        if (valid) v |= (1u << 29);
        v |= (voteX & 0x3fffu) << 14;
        v |= (voteY & 0x3fffu);
        return v;
    }

    static uint32_t bcmWidth(const CmdDbEntry &bcm) {
        return uint32_t(bcm.aux[4]) | (uint32_t(bcm.aux[5]) << 8);
    }

    // Linux v6.18 a6xx_gmu_rpmh_bw_votes_init and a6xx_catalog (0x43050c01).
    // A7xx uses both vote fields. Preserve the old table as a unit if this
    // firmware does not supply the width, unit and clock-domain metadata.
    static uint32_t bcmVote(const CmdDbEntry &bcm, uint32_t busWidth, bool commit, bool a7xx, uint32_t rate) {
        const uint32_t unit = le32(bcm.aux);
        uint64_t vote;
        if (a7xx) {
            vote = (uint64_t(rate) * bcmWidth(bcm) / busWidth) * 1000u / unit;
            if (!vote) vote = 1u;
        } else {
            const uint64_t den = uint64_t(unit ? unit : 1000u) * busWidth;
            vote = (uint64_t(rate) * 1000u + den - 1u) / den;
        }
        const uint32_t peak = vote > 0x3fffu ? 0x3fffu : uint32_t(vote);
        return bcmCmd(commit, true, a7xx ? peak : 0u, peak);
    }

    // Startup hands its sequence to the live worker and never touches
    // the queues again. Runtime commands are exactly one aligned 4-dword
    // vote, with a short bounded ACK poll.
    template<class Read, class Write, class Clean, class Delay>
    static int32_t send(uint8_t *hfiVa, uint32_t &hfiSeq, uint32_t msgId,
                        const uint32_t *payload, uint32_t payloadDw, bool live,
                        Read readGpu, Write writeGpu, Clean cleanVa, Delay delayUs) {
        auto loadHfi32 = [&](uint32_t off) -> uint32_t {
            cleanVa(hfiVa + off, 4u);
            return *reinterpret_cast<const volatile uint32_t *>(hfiVa + off);
        };
        auto storeHfi32 = [&](uint32_t off, uint32_t val) {
            cleanVa(hfiVa + off, 4u);
            *reinterpret_cast<volatile uint32_t *>(hfiVa + off) = val;
            cleanVa(hfiVa + off, 4u);
        };

        constexpr uint32_t q0Hdr = 24u;
        constexpr uint32_t q1Hdr = 24u + 48u;
        constexpr uint32_t q0Dat = 4096u;
        constexpr uint32_t q1Dat = 8192u;
        constexpr uint32_t qSize = 1024u;

        uint32_t ridx = 0, widx = 0;
        for (unsigned t = 0; t < (live ? 2u : 200u); ++t) {
            ridx = loadHfi32(q0Hdr + 40u);
            widx = loadHfi32(q0Hdr + 44u);
            if (ridx == widx) break;
            delayUs(500u);
        }
        if ((live && payloadDw != 3u) || widx >= qSize || (widx & 3u) || payloadDw > 254u) return -6;
        if (ridx != widx) return -1;

        hfiSeq = (hfiSeq + 1u) & 0xfffu;
        const uint32_t totalDw = 1u + payloadDw;
        const uint32_t hdrWord = (hfiSeq << 20) | (totalDw << 8) | (msgId & 0xffu);
        auto *q0 = reinterpret_cast<volatile uint32_t *>(hfiVa + q0Dat);
        uint32_t idx = widx;
        q0[idx] = hdrWord;
        idx = (idx + 1u) % qSize;
        for (uint32_t i = 0; i < payloadDw; ++i) {
            q0[idx] = payload[i];
            idx = (idx + 1u) % qSize;
        }
        while (idx & 3u) {
            q0[idx] = 0xfafafafau;
            idx = (idx + 1u) % qSize;
        }
        cleanVa(hfiVa + q0Dat + (live ? widx*4u : 0u), live ? 16u : 4096u);
        storeHfi32(q0Hdr + 44u, idx);
        writeGpu(kGmuH2gIntrSet, 1u);

        for (unsigned round = 0; round < (live ? 2u : 4u); ++round) {
            uint32_t info = 0, rr = 0, rw = 0;
            for (unsigned t = 0; t < (live ? 8u : 400u); ++t) {
                info = readGpu(kGmuG2hIrqInfo);
                rr = loadHfi32(q1Hdr + 40u);
                rw = loadHfi32(q1Hdr + 44u);
                if (info == UINT32_MAX) return -7;
                if ((info & 1u) || rr != rw) break;
                delayUs(1000u);
            }
            if (!(info & 1u) && rr == rw) return -2;
            if (info & 1u) writeGpu(kGmuG2hIrqClr, 1u);

            for (unsigned m = 0; m < 16u; ++m) {
                rr = loadHfi32(q1Hdr + 40u);
                rw = loadHfi32(q1Hdr + 44u);
                if (rr == rw) break;
                if (rr >= qSize || rw >= qSize || (rr & 3u)) return -6;
                cleanVa(hfiVa + q1Dat, 4096u);
                auto *q1 = reinterpret_cast<const volatile uint32_t *>(hfiVa + q1Dat);
                const uint32_t w0 = q1[rr];
                const uint32_t rdw = (w0 >> 8) & 0xffu;
                const uint32_t rid = w0 & 0xffu;
                const uint32_t w1 = q1[(rr + 1u) % qSize];
                const uint32_t w2 = q1[(rr + 2u) % qSize];
                const uint32_t adv = rdw ? ((rdw + 3u) & ~3u) : 4u;
                if (!rdw || adv > ((rw - rr) & (qSize - 1))) return -6;
                storeHfi32(q1Hdr + 40u, (rr + adv) % qSize);
                if (rid == 100u) return -3;
                if (rdw >= 3u && w1 == hdrWord)
                    return w2 == 0u ? 0 : -4;
            }
        }
        return -5;
    }

    static bool validRail(const CmdDbEntry &rail) {
        if (rail.len < 4 || rail.len % 2 || rail.aux[0] || rail.aux[1]) return false;
        uint32_t last = 0;
        for (unsigned i = 2; i < rail.len; i += 2) {
            const uint32_t level = rail.aux[i] | (uint32_t(rail.aux[i+1]) << 8);
            if (level && level <= last) return false;
            if (!level) {
                for (; i < rail.len; ++i) if (rail.aux[i]) return false;
                break;
            }
            last = level;
        }
        return last > 0;
    }

    template <typename ReadCc, typename WriteCc, typename ReadGpu, typename WriteGpu,
              typename ReadSmmu, typename WriteSmmu, typename ReadCmdDb,
              typename IcachePagePa, typename CleanVa, typename DelayUs>
    static void run(const YogaGpuDmaArena &arena,
                    const uint8_t *gmuFw, uint32_t gmuFwLen,
                    const uint8_t *sqeFw, uint32_t sqeFwLen,
                    ReadCc safeReadCc, WriteCc safeWriteCc,
                    ReadGpu safeReadGpu, WriteGpu safeWriteGpu,
                    ReadSmmu safeReadSmmu, WriteSmmu safeWriteSmmu,
                    ReadCmdDb safeReadCmdDb,
                    IcachePagePa icachePagePa,
                    CleanVa cleanVa, DelayUs delayUs,
                    YogaGpuBringupReport &rep,
                    bool keepGmuLive = false, yoga::dcvs::Limits limits = {}) {
        rep = {};
        if (!arena.cb1TablesVa || !arena.gmuMiscVa || !arena.icacheVa ||
            arena.icacheBytes < kGmuIcacheSize || !gmuFw || gmuFwLen < 16u ||
            (!keepGmuLive &&
             (!arena.cb0TablesVa || !arena.sqeVa || !arena.rb0Va ||
              !arena.memptrsVa || !arena.trapVa || !arena.rtVa ||
              !sqeFw || sqeFwLen <= 4u || sqeFwLen - 4u > 0x20000u))) {
            rep.phase = "bad-arena";
            return;
        }

        uint8_t curStep = 1u;
        auto setStep = [&](uint8_t s) {
            curStep = s;
            rep.lastStep = s;
        };
        auto readCc = [&](uint32_t off) -> uint32_t {
            uint32_t v = ~0u;
            uint64_t esr = 0;
            if (!safeReadCc(off, v, esr)) rep.recordFault(curStep, 1u, 0u, off, esr);
            return v;
        };
        auto writeCc = [&](uint32_t off, uint32_t v) {
            uint64_t esr = 0;
            if (!safeWriteCc(off, v, esr)) rep.recordFault(curStep, 1u, 1u, off, esr);
        };
        auto readSmmu = [&](uint32_t off) -> uint32_t {
            uint32_t v = ~0u;
            uint64_t esr = 0;
            if (!safeReadSmmu(off, v, esr)) rep.recordFault(curStep, 2u, 0u, off, esr);
            return v;
        };
        auto writeSmmu = [&](uint32_t off, uint32_t v) {
            uint64_t esr = 0;
            if (!safeWriteSmmu(off, v, esr)) rep.recordFault(curStep, 2u, 1u, off, esr);
        };
        auto readGpu = [&](uint32_t dw) -> uint32_t {
            uint32_t v = ~0u;
            uint64_t esr = 0;
            if (!safeReadGpu(dw, v, esr)) rep.recordFault(curStep, 3u, 0u, dw * 4u, esr);
            return v;
        };
        auto writeGpu = [&](uint32_t dw, uint32_t v) {
            uint64_t esr = 0;
            if (!safeWriteGpu(dw, v, esr)) rep.recordFault(curStep, 3u, 1u, dw * 4u, esr);
        };
        auto readCmdDb = [&](uint32_t off) -> uint32_t {
            uint32_t v = ~0u;
            uint64_t esr = 0;
            if (!safeReadCmdDb(off, v, esr)) rep.recordFault(curStep, 4u, 0u, off, esr);
            return v;
        };

        // Step 1: Enable all 8 verified X1E80100 GPUCC CX/GMU/SMMU clocks (save original bit 0).
        setStep(1u);
        bool clkHadEnable[8] = {};
        for (unsigned i = 0; i < 8u; ++i) {
            const uint32_t faultsBefore = rep.faultCount;
            const uint32_t before = readCc(kClkOffsets[i]);
            rep.clkBefore[i] = before;
            if (rep.faultCount != faultsBefore) {
                rep.clkAfter[i] = ~0u;
                continue;
            }
            clkHadEnable[i] = (before & 1u) != 0;
            writeCc(kClkOffsets[i], before | 1u);
            if (rep.faultCount != faultsBefore) {
                rep.clkAfter[i] = ~0u;
                continue;
            }
            uint32_t v = before | 1u;
            for (unsigned t = 0; t < 200u; ++t) {
                v = readCc(kClkOffsets[i]);
                if (rep.faultCount != faultsBefore || !(v & (1u << 31))) break;
                delayUs(50u);
            }
            rep.clkAfter[i] = v;
            if (rep.faultCount == faultsBefore && !(v & (1u << 31))) rep.clkReadyMask |= (1u << i);
        }

        auto restoreClocks = [&]() {
            setStep(6u);
            for (int i = 7; i >= 0; --i) {
                if (!clkHadEnable[i]) {
                    const uint32_t cur = readCc(kClkOffsets[i]);
                    if (cur != ~0u) writeCc(kClkOffsets[i], cur & ~1u);
                }
            }
        };

        // Step 2: Audit SMMU GR0 and program CB1 (SID 5) for GMU.
        setStep(2u);
        const uint32_t faultsBeforeAudit = rep.faultCount;
        rep.smmuScr0 = readSmmu(0x0000u);
        rep.smmuIdr0 = readSmmu(0x0020u);
        rep.smmuIdr1 = readSmmu(0x0024u);
        rep.smmuIdr2 = readSmmu(0x0028u);
        rep.smmuGfsr = readSmmu(0x0048u);
        const uint32_t numSmr = rep.smmuIdr0 & 0xffu;
        const uint32_t numCb = rep.smmuIdr1 & 0xffu;
        const uint32_t pageSz = (rep.smmuIdr1 & (1u << 31)) ? 0x10000u : 0x1000u;
        const uint32_t cbBase = (1u << (((rep.smmuIdr1 >> 28) & 7u) + 1u)) * pageSz;
        const uint32_t scanSmr = numSmr > 128u ? 128u : numSmr;
        if (rep.faultCount == faultsBeforeAudit) {
            for (uint32_t i = 0; i < scanSmr; ++i) {
                const uint32_t f0 = rep.faultCount;
                const uint32_t v = readSmmu(0x0800u + 4u * i);
                if (rep.faultCount != f0) break;
                if (v & (1u << 31)) ++rep.smmuValidSmr;
            }
        }
        if (rep.faultCount != faultsBeforeAudit) {
            rep.cmdDbMagic = readCmdDb(4u);
            rep.phase = "smmu-audit-fault";
            restoreClocks();
            return;
        }
        if ((rep.clkReadyMask & (1u << 7)) == 0 || numCb < 2u || numSmr < 6u ||
            pageSz != 0x1000u || cbBase != 0x20000u || rep.smmuValidSmr != 0u) {
            rep.phase = "smmu-guard";
            restoreClocks();
            return;
        }

        auto smmuTlbi = [&](uint32_t cb) {
            const uint32_t cbb = cbBase + cb * 0x1000u;
            const uint32_t f0 = rep.faultCount;
            writeSmmu(cbb + 0x610u, cb);
            writeSmmu(cbb + 0x7f0u, 0u);
            if (rep.faultCount != f0) return;
            for (unsigned t = 0; t < 200u; ++t) {
                if (!(readSmmu(cbb + 0x7f4u) & 1u) || rep.faultCount != f0) break;
                delayUs(50u);
            }
        };

        LpaeTable pt1;
        bool pt1Ok = pt1.init(arena.cb1TablesVa, arena.cb1TablesPa, arena.cb1TablesBytes);
        for (uint32_t off = 0; pt1Ok && off < kGmuIcacheSize; off += 4096u) {
            pt1Ok = pt1.mapPage(kGmuIcacheVa + off, icachePagePa(off), kPrivRw);
        }
        pt1Ok = pt1Ok && pt1.mapContiguous(kGmuDummyVa, arena.gmuMiscPa + 0x0000u, 0x4000u, kPrivRw);
        pt1Ok = pt1Ok && pt1.mapContiguous(kGmuDebugVa, arena.gmuMiscPa + 0x4000u, 0x4000u, kPrivRw);
        pt1Ok = pt1Ok && pt1.mapContiguous(kGmuHfiVa, arena.gmuMiscPa + 0x8000u, 0x4000u, kUnprivRw);
        pt1Ok = pt1Ok && pt1.mapContiguous(kGmuLogVa, arena.gmuMiscPa + 0xc000u, 0x4000u, kUnprivRw);
        rep.cb1TablesUsed = pt1.used;
        if (!pt1Ok) {
            rep.phase = "cb1-pt-fail";
            restoreClocks();
            return;
        }
        cleanVa(arena.cb1TablesVa, pt1.used);

        const uint32_t cb1 = cbBase + 0x1000u;
        const uint32_t origScr0 = rep.smmuScr0;
        const uint32_t faultsBeforeCb1 = rep.faultCount;
        writeSmmu(0x0000u, (origScr0 | (1u << 10)) & ~1u);
        writeSmmu(0x0c00u + 4u * 5u, 2u << 16);
        writeSmmu(0x0800u + 4u * 5u, 0u);
        writeSmmu(cb1 + 0x000u, 0u);
        writeSmmu(cb1 + 0x004u, (3u << 8) | 3u);
        writeSmmu(0x1800u + 4u * 1u, 1u);
        writeSmmu(0x1000u + 4u * 1u, (1u << 16) | (0xfu << 12) | (3u << 8));
        writeSmmu(cb1 + 0x010u, 2u | (7u << 15) | (1u << 4));
        writeSmmu(cb1 + 0x030u, (2u << 12) | 32u | (1u << 23));
        writeSmmu(cb1 + 0x020u, uint32_t(pt1.rootPa() & 0xffffffffu));
        writeSmmu(cb1 + 0x024u, uint32_t((pt1.rootPa() >> 32) | (1u << 16)));
        writeSmmu(cb1 + 0x028u, 0u);
        writeSmmu(cb1 + 0x02cu, 1u << 16);
        writeSmmu(cb1 + 0x038u, 0xf404ff44u);
        writeSmmu(cb1 + 0x03cu, 0u);
        writeSmmu(cb1 + 0x058u, 0xffffffffu);
        writeSmmu(cb1 + 0x000u, (1u << 0) | (1u << 1) | (1u << 2) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 12));
        if (rep.faultCount == faultsBeforeCb1) {
            smmuTlbi(1u);
            writeSmmu(0x0c00u + 4u * 5u, 1u);
            writeSmmu(0x0800u + 4u * 5u, (1u << 31) | 5u);
        }
        rep.smmuScr0After = readSmmu(0x0000u);
        rep.smr5Rb = readSmmu(0x0800u + 4u * 5u);
        rep.s2cr5Rb = readSmmu(0x0c00u + 4u * 5u);
        rep.cb1SctlrRb = readSmmu(cb1 + 0x000u);
        if (rep.faultCount != faultsBeforeCb1) {
            rep.cmdDbMagic = readCmdDb(4u);
            rep.phase = "smmu-cb1-fault";
            setStep(6u);
            writeSmmu(0x0c00u + 4u * 5u, 2u << 16);
            writeSmmu(0x0800u + 4u * 5u, 0u);
            writeSmmu(cb1 + 0x000u, 0u);
            writeSmmu(0x0000u, origScr0);
            restoreClocks();
            return;
        }

        auto quiesceCb1AndGmu = [&]() {
            setStep(6u);
            rep.g2hInfo = readGpu(kGmuG2hIrqInfo);
            rep.cb1Fsr = readSmmu(cb1 + 0x058u);
            rep.cb1FarLo = readSmmu(cb1 + 0x060u);
            rep.cb1FarHi = readSmmu(cb1 + 0x064u);
            rep.cb1Fsynr0 = readSmmu(cb1 + 0x068u);
            cleanVa(arena.gmuMiscVa + 0xc000u, 64u);
            auto *lg = reinterpret_cast<const volatile uint32_t *>(arena.gmuMiscVa + 0xc000u);
            for (unsigned i = 0; i < 4u; ++i) rep.gmuLog[i] = lg[i];
            writeGpu(kGmuCm3SysReset, 1u);
            writeSmmu(0x0c00u + 4u * 5u, 2u << 16);
            writeSmmu(0x0800u + 4u * 5u, 0u);
            writeSmmu(cb1 + 0x000u, 0u);
            smmuTlbi(1u);
            writeSmmu(0x0000u, origScr0);
            restoreClocks();
        };

        // Step 3: Load gen70500_gmu.bin into ITCM / DTCM / icache + init HFI table + boot CM3.
        setStep(3u);
        const uint32_t faultsBeforeGmu = rep.faultCount;
        writeGpu(kGmuCm3SysReset, 1u);
        memset(arena.gmuMiscVa, 0, 0x10000u);
        cleanVa(arena.gmuMiscVa, 0x10000u);
        const uint32_t icacheZero = arena.icacheBytes < 0x400000u ? arena.icacheBytes : 0x400000u;
        memset(arena.icacheVa, 0, icacheZero);
        cleanVa(arena.icacheVa, icacheZero);

        for (uint32_t off = 0; off + 16u <= gmuFwLen;) {
            const uint32_t baddr = le32(gmuFw + off);
            const uint32_t bsize = le32(gmuFw + off + 4u);
            const uint8_t *dat = gmuFw + off + 16u;
            if (bsize > gmuFwLen - (off + 16u)) break;
            off += 16u + bsize;
            if (!bsize) continue;
            if (baddr < 0x4000u) {
                for (uint32_t k = 0; k + 4u <= bsize; k += 4u) {
                    writeGpu(kGmuItcmStart + (baddr + k) / 4u, le32(dat + k));
                    ++rep.itcmWords;
                }
            } else if (baddr >= 0x10004000u && baddr < 0x10008000u) {
                const uint32_t doff = baddr - 0x10004000u;
                for (uint32_t k = 0; k + 4u <= bsize; k += 4u) {
                    writeGpu(kGmuDtcmStart + (doff + k) / 4u, le32(dat + k));
                    ++rep.dtcmWords;
                }
            } else if (baddr >= kGmuIcacheVa && baddr - kGmuIcacheVa + bsize <= arena.icacheBytes) {
                uint8_t *dst = arena.icacheVa + (baddr - kGmuIcacheVa);
                memcpy(dst, dat, bsize);
                cleanVa(dst, bsize);
                rep.icacheBytesLoaded += bsize;
            }
        }
        rep.coreFwVer = readGpu(kGmuDtcmStart + 0xff8u);

        uint8_t *hfiVa = arena.gmuMiscVa + 0x8000u;
        auto *ht = reinterpret_cast<uint32_t *>(hfiVa);
        ht[0] = 0u;
        ht[1] = 24u + 3u * 48u;
        ht[2] = 6u;
        ht[3] = 12u;
        ht[4] = 3u;
        ht[5] = 3u;
        for (uint32_t q = 0; q < 3u; ++q) {
            uint32_t *qh = ht + 6u + q * 12u;
            qh[0] = 1u;
            qh[1] = kGmuHfiVa + 4096u * (q + 1u);
            qh[2] = (10u << 8) | q;
            qh[3] = 1024u;
            qh[6] = 1u;
            qh[7] = 1u;
            qh[8] = 1u;
        }
        cleanVa(hfiVa, 0x4000u);

        writeCc(kCxMiscTcmRetOff, 1u);
        writeGpu(kGmuFwInitRes, 0u);
        writeGpu(kGmuCm3BootCfg, 0x02u);
        writeGpu(kGmuHfiQtblAddr, kGmuHfiVa);
        writeGpu(kGmuHfiQtblInfo, 1u);
        writeGpu(kGmuCm3Cfg, 0x4052u);
        writeGpu(kGmuGeneral10, kGen70500GmuChipId);
        writeGpu(kGmuGeneral8, (kGmuLogVa & 0xfffff000u) | 3u);
        writeGpu(kGmuSysBusCfg, 1u);
        writeGpu(kGmuIcacheCfg, 1u);
        writeGpu(kGmuDcacheCfg, 1u);
        if (rep.faultCount != faultsBeforeGmu) {
            rep.phase = "gmu-mmio-fault";
            quiesceCb1AndGmu();
            return;
        }

        writeGpu(kGmuCm3SysReset, 1u);
        writeGpu(kGmuGeneral9, 0u);
        writeGpu(kGmuCm3SysReset, 0u);

        for (unsigned t = 0; t < 300u; ++t) {
            rep.fwInitResult = readGpu(kGmuFwInitRes);
            if ((rep.fwInitResult & 0x1ffu) == 0x100u) {
                rep.gmuReady = true;
                break;
            }
            delayUs(1000u);
        }
        if (!rep.gmuReady) {
            rep.phase = "gmu-fw-timeout";
            quiesceCb1AndGmu();
            return;
        }

        writeGpu(kGmuHfiCtrlInit, 1u);
        for (unsigned t = 0; t < 100u; ++t) {
            rep.hfiStatus = readGpu(kGmuHfiStatus);
            if (rep.hfiStatus & 1u) {
                rep.hfiReady = true;
                break;
            }
            delayUs(1000u);
        }
        if (!rep.hfiReady) {
            rep.phase = "hfi-init-timeout";
            quiesceCb1AndGmu();
            return;
        }

        // Step 4: Parse AOP cmd-db, perform HFI startup handshake, and OOB GPU_SET -> GX ON.
        setStep(4u);
        const uint32_t faultsBeforeCmdDb = rep.faultCount;
        CmdDbEntry gfx, gmxc, mx, cx, sh0, mc0, acv, cn0;
        if (lookupCmdDb(readCmdDb, "gfx.lvl", gfx, rep.cmdDbMagic)) rep.cmdDbFoundMask |= 1u << 0;
        if (lookupCmdDb(readCmdDb, "gmxc.lvl", gmxc, rep.cmdDbMagic)) rep.cmdDbFoundMask |= 1u << 1;
        if (lookupCmdDb(readCmdDb, "mx.lvl", mx, rep.cmdDbMagic)) rep.cmdDbFoundMask |= 1u << 2;
        if (lookupCmdDb(readCmdDb, "cx.lvl", cx, rep.cmdDbMagic)) rep.cmdDbFoundMask |= 1u << 3;
        if (lookupCmdDb(readCmdDb, "SH0", sh0, rep.cmdDbMagic)) rep.cmdDbFoundMask |= 1u << 4;
        if (lookupCmdDb(readCmdDb, "MC0", mc0, rep.cmdDbMagic)) rep.cmdDbFoundMask |= 1u << 5;
        if (lookupCmdDb(readCmdDb, "ACV", acv, rep.cmdDbMagic)) rep.cmdDbFoundMask |= 1u << 6;
        if (lookupCmdDb(readCmdDb, "CN0", cn0, rep.cmdDbMagic)) rep.cmdDbFoundMask |= 1u << 7;
        if (rep.faultCount != faultsBeforeCmdDb) {
            rep.phase = "cmddb-fault";
            quiesceCb1AndGmu();
            return;
        }
        if (!gfx.found || !mx.found || !cx.found || !sh0.found || !mc0.found || !acv.found || !cn0.found) {
            rep.phase = "cmddb-incomplete";
            quiesceCb1AndGmu();
            return;
        }

        const CmdDbEntry &gxSec = gmxc.found ? gmxc : mx;
        rep.gxVote0 = arcVote(gfx, gxSec, 0u);
        rep.gxVote1 = arcVote(gfx, gxSec, 56u);  // LOW_SVS_D1
        rep.cxVote0 = arcVote(cx, mx, 0u);
        rep.cxVote1 = arcVote(cx, mx, 64u);      // LOW_SVS

        writeGpu(kGmuG2hIrqClr, 0xffffffffu);
        writeGpu(kGmuG2hIrqMask, ~(1u << 23));

        auto hfiSend = [&](uint32_t id, const uint32_t *payload, uint32_t count) {
            return send(hfiVa, rep.lastSequence, id, payload, count, false,
                        readGpu, writeGpu, cleanVa, delayUs);
        };

        rep.a7xxBw = sh0.len >= 8u && mc0.len >= 8u && acv.len >= 8u &&
                     bcmWidth(sh0) && bcmWidth(mc0) && le32(sh0.aux) && le32(mc0.aux);
        uint32_t perf[58] = {};
        perf[0] = 2u;
        perf[1] = 2u;
        perf[2] = rep.gxVote0;
        perf[3] = 0xffffffffu;
        perf[4] = 0u;
        perf[5] = rep.gxVote1;
        perf[6] = 0xffffffffu;
        perf[7] = kGxKHz;
        perf[50] = rep.cxVote0;
        perf[51] = 0u;
        perf[52] = rep.cxVote1;
        perf[53] = 220000u;
        // Preserve the tested two-row tables on missing/invalid metadata.
        // Populate a contiguous prefix only. Never clamp a missing primary
        // corner to a lower voltage.
        if (limits.maxOpp > 1 && limits.maxOpp <= 11 && rep.a7xxBw &&
            validRail(gfx) && validRail(gxSec) && validRail(cx) && validRail(mx) &&
            arcIndex(cx, 128, false) && sh0.addr && mc0.addr && acv.addr && cn0.addr) {
            for (uint32_t i = 2; i <= limits.maxOpp; ++i) {
                const auto &row = yoga::dcvs::opp[i];
                const uint32_t vote = arcVote(gfx, gxSec, row.level);
                if (!(vote & 255u) || !(vote & 0xff00u) || (vote >> 16) < row.level) break;
                perf[2+3*i] = vote;
                perf[3+3*i] = UINT32_MAX;
                perf[4+3*i] = row.khz;
                rep.maxOpp = i;
            }
            if (rep.maxOpp > 1) {
                perf[0] = rep.maxOpp + 1;
                perf[1] = 3;
                perf[54] = arcVote(cx, mx, 128);
                perf[55] = 550000;
            }
        }
        if ((rep.hfiLastErr = hfiSend(4u, perf, 58u)) != 0) {
            rep.phase = "hfi-perf-fail";
            quiesceCb1AndGmu();
            return;
        }
        rep.hfiStepMask |= 1u << 0;

        uint32_t bw[159] = {};
        bw[0] = limits.bwIndex(rep.maxOpp) + 1u;
        bw[1] = 1u;
        bw[2] = 3u;
        bw[3] = 1u;
        // Commit at the end of each VCD group. HFI waits only for commits.
        const bool commitSh = !rep.a7xxBw || sh0.aux[6] != mc0.aux[6];
        const bool commitMc = !rep.a7xxBw || mc0.aux[6] != acv.aux[6];
        bw[4] = (commitSh ? 1u : 0u) | (commitMc ? 2u : 0u) | 4u;
        bw[5] = cn0.addr;
        bw[11] = bcmCmd(true, false, 0, 0);
        bw[17] = bcmCmd(true, true, 0, 1);
        bw[23] = sh0.addr;
        bw[24] = mc0.addr;
        bw[25] = acv.addr;
        bw[31] = bcmCmd(commitSh, false, 0, 0);
        bw[32] = bcmCmd(commitMc, false, 0, 0);
        bw[33] = bcmCmd(true, false, 0, 0);
        for (uint32_t i = 1; i < bw[0]; ++i) {
            const uint32_t rate = yoga::dcvs::bandwidth[i];
            bw[31+8*i] = bcmVote(sh0, 16u, commitSh, rep.a7xxBw, rate);
            bw[32+8*i] = bcmVote(mc0, 4u, commitMc, rep.a7xxBw, rate);
            bw[33+8*i] = bcmCmd(true, true, 0, !rep.a7xxBw || rate >= 16500000u ? 1u << 3 : 0u);
        }
        if ((rep.hfiLastErr = hfiSend(3u, bw, 159u)) != 0) {
            rep.phase = "hfi-bw-fail";
            quiesceCb1AndGmu();
            return;
        }
        rep.hfiStepMask |= 1u << 1;

        const uint32_t cfw[1] = {0u};
        if ((rep.hfiLastErr = hfiSend(14u, cfw, 1u)) != 0) {
            rep.phase = "hfi-cfw-fail";
            quiesceCb1AndGmu();
            return;
        }
        rep.hfiStepMask |= 1u << 2;

        if ((rep.hfiLastErr = hfiSend(10u, nullptr, 0u)) != 0) {
            rep.phase = "hfi-start-fail";
            quiesceCb1AndGmu();
            return;
        }
        rep.hfiStepMask |= 1u << 3;

        const uint32_t vote[3] = {1u, 1u, 1u};
        if ((rep.hfiLastErr = hfiSend(30u, vote, 3u)) != 0) {
            rep.phase = "hfi-vote-fail";
            quiesceCb1AndGmu();
            return;
        }
        rep.hfiStepMask |= 1u << 4;
        rep.ackGxKHz = perf[7];
        rep.ackBwKBps = kBwKBps;

        // OOB GPU_SET -> GX ON
        writeGpu(kGmuH2gIntrSet, 1u << 30);
        for (unsigned t = 0; t < 200u; ++t) {
            rep.oobG2h = readGpu(kGmuG2hIrqInfo);
            if (rep.oobG2h & (1u << 31)) break;
            delayUs(1000u);
        }
        if (!(rep.oobG2h & (1u << 31))) {
            writeGpu(kGmuH2gIntrSet, 1u << 31);
            rep.phase = "oob-timeout";
            quiesceCb1AndGmu();
            return;
        }
        writeGpu(kGmuG2hIrqClr, 1u << 31);
        rep.gxPwrStatus = readGpu(kGmuSptpracPwr);
        if ((rep.gxPwrStatus & 3u) != 0u) {
            writeGpu(kGmuH2gIntrSet, 1u << 31);
            delayUs(5000u);
            rep.phase = "gx-still-off";
            quiesceCb1AndGmu();
            return;
        }
        rep.gxOn = true;
        rep.rbbmStatus = readGpu(kRbbmStatus);

        if (keepGmuLive) {
            rep.phase = "gx-live";
            return;
        }

        auto releaseOobAndQuiesce = [&]() {
            writeGpu(kGmuH2gIntrSet, 1u << 31);
            delayUs(5000u);
            quiesceCb1AndGmu();
        };

        // Step 5: SMMU CB0 (SID 0,1) + A7xx hw_init + SQE + CP_MEM_WRITE fence + 2D clear.
        setStep(5u);
        memset(arena.sqeVa, 0, 0x20000u);
        memcpy(arena.sqeVa, sqeFw + 4u, sqeFwLen - 4u);
        cleanVa(arena.sqeVa, 0x20000u);
        memset(arena.rb0Va, 0, kRb0Dwords * 4u);
        cleanVa(arena.rb0Va, kRb0Dwords * 4u);
        memset(arena.memptrsVa, 0, 0x1000u);
        cleanVa(arena.memptrsVa, 0x1000u);
        memset(arena.trapVa, 0, 0x1000u);
        cleanVa(arena.trapVa, 0x1000u);
        memset(arena.rtVa, 0, 0x10000u);
        cleanVa(arena.rtVa, 0x10000u);

        LpaeTable pt0;
        bool pt0Ok = pt0.init(arena.cb0TablesVa, arena.cb0TablesPa, arena.cb0TablesBytes);
        pt0Ok = pt0Ok && pt0.mapContiguous(kCb0SqeVa, arena.sqePa, 0x20000u, kUnprivRo);
        pt0Ok = pt0Ok && pt0.mapContiguous(kCb0Rb0Va, arena.rb0Pa, 0x08000u, kPrivRw);
        pt0Ok = pt0Ok && pt0.mapContiguous(kCb0MemptrsVa, arena.memptrsPa, 0x01000u, kPrivRw);
        pt0Ok = pt0Ok && pt0.mapContiguous(kCb0TrapVa, arena.trapPa, 0x01000u, kUnprivRw);
        pt0Ok = pt0Ok && pt0.mapContiguous(kCb0RtVa, arena.rtPa, 0x10000u, kUnprivRw);
        rep.cb0TablesUsed = pt0.used;
        if (!pt0Ok) {
            rep.phase = "cb0-pt-fail";
            releaseOobAndQuiesce();
            return;
        }
        cleanVa(arena.cb0TablesVa, pt0.used);

        const uint32_t cb0 = cbBase;
        const uint32_t faultsBeforeCb0 = rep.faultCount;
        writeSmmu(0x0c00u + 0u, 2u << 16);
        writeSmmu(0x0800u + 0u, 0u);
        writeSmmu(0x0c00u + 4u, 2u << 16);
        writeSmmu(0x0800u + 4u, 0u);
        writeSmmu(cb0 + 0x000u, 0u);
        writeSmmu(cb0 + 0x004u, (3u << 8) | 3u);
        writeSmmu(0x1800u + 0u, 1u);
        writeSmmu(0x1000u + 0u, (1u << 16) | (0xfu << 12) | (3u << 8));
        writeSmmu(cb0 + 0x010u, 2u | (7u << 15) | (1u << 4));
        writeSmmu(cb0 + 0x030u, (2u << 12) | 32u | (1u << 23));
        writeSmmu(cb0 + 0x020u, uint32_t(pt0.rootPa() & 0xffffffffu));
        writeSmmu(cb0 + 0x024u, uint32_t(pt0.rootPa() >> 32));
        writeSmmu(cb0 + 0x028u, 0u);
        writeSmmu(cb0 + 0x02cu, 0u);
        writeSmmu(cb0 + 0x038u, 0xf404ff44u);
        writeSmmu(cb0 + 0x03cu, 0u);
        writeSmmu(cb0 + 0x058u, 0xffffffffu);
        writeSmmu(cb0 + 0x000u, (1u << 0) | (1u << 1) | (1u << 2) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 12));
        if (rep.faultCount == faultsBeforeCb0) {
            smmuTlbi(0u);
            writeSmmu(0x0c00u + 0u, 0u);
            writeSmmu(0x0800u + 0u, (1u << 31) | 0u);
            writeSmmu(0x0c00u + 4u, 0u);
            writeSmmu(0x0800u + 4u, (1u << 31) | 1u);
        }
        rep.smr0Rb = readSmmu(0x0800u + 0u);
        rep.s2cr0Rb = readSmmu(0x0c00u + 0u);
        rep.cb0SctlrRb = readSmmu(cb0 + 0x000u);
        if (rep.faultCount != faultsBeforeCb0) {
            rep.phase = "smmu-cb0-fault";
            setStep(6u);
            writeSmmu(0x0c00u + 0u, 2u << 16);
            writeSmmu(0x0800u + 0u, 0u);
            writeSmmu(0x0c00u + 4u, 2u << 16);
            writeSmmu(0x0800u + 4u, 0u);
            writeSmmu(cb0 + 0x000u, 0u);
            releaseOobAndQuiesce();
            return;
        }

        auto wrGpu64 = [&](uint32_t dw, uint64_t val) {
            writeGpu(dw, uint32_t(val & 0xffffffffu));
            writeGpu(dw + 1u, uint32_t(val >> 32));
        };

        writeGpu(kGbifHalt, 0u);
        (void)readGpu(kGbifHalt);
        writeGpu(kRbbmGbifHalt, 0u);
        (void)readGpu(kRbbmGbifHalt);
        writeGpu(kRbbmTsbCntl, 0u);
        wrGpu64(kRbbmTsbBase, 0ULL);
        writeGpu(kRbbmTsbSize, 0u);
        writeGpu(kRbbmGbifQos, 0x02120212u);
        writeGpu(kUcheGbifGxCfg, 0x010240e0u);
        writeGpu(kRbbmBusyMasked, 0xffffffffu);
        wrGpu64(kUcheTrapBase, kCb0TrapVa);
        wrGpu64(kUcheWriteThruBase, kCb0TrapVa);
        wrGpu64(kUcheGmemMin, 0x01000000ULL);
        wrGpu64(kUcheGmemMax, 0x012fffffULL);
        writeGpu(kUcheCacheWays, 1u << 23);
        writeGpu(kCpAhbCntl, 1u);
        writeGpu(kRbbmPerfctrCntl, 1u);
        writeGpu(kRbbmHangIntCntl, (1u << 30) | 0x00cfffffu);
        writeGpu(kUcheClientPf, (1u << 7) | 1u);
        writeGpu(kUcheCmdqCfg, (6u << 16) | (6u << 12) | (9u << 8) | (1u << 3) | (1u << 2) | 2u);
        writeGpu(kCpAprivCntl, 0x6fu);
        writeGpu(kCpBvAprivCntl, 0x0fu);
        writeGpu(kCpLpacAprivCntl, 0x0fu);
        writeGpu(kRbbmIntClearCmd, 0xffffffffu);

        wrGpu64(kCpSqeInstrBase, kCb0SqeVa);
        wrGpu64(kCpRbBase, kCb0Rb0Va);
        writeGpu(kCpRbCntl, 12u | (2u << 8));
        wrGpu64(kCpRbRptrAddr, kCb0MemptrsVa);
        wrGpu64(kCpBvRbRptrAddr, kCb0MemptrsVa + 8u);
        writeGpu(kCpSqeCntl, 1u);

        auto *rb = reinterpret_cast<volatile uint32_t *>(arena.rb0Va);
        uint32_t wptr = 0;
        auto rbPut = [&](uint32_t v) {
            rb[wptr] = v;
            wptr = (wptr + 1u) & (kRb0Dwords - 1u);
        };
        auto rbFlush = [&]() {
            cleanVa(arena.rb0Va, kRb0Dwords * 4u);
            writeGpu(kCpRbWptr, wptr);
        };
        auto waitFence = [&](uint32_t memOff, uint32_t want, uint32_t &gotOut) -> bool {
            for (unsigned t = 0; t < 400u; ++t) {
                cleanVa(arena.memptrsVa + memOff, 4u);
                gotOut = *reinterpret_cast<const volatile uint32_t *>(arena.memptrsVa + memOff);
                if (gotOut == want) return true;
                delayUs(1000u);
            }
            return false;
        };

        // CP_THREAD_CONTROL + CP_ME_INIT + CP_MEM_WRITE(0xDEADBEEF) + CP_WAIT_FOR_IDLE
        rbPut(pkt7(23u, 1u));
        rbPut(1u << 27);
        rbPut(pkt7(72u, 7u));
        rbPut((1u << 0) | (1u << 1) | (1u << 3) | (1u << 6));
        rbPut(0x00000003u);
        rbPut(0x20000000u);
        rbPut(0x00000002u);
        rbPut(0u);
        rbPut(0u);
        rbPut(1u << 31);
        rbPut(pkt7(61u, 3u));
        rbPut(kCb0MemptrsVa + 0x10u);
        rbPut(0u);
        rbPut(0xdeadbeefu);
        rbPut(pkt7(38u, 0u));
        rbFlush();

        rep.sqeFenceOk = waitFence(0x10u, 0xdeadbeefu, rep.sqeFenceGot);
        rep.sqeRptr = readGpu(kCpRbRptr);
        rep.sqeWptr = readGpu(kCpRbWptr);
        rep.sqeRbbm = readGpu(kRbbmStatus);
        rep.sqeInt = readGpu(kRbbmInt0Status);
        rep.sqeHwf = readGpu(kCpHwFault);

        if (rep.sqeFenceOk) {
            // Drop secure mode before non-protected 2D writes (guarded).
            writeGpu(kRbbmSecvidTrust, 0u);
            // 2D Engine offscreen 64x64 BGRA8 clear + readback verify
            constexpr uint32_t bltCntl = (1u << 7) | (48u << 8) | (0xfu << 20);
            constexpr uint32_t dstInfo = 48u | (0u << 8) | (1u << 10);
            rbPut(pkt7(101u, 1u));
            rbPut(12u);
            rbPut(pkt4(kRbA2dBltCntl, 2u));
            rbPut(bltCntl);
            rbPut(0u);
            rbPut(pkt4(kGrasA2dBltCntl, 1u));
            rbPut(bltCntl);
            rbPut(pkt4(kTpl1A2dBltCntl, 1u));
            rbPut(1u << 29);
            rbPut(pkt4(kSpA2dOutputInfo, 1u));
            rbPut((48u << 3) | (0xfu << 12));
            rbPut(pkt4(kRbA2dDstInfo, 4u));
            rbPut(dstInfo);
            rbPut(kCb0RtVa);
            rbPut(0u);
            rbPut(64u * 4u);
            rbPut(pkt4(kGrasA2dDestTl, 2u));
            rbPut(0u);
            rbPut(63u | (63u << 16));
            rbPut(pkt4(kRbA2dClearDw0, 4u));
            rbPut(0xeeu);
            rbPut(0x88u);
            rbPut(0x22u);
            rbPut(0xffu);
            rbPut(pkt7(44u, 1u));
            rbPut(3u);
            rbPut(pkt7(38u, 0u));
            rbPut(pkt7(61u, 3u));
            rbPut(kCb0MemptrsVa + 0x14u);
            rbPut(0u);
            rbPut(0x11223344u);
            rbFlush();

            if (waitFence(0x14u, 0x11223344u, rep.a2dFenceGot)) {
                cleanVa(arena.rtVa, 0x10000u);
                auto *px = reinterpret_cast<const volatile uint32_t *>(arena.rtVa);
                rep.a2dPx0 = px[0];
                rep.a2dPxMid = px[31u * 64u + 31u];
                rep.a2dOk = (rep.a2dPx0 != 0u && rep.a2dPx0 == rep.a2dPxMid);
            }
        }

        rep.cb0Fsr = readSmmu(cb0 + 0x058u);
        writeGpu(kCpSqeCntl, 0u);
        writeSmmu(0x0c00u + 0u, 2u << 16);
        writeSmmu(0x0800u + 0u, 0u);
        writeSmmu(0x0c00u + 4u, 2u << 16);
        writeSmmu(0x0800u + 4u, 0u);
        writeSmmu(cb0 + 0x000u, 0u);
        smmuTlbi(0u);

        rep.phase = rep.a2dOk ? "a2d-ok" : (rep.sqeFenceOk ? "sqe-ok-a2d-fail" : "sqe-fence-timeout");
        releaseOobAndQuiesce();
    }
};
