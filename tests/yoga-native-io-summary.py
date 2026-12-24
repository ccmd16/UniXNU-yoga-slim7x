#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Synthetic heartbeats and CRC snapshots only. No device or boot media needed."""
import json
from pathlib import Path
from runpy import run_path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import zlib

tools = Path(__file__).resolve().parents[1] / "tools"
cli = tools / "yoga-native-io-summary.py"
summary = run_path(str(cli))["summarize"]
reader = run_path(str(tools / "read-yoga-boot-log.py"))


def beat(tick, fields, stamp=None):
    return f"[{tick*2000000 if stamp is None else stamp}us] Yoga writer: tick={tick} {fields}\n".encode()


def kbd(irq, edges="ykb_down=4 ykb_up=4", hold="0/0/84/0"):
    return f"ykb_state=32 ykb_frames=9 ykb_irq={irq} {edges} ykb_hold={hold}"


def screen(flips, copies, gen=3):
    return (f"fb_gen={gen} fb_mdss=18/0/0/0 fb_dp3=12/91/89960/140/0 "
            f"fb_flip={flips} gpu_ready=30 gpu_wait=7 gpu_na=2 gpu_sw=4/1/2 "
            f"xr10_copies={copies} xr10_changed=2")


a = beat(60, kbd("1/5/4/0", "ykb_down=4 ykb_up=3", "1/33/72/0") + " " +
         screen("1/2/2/0/0", 7))
b = beat(61, kbd("1/6/5/0") + " " + screen("1/16/15/0/0", 7) +
         " ytp_evt=5/3/20/2/1 ykb_sync=3/2/0/1 unrelated=PRIVATE_USAGE")
result = summary(b"PRIVATE_ID\n" + a + b)
assert result["keyboard"]["irq"]["path"] == "irq_reports"
assert result["keyboard"]["balance"] == "balanced" and result["keyboard"]["sync"]["released"] == 1
assert result["display"]["dp3"]["measured_milli_hz"] == 89960
assert result["interval"]["release_observed_balanced_at_end"]
assert result["interval"]["activity"] == "flip_confirmed"
assert result["interval"]["fb_flip"]["confirmed"] == 13
assert "native_cost" not in result["display"]  # pre-timing logs
assert "clock_gate" not in result["display"] and "recheck" not in result["keyboard"]
gate = 0x0c082053 | (8 << 20)
new = summary(beat(65, f"fb_gate={gate} fb_clk=60/16 ykb_recheck=16/5/3/11/88 "
                   "ykb_cancel_stage=11/0/28 ykb_tail=12 xr10_retry=2/4/1 gpu_move=3/6/1 fb_dp3=0/0/0/0/0"))
assert new["display"]["movement"] == dict(writer=3, global_epoch=6, unidentified_prefix=1)
assert new["display"]["clock_gate"] == dict(gate="GccHfAxi", reason="Halted", retries=0,
    high_nibble=2, enable_bits=0, hwcg_seen=False, fsm_on_seen=True, reserved_slots=False,
    first_dp3_issue="Clock")
assert new["display"]["timer"]["configured_hz"] == 60 and new["display"]["dp3"]["measured_milli_hz"] is None
assert new["display"]["retry"]["damage_retained"] == 4
assert new["keyboard"]["recheck"]["exit_name"] == "CommitFailed"
assert "arm" not in new["keyboard"]
assert summary(beat(65, "ykb_arm=15/10/8/5/2"))["keyboard"]["arm"] == dict(
    stage=15, cause=10, attempts=8, ok=5, drain=2, stage_name="AckLevel", cause_name="Sticky")
assert new["keyboard"]["recheck"]["commands"] == 5 and new["keyboard"]["frames"] is None
assert new["counters"]["ykb_cancel_stage"] == (11, 0, 28)
assert summary(beat(65, "fb_gate=0"))["display"]["clock_gate"] == dict(reserved_slots=None, first_dp3_issue=None)
assert summary(beat(65, "fb_gate=4294967295"))["display"]["clock_gate"] is None
lut = summary(beat(65, f"fb_gate={0x0e000046}"))["display"]["clock_gate"]
assert lut["local_lut_vote"] is False and lut["physical_clock_running"] is None
cost0 = beat(10, screen("1/2/2/0/0", 7) + " fb_native=1/1/0/3000/11000/0")
def cost1(values, gen=3):
    return beat(15, screen("1/7/6/0/0", 7, gen) + " fb_native=" + values)
good = summary(cost0 + cost1("3/2/1/14000/71000/2"))
part = good["interval"]["native_cost"]
assert part["frames"] == 4 and part["xr10"] == 2 and part["bgra"] == part["blank"] == 1
assert part["mean_prepare_submit_us"] == 2750 and part["mean_observed_latch_wait_us"] == 15000
assert part["over_16667_us"] == 2
for bad in ("5/2/1/14000/71000/2", "3/2/1/2000/71000/2", "3/2/1/3100/12000/3",
            "3/2/1/14000/71000/5", "3/1/2/3100/12000/2"):
    assert "native_cost" not in summary(cost0 + cost1(bad))["interval"]
assert "native_cost" not in (summary(cost0 + cost1("3/2/1/14000/71000/2",4))["interval"] or {})
assert result["interval"]["ykb_irq"] == dict(wakes=1, reports=1, fallbacks=0)
assert result["counters"]["gpu_sw"] == (4, 1, 2) and "PRIVATE" not in json.dumps(result)
assert summary(a)["keyboard"]["balance"] == "held"
assert summary(a+a+b+b) == result  # exact repeats are idempotent

for irq, path in (("1/0/0/0", "armed_only"), ("1/4/0/0", "irq_wakes_only"),
                  ("17/1/0/0", "masked_wait_high"), ("18/8/0/0", "empty_irq_cooldown"),
                  ("4/12/3/1", "poll_fallback"), ("8/0/0/0", "irq_not_admitted"),
                  ("0/0/0/0", "no_irq_observed"), ("1/0/2/0", None), ("250/1/0/0", None)):
    assert summary(beat(10, kbd(irq)))["keyboard"]["irq"]["path"] == path
