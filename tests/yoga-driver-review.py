#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the independent Yoga driver suites on an AArch64 Linux build host."""
import argparse
import concurrent.futures
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PY = [sys.executable, "-B"]


def run_suite(label, commands):
    for cmd in commands:
        print(f"[{label}] {' '.join(map(str, cmd))}", flush=True)
        # Keep diagnostic output together, even when multiple compilers run.
        p = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if p.returncode:
            print(p.stdout, flush=True)
            return False
        print('\n'.join(line for line in p.stdout.splitlines() if
                        line.startswith(("PASS", "test result:", "test-snap", "Yoga panel", "QEMU",
                                         "KNOWN LEAK:", "Standalone", "arm64e", "XR10", "Release sweep"))), flush=True)
    return True


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    for dep in ("framework", "snapintosh", "sql_display", "gop", "metal"):
        cli.add_argument(dep, type=Path)
    cli.add_argument("--layout-git", default="git", help="git.exe for a Windows worktree viewed from WSL")
    cli.add_argument("--mesa", type=Path, help="Pinned 85fda3b Mesa source for IR3 concurrency, rollback and IR3 device identity checks")
    cli.add_argument("--kits", type=Path, help="Pinned AdrenoPM4 and ArmSmmu4K checkout parent")
    cli.add_argument("--owned-armcpu", type=Path, help="ArmCpu.cpp after Hamoa + QUP lease, before GPIO67")
    cli.add_argument("--arm-vm-init", type=Path, help="Pristine xnu-12377.121.6 arm_vm_init.c")
    args = cli.parse_args()
    core, snap, sql, gop, metal = (p.resolve(strict=True) for p in
                                   (args.framework, args.snapintosh, args.sql_display, args.gop, args.metal))
    if sys.platform != "linux" or os.uname().machine != "aarch64" or not __debug__:
        cli.error("Use AArch64 Linux with Python assertions enabled")
    os.environ.update(CC="clang", CXX="clang++", PYTHONDONTWRITEBYTECODE="1",
                      CARGO_NET_OFFLINE="true", SANITIZE="1")
    os.environ.setdefault("LLVM_AR", "llvm-ar-18")
    with tempfile.TemporaryDirectory(prefix="yoga-offline-") as temp:
        d = Path(temp)
        kits = args.kits.resolve(strict=True) if args.kits else core/"kits"
        queue = [*PY, "tests/yoga-adreno-retire.py", core, "--kits", kits]
        suites = {
            "keyboard": [
                [*PY, "tests/yoga-qup0-adt.py"],
                [*PY, "tests/yoga-input-prefix-layout.py", snap, "--git", args.layout_git],
                [*PY, "tools/test-yoga-snap-donor.py", snap, "--sweep-release",
                 "--arm64e-objects", d/"keyboard.a"]],
            "display": [
                [*PY, "tests/yoga-xr10-upstream-fence.py", gop],
                [*PY, "tests/yoga-worker.py"],
                [*PY, "tests/yoga-ss0-host.py"],
                [*PY, "tests/yoga-halt-psci.py"],
                ["env", "SANITIZE=1", *PY, "tests/yoga-present-race.py", metal, gop],
                [*PY, "tests/yoga-present-race.py", metal, gop, "--qemu"],
                [*PY, "tests/yoga-present-90hz.py"],
                [*PY, "tests/yoga-dpu-timing.py", gop, sql, "--qemu", "--link"],
                [*PY, "tests/yoga-dpu-dp3.py", sql]],
            "gpu": [
                [*queue, "--compare-fixture"],
                ["env", "CXX=clang++ -static", "RUNNER=qemu-aarch64", "SANITIZE=0", *queue],
                [*PY, "tests/yoga-metal-abi.py", metal, core/"drivers/Adreno740"],
                [*PY, "tests/yoga-sampler-lod.py", metal],
                [*PY, "tests/yoga-route-probe.py", metal],
                [*PY, "tests/yoga-import-views.py", metal],
                [*PY, "tests/yoga-submit-flow.py", metal, core, kits],
                [*PY, "tests/yoga-gpu-observers.py", core],
                [*PY, "tests/yoga-metal-heap.py", metal],
                [*PY, "tests/yoga-pm4-sysmem.py", metal]],
            "board": [
                [*PY, "tests/yoga-lab-profile.py"],
                [*PY, "tests/yoga-cdc-device.py", "--sanitize"],
                [*PY, "tests/yoga-cdc-device.py", "--qemu"],
                [*PY, "tests/yoga-native-link.py", "--self-test"],
                [*PY, "tests/yoga-native-io-summary.py"],
                [*PY, "tests/yoga-stock-pointer-workflow.py"],
                [*PY, "tests/yoga-peripherals.py"],
                [*PY, "tests/yoga-launch-policy.py", core],
                [*PY, "tests/yoga-diag.py"],
                ["bash", "tests/yoga-114-host.sh", snap/"Snapintosh/drivers/snap-i2c-hid/src"]],
        }
        if args.mesa:
            mesa = args.mesa.resolve(strict=True)
            suites["gpu"].extend([
                [*PY, "tests/yoga-mesa-ir3.py", mesa],
                [*PY, "tests/yoga-ir3-device.py", mesa],
            ])
        if args.owned_armcpu:
            suites["keyboard"].append([*PY, "tests/yoga-tlmm-pinned.py",
                                       args.owned_armcpu.resolve(strict=True), "--sanitize", "--qemu"])
        if args.arm_vm_init:
            suites["board"].extend([
                [*PY, "tests/yoga-native-adt.py", core],
                [*PY, "tests/yoga-memory-window.py", core, "--arm-vm-init", args.arm_vm_init.resolve(strict=True)]])
        request = (gop / "NativeLegacyRequest.h").read_bytes().replace(b"\r\n", b"\n")
        if hashlib.sha256(request).hexdigest() != "81e89e1f40f2f1d0919567f53bc0564c650488843082693d00b9ea256cafae21":
            raise ValueError("review changed GopFramebuffer CPU writer")
        for name in ("yoga-dpu-smmu", "yoga-vig-scanout", "yoga-mdss-dma", "yoga-xr10-dense-latency", "yoga-xr10-transfer", "yoga-flush-pool",
                     "yoga-bgra-transfer",
                     "yoga-colour-plane", "yoga-scanout", "yoga-vblank", "yoga-battery",
                     "yoga-backlight", "yoga-gpu-dcvs", "yoga-cpu-dvfs", "yoga-ss0"):
            build = ["clang++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
                     "-Ipackage/yoga-usb", "-Ipackage/yoga-dpu", "-I", sql, "-I", gop,
                     f"tests/{name}.cpp", "-o", d/name]
            suites["display"].extend([
                [*build, "-fsanitize=address,undefined", "-fno-sanitize-recover=all"],
                [d/name], [*build, "-static"], ["qemu-aarch64", d/name]])
            if name == "yoga-xr10-transfer":
                suites["display"].extend([
                    [*build, "-DYOGA_TEST_UNPAIRED", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"],
                    [d/name], [*build, "-DYOGA_TEST_UNPAIRED", "-static"], ["qemu-aarch64", d/name]])
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            jobs = {name: pool.submit(run_suite, name, suite) for name, suite in suites.items()}
            failed = [name for name, job in jobs.items() if not job.result()]
    if failed:
        raise SystemExit("FAILED: " + ", ".join(failed))
    print("PASS four offline functional suites. See separate fixture leak report. No full kernel link or hardware run.")


if __name__ == "__main__":
    main()
