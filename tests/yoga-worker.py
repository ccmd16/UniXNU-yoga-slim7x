#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the real worker, mapping lifetime and log writer with mock IOKit and USB."""
import os
from pathlib import Path
import platform
import runpy
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
usb = root / "package/yoga-usb"
read_log = runpy.run_path(str(root / "tools/read-yoga-boot-log.py"))["read_log"]
with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    for name in ("IOKit/IORegistryEntry.h", "IOKit/IOReturn.h", "IOKit/IODeviceMemory.h", "IOKit/IOLib.h",
                 "IOKit/IOBufferMemoryDescriptor.h", "IOKit/IOService.h",
                 "IOKit/IODeviceTreeSupport.h", "kern/thread.h", "kern/task.h",
                 "pexpert/pexpert.h", "libkern/c++/OSData.h", "libkern/c++/OSIterator.h",
                 "libkern/c++/OSString.h", "libkern/c++/OSBoolean.h", "libkern/c++/OSDictionary.h"):
        (work / name).parent.mkdir(parents=True, exist_ok=True)
        (work / name).touch()
    source = (usb / "YogaUsbTransport.cpp").read_text()
    source=source.replace('#include "YogaCpuDvfs.inc"', 'static void startCpuGovernor() {} extern "C" uint32_t yoga_cpu_snapshot(unsigned i) {return i ? UINT32_MAX : 3;}')
    start = source.index("    uint64_t ticks;", source.index("uint64_t xhci_now_us(void)"))
    source = source[:start] + "    return mockNowUs;\n" + source[source.index("\n}", start):]
    start = source.index('extern "C" void yoga_clock_sample(void)')
    (work / "transport.cpp").write_text(source[:start] + source[source.index("void yogaSampleReport()", start):])
    # Exercise the production display counters without kernel IOKit dependencies.
    display = (usb / "YogaDisplay.cpp").read_text()
    counters = display[display.index("uint64_t xr10FirstUs,"):display.index("bool valid(")]
    functions = display[display.index("void yoga_xr10_copy_observed("):
                        display.index("void native_legacy_retirement_observed(")]
    (work / "display-sample.cpp").write_text("""
#include "../yoga-dpu/YogaDp3Monitor.h"
#include "../yoga-display/YogaScanoutChannel.h"
namespace yoga::dpu::hamoa {
static struct {
    void sample(yoga::DisplaySample &s) const {
        s.cbMaps=7;
        s.cbFlips=80000;
        s.cbRestores=2;
        s.cbFsr=0x80000002u;
        s.cbReason=22;
        s.cbFar=0x100002000ull;
        for (auto &n:s.cbReadback) n=UINT32_MAX;
        s.cbReadback[2]=UINT32_MAX-1;
        for (auto &n:s.intf5) n=UINT32_MAX;
        for (auto &n:s.timing) n=UINT32_MAX;
        for (auto &n:s.vig) n=UINT32_MAX;
        s.intf5[0]=5;
        s.intf5[8]=15;
        s.vig[0]=4;
        s.cbRepeats=UINT32_MAX;
        s.cbUsValid=true;
        for(auto &n:s.vblank) n=UINT32_MAX;
        for(auto &n:s.pace) n=UINT32_MAX;
        for(auto &n:s.backlight) n=UINT32_MAX;
        for(auto &n:s.backlightInput) n=UINT32_MAX;
        for (auto &n:s.cbUs) n=UINT32_MAX;
        s.imports[0]=UINT32_MAX;
        s.imports[1]=5;
    }
} bootPanel;
}
namespace display_test {
static unsigned yoga_scanout_generation() { return 2; }
unsigned validated, retired, rejected, faults, vsyncs, missed;
unsigned stripedCopies=1, unstableCopies=1, scanoutGeneration=2;
unsigned fenceStats[17]={0,1,3,9,4,1,14,7,6,3,1,2,4,1,1,2,3}, planeBad;
static uint32_t mdssGate() {return 0x0c082053u;}
uint64_t planeBase,planeOffset,planePitch,planeElement;
unsigned count(unsigned &v) { return __atomic_add_fetch(&v,1u,__ATOMIC_RELAXED); }
unsigned sample(const unsigned &v) { return __atomic_load_n(&v, __ATOMIC_RELAXED); }
""" + counters + """
extern "C" {
""" + functions + """
}
}
using display_test::yoga_xr10_copy_observed;
""")
    # Both Mach-O executables must resolve the writer's GPU imports.
    # Link the same provider in both, with sampling enabled only on request.
    gpu = work / "gpu-override.cpp"
    gpu.write_text("""
#include <stdint.h>
#include <stdlib.h>
#include "YogaGpuSample.h"
extern "C" {
volatile int native_gpu_addon_stage=5, native_gpu_addon_status=0, native_gpu_addon_files=2147483647;
volatile int native_gpu_addon_failed=2147483647, native_gpu_addon_error=-1;
volatile int native_gpu_bundle_protected=2147483647, native_gpu_bundle_protect_error=-1;
}
extern "C" bool yoga_gpu_sample(yoga::GpuSample *out) {
    if (!getenv("YOGA_TEST_GPU_SAMPLE")) return false;
    for (auto &n:out->registration) n=UINT32_MAX;
    for (auto &n:out->selftest) n=UINT32_MAX;
    for (auto &n:out->plugin) n=UINT32_MAX;
    for (auto &n:out->client) n=UINT32_MAX;
    for (auto &n:out->submission) n=UINT32_MAX;
    for (auto &n:out->fence) n=UINT32_MAX;
    for (auto &n:out->recovery) n=UINT32_MAX;
    for (auto &n:out->hardware) n=UINT32_MAX;
    for (auto &n:out->power) n=UINT32_MAX;
    for (auto &n:out->oppMs) n=UINT32_MAX;
    for (auto &n:out->dcvs) n=UINT32_MAX;
    for (auto &n:out->tm) n=UINT32_MAX;
    out->registration[2] = 2;
    out->publisherReady = out->publisherSample = true;
    return true;
}
""")
    test = work / "test"
    log = work / "snapshot.bin"
    compile_host = [os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Werror",
                    "-I", str(work), "-I", str(usb), str(root / "tests/yoga-worker.cpp"), str(gpu)]
    subprocess.run([*compile_host, "-o", str(test)], check=True)
    subprocess.run([str(test), "--pending"], timeout=15, check=True)
    bot = work / "bot"
    sources = [usb / "usb_msc.c", usb / "xhci.c"]
    if platform.machine().lower() not in ("arm64", "aarch64"):
        # No hardware is present. Mask only the two ARM instruction strings.
        for src in sources:
            text = src.read_text().replace('"yield"', '""').replace('"dsb sy"', '""')
            (work / src.name).write_text(text)
        sources = [work / src.name for src in sources]
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Werror", "-I", str(usb),
                    root / "tests/yoga-worker-bot.c", *sources, "-o", bot], check=True)
    subprocess.run([bot], timeout=15, check=True)
    print("PASS: BOT timeouts preserve pending TRBs, DMA, tags and cache hits across log and journal attempts")
    # Keep keyboard overrides separate so only the second binary replaces
    # the worker's weak keyboard and input hooks.
    override = work / "kbd-override.cpp"
    override.write_text("""
#include <stdint.h>
#include <stdlib.h>
static unsigned calls;
extern "C" uint64_t yoga_battery_status() {
    return getenv("YOGA_TEST_GPU_SAMPLE") ? UINT64_MAX : 0;
}
extern "C" void yoga_ss0_sample(uint32_t *mouse) {
    if (getenv("YOGA_TEST_GPU_SAMPLE"))
        for (unsigned i=0; i<8; ++i) mouse[i]=UINT32_MAX;
}
extern "C" void yoga_battery_raw(uint32_t *out) {
    if (!getenv("YOGA_TEST_GPU_SAMPLE")) return;
    for (unsigned i=0; i<16; ++i) out[i]=UINT32_MAX;
}
extern "C" void yoga_ss0_detail(uint32_t *dma,uint32_t *hub) {
    if (!getenv("YOGA_TEST_GPU_SAMPLE")) return;
    for (unsigned i=0; i<8; ++i) dma[i]=hub[i]=UINT32_MAX;
}
extern "C" uint64_t yoga_kbd_snapshot() { if(getenv("YOGA_TEST_ATTACH")) return 0x105u; return (3ull << 32) | (getenv("YOGA_TEST_RETIRED") ? (33u | (21u << 16)) : 32u); }
extern "C" uint64_t yoga_input_pair_snapshot() {
    if(getenv("YOGA_TEST_ATTACH")) return 2ull << 32;
    return getenv("YOGA_TEST_RETIRED") ? (2ull << 32) | 17u : 0;
}
extern "C" uint32_t yoga_input_first_denial() { return 13; }
extern "C" uint64_t yoga_input_ticks() {return 65000;}
extern "C" uint64_t yoga_led_snapshot() {return 0x4000300020001ull;}
extern "C" uint32_t yoga_keyboard_capabilities() {return 31;}
extern "C" uint64_t yoga_poll_timing() {return (9ull<<48)|(533ull<<24)|23000;}
extern "C" uint64_t yoga_gesture_snapshot() {return (8ull<<48)|(33ull<<32)|(717ull<<16)|(3ull<<8)|5;}
extern "C" uint64_t yoga_keyboard_handshake() {return (2ull<<32)|0x104u;}
extern "C" uint64_t yoga_input_stage_snapshot(unsigned endpoint) {
 if(endpoint) return 0;
 return 4ull|(3ull<<14)|(2ull<<28)|(1ull<<42)|(3ull<<56)|(4ull<<58);
}
extern "C" uint64_t yoga_ptp_stage_snapshot() {
    return getenv("YOGA_TEST_RETIRED") ? 0xfffull | (1ull<<12) | (3ull<<24) |
        (4ull<<36) | (5ull<<48) | (3ull<<61) : 0;
}
extern "C" uint64_t yoga_key_edges() {
    if (getenv("YOGA_TEST_BEFORE")) return 0;
    return ((getenv("YOGA_TEST_UP") ? 3ull : 2ull) << 32) | 3;
}
extern "C" uint32_t yoga_isc_errors() { return 7; }
extern "C" uint64_t yoga_key_irq_snapshot() {return 0x10002ffff0004ull;}
extern "C" uint64_t yoga_key_tlmm_snapshot() {return (72000ull<<32)|69000ull;}
extern "C" uint64_t yoga_key_latency_snapshot() {return 0x8000700060005ull;}
extern "C" void yoga_gpu_flow(uint32_t *v) {for(int i=0;i<7;++i)v[i]=i<2?UINT32_MAX:1u;}
extern "C" uint32_t yoga_gpu_ab(void) {return UINT32_MAX;}
extern "C" uint32_t yoga_diag_status(void) {return 16777215;}
extern "C" void yoga_gpu_ws(uint32_t *v) {for(int i=0;i<13;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_wifi_link(uint32_t *v) {for(int i=0;i<8;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_wifi_country(uint32_t *v) {v[0]=v[1]=UINT32_MAX;}
extern "C" void yoga_wifi_iouc(uint32_t *v) {for(int i=0;i<8;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_wifi_requests(uint32_t *v) {for(int i=0;i<12;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_wifi_notify(uint32_t *v) {for(int i=0;i<4;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_wifi_menu(uint32_t *v) {for(int i=0;i<3;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_bt_xpc(uint32_t *v) {for(int i=0;i<4;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_wifi_access(uint32_t *v) {for(int i=0;i<4;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_wifi_path(uint32_t *v) {for(int i=0;i<4;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_wifi_ui(uint32_t *v) {for(int i=0;i<8;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_bt_host(uint32_t *v) {for(int i=0;i<8;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_bt_launch(uint32_t *v) {for(int i=0;i<8;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_wifi_errors(uint32_t *v) {for(int i=0;i<8;++i)v[i]=UINT32_MAX;}
static unsigned btAttempts;
extern "C" void yoga_bluetooth_start(void) {++btAttempts;}
extern "C" unsigned test_bt_attempts(void) {return btAttempts;}
extern "C" void yoga_wifi_detail(uint32_t *v) {for(int i=0;i<5;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_bt_detail(uint32_t *v) {for(int i=0;i<5;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_key_detail(uint32_t *v) {for(int i=0;i<8;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_wifi_sample(uint32_t *v) {for(int i=0;i<10;++i)v[i]=UINT32_MAX;}
extern "C" void yoga_bluetooth_sample(uint32_t *v) {for(int i=0;i<6;++i)v[i]=UINT32_MAX;}
extern "C" uint64_t yoga_key_poll_snapshot() {return 0x4000300020001ull;}
extern "C" uint64_t yoga_key_hold_snapshot() {
    if (getenv("YOGA_TEST_BEFORE") || getenv("YOGA_TEST_UP")) return 0;
    if (getenv("YOGA_TEST_HELD")) return 1ull | (1000ull<<16);
    if (getenv("YOGA_TEST_DOWN")) return 1ull | (999ull<<16);
    return 2ull|(480ull<<16)|(65535ull<<32)|(3ull<<48);
}
extern "C" uint64_t yoga_key_sync_snapshot() {return 6ull|(3ull<<16)|(1ull<<32)|(1ull<<48);}
extern "C" uint64_t yoga_key_attention_snapshot() {return (19ull<<48)|(1ull<<32);}
extern "C" uint64_t yoga_key_recheck_snapshot() {return (4ull<<48)|(3ull<<32)|72000;}
extern "C" uint64_t yoga_key_arm_snapshot() {return (2ull<<48)|(5ull<<32)|(8ull<<16)|1;}
extern "C" uint64_t yoga_data_health() { return (1ull << 32) | (3u<<24) | 42; }
extern "C" uint64_t yoga_data_shape() {
    return getenv("YOGA_TEST_RETIRED") ? (1432100ull<<42) | (291123ull<<21) | 123456 :
                                         (45ull<<42) | (7ull<<21) | 9;
}
extern "C" void yoga_qup0_bootstrap() { ++calls; }
extern "C" unsigned test_yoga_bootstrap_count() { return calls; }
""")
    with_keyboard = work / "test-strong-kbd"
    subprocess.run([*compile_host, "-DVERIFY_STRONG_YOGA_KBD_HOOKS", str(override),
                    "-o", str(with_keyboard)], check=True)
    lines = subprocess.check_output([str(with_keyboard), "--budget"], timeout=15,
                                    env={**os.environ, "YOGA_TEST_RETIRED": "1", "YOGA_TEST_GPU_SAMPLE": "1"})
    wide, overflow, recovered = [line for line in lines.splitlines() if line]
    assert b" wlan_notify=4294967295/4294967295/4294967295/4294967295 " in wide
    assert b" gpu_ab=4294967295 diag_bits=16777215 " in wide
    assert 4096 < len(wide) < 7168-2 and b"ykb_irq=4/65535/2/1" in wide and b"ykb_up=2 " in wide
    assert b" fb_cb_us=4294967295/" in wide and b" gpu_power=4294967295/" in wide
    assert b" tick=18446744073709551615 " in wide and b" fmt=5 " in wide
    assert b" wlan_cc=4294967295/4294967295 " in wide
    assert wide.endswith(b" usb_ss1_ped=16") and recovered.endswith(b" usb_ss1_ped=16")
    assert overflow.endswith(b" tick=61 record_omitted=1") and b"report=" not in overflow
    summarize = runpy.run_path(str(root / "tools/yoga-native-io-summary.py"))["summarize"]
    assert summarize(wide+b"\n")["keyboard"]["up"] == 2
    decoded = summarize(wide+b"\n")
    assert decoded["adreno"]["compositor"]["dock_last_error"]==2**32-1
    assert decoded["wifi"]["link"]["power_events"]==0xffffff
    assert decoded["wifi"]["access"]["scan_denied"]==2**32-1
    assert decoded["wifi"]["errors"]["disconnects"]==2**32-1
    assert decoded["wifi"]["requests"]["set_calls"] == 2**23-1
    assert decoded["wifi"]["transport"]["wire_sets"] == 2**32-1
    assert decoded["wifi"]["menu"]["cache_posts_mod16777216"] == 2**24-1
    assert decoded["bluetooth"]["host"]["xpc"]["peer"]["count"] == 65535
    assert decoded["bluetooth"]["host"]["launch"]["bootstrap_stock"]["code"]==65535
    assert decoded["adreno"]["flow"]["manifest_ok"]==decoded["wifi"]["path"]["caps_reads"]==2**32-1
    assert decoded["adreno"]["flow"]["fragment_wide_geometry"]==1
    assert decoded["adreno"]["dcvs"]["changes"] == 2**32-1
    assert decoded["adreno"]["tm"]["rejected"] == 2**32-1
    assert decoded["battery"]["raw"]["deciK"] == 2**32-1
    assert decoded["mouse"]["dma"]["actual"] == decoded["mouse"]["hub"]["flags"] == 2**32-1
    assert decoded["display"]["vblank"]["irqs"] == 2**32-1
    assert decoded["display"]["backlight_input"]["gated"]==2**32-1
    assert decoded["keyboard"]["latency"]["max_wake_us"]==5 and decoded["keyboard"]["latency"]["samples"]==8
    assert decoded["wifi"]["stage"]==decoded["bluetooth"]["stage"]==2**32-1
    assert decoded["wifi"]["station"]["bss_count"]==decoded["bluetooth"]["uart"]["fifo"]==2**32-1
    assert decoded["bluetooth"]["host"]["rejected_opcode"]==decoded["wifi"]["ui"]["expired"]==2**32-1
    assert decoded["keyboard"]["work"]["max_hid_us"]==2**32-1 and "interaction" in decoded
    assert decoded["cpu"]["stage"]==3 and decoded["adreno"]["ack_ms"]["1250"]==2**32-1
    assert decoded["display"]["backlight"]["maximum"] == 2**32-1
    halt = summarize(wide+b"\n"+subprocess.check_output([str(with_keyboard),"--halt"]))["shutdown"]
    assert halt["timeout"] and halt["completed"][0]["us"]==15
    assert [(e["op"],e["target"]) for e in halt["outstanding"]]==[("ack","FakePanel"),("driver","USB")]
    assert decoded["display"]["intf5"]["frame_advanced"] and decoded["display"]["intf5"]["phase_name"] == "Ready"
    assert decoded["display"]["timing"]["hs"] == 2**32-1
    assert decoded["display"]["timing"]["vs"] == 2**32-1
    assert decoded["display"]["vig"]["stage_name"] == "Latch" and decoded["display"]["cb4"]["repeats"] == 2**32-1
    assert decoded["display"]["cb4"]["readback"] == dict(offset=2**32-1, expected=2**32-1,
                                                         actual=2**32-2, mask=2**32-1)
    assert decoded["adreno"]["registration"]["service_registered"]
    assert decoded["adreno"]["recovery"]["last_fsynr0"] == 2**32-1
    assert decoded["adreno"]["addon"]["stage"] == 5 and decoded["adreno"]["addon"]["protect_error"] == -1
    assert summarize(wide+b"\n"+overflow+b"\n")["keyboard"]["up"] is None
    assert summarize(lines)["display"]["mdss"]["names"]["dma"] == "NotIdentity"
    print(f"PASS: {len(wide)+2}-byte heartbeat with complete tail, reentry, overflow and recovery")
    for case in ("off","not-one","input","critical","bad-id","header","io-off",
                 "io-first","io-second","crc","ok"):
        out = subprocess.check_output([str(with_keyboard),"--boot",case],timeout=15)
        assert (b"could not read snapshot payload" in out) == case.startswith("io-")
    print("PASS: boot service gates, no extra probes without logs, unreadable snapshots inhibit writes, CRC peer recovery")
    strong_log = work / "kbd-snapshot.bin"
    subprocess.run([str(with_keyboard), str(strong_log), "0"], timeout=15, check=True,
                   capture_output=True)
    _, _, strong = read_log(strong_log.read_bytes())
    assert b" fb_keys=0/0/0/0/0/0/0/0/3/1 " in strong  # inconsistent count
    assert b" ykb_state=32 ykb_frames=3" in strong and b" ykb_why=" not in strong
    assert b" ykb_down=3 ykb_up=2" in strong
    assert b"yinput_ticks=65000" in strong
    assert b"ykb_led=1/2/3/4 ykb_caps=31 ypoll_us=23000/533/9 ytp_evt=5/3/717/33/8 " in strong
    assert b"ykb_init=4 ykb_ack=1 ykb_init_rc=0 ykb_open=2" in strong
    assert b" ykb_obs=4/3/2/1/3/4 " in strong and b"ytp_obs=" not in strong
    assert b"ytp_ptp=" not in strong
    assert b"ykb_sync=6/3/1/1" in strong
    assert b" ykb_hold=2/480/65535/3 " in strong
    for index, state in enumerate(("BEFORE", "UP", "DOWN", "HELD")):
        sample = work / (state + ".bin")
        subprocess.run([str(with_keyboard), str(sample), "0"], timeout=15, check=True,
                       env={**os.environ, "YOGA_TEST_" + state: "1"}, capture_output=True)
        _, _, packet = read_log(sample.read_bytes())
        counts = [b"0/0"] * 5
        counts[index] = b"3/1"
        assert b" fb_keys=" + b"/".join(counts) + b" " in packet
    assert b"ykb_cancel=1 ykb_empty=2 ykb_invalid=3 ykb_filtered=4 ykb_cancel_stage=0/0/1 ykb_tail=19 " in strong
    assert b" fb_flip=0/0/0/0/0 " in strong
    assert b" fb_native=0/0/0/0/0/0 " in strong
    assert b" gpu_sw=9/4/1 " in strong
    assert b" gpu_guard=14/7/6/3/1 " in strong
    assert b" ykb_irq=4/65535/2/1 " in strong
    assert b" fb_cb4=7/80000/2/2147483650/22/4294975488 " in strong
    assert b" fb_dp3=0/0/0/0/0 " in strong
    assert b" fb_mdss=17/14/8/0 " in strong
    assert f" fb_gate={0x0c082053} xr10_retry=2/4/1 ".encode() in strong
    assert b" gpu_move=1/2/3 " in strong
    assert b" ykb_tlmm=69000/72000/3/4 " in strong
    assert b" ykb_arm=1/0/8/5/2 " in strong
    parsed = summarize(strong)
    assert parsed["display"]["imports"]["reason_name"] == "Segment"
    assert parsed["display"]["source"] == dict(format=0x62336138, planes=2, fourcc="b3a8")
    assert parsed["display"]["cb4"]["cbFar"] == 0x100002000
    assert parsed["display"]["cb4"]["reason_name"] == "Fault"
    assert parsed["keyboard"]["tlmm"]["irqs"] == 69000
    assert parsed["keyboard"]["tlmm"]["exit_name"] == "Storm"
    assert parsed["keyboard"]["arm"]["storm"] and not parsed["keyboard"]["arm"]["fault"]
    assert parsed["keyboard"]["led"]["deferred"] == 4
    assert b"root_err=0 ram_err=0 isc_err=7" in strong
    assert b" data_pages=42 data_reason=3 data_short=1" in strong
    assert b" data_shape=9/7/45 " in strong
    older, _, _ = read_log(strong_log.read_bytes(), previous=True)
    assert older < read_log(strong_log.read_bytes())[0]
    failed = work / "pointer-probe.bin"
    subprocess.run([str(with_keyboard),str(failed),"0"],timeout=15,check=True,
                   capture_output=True,env={**os.environ,"YOGA_TEST_ATTACH":"1"})
    _, _, failed_payload = read_log(failed.read_bytes())
    assert b" ykb_state=261 ykb_frames=0 ytp_frames=0 yinput_endpoint=2 yinput_denial=13" in failed_payload
    assert b" ykb_why=" not in failed_payload
    stopped = work / "kbd-retired.bin"
    subprocess.run([str(with_keyboard), str(stopped), "0"], timeout=15, check=True,
                   capture_output=True, env={**os.environ, "YOGA_TEST_RETIRED": "1", "YOGA_TEST_GPU_SAMPLE": "1"})
    _, _, history = read_log(stopped.read_bytes())
    assert len(history) > 256 * 1024 and b"record_omitted=" not in history
    tail = summarize(history)
    assert tail["tick"] == 240 and tail["mouse"]["hub"]["flags"] == 2**32-1
    assert tail["adreno"]["tm"]["accepted"] == tail["battery"]["raw"]["cycles"] == 2**32-1
    assert b" ytp_frames=" not in strong and b" yinput_denial=" not in strong
    assert b" ykb_state=33 ykb_frames=3 ytp_frames=17 yinput_endpoint=2 ykb_why=21 yinput_denial=13" in history
    assert b" ytp_ptp=4095/1/3/4/5/0 ytp_sw=3 " in history
    assert b" data_shape=123456/291123/1432100 " in history
    no_sample = os.environ.copy()
    no_sample.pop("YOGA_TEST_GPU_SAMPLE", None)
    for mode, expected in enumerate((None, b"hid=map_failed", b"hid=read_failed hid_esr=101",
                                     b"hid_fifo_disable=5 hid_check=fifo_disabled hid_reg=100 hid_raw=5",
                                     b"hid_fifo_disable=0 hid_check=idle",
                                     b"hid_check=packing hid_reg=648 hid_raw=187",
                                     b"hid_check=active hid_reg=64 hid_raw=1",
                                     b"hid_check=access hid_reg=596 hid_raw=0 hid_esr=101",
                                     b"hid=clock_unsafe hid_gcc_reg=335904",
                                     b"hid_lab=owner_unproven hid_irqmask=0 hid_scl=5255192 hid_ios=3",
                                     b"hid_lab=irq_enabled hid_irqmask=8",
                                     b"hid_lab=scl_unset hid_irqmask=0 hid_scl=0",
                                     b"hid_lab=line_low hid_irqmask=0 hid_scl=5255192 hid_ios=1",
                                     b"hid_lab=read_fault hid_lab_reg=1556 hid_esr=101",
                                     None, b"hid_lab=base_gate")):
        output = subprocess.check_output([str(test), str(log), str(mode)], timeout=15, env=no_sample)
        assert b"Yoga sampler: report=46 complete" in output
        _, _, text = read_log(log.read_bytes())
        early = next(row for row in text.splitlines() if b"Yoga writer: tick=5 " in row)
        assert b" gpu_addon=5/" in early
        assert b" gpu_reg=" not in text and b" gpu_submit=" not in text
        assert b" ykb_state=" not in text and b" ykb_frames=" not in text
        assert b" ykb_tlmm=" not in text
        assert b" data_shape=" not in text
        assert b"ykb_obs=" not in text and b"ytp_obs=" not in text
        assert (expected in early) if expected else (b" hid=" not in text)
        if mode < 9 or mode == 14:
            assert b" hid_lab=" not in text
        if mode >= 4:
            assert b"usb_census_report=1 usb_xhci=1 usb_host_device=3 usb_hub=1 usb_hid=1 hid_total=2" in early
        else:
            assert b"usb_xhci=" not in text
        assert b"xr10_copies=3 xr10_first_us=100 xr10_last_copy_ticks=192 xr10_last_stored=4" in early
        assert b"xr10_total_ticks=640193 xr10_changed=2 xr10_over_budget=1" in early
        assert b"xr10_map_ticks=15 xr10_flush_ticks=39" in early
        assert b"xr10_path_slow=2 xr10_spared=10838016 xr10_raw=1" in early
        assert b"fb_valid=4 fb_retired=3 fb_rejected=1 fb_faults=2 fb_vsync=60 fb_late=5" in early
        assert b"xr10_striped=1 xr10_unstable=1 p0_base=32 p0_offset=4096 p0_pitch=12288 p0_elem=4 p0_bad=1 fb_gen=2" in early
        assert b"gpu_wait=1 gpu_ready=3 gpu_na=0" in early
        assert b"gpu_us=30709/20999/1 fb_us=58434/1 fb_clk=0/0 fb_gap=1/1/0/0 fb_pulse=1/1" in early
        # This 34 ms white flash is outside the sustained 150..850 ms window.
        assert b" fb_wash=3/1/1/1/0 " in early
        assert b" fb_keys=0/0/0/0/0/0/0/0/3/1 " in early  # no live owner
        assert b" gpu_wake=1/2/1/1 " in early and b" ykb_hold=" not in early
    data = bytearray(log.read_bytes())
    seq, panic, text = read_log(data)
    assert (seq, panic) == (146, 1) and b"Yoga first panic: host sample" in text
    data[515 * 4096] ^= 1
    try:
        read_log(data, previous=True)
    except ValueError:
        pass
    else:
        raise AssertionError("corrupt previous slot accepted")
    seq, panic, text = read_log(data)
    assert (seq, panic) == (145, 0)
    assert b"Yoga writer: tick=94 report=46 phase=11" in text
    assert b"xr10_total_ticks=640193 xr10_changed=2 xr10_over_budget=1" in text
    assert b"xr10_first_us=100" in text
    assert b"Yoga writer: tick=240 report=46 phase=11 aks_paced=23 missed=0 prev_save_us=0" in text
    for tick, stage in [(90,0), (94,1), (112,2), (240,3)]:
        row = next(x for x in text.splitlines() if f"Yoga writer: tick={tick} ".encode() in x)
        assert f"critical_pid={173 if stage else 0} critical_stage={stage}".encode() in row
    print("PASS: early and stalled writer, XR10 budgets, GENI guarded readiness, USB census cadence, panic retry and CRC recovery")