guard = beat(10, "fb_gen=3 gpu_guard=14/7/6/3/1")
assert summary(guard + beat(15, "fb_gen=3 gpu_guard=24/8/8/6/1"))["interval"]["gpu_guard"] == {
    "tracked": 10, "global": 1, "changed": 2, "unavailable": 3, "other": 0}
assert "gpu_guard" not in (summary(guard + beat(15, "fb_gen=4 gpu_guard=24/8/8/6/1"))["interval"] or {})
assert summary(guard + beat(15, "fb_gen=3 gpu_guard=24/1/8/6/1"))["interval"] is None
for hold in ("1/300/400/1", "0/1/1/0", "0/0/0/1"):
    keyboard = summary(beat(10, kbd("1/1/1/0", "ykb_down=2 ykb_up=2", hold)))["keyboard"]
    assert keyboard["balance"] == ("balanced" if hold == "0/0/0/1" else None)
old = summary(beat(5, "ykb_state=33 ykb_frames=0 ykb_why=21 yinput_denial=4 xr10_copies=4"))
assert old["keyboard"]["phase"] == "retired" and old["keyboard"]["reason"] == 21
assert old["keyboard"]["balance"] is old["keyboard"]["irq"] is old["display"]["dp3"] is None
assert old["counters"] == {"xr10_copies": 4}
assert summary(beat(10, "ykb_state=261 ykb_frames=0"))["keyboard"]["phase"] == "start_failed"
early = b"[1us] Yoga MDSS: stage=14 epoch=77 native=0 dma=8\n"
assert summary(early)["mdss_log"] == dict(stage="NoDomain", native=False, dma="NotIdentity")
assert summary(early)["tick"] is None and summary(early[:-1])["mdss_log"] is None
timing = summary(early + beat(5, "fb_mdss=17/15/0/1 fb_dp3=8/0/0/1/0 fb_flip=0/0/0/0/0"))
assert timing["display"]["mdss"]["names"] == dict(stage="Timing", reject="NoBuffers",
                                                 dma="None", buffer="NoReservation")
assert timing["display"]["dp3"]["measured_milli_hz"] is None
for dp in ("12/0/90000/1/0", "12/80/80000/100/0", "9/99/90000/3/0", "0/0/0/0/0"):
    assert summary(beat(65, "fb_dp3="+dp))["display"]["dp3"]["measured_milli_hz"] is None

for flips, copies, activity in (("1/2/2/1/0", 8, "gop_restored"),
                                 ("1/2/2/0/0", 9, "gop_xr10_copy"),
                                 ("1/3/3/1/0", 7, "mixed"), ("1/3/3/0/0", 9, "mixed")):
    assert summary(a + beat(61, screen(flips, copies)))["interval"]["activity"] == activity
for tail in (beat(61, screen("1/2/1/0/0", 7)), beat(61, screen("1/2/2/0/0", 6)),
             beat(61, screen("1/2/3/0/0", 7)), beat(61, screen("1/2/2/0/0", 7, gen=4)),
             beat(61, "ykb_up=1"), beat(61, "ykb_state=32"), beat(62, "ykb_up=9"),
             beat(60, "ykb_up=4", 121000000), b"[5 bytes omitted]\n"+b,
             b"Darwin Kernel Version 27\n"+b, b"[1us] Restarted\n"+b,
             beat(61, "ykb_up=2 ykb_up=3"), b[:-1], a.replace(b"ykb_up=3", b"ykb_up=2")):
    assert summary(a + tail)["interval"] is None
for value in ("ykb_irq=1/0/1", "ykb_irq=1/65536/0/1", "fb_dp3=1/2/3/4/5 fb_dp3=1/2/3/4/5",
              "fb_mdss=1/2/3/256", "gpu_ready=-1", "gpu_ready=🔴", "xr10_changed=18446744073709551616",
              "ykb_frames=4294967296", "ykb_up=1 " + "x"*4096, "record_omitted=1"):
    assert summary(a + beat(61, value))["tick"] is None
for size in (2046, 4094):
    clipped = beat(61, "ykb_up=1")[:-1].ljust(size, b" ") + b"\n"
    assert summary(a + clipped)["tick"] is None
assert summary(beat(61, "x"*2250 + " ykb_up=24"))["keyboard"]["up"] == 24
assert summary(beat(61, "fb_mdss=17/14/15/0"))["display"]["mdss"]["names"]["dma"] == "Bypass"
assert summary(a + b"[50 bytes omitted]\n")["keyboard"]["irq"] is None
assert summary(early + b"Darwin Kernel Version 27\n")["mdss_log"] is None
assert summary(a + beat(61, "gpu_ready=4"))["keyboard"]["irq"] is None
for x, y in ((55, 60), (60, 61), (111, 112), (112, 116)):
    assert summary(beat(x, "ykb_frames=2") + beat(y, "ykb_frames=7"))["interval"]["ykb_frames"] == 5

# The new layout uses the same ykb_arm bytes and fb_gate high bits as the
# legacy writer. Only the full TLMM/CB4 groups select the new meanings.
def direct(tick, cb, line, irq, arm="0/0/7/7/0", copies=5, gen=2):
    return beat(tick, f"fb_gen={gen} fb_mdss=18/0/0/0 fb_cb4={cb} fb_gate={0xf8000000} "
                f"xr10_copies={copies} ykb_tlmm={line} ykb_arm={arm} " + kbd(irq))


mapped = direct(60, "2/0/0/0/0/0", "65535/4/1/0", "1/65535/2/0")
latched = direct(61, "2/64/0/0/0/0", "65537/7/0/0", "1/65535/4/0")
assert summary(mapped)["display"]["cb4"]["status"] == "mapped_only"
new = summary(mapped + latched)
assert new["display"]["cb4"]["status"] == "zero_copy_observed"
assert new["interval"]["activity"] == "cb4_zero_copy"
repeat = latched.replace(b"fb_gen=2", b"fb_gen=2 fb_repeat=2")
again = direct(62, "2/64/0/0/0/0", "65537/7/0/0", "1/65535/4/0").replace(
    b"fb_gen=2", b"fb_gen=2 fb_repeat=7 fb_import=3/4")
