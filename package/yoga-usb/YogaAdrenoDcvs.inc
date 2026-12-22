// SPDX-License-Identifier: MIT
// Included once by YogaAdrenoRuntime.cpp inside its anonymous namespace.
// This is the only live HFI client. Neither IRQ nor restart nor PM callbacks
// wait for it. The CB1 mapping, queues and GPU window remain kernel-owned.
namespace gpuPower {
using namespace yoga::dcvs;

Limits limits;
uint32_t maxOpp, sequence;
uint32_t telemetry[7];
uint32_t thermal[6];
uint32_t residency[11]; // ms at the last confirmed HFI request, by OPP

Limits readLimits() {
    uint32_t word = 0;
    if (auto *map = mapRange(0x221c8000u, 4096, kIOMapInhibitCache, kIOMapReadOnly)) {
        auto *base = reinterpret_cast<const volatile uint32_t *>(map->getVirtualAddress());
        uint64_t esr = 0;
        if (!yoga_safe_mmio_rd32(base + 0x118/4, &word, &esr)) {
            IOLog("Yoga GPU speed bin unavailable esr=%llx\n", static_cast<unsigned long long>(esr));
            word = 0;
        }
        map->release();
    }
    return Limits::decode(word);
}

bool gpuFault() {
    return __atomic_load_n(&gRestartCount, __ATOMIC_ACQUIRE) != 0 ||
           __atomic_load_n(&gCpErrorIrqs, __ATOMIC_ACQUIRE) != 0;
}

bool readWord(uint32_t dw, uint32_t &out) {
    return ringRead(nullptr, dw, &out) == 0;
}

bool ready() {
    uint32_t status;
    return !yoga_halting() && readWord(YogaGpuBringup::kGmuSptpracPwr, status) &&
           !(status & 3u) && readWord(YogaGpuBringup::kGmuHfiStatus, status) &&
           status != UINT32_MAX && (status & 1u);
}

int32_t vote(uint32_t target) {
    if (!target || target > maxOpp || target > limits.maxOpp) return -6;
    if (!ready() || (target > 1 && gpuFault())) return -7;
    const uint32_t request[] = {1, target, limits.bwIndex(target)};
    bool failed = false;
    const int32_t rc = YogaGpuBringup::send(gGmuMisc.va + 0x8000u, sequence, 30, request, 3, true,
        [&](uint32_t dw) { return failed || yoga_halting() ? UINT32_MAX : gpuRd(dw); },
        [&](uint32_t dw, uint32_t value) {
            if (yoga_halting() || ringWrite(nullptr, dw, value)) failed = true;
        }, cleanVa, [](unsigned) { IOSleep(1); });
    return failed ? -7 : rc;
}

struct Governor {
    Policy policy{};
    uint32_t current = 1, peak = 1, changes = 0, failures = 0;
    uint32_t state = 0;
    uint64_t lastAccounted = 0;
    uint32_t remainder[11]{};

    void publish(uint32_t flags, uint32_t busy, uint32_t dc, uint32_t cap) const {
        const uint32_t sample[] = {flags | state, busy, dc, opp[cap].khz,
                                   opp[peak].khz, changes, failures};
        for (unsigned i = 1; i < 7; ++i)
            __atomic_store_n(&telemetry[i], sample[i], __ATOMIC_RELAXED);
        __atomic_store_n(&telemetry[0], sample[0], __ATOMIC_RELEASE);
    }

