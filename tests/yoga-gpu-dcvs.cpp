// SPDX-License-Identifier: MIT
// Exercise the live owner with a synthetic DMA arena, GMU, TSENS3 and clock.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "YogaGpuBringup.h"
#include "YogaInteraction.h"
static unsigned hint;
extern "C" unsigned yoga_ui_event(unsigned kind) {assert(kind==yoga::ui::Gpu);return hint;}

using namespace yoga::dcvs;
using G = YogaGpuBringup;
static uint32_t gRestartCount, gCpErrorIrqs, native_gpu_dcvs[15];
static uint64_t gAckPower, gSelfTestProgress = 11;
static bool gGpuIrqAttached = true, halt;
static uint32_t tm[1024], srot[1024], qfp[1024], regs[0x24000], dma[16384];
static struct { uint8_t *va; } gGmuMisc{reinterpret_cast<uint8_t *>(dma)};
static uint32_t *const q = dma + 8192;
static uint32_t &cmdR = q[16], &cmdW = q[17], &rspR = q[28], &rspW = q[29];
static uint32_t *const cmd = q + 1024, *const rsp = q + 2048;

static unsigned requests, sleeps, starts, delays;
static bool denyControl;
enum Reply { Ok, Reject, Missing, Stale, Corrupt, FirmwareError, Late };
static Reply reply;
static uint32_t observed, observedBw;
static int ringRead(void *, uint32_t dw, uint32_t *value) {
    assert(dw < 0x24000); *value = regs[dw]; return 0;
}
static uint32_t gpuRd(uint32_t dw) { return regs[dw]; }
static int ringWrite(void *, uint32_t dw, uint32_t v) {
    assert(!halt);
    if (dw == G::kGmuG2hIrqClr) {
        assert(v == 1); regs[G::kGmuG2hIrqInfo] &= ~v;
    } else if (dw == G::kGmuH2gIntrSet) {
        ++requests;
        assert(v == 1 && cmdW == ((cmdR + 4) & 1023));
        const uint32_t header = cmd[cmdR];
        assert((header & 0xfffff) == 0x41e && cmd[cmdR+1] == 1);
        observed = cmd[cmdR+2]; observedBw = cmd[cmdR+3];
        cmdR = cmdW;
        if (reply == Missing) return 0;
        auto respond = [&](uint32_t hdr) {
            rsp[rspW] = ((reply == Corrupt ? 6u : 3u) << 8) | (reply == FirmwareError ? 100 : 126);
            rsp[rspW+1] = hdr;
            rsp[rspW+2] = reply == Reject;
            rspW = (rspW + 4) & 1023;
        };
        if (reply == Late) respond(header - (1u << 20));
        respond(reply == Stale ? header ^ (1u << 20) : header);
        regs[G::kGmuG2hIrqInfo] |= 1;
    } else {
        assert(dw == busyMask || dw == enable || dw == selector);
        regs[dw] = v;
    }
    return 0;
}

struct Map {
    uint32_t *words;
    uintptr_t getVirtualAddress() { return reinterpret_cast<uintptr_t>(words); }
    void release() {}
};
constexpr int kIOMapInhibitCache = 1, kIOMapReadOnly = 2, KERN_SUCCESS = 0;
static Map *mapRange(uint32_t addr, unsigned len, int cache, int opts) {
    static Map ts{tm}, control{srot}, fuses{qfp};
    assert(len == 4096 && cache == 1 && opts == 2);
    if (addr == 0x0c225000) return &control;
    assert(addr == 0x0c274000 || addr == 0x221c8000);
    return addr == 0x0c274000 ? &ts : &fuses;
}
static bool yoga_safe_mmio_rd32(const volatile uint32_t *p, uint32_t *val, uint64_t *) {
    if (denyControl && p == &srot[1]) return false;
    *val = *p; return true;
}
static bool yoga_halting() { return halt; }
static void cleanVa(const void *, size_t) {}
static void IOLog(const char *, ...) {}
using thread_t = int;
using wait_result_t = int;
static uint64_t ringNow(void *) { return (1u + sleeps) * 10000u; }
static void IODelay(unsigned us) { assert(us == 1); ++delays; }
static void IOSleep(unsigned ms) {
    assert(ms == 1 || ms == 10 || ms == 250);
    if (ms == 10) {
        regs[xoLow] += 192000;
        if (++sleeps == 3) halt = true;
    }
}
static void thread_deallocate(int) {}
static int current_thread() { return 1; }
static void thread_terminate(int) {}
static int kernel_thread_start(void (*fn)(void *, int), void *cookie, int *t) {
    ++starts; *t = 1; fn(cookie, 0); return 0;
}
#include "YogaAdrenoDcvs.inc"