history = summary(mapped + repeat + again)
assert history["segment"]["activity_intervals"] == {"cb4_zero_copy": 1, "cb4_repeat": 1}
assert history["display"]["imports"]["reason_name"] == "Prepare"
assert history["interval"]["fb_cb4"]["cbFlips"] == 0
assert new["interval"]["fb_cb4"] == dict(cbMaps=0, cbFlips=64, cbRestores=0)
assert new["interval"]["ykb_tlmm"] == dict(irqs=2, spurious=3)
assert new["keyboard"]["tlmm"]["consecutive_misses"] == 0
assert new["keyboard"]["irq"]["path"] == "irq_reports"
assert all(new["display"]["clock_gate"][x] for x in
           ("vsync_off_seen", "vsync_read_failed", "dp3_shared_seen", "intf5_enabled_by_driver"))
for copies, restores in ((6, 0), (5, 1)):
    mixed = direct(61, f"3/7/{restores}/0/0/0", "65537/4/0/0", "1/65535/3/0", copies=copies)
    assert summary(mapped + mixed)["interval"]["activity"] == "mixed"
assert summary(mapped + latched.replace(b"fb_gen=2", b"fb_gen=3"))["interval"].get("fb_cb4") is None
assert summary(mapped + latched.replace(b"65537/", b"65534/"))["interval"] is None
assert summary(mapped + latched.replace(b"2/64/", b"1/64/"))["interval"] is None
assert summary(latched.replace(b"65537/", b"1/"))["keyboard"]["irq"]["path"] is None
assert summary(beat(5, kbd("1/0/0/0") + " ykb_tlmm=0/0/0/0"))["keyboard"]["irq"]["path"] == "awaiting_arm"
bad = direct(61, "2/0/1/2147483650/22/18446744073709551615", "65537/400/0/4", "4/65535/2/1", "3/0/8/7/2")
err = summary(mapped + bad)
assert err["display"]["cb4"] == dict(cbMaps=2, cbFlips=0, cbRestores=1, cbFsr=0x80000002,
                                      cbReason=22, cbFar=2**64-1, reason_name="Fault", status="fault")
assert err["interval"]["activity"] == "gop_restored"
assert err["keyboard"]["irq"]["path"] == "poll_fallback"
assert err["keyboard"]["tlmm"]["exit_name"] == "Storm"
assert err["keyboard"]["arm"] == dict(storm=True, fault=True, flags=3, attempts=8, ok=7, drain=2)
assert summary(beat(5, "fb_cb4=0/0/0/0/256/0"))["display"]["cb4"]["reason_name"] == "Vig"
readback = "fb_cb4=0/0/0/0/19/0 fb_cb_readback=0/3/2/"
failed = summary(beat(5, readback + "1"))["display"]["cb4"]
assert failed["reason_name"] == "Readback" and failed["status"] == "error"
assert failed["readback"] == dict(offset=0, expected=3, actual=2, mask=1)
assert "readback" not in summary(beat(5, readback + "0"))["display"]["cb4"]
for invalid in (readback[:-1], readback + "4294967296", readback + "1 fb_cb_readback=0/3/2/1",
                "fb_cb4=0/0/0/0/0/18446744073709551616", "fb_cb4=0/0/0/0/0",
                "ykb_tlmm=4294967296/0/0/0", "ykb_tlmm=0/0/0/0 ykb_tlmm=0/0/0/0"):
    assert summary(mapped + beat(61, invalid))["tick"] is None

# GPU completion and recovery survive a display-generation change, while
# INTF5 action bits need not imply successful EN readback or a valid rate.
gpu_base = ("gpu_reg=9/0/6/5/0/0/6 gpu_selftest=11/0/1 gpu_plugin=3/1/18 "
            "gpu_client=3/1/6/2 gpu_hw=0/20/1/16/5/1/1 "
            "gpu_submit=15/3/556/2/9 gpu_fence=3/556/555/554/14/1/2 "
            "gpu_recovery=2/1/1/100/7/1/2147483650/25 gpu_addon=5/0/5/1/13/5/0")
legacy = summary(beat(60, gpu_base.replace("3/1/18", "319/319/18")))["adreno"]["plugin"]
assert legacy["window_server"] == ["init_entered", "publish_marker_passed", "device_state_ready",
                                   "device_returned", "apple4_reported", "imageblock_encoded", "parallel_slice"]
suppressed = summary(beat(60, gpu_base.replace("3/1/18", "4415/4111/18")))["adreno"]["plugin"]
assert suppressed["milestones"] == legacy["window_server"] + ["apple4_suppressed"]
assert suppressed["window_server"] == legacy["window_server"][:4] + ["apple4_suppressed"]
# Marker IDs 0x590e..0x5916 are one-based in the Metal plugin.
for marker, name in enumerate(("air_disk_hit", "air_seed_hit", "air_cold_ok", "air_stored",
                               "air_store_failed", "air_no_dir", "sampler_cubic_linear",
                               "gmem_encoded", "sysmem_encoded"), 14):
    bit = 1 << (marker - 1)
    plugin = summary(beat(60, f"gpu_plugin={bit | 1}/{bit}/2"))["adreno"]["plugin"]
    assert plugin["milestones"] == ["init_entered", name] and plugin["window_server"] == [name]
gpu_next = gpu_base.replace("3/1/18", "15/11/19").replace("15/3/556/2/9", "17/4/560/12/10")
gpu_next = gpu_next.replace("3/556/555/554/14/1/2", "1/560/559/0/16/1/2")
gpu_result = summary(beat(60, "fb_gen=2 " + gpu_base) +
                     beat(61, "fb_gen=3 fb_cb4=2/9/0/0/0/0 fb_repeat=4 "
                              "fb_intf5=6/0/0/1/2/20/20/0/11 fb_vig=7/16/42/5/103/4 " + gpu_next))
