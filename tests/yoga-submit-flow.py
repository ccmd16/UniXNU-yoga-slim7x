#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Real compact kernel dispatch with the upstream host CP and SMMU peers."""
import os
from pathlib import Path
import runpy
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CXX = shlex.split(os.getenv("CXX", "clang++"))
CC = shlex.split(os.getenv("CC", "clang"))
FLAGS = ["-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
         "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]


def run(*args, **kwargs):
    subprocess.run(args, check=True, **kwargs)


def kernel(nm, core, tmp):
    driver = core / "drivers/Adreno740"
    suite = driver / "tests"
    kits = Path(sys.argv[3]).resolve() if len(sys.argv)==4 else core / "kits"
    smmu, pm4 = kits / "ArmSmmu4K", kits / "AdrenoPM4"
    flow = runpy.run_path(str(ROOT / "scripts/yoga_submit_manifest.py"))
    adapter = runpy.run_path(str(ROOT / "scripts/yoga_adreno_source.py"))
    staged = flow["materialize"](driver, adapter["materialize"](driver))
    units = [f"NativeAdreno{unit}.cpp" for unit in
             ("Memory", "SmmuMemory", "Vm", "Ring", "Preempt", "Submit", "Timer", "UserClient")]
    flow["stage"](driver, tmp, staged, units)
    # The upstream host fixture leaves device-lifetime pools allocated.
    # Reclaim those pools only on teardown in this throwaway host test.
    hdr = tmp / "NativeAdrenoSubmit.h"
    dtor = "~NativeAdrenoSubmit() {global_imports_.release();}"
    assert hdr.read_text().count(dtor) == 1
    hdr.write_text(hdr.read_text().replace(dtor, """~NativeAdrenoSubmit() {
        global_imports_.release();
        if(fence_tag_)IOFree(fence_tag_,sizeof(uint32_t)*FenceMap);
        if(fence_ring_)IOFree(fence_ring_,FenceMap);
        for(size_t i=0;i<jobs_.count;++i)delete jobs_.items[i];
        if(jobs_.items)IODeleteData(jobs_.items,Job *,jobs_.count);
    }"""))
    for name in ("IOKit/IOTypes.h", "IOKit/IOReturn.h", "IOKit/IOBufferMemoryDescriptor.h",
                 "IOKit/IOLib.h", "kern/task.h", "sys/resource_private.h"):
        shim = tmp / name
        shim.parent.mkdir(exist_ok=True)
        shim.write_text('#include "XnuMemoryFixture.h"\n')
    objects = []
    for source in [*sorted(smmu.glob("ArmSmmu4K*.c")), pm4 / "AdrenoPM4.c"]:
        obj = tmp / (source.stem+".o")
        run(*CC, "-std=c11", *FLAGS, "-c", source, "-o", obj)
        objects.append(obj)
    code = (suite / "test_obs3_manifest.cpp").read_text()
    code = "#pragma clang diagnostic ignored \"-Wmissing-field-initializers\"\n"+code
    code = code.replace("struct Path {", """struct Path {
        ~Path() {
            CHECK(execbuf.detach()==kIOReturnSuccess);
            CHECK(vm.detach()==kIOReturnSuccess);
            CHECK(tables.release()==kIOReturnSuccess);
        }""")
    marker = '    std::printf("PASS: test_obs3_manifest'
    assert code.count(marker) == 1
    (tmp / "test.cpp").write_text(code.replace(marker, '#include "yoga-submit-flow-flex.cpp"\n' + marker))
    binary = tmp / "flow"
    run(*CXX, "-std=c++20", *FLAGS, "-I", tmp, "-I", suite, "-I", driver, "-I", smmu,
        "-I", pm4, "-I", ROOT / "tests", tmp / "test.cpp", suite / "HostKernelHooks.cpp",
        *(tmp / unit for unit in units), *objects, "-o", binary)
    run(binary, timeout=90)
    rust = (nm / "rust/backend-xnu-adreno/src/abi.rs").read_text()
    for declaration in ("SUBMIT_MANIFEST_FLEX: u32 = 21", "SUBMIT_MANIFEST_FLEX: u32 = 64",
                        "MAX_MANIFEST_FLEX_BUFFERS: usize = 32", "MAX_MANIFEST_FLEX_ACCESSES: usize = 160",
                        "MAX_MANIFEST_FLEX_ENTRIES: usize = 168", "MAX_MANIFEST_FLEX_WIRE_BYTES: usize = 4080"):
        assert declaration in rust, declaration


def frontend(nm, tmp):
    path = Path("objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm")
    obj = tmp / path
    obj.parent.mkdir(parents=True)
    shutil.copyfile(nm / path, obj)
    adapter = runpy.run_path(str(ROOT / "tools/build-yoga-gpu-addon-ci.py"))
    flow = runpy.run_path(str(ROOT / "scripts/yoga_submit_flow.py"))
    adapter["patch_yoga_handoff"](obj)
    flow["patch"](tmp)
    text = obj.read_text()
    adapter["patch_yoga_handoff"](obj)
    flow["patch"](tmp)
    assert text == obj.read_text()
    start = text.index("struct NMV2PhysRange {")
    ranges = text[start:text.index("\n};", start)+3]
    start = text.index("static inline BOOL nm_v2_phys_range_is_unverified_host")
    end = text.index("\n}", text.index("static inline BOOL nm_v2_phys_ranges_may_overlap"))+2
    (tmp / "flow.inc").write_text(ranges + "\n" + text[start:end] + "\n" + flow["HELPERS"])
    # Run the full upstream and staged decisions on the same IOSurfaces.
    # A deferred color store can re-record a write. All five sites need
    # the attachment role, but blit/compute and depth/stencil keep defaults.
    upstream = (nm / path).read_text()
    assert "_yogaPresented" not in text
    for name, src in (("baseline", upstream), ("capture", text)):
        pos = src.index("static inline BOOL nm_v2_is_ws_linear_iosurface_write(")
        code = src[pos:src.index("\n}", pos)+2]
        (tmp / (name+".inc")).write_text(code.replace("nm_v2_is_ws_linear_iosurface_write(", name+"("))
    start = text.index("    const BOOL syncDirect = isWrite && ")
    (tmp/"sync.inc").write_text(text[start:text.index("\n",start)].replace(
        "nm_v2_is_ws_linear_iosurface_write(", "capture("))
    assert "BOOL isWrite, BOOL colorTarget = NO)" in text
    calls = [line.strip() for line in text.splitlines() if line.lstrip().startswith("nm_v2_append_texture_accesses(")]
    before = [line.strip() for line in upstream.splitlines() if line.lstrip().startswith("nm_v2_append_texture_accesses(")]
    changes = [b for a,b in zip(before,calls) if a != b]
    assert len(before) == len(calls) and changes == [
        "nm_v2_append_texture_accesses(passAccesses, colorTextures[i], writesColor, YES);",
        "nm_v2_append_texture_accesses(passAccesses, resolveTextures[i], YES, YES);",
        "nm_v2_append_texture_accesses(acc, rtex, YES, YES);",
        "nm_v2_append_texture_accesses(acc, ctex, YES, YES);",
        "nm_v2_append_texture_accesses(acc, ctex, YES, YES);",
    ]
    start = text.index("static inline uint64_t nm_v2_transient_pool_max_bo_bytes(")
    end = text.index("static inline size_t nm_v2_pending_shared_transient_max",start)
    limits = "".join(line+"\n" for line in text.splitlines()
                     if line.startswith("static constexpr uint64_t kNMV2TransientPoolMax"))
    (tmp/"pool.inc").write_text(limits + text[start:end])
    start = text.index("    const uint64_t popLimit = ")
    (tmp/"pop.inc").write_text(text[start:text.index("    if (_hasPendingSharedTransientBos",start)])
    begin = text.index(flow["ROUTE"])
    retire = text[begin:text.index("    if (needSyncRetire) {", begin)]
    assert retire.index("nm_v2_wait_fence(") < retire.index("_retireOrDeferDirectLease:") < retire.index(
        "_finalizeShadowEntriesAfterRetire:") < retire.index("_finishCommittedShadowWrites:") < retire.index(
        "nm_surface::idle.leave(ticket)") < retire.index("dispatch_semaphore_signal(ready)")
    assert retire.index("dispatch_group_async(") < retire.index("dispatch_semaphore_wait(") < retire.index(
        "_dispatchCompletion:") < retire.index("_completeWithWaitCode:result")
    assert "dispatch_async(_queue->_nmRetireLane, ^{" in retire
    assert "if (nm_surface::async_tail(wsSubmitted," in retire
    assert text.index(flow["GUARD"]) < text.index(flow["REGISTER"]) < text.index(
        "[st _acquireShadowReservationsForEntries:tailExplicitShadowSyncs") < begin
    assert "nm_surface::compositor(getprogname())" in flow["GUARD"]
    assert "if (wsX185 &&" in flow["ARM"]
    # Applications never use a worker for shadow writeback. Verify the
    # original path, including both lease ownership resets, remains intact.
    cut = "    } else if (submittedFence != 0 && st && st->_dev) {"
    def sync(src):
        i = src.index("    if (needSyncRetire) {")
        return src[i:src.index(cut,i)]
    assert sync(text).replace("            nm_surface::SubmitDelay syncWait(wsX185);\n","").replace(
        "        nm_surface::idle.leave(ticket);\n","") == sync((nm / path).read_text())
    (tmp / "retire.inc").write_text(retire)
    start = text.index("            dispatch_block_t finishDirect = ^{", begin)
    end = text.index("\n        } else {", start)
    direct = text[start:end]
    assert "if (pending)" in direct and "dispatch_group_async(_queue->_nmDispatched" in direct
    assert "if (!pending && !_nmNotification && sDirectWaitEnabled" in text
    (tmp / "direct.inc").write_text(direct)
    assert retire.index("committedDirectWriteId:committedDirectWriteId]") < retire.index("nm_surface::Notifications")
    assert "wsDirect && committedDirectWriteId && allRetired && finalRc == NM_V2_OK" in retire
    assert "_rtCallbackExecutor->enqueue(runBlock)" in text
    assert begin > text.index("    const BOOL tailCommitOk =")
    assert "nm_surface::SubmitDelay delay(isWs && _deviceState" in text
    assert text.count(flow["SUBMIT_ONLY"]) == 1
    assert retire.count("_finishCommittedShadowWrites:") == retire.count("_retireOrDeferDirectLease:") == 1
    assert retire.count("tailDirectLeaseId:0ULL") == 1
    assert retire.index("_committedDirectWriteId = 0ULL;") < retire.index("_finishCommittedShadowWrites:")
    assert retire.index("dispatch_group_async(") < retire.index("return;") < retire.index("dispatch_group_wait(")
    assert retire.index("dispatch_async(reporter") < retire.index("yoga_ws_flow") < retire.index("IOObjectRelease(port)")
    assert "st->" not in retire[retire.index("dispatch_async(reporter"):retire.index("IOObjectRelease(port)")]
    assert "self->" not in retire[retire.index("dispatch_async(reporter"):retire.index("IOObjectRelease(port)")]
    assert text.count("[self waitUntilScheduled];") == (nm / path).read_text().count("[self waitUntilScheduled];")
    for block in ("GUARD", "REGISTER", "ARM", "NOTIFY", "SUBMIT_ONLY"):
        (tmp / (block.lower()+".inc")).write_text(flow[block])
    run("clang++", "-std=c++20", "-x", "objective-c++", "-fblocks", "-fobjc-arc",
        "-fobjc-runtime=macosx-14.0", "-fsyntax-only", "-I", tmp, "-Wall", "-Wextra", "-Werror",
        ROOT / "tests/yoga-submit-flow-objc.cpp")
    test = ROOT / "tests/yoga-submit-flow.cpp"
    program = tmp / "check"
    run(*CXX, "-std=c++20", *FLAGS, "-I", tmp, "-pthread", test, "-o", program)
    run(program, timeout=15)


if __name__ == "__main__":
    nm, core = (Path(arg).resolve() for arg in sys.argv[1:3])
    with tempfile.TemporaryDirectory() as tmp:
        frontend(nm, Path(tmp))
        if "--frontend-only" not in sys.argv:
            kernel(nm, core, Path(tmp))
