#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile the Yoga XNU transition patch. Only a simulated SMC runs on the host."""
from pathlib import Path
import re
import subprocess
import tempfile


root = Path(__file__).resolve().parents[1]
patch = (root / "patches/xnu/yoga-halt-timing.patch").read_text()
expert = patch.split("--- a/iokit/Kernel/IOPMrootDomain.cpp", 1)[0]
added = "\n".join(line[1:] for line in expert.splitlines() if line.startswith("+"))
helper = added[added.index("static int\nyoga_psci_transition"):added.index("#endif")]
dispatch = added[added.index("const bool yogaTransition"):]
assert "yoga-halt-timing.patch" in (root / "patches/xnu/series").read_text().splitlines()
assert 'panic("Halt/Restart Timed Out")' in expert
assert 'yoga_halt_event("timeout", "PE", 0, 0)' in added
assert 'thread_call_enter1_delayed(' in expert
assert 'method = "smc";' in (root / "dts/yoga_slim7x.dts").read_text()

# Enum values from xnu-12377.121.6 iokit/IOKit/IOPlatformExpert.h.
context = """
typedef __UINT64_TYPE__ uint64_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __INT32_TYPE__ int32_t;
enum { kPEHaltCPU, kPERestartCPU, kPEHangCPU, kPEUPSDelayHaltCPU };
extern "C" uint64_t yoga_halt_event(const char *, const char *, uint64_t, uint64_t);
struct Platform { int haltRestart(unsigned int); };
extern Platform *gIOPlatform;
extern int (*PE_halt_restart)(unsigned int);
"""
body = """
int dispatch(unsigned int type, bool panic_begin_called) {
""" + dispatch + "\n}\n"

# Substitute only the four fixed registers and the SMC. Exercise the real
# branch conditions, function IDs, arguments, tracing and error handling.
mock, count = re.subn(r'register uint64_t x([0-3]) __asm__\("x\1"\)', r'uint64_t x\1', helper)
assert count == 4
mock, count = re.subn(r'__asm__ volatile \("dsb sy\\n\\tsmc #0".*?\);',
                      'x0 = firmware(x0, x1, x2, x3);', mock, flags=re.S)
assert count == 1 and "__asm__" not in mock
fixture = r"""
#include <cassert>
#include <cstring>

Platform instance;
Platform *gIOPlatform = &instance;
int (*PE_halt_restart)(unsigned int);
int platformResult = -1;
unsigned platformCalls, calls, events;
uint64_t lastFID, firmwareStatus;
const char *target;
unsigned original;

int Platform::haltRestart(unsigned int type) {
    assert(type == original);
    ++platformCalls;
    return PE_halt_restart ? PE_halt_restart(type) : platformResult;
}
uint64_t firmware(uint64_t fid, uint64_t a, uint64_t b, uint64_t c) {
    assert(events == 2 && platformCalls == 1 && !a && !b && !c);
    lastFID = fid;
    ++calls;
    return firmwareStatus;
}
uint64_t yoga_halt_event(const char *op, const char *name, uint64_t id, uint64_t begin) {
    assert(!begin);
    if (events == 0) {
        assert(!strcmp(op, "platform") && !strcmp(name, "haltRestart") && id == original);
    } else if (events == 1) {
        assert(!strcmp(op, "psci") && !strcmp(name, target) && id == (original == 1));
    } else {
        assert(!strcmp(op, "psci-return") && !strcmp(name, target));
        assert(id == (uint32_t)firmwareStatus);
    }
    return ++events;
}
"""
checks = """
int main() {
    for (original = 0; original <= 12; ++original) {
        const bool transition = original == 0 || original == 1 || original == 3;
        target = original == 1 ? "SYSTEM_RESET" : "SYSTEM_OFF";
        for (int mode = 0; mode < 5; ++mode) {
            platformResult = mode == 2 ? 0 : mode == 3 ? -7 : -1;
            PE_halt_restart = mode == 4 ? +[](unsigned) { return -1; } : nullptr;
            const uint64_t responses[] = {0, 0xfffffffdULL, 0xffffffffffffffffULL, 1};
            for (const auto response : responses) {
                firmwareStatus = response;
                calls = events = platformCalls = 0;
                const int result = dispatch(original, mode == 1);
                assert(platformCalls == 1);
                if (transition && mode == 0) {
                    assert(calls == 1 && events == 3);
                    assert(lastFID == (original == 1 ? 0x84000009ULL : 0x84000008ULL));
                    assert(result == (response ? (int32_t)response : -1));
                } else {
                    assert(!calls && events == (unsigned)transition && result == platformResult);
                }
            }
        }
    }
}
"""
with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    compiler = ["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O2"]
    subprocess.run([*compiler, "-target", "arm64e-apple-darwin", "-ffreestanding", "-c",
                    "-x", "c++", "-", "-o", str(work / "transition.o")],
                   input=context + helper + body, text=True, check=True)
    host = work / "fixture.exe"
    subprocess.run([*compiler, "-D__arm64__=1", "-x", "c++", "-", "-o", str(host)],
                   input=context + fixture + mock + body + checks, text=True, check=True)
    subprocess.run([str(host)], check=True)
print("Yoga PSCI: arm64e compile and 260 simulated transition cases passed")