int main() {
    using namespace gpuPower;
    for (unsigned bin = 0; bin < 256; ++bin) {
        qfp[0x118/4] = (bin << 15) | 1u;
        auto l = readLimits();
        const unsigned expected = bin == 146 ? 4 : bin == 232 ? 9 :
            bin == 0 || bin == 59 || bin == 7 ? 11 : 3;
        assert(l.maxOpp == expected);
        for (unsigned i = 1; i <= l.maxOpp; ++i)
            assert(l.bwIndex(i) == ((i == expected && (bin == 146 || bin == 232)) ? 8 : opp[i].bw));
    }
    assert(Limits::decode(0).maxOpp == 3 && Limits::decode(UINT32_MAX).maxOpp == 3);
    G::CmdDbEntry rail{};
    rail.len = 8; rail.aux[2] = 56; rail.aux[4] = 64;
    assert(G::validRail(rail));
    rail.aux[4] = 52; assert(!G::validRail(rail));
    rail.aux[4] = 0; rail.aux[6] = 128; assert(!G::validRail(rail));

    ThermalHistory history;
    unsigned transient = 0, fault = 0;
    auto sense = [&](uint32_t addr, uint32_t &v) {
        if (addr == fault) return false;
        if (addr == 0x0c225004) v = srot[1];
        else {
            assert(addr == 0x0c2740e4 || (addr >= 0x0c2740b4 && addr <= 0x0c2740d0));
            v = tm[(addr-0x0c274000)/4];
            if (addr == 0x0c2740d0 && transient) { --transient; v = 0; }
        }
        return true;
    };
    auto sample = [&](uint64_t now = 10000) {
        return temperature(sense, IODelay, history, now);
    };
    for (unsigned i = 5; i <= 12; ++i) tm[40+i] = (1u << 21) | (500+i);
    constexpr uint32_t enabled = (0x1fe0u << 3) | 1u;
    assert(!sample() && (history.flags & Disabled));
    srot[1] = enabled | 2;
    assert(!sample() && (history.flags & Disabled));
    srot[1] = enabled;
    tm[0xe4/4] = 8;
    assert(sample() == 512 && history.flags == Trdy3 && history.mask == 0x1fe0u);
    tm[0xe4/4] = 0;
    assert(sample() == 512 && !history.flags);
    tm[0xe4/4] = 1;
    transient = 2;
    assert(sample() == 512 && delays == 2 && history.flags == (Trdy0 | Retried));
    for (unsigned addr : {0x0c225004u, 0x0c2740e4u, 0x0c2740b4u, 0x0c2740d0u}) {
        fault = addr;
        assert(!sample() && (history.flags & ReadError));
    }
    fault = 0;
    for (unsigned i = 5; i <= 12; ++i) {
        const auto saved = tm[40+i];
        srot[1] = enabled ^ (1u << (3+i));
        assert(!sample() && (history.flags & Disabled));
        assert((history.flags >> 8) == srot[1]);
        srot[1] = enabled;
        tm[40+i] = 500;
        const unsigned beforeDelay = delays;
        assert(!sample() && (history.flags & InvalidChannel) && delays == beforeDelay + 2);
        assert(history.mask == (0x1fe0u ^ (1u << i)));
        for (unsigned bad : {0u, 1401u, 4095u}) {
            tm[40+i] = (1u << 21) | bad;
            assert(!sample() && (history.flags & OutOfRange));
        }
        tm[40+i] = UINT32_MAX; assert(!sample() && (history.flags & ReadError));
        tm[40+i] = saved;
    }
    assert(sample(2009999) == 512 && history.ageMs == 1999);
    transient = 1;
    assert(!sample(2010000) && (history.flags & StaleScan) && history.ageMs == 2000);
    ++tm[45];
    assert(sample(2020000) == 512 && !history.ageMs);
    tm[0xe4/4] = 8;
    regs[enable] = 1; regs[selector] = 22;
    assert(!startCounter(readWord, [](uint32_t, uint32_t) { assert(false); return false; }));
    assert(regs[selector] == 22);
    regs[enable] = 0;
    regs[G::kGmuHfiStatus] = 1;
    limits = {11};
    G::CmdDbEntry gfx{};
    gfx.len = 24;
    for (unsigned i = 1; i < 12; ++i) {
        gfx.aux[2*i] = uint8_t(opp[i].level);
        gfx.aux[2*i+1] = uint8_t(opp[i].level >> 8);
    }
    assert(G::validRail(gfx) && G::arcVote(gfx, gfx, 448) == 0x01c00b0bu);
    YogaGpuBringupReport rep{};
    rep.maxOpp = 11; rep.lastSequence = 5;
    gSelfTestProgress = 10; start(rep); assert(starts == 0);
    gSelfTestProgress = 11; gGpuIrqAttached = false; start(rep); assert(starts == 0);
    gGpuIrqAttached = true;
    denyControl = true; start(rep);
    assert(starts == 1 && !sleeps && !requests && native_gpu_dcvs[1] == 1);
    assert((telemetry[0] & Frozen) && (thermal[0] & ReadError) && thermal[5] == 1);
    denyControl = false; start(rep);
    assert(starts == 2 && halt && sequence == 6 && observed == 11 && observedBw == 8);
    assert(!(telemetry[0] & Worker) && native_gpu_dcvs[1] == 11);
    assert(thermal[0] == Trdy3 && thermal[1] == 8160 && thermal[2] == 512);
    assert(thermal[3] == 20 && thermal[4] == 3 && !thermal[5]);
    assert(vote(1) == -7 && requests == 1);
    halt = false;
    assert(vote(0) == -6 && vote(12) == -6);
    sequence = 4095;
    cmdW = cmdR = rspW = rspR = 1020;
    assert(vote(1) == 0 && sequence == 0 && !cmdW && !rspR);
    reply = Late; assert(vote(3) == 0);
    reply = Stale; assert(vote(3) == -2);
    reply = FirmwareError; assert(vote(3) == -3);
    reply = Reject; assert(vote(3) == -4);
    reply = Corrupt; assert(vote(3) == -6);
    rspR = rspW;
    cmdW += 4; assert(vote(3) == -1); cmdW = cmdR;
    cmdW = cmdR = 1024; assert(vote(3) == -6); cmdW = cmdR = 0;
    reply = Ok;
    const unsigned before = requests;
    Governor gov;
    auto step = [&](unsigned n, unsigned dc, bool valid = true) {
        gov.step(10000ull * n, valid, 0xffff0000u + 192000u*n, dc);
    };
    step(1, 400); assert(requests == before);
    step(2, 400);
    assert(gov.current == 11 && telemetry[1] == 100 && telemetry[3] == 1250000);
    assert(uint32_t(gAckPower) == 1250000 && (gAckPower >> 32) == 16500000);
    step(3, 700); assert(gov.current == 6 && observedBw == 6);
    step(4, 780); assert(gov.current == 3);
    step(5, 850); assert(gov.current == 1 && (telemetry[0] & Throttled));
    step(6, 805); assert(gov.current == 1);
    step(7, 715); assert(gov.current == 6);
    step(8, 640); assert(gov.current == 11);
    step(9, 0); assert(gov.current == 1 && !(telemetry[0] & ThermalValid));
    step(10, 400); step(11, 400, false); assert(gov.current == 1);
    step(12, 400); step(13, 400); assert(gov.current == 11);
    step(100, 400); assert(gov.current == 1 && (telemetry[0] & Discontinuity));
    reply = Missing;
    step(101, 400); assert(gov.current == 1 && observed == 11 && (telemetry[0] & Uncertain));
    reply = Ok;
    step(102, 400); assert(observed == 1 && !(telemetry[0] & Uncertain));
    step(103, 400); assert(gov.current == 1 && (telemetry[0] & Frozen) && telemetry[6] == 1);
    // Continuous real XO work, bit 0 clear, occasional VALID gaps. Do not
    // downvote unless the readings actually go stale, turn hot or go missing.
    Governor loaded;
    history = {};
    auto runWindow = [&](unsigned n) {
        const uint64_t now = 10000ull * n;
        loaded.step(now, true, n * 192000u, sample(now));
    };
    for (unsigned n = 1; n <= 500; ++n) {
        if (n % 100 == 0) ++tm[45];
        if (n % 10 == 0) transient = 1;
        runWindow(n);
        assert(loaded.current == (n == 1 ? 1u : 11u));
    }
    assert(loaded.changes == 1 && history.accepted == 500 && !history.rejected);
    for (unsigned n = 501; n < 700; ++n) {
        runWindow(n);
        assert(loaded.current == 11);
    }
    runWindow(700);
    assert(loaded.current == 1 && (history.flags & StaleScan) && (telemetry[0] & BusyValid));
    ++tm[45];
    runWindow(701); assert(loaded.current == 11);
    tm[52] = (1u << 21) | 855u;
    runWindow(702); assert(loaded.current == 1 && (telemetry[0] & Throttled));
    tm[52] = (1u << 21) | 510u;
    runWindow(703); assert(loaded.current == 11);
    transient = 3;
    runWindow(704); assert(loaded.current == 1 && !(telemetry[0] & ThermalValid));
    runWindow(705); assert(loaded.current == 11);
    srot[1] = 0;
    runWindow(706); assert(loaded.current == 1 && (history.flags & Disabled));
    srot[1] = enabled;
    // At mid load, isolated troughs shorter than six samples must not
    // induce repeated down/up votes. Sustained light work steps down.
    Governor mid;
    uint32_t ticks=0;
    for(unsigned n=1;n<=60;n++) {
        ticks+=1920*(n%6?3:34);
        mid.step(n*10000ull,true,ticks,450);
        if(n>=2) assert(mid.current==6);
    }
    assert(mid.changes==1);
    const auto prior=residency[5];
    for(unsigned n=61;n<=108;n++) mid.step(n*10000ull,true,ticks+=1920,450);
    assert(mid.current==1 && residency[5]>prior);
    mid.step(1090000,true,ticks+=192000,450);
    assert(mid.current==11);
    mid.step(1100000,true,ticks+=192000,850);
    assert(mid.current==1);
    Governor ui;
    ui.step(10000,true,0,420);
    hint=3;
    ui.step(20000,true,0,420);
    assert(ui.current==8 && observedBw==7);
    ui.step(30000,true,0,790);
    assert(ui.current==3 && observedBw==3);
    ui.step(40000,true,0,0);
    assert(ui.current==1);
    hint=2;
    ui.step(50000,true,0,420);
    assert(ui.current==7);
    hint=0;
    ui.step(60000,true,0,420);
    assert(ui.current==1);
    hint=1;
    ui.step(70000,true,0,420);
    assert(ui.current==5);
    hint=0;
    Governor idle;
    idle.step(10000, true, 0, 500);
    idle.step(20000, true, 190000, 500);
    for (unsigned n = 3; n <= 10; ++n) idle.step(10000*n, true, 190000, 500);
    assert(idle.current == 1 && (telemetry[0] & Idle));
    idle.step(110000, true, 191000, 500); assert(idle.current == 6 && telemetry[1] == 0);
    gRestartCount = 1;
    reply = Reject;
    idle.step(120000, true, 200000, 500);
    assert(idle.current == 6 && observed == 1 && (telemetry[0] & Uncertain));
    reply = Ok;
    idle.step(130000, true, 201000, 500);
    assert(idle.current == 1 && (telemetry[0] & Fault) && (telemetry[0] & Frozen));
    std::puts("PASS X1E GPU DCVS: bins, TSENS, XO, live handoff, HFI errors, thermal/idle/reset/halt");
}