gpu_status = gpu_result["adreno"]
assert gpu_status["registration"]["service_registered"] and gpu_status["registration"]["accelerator_registered"]
assert gpu_status["plugin"]["window_server"] == ["init_entered", "publish_marker_passed", "device_returned"]
assert gpu_status["fences"]["software_prefix"] is None and gpu_status["fences"]["hardware_prefix"] == 559
assert gpu_status["recovery"]["last_fsr"] == 0x80000002
assert gpu_status["hardware"]["cp_hw_fault"] == 5 and gpu_status["selftest"]["fence"] == 1
assert gpu_result["interval"]["adreno"]["gpu_submit"] == dict(accepted=2, refused=1, window_server_accepted=1)
assert gpu_status["addon"]["stage"] == 5 and gpu_status["addon"]["failed"] == 1
assert summary(beat(5, "gpu_addon=0/4294967295/4294967295/0/0/0/0"))["adreno"]["addon"]["files"] == -1
assert gpu_result["interval"]["adreno"]["gpu_fence"] == dict(completed_jobs=2)
assert gpu_result["display"]["intf5"]["write_attempted"] and gpu_result["display"]["intf5"]["line_advanced"]
assert gpu_result["display"]["intf5"]["en_after"] == 0 and not gpu_result["display"]["intf5"]["frame_advanced"]
assert gpu_result["display"]["vig"]["stage_name"] == "AccessFailed"
assert gpu_result["display"]["cb4"]["repeats"] == 4
assert summary(beat(60, "fb_gen=3 fb_repeat=2") + beat(61, "fb_gen=3 fb_repeat=4"))["interval"]["fb_repeat"] == 2
assert old["adreno"] is None and "intf5" not in old["display"]
control140 = "fb_timing=1/99090448/2903040/121000/2903039/125832144/4718664/120589184/0/0/11/0/1"
control = summary(beat(60, control140 + " fb_clk=60/16 fb_intf5=9/0/0/283/77/1854/1946/90103/12"))["display"]
assert control["intf5"]["phase_name"] == "WrongRate" and not control["timing"]["ctl_sampled"]
assert (control["timing"]["h_period"], control["timing"]["v_lines"]) == (1512, 1920)
probe = summary(beat(60, gpu_base.replace("3/1/18", "4095/3519/23") + " fb_clk=90/80 " +
                     control140.replace("/0/0/11/", "/32/196608/15/")))
assert probe["display"]["timing"]["ctl_sampled"] and probe["display"]["timer"]["refresh_published"]
ws = probe["adreno"]["plugin"]["window_server"]
assert ws[-3:] == ["parallel_slice", "parallel_partial_y", "blur_parallel_partial_y"] and "partial_x" not in ws
busy = summary(beat(60, gpu_base) +
               beat(61, "gpu_reg=9/0/6/5/0/0/6 gpu_client=3/1/8/2"))
assert busy["adreno"]["fences"] is None and "gpu_fence" not in busy["interval"]["adreno"]
assert busy["segment"]["last_complete_gpu"]["tick"] == 60
assert busy["segment"]["last_complete_gpu"]["adreno"]["fences"] is not None

# Simultaneous CP cycle and timestamp wrap. Writer times have a different
# origin, and the second fence IRQ need not align with the second heartbeat.
cp0 = "gpu_hw=0/50/0/0/0/0/0 gpu_power=300000/2136719/4200000000/4294000000"
cp1 = "gpu_hw=0/70/0/0/0/0/0 gpu_power=300000/2136719/301032704/1012704"
cb0 = ("fb_gen=2 fb_mdss=18/0/0/0 fb_cb4=2/4294967294/0/0/0/0 fb_repeat=5 "
       "fb_valid=4294967294 fb_vsync=99 fb_late=4 fb_faults=0 fb_import=0/0 xr10_copies=1 "
       "fb_cb_us=4294967294/4294967290/4294967000/25000/4294967294")
cb1 = ("fb_gen=2 fb_mdss=18/0/0/0 fb_cb4=2/98/0/0/0/0 fb_repeat=15 "
       "fb_valid=108 fb_vsync=279 fb_late=7 fb_faults=0 fb_import=0/0 xr10_copies=1 "
       "fb_cb_us=98/19994/799704/7000/88")
start = beat(60, cb0 + " " + cp0)
end = beat(61, cb1 + " " + cp1)
sample = summary(start + end)
assert sample["adreno"]["power"] == dict(ack_gx_khz=300000, ack_peak_kBps=2136719,
                                          cp_cycles_lo=301032704, sample_us_lo=1012704)
assert sample["interval"]["adreno"]["gpu_power"] == dict(
    cp_cycles=396000000, sample_elapsed_us=1980000, effective_cp_mhz=200)
assert sample["display"]["cb4"]["timing"]["last_observed_latch_us"] == 7000
assert sample["counters"]["fb_valid"] == 108
assert sample["interval"]["fb_vsync"] == 180 and sample["interval"]["fb_late"] == 3
active = dict(generation=2, fresh_flips=100, repeats=10, fresh_flip_fps=50, ws_validated_hz=55,
              timed_latches=100, fast_completions=90, mean_submit_us=200,
              mean_observed_latch_us=8000, last_observed_latch_us=7000)
assert sample["interval"]["cb4_active"] == active
timed = summary(beat(60,cb0+" "+cp0+" fb_pace=0/0/0/0/0 gpu_dcvs=31/20/500/1250000/550000/2/0") +
                beat(61,cb1+" "+cp1+" fb_pace=67/24/8/1/715 gpu_dcvs=31/44/525/1250000/550000/4/0 "
                     "gpu_plugin=4194304/4194304/1 ss0_mouse=5/1/1/0/1/50/49/0 batt=8/84/1/0/15"))
