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
METAL = "cb6ca421255af4d34d3e05e18195835dc6f2e3f8"
OBJC_SHA256 = "985a3e829781ba347e0be4c1564a3ae3966bf8a1ef852b966a1986689537a68d"


def one(text, expr):
    matches = list(re.finditer(expr, text, re.S))
    if len(matches) != 1:
        raise ValueError(f"expected one match for {expr!r}, found {len(matches)}")
    return matches[0].group()


def predicates(metal, gop, tmp):
    build = runpy.run_path(str(ROOT / "tools/build-yoga-gpu-addon-ci.py"))
    if build["NATIVEMETAL_PIN"]["commit"] != METAL:
        raise ValueError("review ordinary commit semantics against the new NativeMetal pin")
    # Only the seven source inputs touched by the X1-85 adapter. Stage in
    # isolation so neither checkout needs to be writable.
    for rel in (OBJC, "schema/rust/src/resource.rs", "schema/include/native_metal/resource_contract.h",
                "cpp/air-to-nir/include/air_to_nir/air_to_nir_cabi.h", "cpp/air-to-nir/src/air_to_nir_cabi.cpp",
                "cpp/pm4-a740/src/emitter.cpp", "rust/native-metal-v2-ffi/src/lib.rs"):
        source = (metal / rel).read_text(encoding="utf-8").encode()
        if rel == OBJC and hashlib.sha256(source).hexdigest() != OBJC_SHA256:
            raise ValueError("unexpected NativeMetal input; use the pristine pinned tree")
        (tmp / rel).parent.mkdir(parents=True, exist_ok=True)
        (tmp / rel).write_bytes(source)
    build["patch_nativemetal_for_x185"](tmp)
    m = (tmp / OBJC).read_text(encoding="utf-8")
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
           r"if \(__builtin_expect\(\(hasCapWrite[^{}]+\{\s*\[self waitUntilScheduled\];")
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