    void step(uint64_t now, bool valid, uint32_t ticks, uint32_t dc) {
        if (lastAccounted && now > lastAccounted && now-lastAccounted <= 50000 &&
            current && current <= 11 && !(state & Uncertain)) {
            const auto i = current-1;
            const uint32_t elapsed = uint32_t(now-lastAccounted)+remainder[i];
            __atomic_fetch_add(&residency[i], elapsed/1000, __ATOMIC_RELAXED);
            remainder[i] = elapsed%1000;
        }
        lastAccounted = now;
        if (gpuFault()) state |= Frozen | Fault;
        uint32_t flags = state, busy = 0, cap = 1;
        const uint32_t target = policy.choose(current, maxOpp, now, ticks, valid,
                                              dc, flags, busy, cap, yoga_ui_event(yoga::ui::Gpu));
        if (target != current || (state & Uncertain)) {
            const int32_t error = vote(target);
            if (error) {
                // A timed out raise may have taken effect. Even if the last
                // ACK was at 300, insist on a fresh floor ACK. Never increase
                // again this boot or reset/overwrite a stuck firmware queue.
                ++failures;
                state = (state & 0xffffu) | Frozen | Uncertain | (uint32_t(-error) << 16);
                cap = 1;
                if (failures == 1) IOLog("Yoga GPU DCVS error=%d request=%u last_ack=%u\n",
                                          error, target, current);
            } else {
                state &= ~Uncertain;
                if (current != target) ++changes;
                current = target;
                if (current > peak) peak = current;
                const uint64_t power = uint64_t(bandwidth[limits.bwIndex(current)]) << 32 |
                                       opp[current].khz;
                __atomic_store_n(&gAckPower, power, __ATOMIC_RELEASE);
                __atomic_store_n(&native_gpu_dcvs[1], current, __ATOMIC_RELEASE);
            }
        }
        publish(flags & (ThermalValid | BusyValid | Throttled | Idle | Discontinuity), busy, dc, cap);
    }
};

void run(void *, wait_result_t) {
    Governor governor;
    ThermalHistory history;
    governor.state = __atomic_load_n(&telemetry[0], __ATOMIC_ACQUIRE);
    auto *tm = mapRange(tmBase, 4096, kIOMapInhibitCache, kIOMapReadOnly);
    auto *srot = mapRange(srotBase, 4096, kIOMapInhibitCache, kIOMapReadOnly);
    if (tm && srot && ready() && !gpuFault() &&
        startCounter(readWord, [](uint32_t dw, uint32_t value) {
            return !yoga_halting() && !ringWrite(nullptr, dw, value);
        })) {
        auto *base = reinterpret_cast<const volatile uint32_t *>(tm->getVirtualAddress());
        auto *control = reinterpret_cast<const volatile uint32_t *>(srot->getVirtualAddress());
        auto readSensor = [&](uint32_t addr, uint32_t &value) {
            if (addr != srotBase + 4 && (addr - tmBase >= 4096u || (addr & 3u))) return false;
            auto *reg = addr == srotBase + 4 ? control + 1 : base + (addr - tmBase)/4;
            uint64_t esr = 0;
            if (yoga_safe_mmio_rd32(reg, &value, &esr) && value != UINT32_MAX) return true;
            IOLog("Yoga GPU TSENS unavailable addr=%x esr=%llx\n", addr,
                  static_cast<unsigned long long>(esr));
            return false;
        };
        governor.state |= Worker;
        while (!yoga_halting()) {
            uint32_t ticks = 0;
            const bool valid = ready() && busyCounter(readWord, ticks);
            const uint64_t now = ringNow(nullptr);
            // Do not repeatedly fault on a protected page while trying to
            // recover a missing floor ACK. A clear VALID bit is recoverable.
            const uint32_t dc = (history.flags & ReadError) ? 0 :
                temperature(readSensor, [](unsigned us) { IODelay(us); }, history, now);
            if (history.flags & ReadError) governor.state |= Frozen | Unavailable;
            const uint32_t sample[] = {history.flags, history.mask, history.peak,
                                       history.ageMs, history.accepted, history.rejected};
            for (unsigned i = 0; i < 6; ++i)
                __atomic_store_n(&thermal[i], sample[i], __ATOMIC_RELAXED);
            governor.step(now, valid, ticks, dc);
            if ((governor.state & Frozen) && !(governor.state & Uncertain)) break;
            IOSleep(governor.failures >= 3 ? 250 : 10);
        }
        governor.state &= ~Worker;
    } else {
        governor.state |= Unavailable;
        if (!tm || !srot) __atomic_store_n(&thermal[0], uint32_t(ReadError), __ATOMIC_RELEASE);
    }
    governor.publish(0, 0, 0, 1);
    if (srot) srot->release();
    if (tm) tm->release();
    thread_terminate(current_thread());
}

void start(const YogaGpuBringupReport &report) {
    sequence = report.lastSequence;
    maxOpp = report.maxOpp;
    Governor initial;
    if (limits.maxOpp > 3) initial.state |= KnownBin;
    if (maxOpp > 1) initial.state |= Tables;
    initial.publish(0, 0, 0, 1);
    __atomic_store_n(&native_gpu_dcvs[1], 1u, __ATOMIC_RELEASE);
    thread_t thread;
    if (maxOpp > 1 && maxOpp <= limits.maxOpp && gGpuIrqAttached && !gpuFault() && !yoga_halting() &&
        __atomic_load_n(&gSelfTestProgress, __ATOMIC_ACQUIRE) == 11u &&
        kernel_thread_start(run, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else initial.publish(Unavailable, 0, 0, 1);
}
} // namespace gpuPower