assert timed["interval"]["cb4_active"]["periods_per_latch"] == [67,24,8,1]
assert timed["interval"]["cb4_active"]["last_submit_us"] == 715
assert "gpu_power" not in timed["interval"].get("adreno",{})
assert timed["mouse"]["published"]==49 and timed["battery"]["percent"]==84
assert timed["adreno"]["plugin"]["window_server"]==["blit_published"]
texture = summary(beat(61,cb1+" "+cp1+" gpu_plugin=58720256/58720256/1"))
assert texture["adreno"]["plugin"]["window_server"] == [
    "heap_color_alias", "deferred_sampler_lod", "texel_add_preserved"]
details=summary(beat(61,cb1+" "+cp1+" gpu_plugin=2080374784/2080374784/1 "
    "bt=4/16/517/0/0/0 bt_uart=7/512/3/65536/0 wlan=6/0/31/128/4/4294967277/0/0/3/98 "
    "wlan_ctl=47/5/2/65793/6 ui_us=2/0/2/90000/1/0/2/6000/0/0/11/0 ykb_work=60/74/5000/300/5100/4900/30/6100"))
assert details["adreno"]["plugin"]["window_server"]==["fragment_fine_derivatives","fragment_inline_transparent_border",
    "fragment_inline_opaque_border","fragment_inline_lod_clamped","mrt0_premultiplied_over"]
assert details["bluetooth"]["uart"]["name"]=="Dma" and details["wifi"]["station"]["scans_sent"]==2
assert details["wifi"]["station"]["scanned"] and details["wifi"]["station"]["done_status"]==0
assert details["bluetooth"]["uart"]["dma_enabled"]
assert details["interaction"]["max_make_to_ws_us"]==90000 and details["keyboard"]["work"]["timer_frames"]==74
assert "interaction" not in timed and "work" not in timed["keyboard"]
host = summary(beat(63, cb1+" "+cp1+" gpu_plugin=2147483648/2147483648/1 "
    "bt=9/0/517/1112/40/1 bt_host=12495/196630/45/3075/234884099/252117123/10/0 "
    "wlan=6/0/31/128/4/0/1/1/3/1424 wlan_ui=60/1/3/21/20/1/16843009/100729089"))
assert host["adreno"]["plugin"]["window_server"]==["air_inflight_clone"]
ui=host["wifi"]["ui"]
assert ui["scan_posts_mod256"]==ui["joins_mod256"]==1 and ui["scan_done_errno"]==0
assert ui["records"]==20 and ui["result_errno"]==5 and "ui" not in details["wifi"]
h=host["bluetooth"]["host"]
assert h["errno"]==22 and h["error_stage"]=="ioctl" and h["ack_fields"]==dict(event=14,status=0,code=3075)
assert h["discovery"]==["le_scan","le_report"] and "host" not in details["bluetooth"]
halted = summary(beat(60,cb0+" fb_irq=2/555/0/500/1/22000/301/0 batt=8/80/1/0/12") +
                 beat(61,"fb_mdss=21/0/0/0 batt=9/0/0/15/12"))
assert halted["battery"]["percent"] is None and halted["segment"]["last_running"]["battery"]["percent"]==80
assert halted["adreno"] is None and "raw" not in halted["battery"]
details = ("gpu_tm=128/8160/512/47/220/2 ss0_mouse=5/1/1/0/1/50/49/0 "
           "ss0_dma=2/3/4/5/6/7/8/9 ss0_hub=1/2/3/4/5/6/7/8 "
           "batt=9/0/0/13/0 braw=6/3/728/1/100/90/14400/201/28/1/96/2/14500/0/0/3000")
diag = summary(beat(60, cb0+" fb_irq=2/555/0/500/1/22000/301/0 "+details) +
               beat(61, "fb_mdss=21/0/0/0 "+details.replace("128/8160/512/47","16/8160/512/2000")
                     .replace("6/3/728","7/4/728").replace("4/5/6/7/8","4/5/6/7/10")))
running = diag["segment"]["last_running"]
assert running["adreno"]["tm"]["status"] == ["TRDY3"]
assert diag["adreno"]["tm"]["status"] == ["StaleScan"] and diag["adreno"]["tm"]["age_ms"] == 2000
assert running["battery"]["percent"] is None and running["battery"]["raw"]["reject_name"] == "Capacity"
assert running["battery"]["raw"]["rejectedCount"] == 3 and diag["battery"]["raw"]["reject_name"] == "Power"
assert running["mouse"]["dma"]["offset"] == 8 and diag["mouse"]["dma"]["offset"] == 10
assert running["mouse"]["hub"]["flags"] == 8 and diag["mouse"]["hub"]["flags"] == 10
assert running["mouse"]["published"] == running["ss0_mouse"][6] == 49
tm = summary(beat(60, f"gpu_tm={64 | 256 | (254<<16)}/8160/512/4294967295/0/1"))["adreno"]["tm"]
assert tm["controller_enabled"] and not tm["controller_reset"] and tm["enabled_mask"] == 8128
assert tm["age_ms"] is None and tm["status"] == ["Disabled"]
assert summary(beat(60, "braw=" + "/".join(["0"] * 16)))["battery"]["raw"]["reject_name"] is None
for name, width in (("gpu_tm", 6), ("ss0_dma", 8), ("ss0_hub", 8), ("braw", 16)):
    for bad in (["0"] * (width-1), ["0"] * (width+1), ["0"] * (width-1) + ["4294967296"]):
        assert summary(beat(60, name+"="+"/".join(bad)))["boundary"] == "ambiguous_or_truncated"
transition = summary(b"Yoga halt: at=100 op=driver target=Display id=8 begin=0 us=0\n"
                     b"Yoga halt: at=123 op=psci target=SYSTEM_OFF id=0 begin=0 us=0\n"
                     b"Yoga halt: at=124 op=psci-return target=SYSTEM_OFF id=4294967295 begin=0 us=0\n")["shutdown"]
