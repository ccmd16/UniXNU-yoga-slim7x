// SPDX-License-Identifier: MIT
#pragma once

// Linux gpucc-x1e80100.c (gpu_cx_gdsc) and gdsc.c (gdsc_toggle_logic).
// One board-qualified pulse. This is neither a GMU boot nor a power lease.
// Preserve the firmware retention and wait fields, never vote against
// another owner, and never touch GX, firmware, clocks or ring registers.
struct YogaCxVote {
    static constexpr uint32_t baseline = 0x0022f801;
    static constexpr uint32_t physicalOff = 0x0000dff4;
    static constexpr uint32_t power = 1u << 31;
    static constexpr unsigned maxPoll = 2000;
    uint32_t before, initial, during, observed, after, finalStatus;
    uint32_t busClock, gmuClock;
    unsigned polls;

    template<class ReadVote, class ReadStatus, class WriteVote, class Delay, class SampleClocks>
    const char *run(ReadVote vote, ReadStatus status, WriteVote write, Delay delay, SampleClocks sampleClocks) {
        *this = {};
        before = vote();
        initial = status();
        if (before != baseline || initial != physicalOff) return "skip-state";
        delay(1);
        if (status() != initial || vote() != before) return "skip-changing";

        write(before & ~1u);
        during = vote(); // flush the posted write
        const char *result = "vote-rejected";
        if ((during & ~power) == (baseline & ~1u)) {
            result = "timeout";
            while (polls < maxPoll) {
                delay(1);
                ++polls;
                observed = status();
                if (observed == ~0u) { result = "bad-status"; break; }
                if (observed & power) {
                    delay(1);
                    observed = status();
                    if (observed != ~0u && (observed & power)) {
                        result = "cx-confirmed";
                        // Read-only GPUCC clock observation on the same mapped page
                        // while CX is confirmed ON, before withdrawing our vote.
                        sampleClocks(busClock, gmuClock);
                    } else {
                        result = "unstable";
                    }
                    break;
                }
            }
        }

        // Withdraw just our vote even after a timeout. Do not restore a
        // stale register image over another writer or touch an unreadable page.
        const uint32_t current = vote();
        if (current == ~0u) return "restore-unreadable";
        if (!(current & 1)) write(current | 1u);
        after = vote();
        delay(500); // votable GDSC discharge grace, no forced collapse
        finalStatus = status();
        if (after == ~0u || (after & ~power) != baseline) return "restore-mismatch";
        if (finalStatus == ~0u) return "status-unreadable";
        return result;
    }

    template<class ReadVote, class ReadStatus, class WriteVote, class Delay>
    const char *run(ReadVote vote, ReadStatus status, WriteVote write, Delay delay) {
        return run(vote, status, write, delay, [](uint32_t &, uint32_t &) {});
    }
};
