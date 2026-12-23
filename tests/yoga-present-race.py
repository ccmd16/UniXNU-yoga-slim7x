#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Replay a late IOSurface writer with the paired NativeMetal and display source.

Usage: python3 tests/yoga-present-race.py <NativeMetal> <GopFramebuffer> [--qemu]
Only plain C++ predicates are extracted from the Objective-C++ producer. This
does not run WindowServer, emulate an Apple API or assert its choice of commit.
"""
import argparse
import hashlib
import os
from pathlib import Path
import re
import runpy
import shlex
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
OBJC = "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm"
METAL = "7b8620cbd28a257d87d67d1ce3298dd4ad7f8911"
OBJC_SHA256 = "52119da26de7bc5cf2cfee0d960fc878ba7197460db1c7a07f358f29175dc2b7"


def one(text, expr):
    matches = list(re.finditer(expr, text, re.S))
    if len(matches) != 1:
        raise ValueError(f"expected one match for {expr!r}, found {len(matches)}")
    return matches[0].group()


def predicates(metal, gop, tmp):
    build = runpy.run_path(str(ROOT / "tools/build-yoga-gpu-addon-ci.py"))
    if build["NATIVEMETAL_PIN"]["commit"] != METAL:
        raise ValueError("review ordinary commit semantics against the new NativeMetal pin")
    # Only the source inputs touched by the X1-85 adapter. Stage in
    # isolation so neither checkout needs to be writable.
    for rel in (OBJC, "schema/resource_contract.schema", "schema/rust/src/resource.rs", "schema/include/native_metal/resource_contract.h",
                "cpp/air-to-nir/include/air_to_nir/air_to_nir_cabi.h", "cpp/air-to-nir/src/air_to_nir_cabi.cpp",
                "cpp/air-to-nir/include/air_to_nir/air_to_nir.hpp", "cpp/air-to-nir/src/air_to_nir.cpp",
                "cpp/air-to-nir/src/ir3_pipeline.cpp", "cpp/pm4-a740/src/emitter.cpp",
                "cpp/pm4-a740/src/ib_writer.cpp", "cpp/pm4-a740/include/pm4_a740/ib_writer.hpp",
                "rust/native-metal-v2-ffi/src/lib.rs"):
        source = (metal / rel).read_text(encoding="utf-8").encode()
        if rel == OBJC and hashlib.sha256(source).hexdigest() != OBJC_SHA256:
            raise ValueError("unexpected NativeMetal input; use the pristine pinned tree")
        (tmp / rel).parent.mkdir(parents=True, exist_ok=True)
        (tmp / rel).write_bytes(source)
    build["patch_nativemetal_for_x185"](tmp)
    m = (tmp / OBJC).read_text(encoding="utf-8")
    build["patch_nativemetal_for_x185"](tmp)
    assert (tmp / OBJC).read_text(encoding="utf-8") == m
    # The SPI may wait for submission but must not depend on a handler
    # which is itself waiting on a GPU fence or another callback.
    spi = m[m.index("- (BOOL)commitAndWaitUntilSubmitted {"):]
    spi = spi[:spi.index("\n}")]
    assert "while (!_submitDone)" in spi and "waitUntilScheduled" not in spi
    # Reproduce route selection from the pinned frontend. The adjacent
    # writer can be present even on a queue that does not use its receipt.
    compositor = one(m, r"static inline BOOL nm_v2_is_compositor_name\([^{}]+\{[^{}]+\}")
    dispatch_mode = one(m, r"static BOOL nm_v2_use_realtime_executors\(void\) \{.*?\n\}")
    dispatch_mode = dispatch_mode.replace("(void)", "(const char *program, const char *preference)")
    dispatch_mode = dispatch_mode.replace('getenv("NM_V2_REALTIME_EXECUTORS")', "preference")
    dispatch_mode = dispatch_mode.replace("getprogname()", "program")
    one(m, r"_useRealtimeExecutors = nm_v2_use_realtime_executors\(\);")
    one(m, r"if \(st && st->_useRealtimeExecutors\) \{\s+q->_rtSubmitExecutor[^;]+;"
           r"\s+q->_rtCallbackExecutor = [^;]+;")
    queue_gate = one(m, r"cbQ && cbQ == _queue->_callbackQueue &&\s+\(!_queue->_rtCallbackExecutor"
                        r" \|\| \(st && st->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID &&\s+"
                        r"nm_v2_is_window_server_proc\(\)\)\)")
    queue_gate = queue_gate.replace("nm_v2_is_window_server_proc()", "nm_v2_is_compositor_name(program)")
    one(m, r"if \(q && q->_rtCallbackExecutor && cbQ == q->_callbackQueue\) \{"
           r"\s+q->_rtCallbackExecutor->enqueue\(runBlock\);")
    one(m, r"tasks_\.push_back\(copied\);[^{}]*\}\s+wake_\.changed\(\);")
    assert 'nm_make_error(rc, @"IOSurface producer fence failed")' in m
    (tmp / "callback.inc").write_text(compositor + "\n" + dispatch_mode + "\n"
        + "bool eligibleCallbackQueue(const char *program, const char *preference, unsigned cbQ, unsigned chip) {\n"
        + "    constexpr unsigned NM_ADRENO_X185_CHIP_ID = 0x43050c01u;\n"
        + "    struct Device { struct { unsigned chip_id; } _devInfo; } device{{chip}};\n"
        + "    const Device *st = &device;\n"
        + "    struct Queue { unsigned _callbackQueue; bool _rtCallbackExecutor; };\n"
        + "    const Queue state{1, nm_v2_use_realtime_executors(program, preference)};\n"
        + "    const auto *_queue = &state;\n"
        + "    return " + queue_gate + ";\n}\n", encoding="utf-8")
    one(m, r"\[self _markSubmitDoneWithQueue:cbQ\];\s*"
           r"\[self _runScheduledDrainerOnQueue:cbQ afterFence:yogaCallbackFence\];")
    one(m, r"void \(\^runBlock\)\(void\) = \^\{\s*// Only the built-in[^{}]+"
           r"if \(producer\) \{[^{}]+nm_v2_wait_fence\(")
    one(m, r"_scheduledHandlers.count == 0 &&\s*!_schedDispatchInFlight && !_schedDrainerActive")
    one(m, r"_waitCondWaiters \+= 1u;\s*BOOL woke = \[_waitCond waitUntilDate:until\];\s*"
           r"_waitCondWaiters -= 1u;")
    display = runpy.run_path(str(ROOT / "scripts/yoga_display_source.py"))
    g = display["materialize"]((gop / "NativeLegacyDisplay.cpp").read_text(encoding="utf-8"),
                               retire=True, provider=True)

    # Capture the actual decision, not a second Python implementation.
    # The case under test has only one ready CB and the caller is not a
    # submit worker. Keep the worker handoff and its lock boundary explicit.
    one(m, r"cb->_hasShadowAtCommit = hasShadow;")
    one(m, r"if \(!runInline && !_submitExecuting && !_submitWorkerDispatched && "
           r"_readyToSubmit.count > 0\) \{\s*\[self _scheduleSubmitDrainLocked\];")
    one(m, r"\[_queue _commitBuffer:self preferInline:preferInline\];\s*"
           r"if \(__builtin_expect\(\(hasCapWrite[^{}]+\{\s*const bool wsDirectSubmit =")
    wait = one(m, r"if \(onlySubmit\) \{.*?\} else\s+\[self waitUntilScheduled\];")
    assert "while (!_submitDone)" in wait and "_scheduledHandlersDone" not in wait
    assert "waitUntilScheduled" not in wait[:wait.index("} else")]
    one(m, r"if \(anyExtIosWrite\) _hasExternalIosurfaceWrite = YES;")
    route = [
        one(m, r"if \(a.isWrite && \(a.range.iosurfaceId[^{}]+\{\s*anyExtIosWrite = YES;\s*\}"),
        "const BOOL hasExtIosWrite = anyExtIosWrite;",
        one(m, r"BOOL hasShadow = \(cb->_curBatchShadowSyncs[^;]+;"),
        "item->_hasShadowAtCommit = hasShadow;",
        "const BOOL _hasShadowAtCommit = hasShadow;",
        one(m, r"const BOOL blockedByWork =\s+item->_hasShadowAtCommit[^;]+;"),
        one(m, r"const BOOL wsAsyncOk = isWs[^;]+;\s+const BOOL shouldOffloadAsync =[^;]+;"
               r"\s+const BOOL preferInline =[^;]+;"),
        one(m, r"if \(__builtin_expect\(\(hasCapWrite && !hasPresentAtCommit[^{]+") + " { waits = true; }",
        "const BOOL _yogaDirectAtCommit = yoga::metal::writesSurface(directAccesses);",
        "const BOOL _waitFlagAtCommit = false, _hasTailSignalsAtCommit = false, _hasSegmentsAtCommit = false;",
        "if (" + one(m, r"yoga::metal::needsSubmitWait\(isWs,[^;]+?isOnSubmitQueue\]\)")
        .replace("pthread_main_np() != 0", "true")
        .replace("tNMV2ActiveSubmitQueue || tNMV2ActiveCallbackQueue || [_queue _isOnSubmitQueue]", "false")
        + ") waits = true;",
        "return {hasExtIosWrite, preferInline && !blockedByWork, waits};",
    ]
    (tmp / "commit.inc").write_text("\n".join(route) + "\n", encoding="utf-8")
    fence = one(g, r"const bool hwDone=hwKnown[^;]+;\s+const bool globalDone=known[^;]+;")
    (tmp / "prefix.inc").write_text(fence + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("metal", type=Path)
    parser.add_argument("gop", type=Path)
    parser.add_argument("--qemu", action="store_true", help="static AArch64 Linux replay with qemu-aarch64")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="yoga-present-race-") as d:
        tmp = Path(d)
        predicates(args.metal, args.gop, tmp)
        flags = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-UNDEBUG"]
        if args.qemu:
            flags += ["-static"]
        elif os.environ.get("SANITIZE") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
        exe = tmp / ("probe.exe" if os.name == "nt" else "probe")
        subprocess.run([*shlex.split(os.environ.get("CXX", "clang++")), *flags, "-I", str(tmp),
                        str(Path(__file__).with_suffix(".cpp")), "-o", str(exe)], check=True)
        runner = ["qemu-aarch64"] if args.qemu else []
        subprocess.run([*runner, str(exe)], check=True, timeout=120)


if __name__ == "__main__":
    main()