assert [m["op"] for m in transition["marks"]] == ["psci", "psci-return"]
assert transition["marks"][1]["id"] == 4294967295 and not transition["timeout"]
assert [e["op"] for e in transition["outstanding"]] == ["driver"] and not transition["completed"]
idle = beat(62, cb1.replace("repeat=15", "repeat=20"))
history = summary(start + end + idle)
assert history["segment"]["activity_intervals"] == {"cb4_zero_copy": 1, "cb4_repeat": 1}
assert history["segment"]["cb4_active_intervals"] == [
    dict(start_us=120000000, end_us=122000000, effective_cp_mhz=200, **active)]
assert "cb4_active" not in history["interval"]
assert not summary(start + b"[bytes omitted]\n" + end)["segment"]["cb4_active_intervals"]
for old_text, replacement in (("copies=1", "copies=2"), ("gen=2", "gen=3"), ("2/98/0/", "2/98/1/"),
                              ("2/98/0/0/0/", "2/98/0/0/22/"), ("faults=0", "faults=1"),
                              ("import=0/0", "import=1/4"), ("mdss=18", "mdss=22")):
    changed = summary(start + beat(61, cb1.replace(old_text, replacement)))
    assert "cb4_active" not in (changed["interval"] or {}) and not changed["segment"]["cb4_active_intervals"]
for old_text, replacement in (("98/19994", "97/19994"), ("7000/88", "7000/99"),
                              ("7000/88", "900000/88"), ("19994", "40000000"),
                              ("fb_cb_us=", "unknown=")):
    partial = summary(start + beat(61, cb1.replace(old_text, replacement)))["interval"]["cb4_active"]
    assert partial["fresh_flip_fps"] == 50 and "mean_submit_us" not in partial


def cp_interval(first, second, stamp=122000000):
    pair = summary(beat(60, first) + beat(61, second, stamp))
    return (pair["interval"] or {}).get("adreno", {}).get("gpu_power")


for original, replacement in (("1012704", "0"), ("1012704", "4294000000"), ("1012704", "70000"),
                              ("300000", "390000"), ("2136719", "0"), ("301032704", "601032704"),
                              ("0/70/0", "0/50/0"), ("0/70/0", "0/70/1"), ("0/70/0", "1/70/0"),
                              ("70/0/0/0/0/0", "70/0/0/0/1/1"), ("gpu_hw=", "unknown=")):
    assert cp_interval(cp0, cp1.replace(original, replacement)) is None
assert cp_interval(cp0 + " fb_gen=1", cp1 + " fb_gen=2") is None
assert cp_interval(cp0 + " gpu_fence=3/9/9/9/9/0/1", cp1 + " gpu_fence=3/10/10/10/10/0/2") is None
assert cp_interval(cp0, cp1.replace("1012704", "14032704"), 135000000) is None  # ambiguous full turn
for invalid in ("gpu_power=1/2/3", "gpu_power=1/2/3/4294967296", "fb_cb_us=1/2/3/4",
                "fb_cb_us=1/2/3/4/4294967296", "fb_valid=4294967296"):
    assert summary(beat(60, invalid))["tick"] is None

for cut in (b"[bytes omitted]"+b"\n", beat(61, "gpu_hw=1/2"), beat(50, gpu_next)):
    assert summary(beat(60, gpu_base)+cut+beat(61,"fb_gen=2"))["segment"]["last_complete_gpu"] is None
assert "timing" not in old["display"]
for te, hs, vs, valid, issue, expected in (
        (1, 1600 << 16 | 22, 1600 * 2250, 7, 0, "None"),
        (0, 0, 0, 1, 1, "EngineOff"),
        (3, 0, 1, 1, 2, "Period"),
        (1, 1600 << 16, 3600001, 3, 3, "Geometry"),
        (0, 0, 0, 0, 7, "Access")):
    status = int(issue != 1)
    if valid:
        valid |= 8
    raw = f"fb_timing={te}/{hs}/{vs}/0/0/0/0/0/32/196608/{valid}/{issue}/{status}"
    decoded = summary(beat(60, raw))["display"]["timing"]
    assert (decoded["te"], decoded["hs"], decoded["vs"]) == (te, hs, vs)
    assert decoded["issue_name"] == expected
    assert decoded["engine_on"] is (bool(status) if valid else None)
    if hs:
        assert decoded["h_period"] == 1600 and decoded["v_lines"] == (2251 if issue else 2250)
    else:
        assert "v_lines" not in decoded
for torn in ("fb_timing=1/2/3", "gpu_hw=1/2/3", "gpu_fence=1/2/3/4/5/6/4294967296", "fb_intf5=1/2/3/4/5/6/7/8"):
    assert summary(beat(61, torn))["tick"] is None

# Exercise both CLI inputs and the reader's real CRC and prior-slot selection.
def run(*opts, stdin=b""):
    return json.loads(subprocess.check_output([sys.executable, "-B", str(cli), *opts], input=stdin))


