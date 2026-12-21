#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the pinned Adreno740 queue, VM and CP/SMMU fixture with Yoga's display query.

Use an ARM64 host with Clang, or an ARM64 cross compiler and QEMU. The driver
contains real ARM barriers. Only IOKit, the IRQ worker and register peers are
doubles. No firmware, device access or checkout modifications.
"""
import argparse
from collections import Counter
import re
from hashlib import sha256
import os
from pathlib import Path
import runpy
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ADAPTER = runpy.run_path(str(ROOT / "scripts/yoga_adreno_source.py"))


def once(text, anchor, extra):
    if text.count(anchor) != 1:
        raise ValueError("Adreno740 host test changed: " + anchor)
    return text.replace(anchor, anchor + "\n" + extra)


def fixture(driver, staged, original):
    text = (driver / "tests/test_submit.cpp").read_text(encoding="utf-8")
    if sha256(text.encode()).hexdigest() != "21042ed7d4d701ff4b7474c1878240a73b94da473adfe0f1ede54493c243298f":
        raise ValueError("Review changed Adreno740 submit fixture")
    # The same query used by native GopFramebuffer. Compile the production
    # board bridge and upstream hardware query in the same translation unit.
    hw = staged[staged.index('extern "C" bool native_adreno_fences_detail('):
                staged.index('extern "C" bool native_adreno_fences(')]
    bridge = staged[staged.index('#line 1 "YogaAdrenoRetirement.inc"'):]
    variables = staged[staged.index('#include "YogaGpuSample.h"'):
                       staged.index("/* The plugin's telemetry table")]
    hooks = r'''
using thread_call_t = unsigned *;
static unsigned queued;
static IOLock gate{}, wake{};
static struct {
    bool published;
    IOLock *lock;
    NativeAdrenoSubmit *submit;
    NativeAdrenoRing *ring;
    IOLock *wake_lock;
    thread_call_t fence_call;
    bool retire_in_flight;
    uint32_t fault_epoch;
} g{};
static uint32_t native_adreno_recovery[8], native_adreno_recovery_fault[5];
static bool IOLockTryLock(IOLock *p) {
    if (p->held) return false;
    IOLockLock(p);
    return true;
}
static void thread_call_enter(thread_call_t call) {
    CHECK(!gate.held && call==&queued);
    ++*call;
}
''' + variables + hw + bridge + r'''
#line 1 "yoga-adreno-retire-hooks"
static void connectDisplay(Path &p) {
    queued=0;
    g={true,&gate,&p.submit,&p.ring,&wake,&queued,false,0};
}
static void snapshot(uint32_t submitted, uint32_t retired) {
    uint32_t s=~0u,r=~0u,e=~0u,f=~0u;
    CHECK(yoga_adreno_retirement(&s,&r,&e,&f));
    CHECK(!gate.held && s==submitted && r==retired);
    CHECK(e==g.submit->recoveryEpoch() && f==g.fault_epoch);
    const auto kicks=queued;
    uint32_t words[4]{};
    uint64_t generation=~0ull;
    CHECK(yoga_adreno_capture(nullptr,words,&generation) && !generation);
    CHECK(!gate.held && words[0]==s && words[1]==r && words[2]==e && words[3]==f);
    const uint64_t unknown[]={0x710000,0x712000,0x713000,16384};
    CHECK(yoga_adreno_capture(unknown,words,&generation));
    CHECK(!gate.held && !uint32_t(generation) && generation>>32);
    CHECK(!yoga_adreno_capture(unknown,nullptr,&generation));
    CHECK(!yoga_adreno_capture(unknown,words,nullptr));
    CHECK(kicks==queued);
}
static void writerSample() {
    yogaPluginMilestones=15; yogaWindowServerMilestones=7; yogaPluginNameReads=3;
    yogaMounts=5; yogaMountRefusals=4; yogaWaits=6; yogaWaitErrors=1;
    yogaAccepted=12; yogaRejected=3; yogaLastFence=0xdead; yogaLastSubmitStatus=0x123;
    yogaWindowServerAccepted=9;
    native_adreno_recovery[0]=4; native_adreno_recovery[4]=77;
    native_adreno_recovery_fault[0]=2; native_adreno_recovery_fault[1]=0x80000002;
    native_adreno_recovery_fault[4]=25;
    yoga::GpuSample ready{};
    yoga_adreno_sample(&ready);
    CHECK(ready.publisherReady && ready.publisherSample && !gate.held);
    CHECK(ready.plugin[0]==15 && ready.plugin[1]==7 && ready.plugin[2]==3);
    CHECK(ready.client[0]==5 && ready.client[1]==4 && ready.client[2]==6 && ready.client[3]==1);
    CHECK(ready.submission[0]==12 && ready.submission[1]==3 &&
          ready.submission[2]==0xdead && ready.submission[3]==0x123 && ready.submission[4]==9);
    CHECK(ready.fence[0]==3 && ready.fence[1]==1 && ready.fence[2]==1 &&
          ready.fence[3]==1 && ready.fence[4]==1);
    CHECK(ready.recovery[0]==4 && ready.recovery[4]==77 && ready.recovery[5]==2 &&
          ready.recovery[6]==0x80000002 && ready.recovery[7]==25);
    IOLockLock(&gate);
    yoga::GpuSample busy{};
    yoga_adreno_sample(&busy);
    CHECK(busy.publisherReady && !busy.publisherSample && gate.held && busy.client[0]==5);
    IOLockUnlock(&gate);
    CHECK(!queued);
    std::puts("PASS Yoga durable GPU sample, completion, faults and lock contention");
}
static void unavailable() {
    uint32_t s=4,r=3,e=2,f=1;
    CHECK(!yoga_adreno_retirement(&s,&r,&e,&f));
    CHECK(s==4 && r==3 && e==2 && f==1);
    uint32_t words[4]={4,3,2,1};
    uint64_t generation=0xbeef;
    CHECK(!yoga_adreno_capture(nullptr,words,&generation));
    CHECK(words[0]==4 && words[1]==3 && words[2]==2 && words[3]==1 && generation==0xbeef);
}
'''
    if original:
        return once(text, "CHECK(p.submit.outstanding()==0 && p.submit.stats().completed==1);", r'''
        uint32_t is,rt,swIs,swRt,rr[2];
        CHECK(p.submit.fenceProgress(&is,&rt));
        CHECK(p.submit.softwareFenceStatus(&swIs,&swRt,rr));
        CHECK(is==1 && rt==1 && swIs==0 && swRt==0 && rr[0]==1);
        std::puts("PASS reproduced pinned single ring: HW 1/1, SW 0/0, per-ring 1");
''')
    text = text.replace("int main()", hooks + '\n#line 137 "test_submit.cpp"\nint main()')
    text = once(text, "CHECK(p.submit.outstanding()==0 && p.submit.stats().completed==1);",
                "connectDisplay(p); snapshot(1,1); writerSample();")
    text = once(text, "CHECK(p.submit.wait(3,&ringclock,1000)==kIOReturnSuccess);\n        native_adreno_audit_mode=0;", r'''
        connectDisplay(p);
        // Restart at either side of the modular boundary. This exercises
        // the snapshot arithmetic only. Fence zero is reserved by wait().
        for (uint32_t at : {0x7fffffffu,0x80000000u,0xfffffffeu,0xffffffffu,1u}) {
            CHECK(p.ring.restart(at)==kIOReturnSuccess);
            uint32_t sent=0,done=0;
            CHECK(native_adreno_fences_detail(&sent,&done,nullptr) && sent==at && done==at);
            snapshot(at,at);
        }
        CHECK(!queued);
''')
    text = once(text, "CHECK(!fence && p.submit.poisoned() && p.ring.poisoned());",
                "connectDisplay(p); unavailable();")
    text = once(text, "const uint32_t refs=p.object.deviceReferences();", r'''
        connectDisplay(p);
        const auto initialEpoch=p.submit.recoveryEpoch();
        snapshot(3,0);
        CHECK(!queued);
''')
    text = once(text, "CHECK(p.submit.stats().restarts==1);", r'''
        // Publish increments fault_epoch for a guilty job. A skipped job
        // can be inside the new prefix, so the consumer must compare epochs.
        if (result.guilty) ++g.fault_epoch;
        CHECK(g.fault_epoch==1 && initialEpoch!=p.submit.recoveryEpoch());
        snapshot(3,1);
''')
    text = once(text, "CHECK(sub == lfB && gret == hfA - 1 && rret[0] == hfA - 1 && rret[1] == lfB);",
                "connectDisplay(p); snapshot(lfB,hfA-1);")
    text = once(text, "CHECK(sub == lfB && gret == lfB && rret[0] == hfA && rret[1] == lfB);",
                "snapshot(lfB,lfB);")
    text = once(text, "CHECK(p.submit.submit(&p.vm, &sb, 1, 1, &f1, &ringclock, &mf) == kIOReturnSuccess && f1 == 1);", r'''
        connectDisplay(p);
        CHECK(imp.spanCount() && imp.bytes()==8192);
        const auto &tail=imp.spans()[imp.spanCount()-1];
        CHECK(tail.bytes>=4096);
        const uint64_t last=tail.physical+tail.bytes-4096;
        // An 8 KiB import's middle and last pages coincide.
        uint64_t key[]={imp.spans()[0].physical,last,last,imp.bytes()};
        uint32_t observed[4]{};
        uint64_t gen1=0,gen2=0;
        CHECK(yoga_adreno_capture(key,observed,&gen1) && observed[0]==f1 && !observed[1]);
        CHECK((gen1>>32) && uint32_t(gen1)==1);
''')
    text = once(text, "CHECK(p.submit.outstanding() == 2); /* f1 deferred because it needs dc civac */", r'''
        CHECK(yoga_adreno_capture(key,observed,&gen2) && observed[0]==f2 && gen2==gen1);
        connectDisplay(p);
        uint32_t hs=0,hr=0,detail[3]={};
        CHECK(!yoga_adreno_retirement(&hs,&hr,nullptr,&detail[2]));
        g.published=false; unavailable(); g.published=true;
        IOLockLock(g.lock); unavailable(); CHECK(gate.held); IOLockUnlock(g.lock);
        CHECK(native_adreno_fences_detail(&hs,&hr,detail) && hs==f2 && hr==f1);
        g.fence_call=nullptr;
        CHECK(!yoga_adreno_retirement(&hs,&hr,&detail[0],&detail[1]));
        uint32_t prefix[4]{};
        uint64_t generation=1;
        CHECK(yoga_adreno_capture(nullptr,prefix,&generation) && !generation);
        CHECK(prefix[0]==f2 && !prefix[1] && !queued);
        g.fence_call=&queued;
        snapshot(f2,0);
        CHECK(queued==1); // CP ahead, no interrupt delivered
''')
    text = once(text, "/* Invariants while unlocked in Phase 1.5 (Findings #1, #2): */", r'''
        // Actual fencePass drops g.lock here. CP has finished both jobs.
        // The first imported mapping is still awaiting CPU cache maintenance.
        g.retire_in_flight=true;
        CHECK(native_adreno_fences_detail(&hs,&hr,detail) && hs==f2 && hr==f2);
        snapshot(f2,0);
        CHECK(queued==1 && fixture.physical_calls==phys_before);
''')
    text = once(text, "CHECK(fixture.physical_calls > phys_before);", "snapshot(f2,0);")
    text = once(text, "CHECK(p.submit.finishRetireCompleted(batch) == kIOReturnSuccess);", r'''
        g.retire_in_flight=false;
        snapshot(f2,f1);
''')
    text = once(text, "CHECK(p.submit.softwareFenceStatus(&sub, &gret, rret) && rret[0] == f2);", r'''
        snapshot(f2,f2);
        std::puts("PASS Yoga HW=2 / software=0 during acquire, then software=1,2; lock, poison, recovery and lost IRQ");
''')
    text = once(text, "CHECK(p.submit.outstanding() == 64); /* all 64 deferred */", r'''
        CHECK(yoga_adreno_capture(key,observed,&gen2));
        CHECK(gen2==gen1+64 && observed[0]==f3+64 && observed[1]==f3 && !gate.held);
        std::puts("PASS imported surface generation 1 -> 1 after read -> 65 after 64 writes before CPU retirement");
''')
    return text


def leak_signature(err):
    # Pinned test_submit leaves some test objects live on exit.
    # Compare allocation profiles, including indirect allocations, on this host.
    groups = Counter()
    pattern = r'^(Direct|Indirect) leak of (\d+) byte\(s\) in (\d+) object\(s\) allocated from:\n((?: +#\d+ .*\n)+)'
    for kind, size, count, stack in re.findall(pattern, err, re.M):
        funcs = [s.split(" in ", 1)[-1].split(" ", 1)[0].split("(", 1)[0]
                 for s in stack.splitlines()[1:4]]
        if not funcs or any(not f for f in funcs):
            raise AssertionError("need symbolized allocations")
        key = (kind, tuple(funcs), int(size), int(count))
        groups[key] += 1
    return groups

def verify_profile(result, marker):
    # Keep plain SANITIZE=1 runs strict. Only the explicitly comparative
    # run accepts the pinned fixture's existing, separately reported leaks.
    if marker not in result.stdout or "PASS: 1 execbuf submission" not in result.stdout:
        raise AssertionError("fixture did not run to completion\n" + result.stderr[:1000])
    if not result.returncode and not result.stderr.strip():
        return Counter()
    groups = leak_signature(result.stderr)
    if (result.returncode != 1 or result.stderr.count("ERROR:") != 1 or
        "ERROR: LeakSanitizer: detected memory leaks" not in result.stderr or
        "runtime error:" in result.stderr or
        "SUMMARY: AddressSanitizer: 2621832 byte(s) leaked in 644 allocation(s)." not in result.stderr or
        sum(n*k[2] for k,n in groups.items()) != 2621832 or sum(n*k[3] for k,n in groups.items()) != 644):
        raise AssertionError("unexpected test or sanitizer failure\n" + result.stderr[:1200])
    return groups


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tree", type=Path)
    parser.add_argument("--kits", type=Path, help="directory holding the pinned ArmSmmu4K and AdrenoPM4")
    parser.add_argument("--original", action="store_true", help="reproduce the original single-ring defect")
    parser.add_argument("--compare-fixture", action="store_true",
                        help="run unmodified Submit too and compare pinned LeakSanitizer findings")
    args = parser.parse_args()
    if args.original and args.compare_fixture:
        parser.error("Select either the single original run or the comparison")
    driver = args.tree / "drivers/Adreno740"
    suites = driver / "tests"
    kits = args.kits or args.tree / "kits"
    smmu, pm4 = kits / "ArmSmmu4K", kits / "AdrenoPM4"
    cc = shlex.split(os.environ.get("CC", "clang"))
    cxx = shlex.split(os.environ.get("CXX", "clang++"))
    flags = ["-O1", "-g", "-fno-omit-frame-pointer"]
    if os.environ.get("SANITIZE") == "1":
        flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    with tempfile.TemporaryDirectory() as temp:
        work = Path(temp)
        query = ADAPTER["materialize"](driver)
        target = work / "retire.cpp"
        drift = work / "drift"
        drift.mkdir()
        for name in ADAPTER["PINS"]:
            (drift / name).write_text((driver / name).read_text() + "// drift\n")
            try:
                ADAPTER["materialize"](drift)
            except ValueError as exc:
                assert name in str(exc)
            else:
                raise AssertionError("accepted changed " + name)
            (drift / name).write_text((driver / name).read_text())
        assert ADAPTER["materialize"](drift) == query
        submit = work / "NativeAdrenoSubmit.cpp"
        submit.write_text(query[submit.name])
        # Use the upstream XnuMemoryFixture.h shims as in check-turnip-darwin-host.py.
        for name in ("IOKit/IOTypes.h", "IOKit/IOReturn.h", "IOKit/IOBufferMemoryDescriptor.h",
                     "IOKit/IOLib.h", "kern/task.h"):
            header = work / name
            header.parent.mkdir(exist_ok=True)
            header.write_text('#include "XnuMemoryFixture.h"\n')
        objects = []
        for source in sorted(smmu.glob("ArmSmmu4K*.c")) + [pm4 / "AdrenoPM4.c"]:
            obj = work / (source.stem + ".o")
            subprocess.run([*cc, "-std=c11", *flags, "-c", source, "-o", obj], check=True)
            objects.append(obj)
        units = ("Memory", "SmmuMemory", "Vm", "Ring", "Preempt")
        binary = work / "test-retirement"
        baseline = None
        for original in ((True, False) if args.compare_fixture else (args.original,)):
            source = fixture(driver, query["NativeAdrenoPublish.cpp"], original)
            source = once(source, "int main()\n{", "    std::setvbuf(stdout,nullptr,_IONBF,0);")
            target.write_text(source, encoding="utf-8")
            subprocess.run([*cxx, "-std=c++20", *flags, "-I", work, "-I", suites, "-I", driver,
                            "-I", smmu, "-I", pm4, "-I", ROOT / "package/yoga-usb",
                            target, suites / "HostKernelHooks.cpp",
                            *(driver / f"NativeAdreno{unit}.cpp" for unit in units),
                            driver / submit.name if original else submit, *objects, "-o", binary],
                           check=True)
            result = subprocess.run([*shlex.split(os.environ.get("RUNNER", "")), binary],
                                    text=True, stdout=subprocess.PIPE, timeout=90,
                                    stderr=subprocess.PIPE if args.compare_fixture else None)
            marker = "PASS reproduced" if original else "PASS Yoga HW=2"
            print(result.stdout, end="")
            if not args.compare_fixture:
                result.check_returncode()
                if marker not in result.stdout:
                    raise AssertionError("retirement fixture was not reached")
                continue
            groups = verify_profile(result, marker)
            if original:
                baseline = groups
            elif groups != baseline:
                raise AssertionError(f"different allocation sites: {groups-baseline} vs {baseline-groups}")
            elif groups:
                print("KNOWN LEAK: upstream and patched test_submit each retain 2621832 bytes in "
                      "644 allocations with the same allocation profile. This is not a clean leak check.")



if __name__ == "__main__":
    main()