block, slot = reader["BLOCK"], reader["SLOT"]
raw = bytearray(block + 2*slot)
struct.pack_into("<8s16xI", raw, 0, b"YOGALOG1", len(raw)//block)
for i, payload in enumerate((a, a+b)):
    offset = block + i*slot
    struct.pack_into("<8sQQIIII", raw, offset, b"YOGASNP1", 17+i, len(payload), len(payload),
                     zlib.crc32(payload), i, 0)
    raw[offset+block:offset+block+len(payload)] = payload
with TemporaryDirectory() as tmp:
    source = Path(tmp) / "synthetic.bin"
    source.write_bytes(raw)
    decoded = subprocess.check_output([sys.executable, "-B", str(tools / "read-yoga-boot-log.py"),
                                       str(source)], stderr=subprocess.DEVNULL)
    assert run(stdin=decoded) == json.loads(json.dumps(result))
    assert run("--snapshot", source) == dict(run(stdin=decoded), snapshot=18, panic=True)
    assert run("--snapshot", source, "--previous") == dict(run(stdin=a), snapshot=17, panic=False)
    raw[-slot+block] ^= 1
    source.write_bytes(raw)
    assert run("--snapshot", source)["snapshot"] == 17
    source.write_bytes(decoded)
    assert run("--decoded", source) == run(stdin=decoded)
print("PASS native IO evidence, edge balance, TLMM IRQ, CB4/VIG, timing/flip/GOP, resets, redaction and CRC")

# An extended line budget must not admit truncated records from older boots.
for fmt,limit in ((2,5118),(3,6142),(4,6654),(5,7166)):
    prefix=beat(60,f"fmt={fmt} gpu_plugin=1/1/1 filler=")[:-1]
    assert summary(prefix.ljust(limit-1,b"x")+b"\n")["tick"]==60
    assert summary(prefix.ljust(limit,b"x")+b"\n")["tick"] is None
    assert summary(prefix.ljust(limit-1,b"x"))["tick"] is None
probe=summary(beat(60,"fmt=4 gpu_ws=41/0/63/22/19/17/9/80/1200/15/11/0/0 "
                      "wlan=5/0/31/128/4/0/0/0/3/96 wlan_link=1/2/0/1/7/16783361/16780289/513 "
                      "wlan_access=12/3/2/1 bt=9/0/517/1112/40/0 bt_host=16777216/0/0/0/0/0/0/0"))
assert probe["wifi"]["access"]==dict(client_opens=12,admin_opens=3,early_opens=2,scan_denied=1)
assert probe["bluetooth"]["host"]["observed"]==["stock_released"]
assert probe["adreno"]["experiments"] is None and probe["diagnostic"] is None
ab=summary(beat(60,"fmt=5 gpu_ab=65535 diag_bits=8388613"))
assert ab["adreno"]["experiments"] == ("u_requested t_requested ut_requested ubwc_skipped "
    "tile_all_cleared ut_both_hit mesa_selected mesa_entered b_selected e_selected f_selected tier1_reported "
    "family_suppressed early_enabled fine_emitted app_denied").split()
assert ab["diagnostic"] == ["collected", "fs_disabled", "log_ok"]
for code, name in enumerate([None,"wb","we","wf","wc","wbc","wm","wbcm"]):
    for pending in (0, code):
        word = (code<<29) | (pending<<26) | 60
        obs = summary(beat(62, f"fmt=5 gpu_ab={word}"))["adreno"]
        assert obs["ws_pending"] == (name if pending else None)
        assert obs["ws_last_armed"] == name and "ut_both_hit" in obs["experiments"]
ws=summary(beat(61, f"fmt=5 gpu_ab={0x3ff0000}"))["adreno"]["experiments"]
assert ws == ("ws_mesa_selected ws_mesa_entered ws_b_selected ws_e_selected ws_f_selected "
              "ws_tier1_reported ws_apple4_suppressed ws_early_enabled ws_fine_emitted ws_denied").split()
assert probe["adreno"]["compositor"]["blocked_commits"]==9
assert probe["adreno"]["compositor"]["independent_notified"]==17
link=probe["wifi"]["link"]
assert link["reported_on"] and link["via_client"] and link["get_last_length"]==24
assert link["set_last_length"]==12 and link["power_events"]==2

# Older snapshots used the S/T markers for geometry shaders only.
for mask,scope in ((2239,"geometry"),((1<<25)|(1<<14)|2048|63,"bgr10a2_samplers")):
    sample=summary(beat(70,f"fmt=4 gpu_ws=29/0/{mask}/21/7/6/1/300/2000/0/0/0/0"))["adreno"]["compositor"]
    assert "edge_both" in sample[scope]
    assert sample["routes"]==([] if scope=="geometry" else ["drawable_b3a8","bgr10a2_draw"])

round_only=summary(beat(72,"fmt=4 gpu_ws=1/0/127/0/0/0/0/0/0/0/0/0/0 wlan_access=0/0/0/0"))["adreno"]["compositor"]
assert round_only["fs_round_away"] and not round_only["bgr10a2_samplers"]

# Distinguish an absent job from exit(0), exit(5), errno and a signal.
err=(1<<31)|(86<<16)|(1<<8)|7
control=(4<<24)|(3<<16)|(2<<8)|32
mask=(1<<31)|(1<<30)|(1<<29)|(1<<26)|(1<<14)|(1<<7)|63
r=summary(beat(100,f"fmt=4 gpu_ws=1/0/{mask}/1/1/1/0/0/0/0/0/0/0 "
    f"wlan=5/0/31/128/4/0/5/1/2/6809 wlan_errors={err}/0/0/{err}/0/0/2/{control} "
    "bt=9/0/517/1112/40/0 bt_host=1/458757/0/0/0/0/0/0/65536/65541/131085/196617/0/0/0/0"))
ws=r["adreno"]["compositor"]
assert "fs_round_away" not in ws and set(ws["routes"])=={
    "capture_other","capture_b3a8","gmem_1x_emitted","sysmem_requested","scanout_b3a8","route_config_denied"}
assert "country" not in r["wifi"]  # 157 and earlier
def country(sizes, status):
    return summary(beat(101, f"fmt=5 wlan=5/0/31/128/4/0/5/1/2/6809 wlan_cc={sizes}/{status}"))["wifi"]["country"]

assert country(0, 0)["errno"] is None
assert country(3 << 16, (2 << 24) | (11 << 16) | (3 << 11) | (3 << 8) | 1) == dict(
    requested=0, room=3, returned=3, errno=0, via_client=True, scalar=True, oversize=False,
    null_data=False, descriptor_error=False, calls_mod256=11, scalar_ok_mod256=2)
short = country((4 << 16) | 65535, (1 << 16) | (1 << 13) | (1 << 11) | 23)
assert short["errno"] == 22 and short["oversize"] and not short["returned"] and short["requested"] == 65535
er=r["wifi"]["errors"]
assert er["recent"]==er["frequent"]==[dict(is_set=True,req_type=86,errno=1,count=7)]
assert er["disconnects"]==2 and er["prior_error"]=="receive" and er["control"]=="close" and er["control_errno"]==32
h=r["bluetooth"]["host"]
assert h["error_stage"]=="bootout_stock" and h["last_launch_code"]==5 and h["errno"] is None
assert h["launch"]["disable_stock"]==dict(kind="exit",code=0)
assert h["launch"]["bootout_stock"]==dict(kind="exit",code=5)
assert h["launch"]["enable_board"]==dict(kind="errno",code=13)
assert h["launch"]["bootstrap_board"]==dict(kind="signal",code=9)
assert h["launch"]["kickstart_host"] is None
assert "xpc" not in h and "requests" not in r["wifi"]

# SET compatibility and rejection must remain visible beside a busy GET.
busy=(96<<16)|(102<<8)|255
ignored=(1<<31)|(512<<16)|2
role=(18<<24)|(1<<20)|1
debug=(2<<24)|(5<<20)|(2600<<8)|1
listener=(3<<16)|(0b110<<8)|2
peer=(1<<16)|(1<<13)|6
set_flags=(1<<23)|(1<<30)|(1<<31)|9
caps=(1<<31)|(3<<16)|23
sample=summary(beat(102, f"fmt=5 wlan=5/0/31/128/4/0/16/1/2/17775 wlan_errors={busy}/0/0/{busy}/0/0/0/0 "
    f"wlan_req={err}/0/0/{ignored}/0/0/{role}/0/{debug}/0/0/{set_flags} wlan_iouc=2147483713/1/2/3/4/5/12/{caps} bt=9/0/517/1112/40/0 "
    f"bt_host=302743555/458757/0/0/0/0/0/0/65536/65541/65536/65536/0/0/0/0 "
    f"bt_xpc=65649/65536/{listener}/{peer}"))
assert "menu" not in sample["wifi"] and "notify" not in sample["wifi"]
for typ, is_set in ((19,False),(10,True),(None,None)):
    raw = ((typ or 0) << 16) | (int(bool(is_set)) << 31) | (2 if typ else 0)
    trace = summary(beat(205, "fmt=5 wlan=5/0/31/128/4/0/16/1/2/17775 "
        "wlan_errors=12740097/11494913/7104001/0/0/0/0/0 "
        f"wlan_notify=4/3/{raw}/609"))["wifi"]
    assert trace["notify"] == dict(requested=4, batches=3, in_flight=2 if typ else 0,
                                   oldest_request=typ, oldest_is_set=is_set, max_handler_us=609)
    assert [v["name"] for v in trace["errors"]["recent"]] == ["DESENSE_LEVEL","DESENSE","TX_CHAIN_POWER"]
menu=summary(beat(201,"fmt=5 wlan=5/0/31/128/4/0/16/1/2/17775 wlan_menu=65575/769/65537"))["wifi"]["menu"]
assert menu==dict(airportd_get19_mod65536=39, airportd_nodes_mod65536=1,
                  cache_posts_mod16777216=3,cache_errno=0,get353_mod65536=1,get353_errno=0,link_nss=0)
menu=summary(beat(202,"fmt=5 wlan=5/0/31/128/4/0/16/1/2/17775 wlan_menu=0/56/131585"))["wifi"]["menu"]
assert menu["link_nss"]==2 and menu["get353_mod65536"]==2 and menu["cache_errno"]==55
assert summary(beat(203,"fmt=5 wlan_menu=0/0"))["tick"] is None
sets=sample["wifi"]["requests"]
wire=sample["wifi"]["transport"]
assert wire["selectors"]==[0,6] and wire["selector_ge31"] and wire["wire_sets"]==12
assert wire["last_caps"]==dict(failed=False,returned=23,named_scan=True,scan_done_event=True)
assert sets["scan_related_sets"]==[47,360,382]
assert sets["set_calls"]==9 and sets["set_errors"]==er["recent"]
assert sets["ignored_sets"]==[dict(is_set=True,req_type=512,errno=0,count=2)]
assert sets["gets"]=={"96":dict(requested=0,reply="scalar",errno=0,calls_mod256=18),
                      "115":dict(requested=2600,reply="empty_stats",errno=0,calls_mod256=2)}
assert sample["wifi"]["errors"]["recent"][0]["req_type"]==96
assert "kickstart_board" in sample["bluetooth"]["host"]["launch"] and "bootout_board" in h["launch"]
assert "registry" not in sample["bluetooth"]["host"]
progress = (255<<10) | (1<<18) | (31<<23) | (3<<28) | 8
io = summary(beat(206, f"fmt=5 bt=9/0/517/1112/40/0 bt_host=1/0/0/0/0/0/{progress}/0"))["bluetooth"]["host"]
assert io["discovery"] == ["le_report"] and len(io["registry"]) == 8
assert io["messages"] == ["dictionary","peer_name_bluetoothd"]
assert io["pre"]["checked"] and io["pre"]["controller"] is None and io["pre"]["client"] is None
assert io["post"] == dict(checked=True,match_ok=True,controller=True,children_ok=True,client=True)
io = summary(beat(207, f"fmt=5 bt=9/0/517/1112/40/0 bt_host=1/0/0/0/0/0/{(3<<18)|(15<<23)}/0"))["bluetooth"]["host"]
assert io["pre"]["controller"] is False and io["pre"]["client"] is None
assert io["post"]["controller"] and io["post"]["client"] is False
xpc=sample["bluetooth"]["host"]["xpc"]
assert xpc["stock_print"]==dict(kind="exit",code=113) and xpc["board_print"]==dict(kind="exit",code=0)
assert xpc["listener"]==dict(last="connection_invalid", count=3, seen=["connection_invalid","connection_interrupted"])
assert xpc["peer"]==dict(last="unexpected_object", count=1, seen=["unexpected_object"])
assert summary(beat(103,"fmt=5 wlan_req=1/2/3"))["tick"] is None
assert summary(beat(104,"fmt=5 bt_xpc=1/2/3/4294967296"))["tick"] is None
