#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Summarize Yoga writer counters from read-yoga-boot-log.py stdout or a local snapshot.

Current totals come from the last complete heartbeat. Rates use adjacent
heartbeats within one writer segment. The CB4 fault register contains a device IOVA.
No HID payload, free text, CPU pointers or pixels are emitted.
"""
import argparse
import json
from pathlib import Path
import re
import runpy
import sys

# Positional enums in YogaKeyboardIrq, YogaGpio67Domain, YogaPanelClock,
# YogaMdssPlatform, YogaHamoaDma and YogaMdssBuffers, respectively.
IRQ = ("Polling Active Rejected Revoked Storm Missed Stopped Denied PdcBusy PinBusy "
       "ParentBusy CommitFailed OtherLine Unrestored ArmFailed PowerPending Drain "
       "MaskedWaitHigh EmptyIrqCooldown").split()
DP3 = ("NoOwner Denied BadGrant ReadFailed Revoked Fingerprint Unstable Clock First "
       "TooEarly Expired RateMismatch Ready AlreadyStarted WrongGop CountersOff Waiting Busy").split()
MDSS = ("None Unpublished Ambiguous WrongBoard OpenBusy MissingPolicy NoRoot NoTimer "
        "WaitingPower NoPower NoClocks ClockOff WrongDisplay NoCounter NoDomain "
        "NoBuffers NotBootPlanes Timing Native Draining Quarantined Released").split()
DMA = ("None Owner Properties Console Descriptor Geometry Routes Context NotIdentity Fault "
       "Changed Access TooMany Extended WrongBank Bypass").split()
CB4 = DMA + ("Table BadOas Access Readback TlbTimeout StreamChanged Fault Retire "
             "BadOwner BadContext").split()
BUFFER = "Good NoReservation BadRanges BadDescriptor BadMapping BadPage Cache StaleDomain".split()
GATE = ("Ready Power GdscBefore GccHfAxi Ahb Mdp MdpLut Vsync Dp3Link Dp3Intf "
        "Dp3Pixel0 GdscAfter").split()
REASON = "Ready Power Read DomainOff NotEnabled Halted".split()
ARM_STAGE = ("None OpenType OpenBank OpenConfig OpenCheck OpenParent BeginCheck WatchCheck "
             "FinishCheck ArmSample ArmLevel AckCheck AckWrite AckReadback AckResample AckLevel ArmParent").split()
ARM_CAUSE = "None InvalidState Lease Read Write Pin PdcInfo Config Bank Attention Sticky Parent Pending".split()
INTF5 = "NotStarted Probe Write Verify Calibrate Ready NoProgress AccessFailed WrongMode WrongRate".split()
VIG = "NotStarted Takeover Taken Submit Latch Restore LayoutError AccessFailed Timeout".split()
GPU_BRINGUP = "NotStarted Map CX GMU CB0 SQE CP Submit Publish Published".split()
GPU_METAL = "NotStarted Family Metaclass Allocate Attach RegisterRequested".split()
BATTERY_REJECT = "Accepted InfoSize Unit Full StatusSize State Capacity Power".split()
METAL_MILESTONES = ("init_entered publish_marker_passed device_state_ready device_returned "
                    "apple4_reported imageblock_encoded partial_x partial_y parallel_slice "
                    "parallel_partial_x parallel_partial_y blur_parallel_partial_y apple4_suppressed "
                    "air_disk_hit air_seed_hit air_cold_ok air_stored air_store_failed air_no_dir "
                    "sampler_cubic_linear gmem_encoded sysmem_encoded blit_published "
                    "heap_color_alias deferred_sampler_lod texel_add_preserved "
                    "fragment_fine_derivatives fragment_inline_transparent_border "
                    "fragment_inline_opaque_border fragment_inline_lod_clamped mrt0_premultiplied_over air_inflight_clone").split()

# YogaBootLog.cpp checkpoint. Unknown fields are deliberately discarded.
SIZES = {
    **dict.fromkeys("tick yinput_ticks xr10_copies xr10_changed xr10_total_ticks xr10_map_ticks "
                    "xr10_flush_ticks xr10_over_budget".split(), (64,)),
    **dict.fromkeys("ykb_frames ytp_frames yinput_denial yinput_endpoint ykb_open fb_gen fb_faults "
                    "fb_rejected fb_retired fb_valid fb_vsync fb_late gpu_wait gpu_ready gpu_na xr10_unstable p0_bad".split(), (32,)),
    **dict.fromkeys("ykb_state ykb_why ykb_init_rc ykb_cancel ykb_empty ykb_invalid ykb_filtered".split(), (16,)),
    "ykb_down": (32,), "ykb_up": (32,), "ykb_irq": (16,)*4, "ykb_hold": (16,)*4,
    "ykb_recheck": (16, 16, 16, 8, 8), "ykb_cancel_stage": (16,)*3, "ykb_tail": (16,),
    "ykb_arm": (8, 8, 16, 16, 16),
    "ykb_lat": (16,)*4, "fb_blin": (32,)*6, "gpu_opp": (32,)*11,
    "wlan_link": (32,)*8, "gpu_ws": (32,)*13, "wlan_access": (32,)*4, "wlan_errors": (32,)*8,
    "wlan_cc": (32,)*2, "wlan_req": (32,)*12, "wlan_iouc": (32,)*8, "wlan_menu": (32,)*3, "wlan_notify": (32,)*4, "bt_xpc": (32,)*4,
    "wlan_ui": (32,)*8, "wlan_path": (32,)*4, "gpu_flow": (32,)*7, "bt_host": (32,)*8,
    "ykb_work": (32,)*8, "ui_us": (32,)*12, "wlan_ctl": (32,)*5, "bt_uart": (32,)*5,
    "cpu_opp": (32,)*10, "wlan": (32,)*10, "bt": (32,)*6,
    "ykb_tlmm": (32, 32, 16, 16), "ykb_led": (16,)*4,
    "ykb_sync": (16,)*4, "ypoll_us": (24, 24, 16), "ytp_evt": (8, 8, 16, 16, 16),
    "fb_mdss": (8,)*4, "fb_flip": (32,)*5, "fb_dp3": (32,)*5,
    "fb_cb4": (32, 32, 32, 32, 32, 64), "fb_cb_us": (32,)*5,
    "fb_cb_readback": (32,)*4,
    "fb_timing": (32,)*13,
    "fb_intf5": (32,)*9, "fb_vig": (32,)*6, "fb_src": (32, 32), "fb_import": (32, 32), "fb_repeat": (32,),
    "fb_gate": (32,), "fb_clk": (32, 32), "xr10_retry": (32,)*3,
    "gpu_move": (32,)*3, "gpu_ab": (32,), "diag_bits": (24,),
    "fb_native": (64,)*6, "gpu_guard": (32,)*5, "gpu_power": (32,)*4,
    "fb_irq": (32,)*8, "fb_bl": (32,)*5, "gpu_dcvs": (32,)*7, "gpu_tm": (32,)*6,
    "fb_pace": (32,)*5,
    "ss0_mouse": (32,)*8, "batt": (8,8,2,8,32),
    "ss0_dma": (32,)*8, "ss0_hub": (32,)*8, "braw": (32,)*16,
    "fb_pulse": (32,)*2, "fb_wash": (32,)*5,
    "gpu_sw": (32,)*3, "gpu_wake": (32,)*4, "gpu_us": (64, 32, 32),
    "gpu_reg": (32,)*7, "gpu_selftest": (32,)*3,
    "gpu_plugin": (32,)*3, "gpu_client": (32,)*4, "gpu_hw": (32,)*7,
    "gpu_submit": (32,)*5, "gpu_fence": (32,)*7, "gpu_recovery": (32,)*8, "gpu_addon": (32,)*7,
}
STAMP = re.compile(rb"^\[([0-9]{1,20})us\] ")
EARLY = re.compile(rb"Yoga MDSS: stage=([0-9]{1,3}) epoch=([0-9]{1,20}) native=([01]) dma=([0-9]{1,3})")
WRITER = b"Yoga writer: "


def label(names, value):
    return names[value] if value < len(names) else "Unknown"


def fields(body):
    result = {}
    for part in body.split():
        key, sep, value = part.partition(b"=")
        name = key.decode("ascii", "replace")
        if name not in SIZES:
            continue
        items = value.split(b"/")
        # #157 appends the eight launchctl outcomes after the original HCI fields.
        sizes = (32,)*16 if name=="bt_host" and len(items)==16 else SIZES[name]
        if not sep or name in result or len(items) != len(sizes):
            return None
        if any(not item.isdigit() or len(item) > 20 or int(item) >= 1 << bits
               for item, bits in zip(items, sizes)):
            return None
        result[name] = int(value) if len(items) == 1 else tuple(map(int, items))
    return result if result else None


def latest(payload, rows=None):
    # Optional history is limited to the final contiguous writer segment.
    # Never backfill current fields from older samples or a prior boot.
    last = prior = early = None
    stamp = None
    boundary = "first"
    for line in payload.splitlines(keepends=True):
        full = line.endswith(b"\n")
        line = line.rstrip(b"\r\n")
        m = STAMP.match(line)
        t = int(m[1]) if m and int(m[1]) < 1 << 64 else None
        body = line[m.end():] if m else line
        if (b"bytes omitted]" in body or body.startswith(b"Darwin Kernel Version ") or
                (t is not None and stamp is not None and t < stamp)):
            last = prior = early = None
            if rows is not None:
                rows.clear()
            boundary = "discontinuity"
            stamp = None
        if t is not None:
            stamp = t
        if body.startswith(b"Yoga MDSS:"):
            record = EARLY.fullmatch(body) if full else None
            early = None
            if record:
                stage, epoch, native, dma = map(int, record.groups())
                if max(stage, dma) <= 255 and epoch < 1 << 64:
                    early = dict(stage=label(MDSS, stage), native=bool(native), dma=label(CB4, dma))
        if b"Yoga writer:" not in body:
            continue
        # The old 2048-byte line reserves both a leading and trailing LF.
        # A saturated old heartbeat can end in a silently truncated decimal.
        complete_size = (len(line)<7166 if b" fmt=5 " in body else
                         len(line)<6654 if b" fmt=4 " in body else
                         len(line)<6142 if b" fmt=3 " in body else
                         len(line)<5118 if b" fmt=2 " in body else
                         len(line)!=2046 and len(line)<4094)
        row = fields(body[len(WRITER):]) if (full and t is not None and
                body.startswith(WRITER) and complete_size and
                b" record_omitted=" not in body) else None
        if row is not None:
            row["us"] = t
            if row == last:
                continue
        if row is None or (last and t == last["us"]):
            last = prior = None
            if rows is not None:
                rows.clear()
            boundary = "ambiguous_or_truncated"
            continue
        prior, last = last, row
        if prior is not None:
            a, b = prior.get("tick"), row.get("tick")
            if a is None or b is None:
                prior, boundary = None, "no_tick"
            elif b <= a:
                prior, early, boundary = None, None, "tick_reset"
            elif b-a != (5 if a < 60 else 1 if a < 112 else 4):
                prior, boundary = None, "tick_gap"
            else:
                boundary = None
        if rows is not None:
            if prior is None:
                rows.clear()
            rows.append(row)
    return prior, last or {}, early, boundary


def named(value, names):
    return dict(zip(names.split(), value)) if value is not None else None


def keyboard(row):
    state = row.get("ykb_state")
    irq = row.get("ykb_irq")
    tlmm = row.get("ykb_tlmm")
    phase = {32: "started", 33: "retired"}.get(state)
    if state is not None and state & 0xff00 == 0x100:
        phase = "start_failed"
    result = dict(state=state, phase=phase, frames=row.get("ykb_frames"), reason=row.get("ykb_why"),
                  denial=row.get("yinput_denial"), endpoint=row.get("yinput_endpoint"),
                  irq=named(irq, "state wakes reports fallbacks"),
                  poll=named(row.get("ypoll_us"), "max_gap_us max_work_us gaps_over_16ms"),
                  sync=named(row.get("ykb_sync"), "queries held invalid released"))
    if "ykb_work" in row:
        result["work"]=named(row["ykb_work"],"irq_frames timer_frames max_poll_frame_us max_hid_us "
                             "max_irq_publish_us max_timer_publish_us after_empty_wakes max_empty_publish_us")
    if "ykb_lat" in row:
        result["latency"]=named(row["ykb_lat"],"max_wake_us max_publish_us over_2ms samples")
    if "ykb_led" in row:
        result["led"] = named(row["ykb_led"], "sent rejected faults deferred")
    if tlmm:
        line = named(tlmm, "irqs spurious consecutive_misses exit_reason")
        line["exit_name"] = label(IRQ, line["exit_reason"]) if line["exit_reason"] else None
        result["tlmm"] = line
        if "ykb_arm" in row:
            # On TLMM the low word is a fault mask. Only legacy PDC
            # snapshots encode a stage and a cause in those two bytes.
            flags, high, attempts, ok, drain = row["ykb_arm"]
            result["arm"] = dict(storm=bool(flags & 1), fault=bool(flags & 2),
                                 flags=flags | high << 8, attempts=attempts, ok=ok, drain=drain)
    elif "ykb_arm" in row:
        arm = named(row["ykb_arm"], "stage cause attempts ok drain")
        arm.update(stage_name=label(ARM_STAGE, arm["stage"]), cause_name=label(ARM_CAUSE, arm["cause"]))
        result["arm"] = arm
    if "ykb_recheck" in row and not tlmm:
        check = named(row["ykb_recheck"], "attempts commands relatched exit_reason max_gap_us")
        code = check["exit_reason"]
        check["exit_name"] = label(IRQ, code) if code else None
        result["recheck"] = check
    if irq:
        mode, wakes, reports, fallbacks = irq
        path = None
        if state == 32:
            if (mode == 1 and not fallbacks and (wakes or not reports) and
                    reports <= row.get("ykb_frames", 0)):
                path = ("irq_reports" if reports else "irq_wakes_only" if wakes else "armed_only")
                if tlmm:
                    # Independently published counters can straddle an IRQ.
                    arm = result.get("arm", {})
                    if min(65535, tlmm[0]) != wakes or tlmm[3] or arm.get("flags"):
                        path = None
                    elif not wakes and not arm.get("ok"):
                        path = "awaiting_arm"
            elif mode in (0, 15) and not any(irq[1:]):
                path = "no_irq_observed"
            elif mode in (17, 18):
                path = "masked_wait_high" if mode == 17 else "empty_irq_cooldown"
            elif mode in (2, 3, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14):
                path = "poll_fallback" if fallbacks else "irq_not_admitted"
        result["irq"].update(name=label(IRQ, mode), path=path)
    down, up, hold = row.get("ykb_down"), row.get("ykb_up"), row.get("ykb_hold")
    result.update(down=down, up=up, hold=named(hold, "count age_ms peak_ms query_error"), balance=None)
    if state == 32 and down is not None and up is not None and hold:
        count, age, peak, _ = hold
        if down-up == count <= 14 and age <= peak and (count or not age):
            result["balance"] = "held" if count else "balanced" if down else "no_edges"
    return result


def native_cost(values, confirmed):
    xr, bgra, blank, prepare, wait, slow = values
    count = xr + bgra + blank
    # Cancellations can remove a latched frame before request retirement.
    # Reject a sample racing either counter instead of inventing a rate.
    if (count > confirmed or slow > count or prepare + wait < slow * 16668 or
            (not count and (prepare or wait))):
        return None
    result = dict(frames=count, xr10=xr, bgra=bgra, blank=blank, over_16667_us=slow,
                  prepare_submit_us=prepare, observed_latch_wait_us=wait)
    if count:
        result.update(mean_prepare_submit_us=round(prepare / count, 2),
                      mean_observed_latch_wait_us=round(wait / count, 2))
    return result


def clock_gate(word, cb4=False):
    # Only the new writer defines the high nibble. Keep the original
    # interpretation of earlier logs and reject impossible gate IDs.
    if (word >> 28 and not cb4) or (word & 15) >= len(GATE) or ((word >> 4) & 15) >= len(REASON):
        return None
    first = (word >> 20) & 31
    result = dict(reserved_slots=bool(word & (1 << 25)) if word & (1 << 26) else None,
                  first_dp3_issue=label(DP3, first-1) if first else None)
    if word & (1 << 27):
        if cb4:
            result.update(vsync_off_seen=bool(word & (1 << 28)), vsync_read_failed=bool(word & (1 << 29)),
                          dp3_shared_seen=bool(word & (1 << 30)), intf5_enabled_by_driver=bool(word & (1 << 31)))
        result.update(gate=label(GATE, word & 15), reason=label(REASON, (word >> 4) & 15),
                      retries=(word >> 8) & 15, high_nibble=(word >> 12) & 15,
                      enable_bits=(word >> 16) & 3, hwcg_seen=bool(word & (1 << 18)),
                      fsm_on_seen=bool(word & (1 << 19)))
        if result["gate"] == "MdpLut" and result["reason"] == "NotEnabled":
            # A missing local vote on a shared, voted clock is a failed
            # ownership prerequisite. It says nothing about other voters.
            result.update(local_lut_vote=False, physical_clock_running=None)
    return result


def display(row):
    dp, mdss, flip = row.get("fb_dp3"), row.get("fb_mdss"), row.get("fb_flip")
    result = dict(generation=row.get("fb_gen"), mdss=named(mdss, "stage reject dma buffer"),
                  vblank=named(row.get("fb_irq"),"state irqs stray wakes late max_gap_us irq_done watchdogs"),
                  cadence=named(row.get("fb_pace"),"one two three four_or_more last_submit_us"),
                  backlight_input=named(row.get("fb_blin"),"registered child parent gated swap refused"),
                  backlight=named(row.get("fb_bl"),"state raw maximum applied failed"),
                  dp3=named(dp, "status frames milli_hz samples gaps"),
                  flips=named(flip, "installed queued confirmed gop_restored refused"))
    if "fb_gate" in row:
        result["clock_gate"] = clock_gate(row["fb_gate"], "fb_cb4" in row)
    if "fb_intf5" in row:
        intf = named(row["fb_intf5"], "phase en_before en_after line0 line1 frame0 frame1 milli_hz flags")
        intf["phase_name"] = label(INTF5, intf["phase"])
        for bit, key in enumerate(("write_attempted", "ctl_flush_requested", "frame_advanced", "line_advanced")):
            intf[key] = bool(intf["flags"] & (1 << bit))
        result["intf5"] = intf
    if "fb_timing" in row:
        t = named(row["fb_timing"], "te hs vs start end link_total link_start active ctl_intf ctl_fetch valid issue status")
        t["engine_on"] = bool(t["status"] & 1) if t["valid"] & 8 else None
        t["ctl_sampled"] = bool(t["valid"] & 4)
        t["issue_name"] = label("None EngineOff Period Geometry Changed Route Fetch Access".split(), t["issue"])
        horizontal = t["hs"] >> 16
        if t["valid"] & 1 and horizontal and t["hs"] != 0xffffffff and t["vs"] != 0xffffffff:
            t.update(h_period=horizontal, v_lines=(t["vs"] + horizontal - 1) // horizontal)
        result["timing"] = t
    if "fb_import" in row:
        count, code = row["fb_import"]
        names = "None BadRange InFlight NoSlot Prepare Segment".split()
        result["imports"] = dict(refused=count, last_reason=code, reason_name=label(names, code))
    if "fb_src" in row:
        fmt, planes = row["fb_src"]
        tag = fmt.to_bytes(4, "big")
        result["source"] = dict(format=fmt, planes=planes,
                                fourcc=tag.decode("ascii") if all(32 <= c < 127 for c in tag) else None)
    if "fb_vig" in row:
        vig = named(row["fb_vig"], "stage offset expected actual format flush")
        vig["stage_name"] = label(VIG, vig["stage"])
        result["vig"] = vig
    if "fb_cb4" in row:
        cb = named(row["fb_cb4"], "cbMaps cbFlips cbRestores cbFsr cbReason cbFar")
        reason = cb["cbReason"]
        cb["reason_name"] = "Vig" if reason == 0x100 else label(CB4, reason)
        # Totals survive a restore. Only an adjacent interval establishes
        # that another direct latch occurred without a recorded GOP copy.
        cb["status"] = ("fault" if cb["cbFsr"] else "error" if reason else
                        "restore_observed" if cb["cbRestores"] else
                        "zero_copy_observed" if cb["cbMaps"] and cb["cbFlips"] else
                        "mapped_only" if cb["cbMaps"] else "no_latch" if not cb["cbFlips"] else None)
        if "fb_cb_readback" in row and row["fb_cb_readback"][3]:
            cb["readback"] = named(row["fb_cb_readback"], "offset expected actual mask")
        result["cb4"] = cb
        if "fb_repeat" in row:
            cb["repeats"] = row["fb_repeat"]
        if "fb_cb_us" in row:
            cb["timing"] = named(row["fb_cb_us"], "samples submit_us observed_latch_us "
                                                    "last_observed_latch_us fast_completions")
    if "fb_clk" in row:
        result["timer"] = named(row["fb_clk"], "configured_hz flags")
        flags = result["timer"]["flags"]
        result["timer"].update(refresh_published=bool(flags & 64), refresh_publish_failed=bool(flags & 128))
    if "xr10_retry" in row:
        result["retry"] = named(row["xr10_retry"], "baseline_retained damage_retained leading_changed")
    if "gpu_move" in row:
        result["movement"] = named(row["gpu_move"], "writer global_epoch unidentified_prefix")
    if flip and "fb_native" in row:
        result["native_cost"] = native_cost(row["fb_native"], flip[2])
    if mdss:
        # Last rejection persists through a later timing-only attach or release.
        result["mdss"]["names"] = dict(zip(("stage","reject","dma","buffer"),
            (label(names, code) for names, code in zip((MDSS, MDSS, DMA, BUFFER), mdss))))
    if dp:
        status, frames, rate, samples, _ = dp
        valid = (status == 12 and frames > 0 and samples >= 2 and
                 min(abs(rate - 60000), abs(rate - 90000)) <= 1200)
        result["dp3"].update(name=label(DP3, status), measured_milli_hz=rate if valid else None)
    return result


def gpu(row):
    if not any(k in row for k in ("gpu_reg", "gpu_addon", "gpu_power", "gpu_plugin", "gpu_flow", "gpu_ws", "gpu_ab", "gpu_dcvs", "gpu_tm")):
        return None
    reg = named(row.get("gpu_reg"), "bringup_stage bringup_status service_state accelerator_stage "
                                    "accelerator_status family_status accelerator_state")
    if reg is not None:
        reg.update(bringup_name=label(GPU_BRINGUP, reg["bringup_stage"]),
                   accelerator_name=label(GPU_METAL, reg["accelerator_stage"]),
                   service_registered=(reg["service_state"] & 3) == 2,
                   accelerator_registered=(reg["accelerator_state"] & 3) == 2)
    addon = named(row.get("gpu_addon"), "stage lookup_status files failed install_error protected protect_error")
    if addon is not None:
        for key in ("lookup_status", "files", "install_error", "protect_error"):
            if addon[key] >= 1 << 31:
                addon[key] -= 1 << 32
    plugin = named(row.get("gpu_plugin"), "milestone_bits window_server_bits plugin_name_reads")
    if plugin is not None:
        for key, mask in (("milestones", "milestone_bits"), ("window_server", "window_server_bits")):
            plugin[key] = [name for bit, name in enumerate(METAL_MILESTONES) if plugin[mask] & (1 << bit)]
    fences = named(row.get("gpu_fence"), "valid issued hardware_prefix software_prefix completed_jobs "
                                      "recovery_epoch fault_epoch")
    if fences is not None:
        valid = fences["valid"]
        for key, mask in (("issued", 3), ("hardware_prefix", 1), ("software_prefix", 2)):
            if not valid & mask:
                fences[key] = None
    hardware = named(row.get("gpu_hw"), "irq_attach_status irqs cp_error_irqs cp_interrupt_status "
                                      "cp_hw_fault restart_entries reset_sequences_issued")
    if hardware is not None:
        for key in ("cp_interrupt_status", "cp_hw_fault"):
            if not hardware["cp_error_irqs"] or hardware[key] == 0xffffffff:
                hardware[key] = None
    tm = named(row.get("gpu_tm"), "flags valid_mask peak_dC age_ms accepted rejected")
    if tm:
        flags = tm["flags"]
        tm["status"] = [name for bit, name in enumerate(
            ("TRDY0", "ReadError", "InvalidChannel", "OutOfRange", "StaleScan", "Retried", "Disabled", "TRDY3"))
            if flags & (1 << bit)]
        if flags & 64:
            tm.update(controller_enabled=bool(flags & 256), controller_reset=bool(flags & 512),
                      enabled_mask=((flags >> 16) & 255) << 5)
        if tm["age_ms"] == 0xffffffff:
            tm["age_ms"] = None
    ws=named(row.get("gpu_ws"), "method19_ok method19_failed sample_mask direct_candidates "
             "async_retired independent_notified blocked_commits wait_total_100us wait_peak_us "
             "dock_init_mask dock_submits dock_refused dock_last_error")
    if ws:
        ws["sample_complete"]=(ws["sample_mask"]&63)==63
        ws["geometry"]=[name for i,name in enumerate(("split_norm_pipeline norm_draw edge_s_border_t "
            "border_s_edge_t transparent_both edge_both nontransparent_border").split(),6)
            if ws["sample_mask"]&(1<<i)]
        ws["routes"]=[name for i,name in enumerate(("capture_wait drawable_b3a8 present segments "
            "deferred_ubo event_wait shadow coalesced overlap_wait async_shadow async_after_wait "
            "inline_submit bgr10a2_draw sysmem_requested gmem_requested sysmem_1x_emitted "
            "gmem_1x_emitted capture_b3a8 capture_other").split(),13) if ws["sample_mask"]&(1<<i)]
        # #155 used bit 6 for expanded norms and recorded the axes on
        # those draws. #156 removed norm rewriting and scopes axes to MRT0.
        if "wlan_access" in row or ws["sample_mask"]>>13:
            if "wlan_errors" in row:
                if ws["sample_mask"] & (1<<7):
                    ws["routes"].append("route_config_denied")
                ws["routes"]=["scanout_b3a8" if v=="drawable_b3a8" else v for v in ws["routes"]]
            else:
                ws["fs_round_away"]=bool(ws["sample_mask"]&(1<<6))
            ws["bgr10a2_samplers"]=[v for v in ws.pop("geometry")
                                    if v not in ("split_norm_pipeline","norm_draw")]
    startup = ("mesa_selected mesa_entered b_selected e_selected f_selected tier1_reported "
               "family_suppressed early_enabled fine_emitted")
    ws_startup = startup.replace("family_suppressed", "apple4_suppressed")
    ab = observed_bits(row.get("gpu_ab"),
        "u_requested t_requested ut_requested ubwc_skipped tile_all_cleared ut_both_hit "
        + startup + " app_denied " + " ".join("ws_" + name for name in ws_startup.split()) + " ws_denied")
    modes = (None, "wb", "we", "wf", "wc", "wbc", "wm", "wbcm")
    ab_word = row.get("gpu_ab", 0)
    return dict(experiments=ab, ws_pending=modes[(ab_word >> 26) & 7],
                ws_last_armed=modes[(ab_word >> 29) & 7], registration=reg, addon=addon, plugin=plugin, hardware=hardware, fences=fences, tm=tm,
                ack_ms=named(row.get("gpu_opp"),"300 390 550 687 744 800 925 1000 1100 1175 1250"),
                compositor=ws,
                flow=named(row.get("gpu_flow"), "manifest_ok manifest_failed async_retire direct_notify "
                            "ws_sysmem ws_draw_clear fragment_wide_geometry"),
                dcvs=named(row.get("gpu_dcvs"),"flags busy_pct peak_dC cap_khz peak_ack_khz changes failures"),
                power=named(row.get("gpu_power"), "ack_gx_khz ack_peak_kBps cp_cycles_lo sample_us_lo"),
                selftest=named(row.get("gpu_selftest"), "stage status fence"),
                client=named(row.get("gpu_client"), "mounts refused wait_successes wait_errors"),
                submissions=named(row.get("gpu_submit"), "accepted refused last_fence last_status window_server_accepted"),
                recovery=named(row.get("gpu_recovery"), "hangs recovered failed last_fence last_status "
                                                        "smmu_faults_cleared_for_recovery last_fsr last_fsynr0"))


def u32_delta(x, y):
    return (y - x) & 0xffffffff


def cp_rate(a, b):
    if not all("gpu_power" in r and "gpu_hw" in r for r in (a, b)):
        return None
    gx, bw, cycles, stamp = a["gpu_power"]
    end_gx, end_bw, end_cycles, end_stamp = b["gpu_power"]
    if not (gx and bw and stamp and end_stamp) or (gx, bw) != (end_gx, end_bw):
        return None
    if a.get("gpu_dcvs", ())[5:] != b.get("gpu_dcvs", ())[5:]:
        return None
    if any(r.get("gpu_dcvs", (0,))[0] & 0x380 for r in (a,b)):
        return None
    if a.get("fb_gen") != b.get("fb_gen"):
        return None
    # The IRQ sampler stops after a restart. Do not span faults, missing
    # interrupts or recovery even if an older cached sample is present.
    if any(r["gpu_hw"][0] or any(r["gpu_hw"][5:]) for r in (a, b)):
        return None
    if b["gpu_hw"][1] <= a["gpu_hw"][1] or b["gpu_hw"][2] != a["gpu_hw"][2]:
        return None
    if a.get("gpu_fence", ())[5:] != b.get("gpu_fence", ())[5:]:
        return None
    if a.get("gpu_recovery") != b.get("gpu_recovery"):
        return None
    dt = u32_delta(stamp, end_stamp)
    elapsed = b["us"] - a["us"]
    # Writer stamps start at firstUs. CP uses mach_absolute_time with a
    # different origin. Compare spans, allowing two 20 ms sampling periods
    # plus one 60 Hz frame of skew, never more than 10% of the heartbeat.
    if not dt or abs(dt - elapsed) > min(56667, elapsed // 10):
        return None
    # A cycle word may cross zero. Discard spans long enough for an
    # unobservable full turn at the voted rate, with 5% clock tolerance.
    limit = dt * gx * 105 // 100000
    dc = u32_delta(cycles, end_cycles)
    if limit >= 1 << 32 or not 0 < dc <= limit:
        return None
    return dict(cp_cycles=dc, sample_elapsed_us=dt, effective_cp_mhz=round(dc / dt, 3))


def cb4_active(a, b, window):
    if window.get("activity") != "cb4_zero_copy" or any(a["fb_cb4"][3:5]):
        return None
    if any("fb_mdss" in r and label(MDSS, r["fb_mdss"][0]) != "Native" for r in (a, b)):
        return None
    if a.get("fb_faults") != b.get("fb_faults") or a.get("fb_import", ())[:1] != b.get("fb_import", ())[:1]:
        return None
    elapsed = b["us"] - a["us"]
    fresh = window["fb_cb4"]["cbFlips"]
    validated = window.get("fb_valid")
    # cbFlips already excludes same-slot repeats. They are separate swap
    # requests and must neither inflate nor be subtracted from fresh flips.
    result = dict(generation=b["fb_gen"], fresh_flips=fresh, repeats=window.get("fb_repeat"),
                  fresh_flip_fps=round(fresh * 1e6 / elapsed, 3),
                  ws_validated_hz=None if validated is None else round(validated * 1e6 / elapsed, 3))
    if not all("fb_cb_us" in r for r in (a, b)):
        return result
    if all("fb_pace" in r for r in (a,b)):
        gaps=[u32_delta(x,y) for x,y in zip(a["fb_pace"][:4],b["fb_pace"][:4])]
        if sum(gaps) in (fresh-1,fresh):
            result.update(periods_per_latch=gaps,last_submit_us=b["fb_pace"][4])
    # The fourth word is the last wait, not a cumulative counter. Reject
    # raced or reset timing snapshots independently of the latch count.
    start, end = a["fb_cb_us"], b["fb_cb_us"]
    count, submit, wait, fast = (u32_delta(start[i], end[i]) for i in (0, 1, 2, 4))
    # A serialized present can start just before the interval. Allow
    # two VIG wait budgets (50 ms each) for this boundary and sample skew.
    if (count == fresh and fast <= count and end[3] <= wait and
            submit + wait <= elapsed + 100000 < 1 << 32):
        result.update(timed_latches=count, fast_completions=fast,
                      mean_submit_us=round(submit / count, 2),
                      mean_observed_latch_us=round(wait / count, 2),
                      last_observed_latch_us=end[3])
    return result


def interval(a, b):
    if a is None or b["us"] <= a["us"]:
        return None
    # Never subtract states, last values, DP3's resettable observation span,
    # or records across display generations. No interpolation across holes.
    window = dict(start_us=a["us"], end_us=b["us"])
    for key in ("ykb_frames", "ykb_down", "ykb_up", "yinput_ticks", "ytp_frames", "ykb_irq", "ykb_tlmm",
                "fb_flip", "fb_cb4", "gpu_wait", "gpu_ready", "gpu_na", "gpu_guard", "xr10_copies", "xr10_changed",
                "gpu_move", "xr10_retry", "ykb_cancel_stage", "fb_repeat", "fb_valid", "fb_vsync", "fb_late"):
        if key not in a or key not in b:
            continue
        if key.startswith(("fb_", "gpu_", "xr10_")) and ("fb_gen" not in a or a["fb_gen"] != b.get("fb_gen")):
            continue
        if key == "ykb_irq":
            delta = [y-x for x, y in zip(a[key][1:], b[key][1:])]
        elif key in ("fb_cb4", "ykb_tlmm"):
            count = 3 if key == "fb_cb4" else 2
            delta = [y-x for x, y in zip(a[key][:count], b[key][:count])]
            if key == "fb_cb4":
                delta[1] = u32_delta(a[key][1], b[key][1])
                if delta[1] >= 1 << 31:
                    return None
        elif key in ("fb_valid", "fb_vsync", "fb_late", "fb_repeat"):
            delta = [u32_delta(a[key], b[key])]
            if delta[0] >= 1 << 31:
                return None
        elif key in ("fb_flip", "gpu_guard", "gpu_move", "xr10_retry", "ykb_cancel_stage"):
            delta = [y-x for x, y in zip(a[key], b[key])]
        else:
            delta = [b[key]-a[key]]
        if min(delta) < 0:
            return None
        window[key] = delta if len(delta) > 1 else delta[0]
    if "ykb_irq" in window:
        window["ykb_irq"] = named(window["ykb_irq"], "wakes reports fallbacks")
    if "ykb_tlmm" in window:
        window["ykb_tlmm"] = named(window["ykb_tlmm"], "irqs spurious")
    if "gpu_guard" in window:
        window["gpu_guard"] = named(window["gpu_guard"], "tracked global changed unavailable other")
    if "fb_flip" in window:
        _, _, confirmed, restored, _ = window["fb_flip"]
        if any(not v[0] and any(v[1:]) or v[2] > v[1] for v in (a["fb_flip"], b["fb_flip"])):
            return None
        window["fb_flip"] = named(window["fb_flip"], "installed queued confirmed gop_restored refused")
        if all("fb_native" in r and native_cost(r["fb_native"], r["fb_flip"][2]) is not None
               for r in (a, b)):
            delta = [y-x for x, y in zip(a["fb_native"], b["fb_native"])]
            if min(delta) >= 0:
                part = native_cost(delta, confirmed)
                if part and part["frames"]:
                    window["native_cost"] = part
        # Both events can occur between heartbeats. Their order is unknown.
        copies = window.get("xr10_copies")
        if confirmed or restored or copies:
            if confirmed:
                window["activity"] = "mixed" if (copies or restored) else "flip_confirmed"
            else:
                window["activity"] = "gop_restored" if restored else "gop_xr10_copy"
    if "fb_cb4" in window:
        direct = named(window["fb_cb4"], "cbMaps cbFlips cbRestores")
        window["fb_cb4"] = direct
        if direct["cbFlips"]:
            if not b["fb_cb4"][0]:
                return None
            if direct["cbRestores"] or window.get("xr10_copies") or "activity" in window:
                window["activity"] = "mixed"
            elif window.get("xr10_copies") == 0 and not any(b["fb_cb4"][3:5]):
                window["activity"] = "cb4_zero_copy"
        elif direct["cbRestores"]:
            window["activity"] = "gop_restored"
        elif (window.get("fb_repeat") and window.get("xr10_copies") == 0 and
              b["fb_cb4"][0] and b["fb_cb4"][1] and not any(b["fb_cb4"][3:5]) and
              "activity" not in window):
            window["activity"] = "cb4_repeat"
    if "xr10_changed" in window:
        if "xr10_copies" not in window:
            del window["xr10_changed"]
        elif (window["xr10_changed"] > window["xr10_copies"] or
              any(row["xr10_changed"] > row["xr10_copies"] for row in (a, b))):
            return None
    # Adreno's singleton outlives display generations. Only cumulative
    # counts qualify here. The global fence prefixes wrap and can reset.
    gpu_delta = {}
    for field, indexes, names in (
        ("gpu_client", (0, 1, 2, 3), "mounts refused wait_successes wait_errors"),
        ("gpu_submit", (0, 1, 4), "accepted refused window_server_accepted"),
        ("gpu_fence", (4,), "completed_jobs"),
        ("gpu_hw", (1, 2, 5, 6), "irqs cp_error_irqs restart_entries reset_sequences_issued"),
        ("gpu_recovery", (0, 1, 2, 5), "hangs recovered failed smmu_faults_cleared_for_recovery"),
    ):
        if field in a and field in b:
            values = [b[field][i]-a[field][i] for i in indexes]
            if min(values) >= 0:
                gpu_delta[field] = named(values, names)
    power = cp_rate(a, b)
    if power:
        gpu_delta["gpu_power"] = power
    if gpu_delta:
        window["adreno"] = gpu_delta
    active = cb4_active(a, b, window)
    if active:
        window["cb4_active"] = active
    if (window.get("ykb_up", 0) and keyboard(a)["balance"] is not None and
            keyboard(b)["balance"] == "balanced"):
        window["release_observed_balanced_at_end"] = True
    return window if len(window) > 2 else None


def request_records(words):
    queries = {108:"TX_CHAIN_POWER", 175:"DESENSE", 194:"DESENSE_LEVEL"}
    records = [dict(is_set=bool(w >> 31), req_type=(w >> 16) & 32767, errno=(w >> 8) & 255,
                    count=w & 255) for w in words if w]
    for record in records:
        if not record["is_set"] and record["req_type"] in queries:
            record["name"] = queries[record["req_type"]]
    return records


def wifi_requests(words):
    # Two disjoint SET views. An accepted compatibility hint did not
    # perform an operation and must not appear among failed requests.
    gets = {}
    replies = ("none", "scalar", "raw4", "version_value8", "parent16", "empty_stats")
    for key, status in zip((96, 97, 115, 28, 57), words[6:11]):
        code = status & 255
        if code:
            gets[str(key)] = dict(requested=(status >> 8) & 4095,
                                  reply=label(replies, (status >> 20) & 15),
                                  errno=code - 1, calls_mod256=status >> 24)
    # Presence bits distinguish scan-related hints from actual SET 10/86.
    scan_types = (47, 90, 93, 176, 193, 211, 267, 360, 382)
    return dict(set_errors=request_records(words[:3]), ignored_sets=request_records(words[3:6]),
                gets=gets, set_calls=words[11] & 0x7fffff,
                scan_related_sets=[t for i, t in enumerate(scan_types, 23) if words[11] & (1 << i)])


def wifi_transport(words):
    values = named(words[1:7], "unsupported_selectors before_attach bad_input_size "
                               "input_read_failed unknown_ioctl wire_sets")
    values["selectors"] = [i for i in range(31) if words[0] & (1 << i)]
    values["selector_ge31"] = bool(words[0] >> 31)
    caps = words[7]
    values["last_caps"] = (dict(failed=bool(caps & (1 << 30)), returned=caps & 65535,
                                named_scan=bool(caps & (1 << 16)),
                                scan_done_event=bool(caps & (1 << 17))) if caps >> 31 else None)
    return values


def job_status(word):
    return dict(kind=label((None, "exit", "errno", "signal"), word >> 16),
                code=word & 65535) if word else None


def xpc_events(word):
    kinds = (None, "create_failed", "connection_invalid", "connection_interrupted",
             "termination_imminent", "other_error", "unexpected_object")
    return dict(last=label(kinds, word & 255), count=word >> 16,
                seen=[name for i, name in enumerate(kinds[1:]) if word & (1 << (8 + i))])


def platform_state(row):
    cpu=None
    if "cpu_opp" in row:
        s,*levels=row["cpu_opp"]
        clusters=[]
        for i,word in enumerate(levels[:3]):
            dc=(word>>20)&2047
            clusters.append(dict(amu_mhz=word&8191,duty_pct=(word>>13)&127,peak_dC=None if dc==2047 else dc,
                                 sensors_valid=bool(word>>31),request=levels[3+i],readback=levels[6+i]))
        cpu=dict(stage=s&255,command=(s>>8)&255,status=(s>>16)-(65536 if s>>31 else 0),clusters=clusters)
    wifi=named(row.get("wlan"),"stage error firmware pool_mib driver_stage driver_error scans state control interrupts")
    bt=named(row.get("bt"),"stage error uart_status patch_segments nvm_segments tty_opens")
    if bt and "bt_uart" in row:
        detail=named(row["bt_uart"],"reason version status dma fifo")
        reasons=("None Pins Protocol Version FifoLayout Readback Gsi Dma TxBusy RxOwner "
                 "Changing CancelTimeout RxDrain FifoMode Clocks Power").split()
        reason=detail["reason"]
        detail["name"]=reasons[reason] if reason<len(reasons) else "Unknown"
        dma,fifo=detail["dma"],detail["fifo"]
        detail.update(dma_debug=dma&65535,dma_enabled=bool(dma&(1<<16)),gsi=(dma>>20)&15,
                      fifo_disabled=bool(dma&(1<<24)),rx_opcode=dma>>27,
                      tx_depth=fifo>>24,rx_depth=(fifo>>16)&255,tx_used=(fifo>>8)&255,rx_used=fifo&255)
        bt["uart"]=detail
    if wifi and "wlan_ctl" in row:
        ctl=named(row["wlan_ctl"],"flags power_attempts scans_sent status bss_count")
        for bit,name in enumerate("wanted primary powered info_ok scanning scanned pending".split()):
            ctl[name]=bool(ctl["flags"]&(1<<bit))
        for shift,name in enumerate(("info_status","scan_status","done_status")):
            value=(ctl["status"]>>(8*shift))&255
            ctl[name]=value-1 if value else None
        ctl["queue_errno"]=ctl["status"]>>24
        wifi["station"]=ctl
    if wifi and "wlan_access" in row:
        wifi["access"]=named(row["wlan_access"],"client_opens admin_opens early_opens scan_denied")
    if wifi and "wlan_errors" in row:
        failures = row["wlan_errors"]
        evt=failures[7]
        kinds=(None,"attach","receive","send","close","close_failed_attach","stale_owner")
        wifi["errors"]=dict(recent=request_records(failures[:3]),frequent=request_records(failures[3:6]),
                            disconnects=failures[6],control=label(kinds,evt>>24),
                            station_flags=(evt>>16)&255,prior_error=label(kinds,(evt>>8)&255),
                            control_errno=(evt&255) or None)
    if wifi and "wlan_iouc" in row:
        wifi["transport"] = wifi_transport(row["wlan_iouc"])
    if wifi and "wlan_req" in row:
        wifi["requests"] = wifi_requests(row["wlan_req"])
    if wifi and "wlan_cc" in row:
        sizes, status = row["wlan_cc"]
        code = status & 255
        wifi["country"] = dict(requested=sizes & 65535, room=sizes >> 16,
                               returned=(status >> 8) & 7, errno=code-1 if code else None,
                               via_client=bool(status & (1 << 11)), scalar=bool(status & (1 << 12)),
                               oversize=bool(status & (1 << 13)), null_data=bool(status & (1 << 14)),
                               descriptor_error=bool(status & (1 << 15)),
                               calls_mod256=(status >> 16) & 255, scalar_ok_mod256=status >> 24)
    if wifi and "wlan_notify" in row:
        requested, batches, pending, peak = row["wlan_notify"]
        count = pending & 65535
        oldest = (pending >> 16) & 32767 if count else 0
        wifi["notify"] = dict(requested=requested, batches=batches, in_flight=count,
                              oldest_request=oldest or None,
                              oldest_is_set=bool(pending >> 31) if oldest else None,
                              max_handler_us=peak)
    if wifi and "wlan_menu" in row:
        reads, cache, nss = row["wlan_menu"]
        wifi["menu"] = dict(
            airportd_get19_mod65536=reads & 65535, airportd_nodes_mod65536=reads >> 16,
            cache_posts_mod16777216=cache >> 8, cache_errno=(cache & 255)-1 if cache & 255 else None,
            get353_mod65536=nss >> 16, get353_errno=(nss & 255)-1 if nss & 255 else None,
            link_nss=(nss >> 8) & 255 if (nss & 255)==1 else None)
    if wifi and "wlan_link" in row:
        link=named(row["wlan_link"], "bsd_set19 client_set19 denied invalid get19_reads get_last set_last power_event")
        for key in ("get_last","set_last","power_event"):
            code=link[key]&255
            link[key+"_errno"]=code-1 if code else None
        for key in ("get_last","set_last"):
            link[key+"_length"]=(link[key]>>8)&65535
        link["reported_on"]=bool(link["get_last"]&(1<<24)) if link["get_last_errno"]==0 else None
        link["via_client"]=bool(link["set_last"]&(1<<24)) if link["set_last"] else None
        link["power_events"]=link["power_event"]>>8
        wifi["link"]=link
    if wifi and "wlan_path" in row:
        path=named(row["wlan_path"],"power_off power_on caps_reads scan_status")
        path["scan_errno"]=path["scan_status"]-1 if path["scan_status"] else None
        wifi["path"]=path
    if wifi and "wlan_ui" in row:
        ui=named(row["wlan_ui"],"ioctls clients scan_sets result_reads records expired events join")
        def rc(word,shift):
            code=(word>>shift)&255
            return code-1 if code else None
        ui.update(driver_available_errno=rc(ui["events"],0),scan_done_errno=rc(ui["events"],8),
                  assoc_done_errno=rc(ui["events"],16),scan_posts_mod256=ui["events"]>>24,
                  joins_mod256=ui["join"]&255,join_errno=rc(ui["join"],8),
                  assoc_status=(ui["join"]>>16)&255,result_errno=rc(ui["join"],24))
        wifi["ui"]=ui
    if bt and "bt_host" in row:
        host=named(row["bt_host"][:8],"flags last_error failed_ioctl opcode ack radio_error progress rejected_opcode")
        for word,category,names in [
            ("flags","observed","registered bootstrap boot init unsupported ready open_attempt open close "
             "ioctl read write hci_command hci_event vendor_refused "
             "launcher h4_ready tool_kicked tool_failed listener xpc_peer daemon_kicked daemon_failed tty_present "
             "stock_released release_failed stock_restored restore_failed listener_error listener_timeout invalid_job"),
            ("progress","discovery","inquiry le_scan inquiry_result le_report connect connected pairing "
             "authenticated encrypted ssp_complete")]:
            host[category]=[name for i,name in enumerate(names.split()) if host[word]&(1<<i)]
        # Keep discovery distinct from service publication and the client
        # route. A failed or unattempted query cannot prove absence.
        progress = host["progress"]
        if progress >> 10:
            registry = ("registry_checked chosen_found chosen_address_ok dt_found dt_address_ok "
                        "dt_encoding_ok dt_speed_ok service_transport_ok")
            host["registry"] = observed_bits((progress >> 10) & 255, registry)
            for key, shift in (("pre", 18), ("post", 23)):
                bits = progress >> shift
                match_ok = bool(bits & 2)
                child_ok = bool(bits & 8)
                host[key] = dict(checked=bool(bits & 1), match_ok=match_ok,
                                 controller=bool(bits & 4) if match_ok else None,
                                 children_ok=child_ok, client=bool(bits & 16) if child_ok else None)
            host["messages"] = observed_bits(progress >> 28,
                "dictionary peer_name_bluetoothd peer_name_other peer_name_unknown")
        stage=host["last_error"]>>16
        host["error_stage"]={0:None,1:"query",2:"open",3:"ioctl",4:"read",5:"write"}.get(stage,"unknown")
        host["errno"]=host["last_error"]&65535
        if len(row["bt_host"])==16:
            steps="disable_stock bootout_stock enable_board bootstrap_board kickstart_host bootout_board enable_stock bootstrap_stock".split()
            if "bt_xpc" in row:
                steps[5] = "kickstart_board"  # formerly bootout_board
            host["launch"] = {key: job_status(w) for key, w in zip(steps, row["bt_host"][8:])}
            if 6 <= stage < 6+len(steps):
                step=steps[stage-6]
                host["error_stage"]=step
                host["last_launch_code"]=host["errno"]
                host["errno"]=None
        for word in ("ack","radio_error"):
            w=host[word]
            if w:
                host[word+"_fields"]=dict(event=w>>24,status=(w>>16)&255,code=w&65535)
        if "bt_xpc" in row:
            stock, board, listener, peer = row["bt_xpc"]
            host["xpc"] = dict(stock_print=job_status(stock), board_print=job_status(board),
                               listener=xpc_events(listener), peer=xpc_events(peer))
        bt["host"]=host
    platform=dict(cpu=cpu,wifi=wifi,bluetooth=bt)
    if "ui_us" in row:
        platform["interaction"]=named(row["ui_us"],"make_reports superseded_before_ws "
            "ws_samples max_make_to_ws_us ws_over_33ms ws_expired latch_samples "
            "max_ws_to_latch_us latch_over_33ms latch_expired gpu_hint_ticks superseded_before_latch")
    return platform


def battery(row):
    result=named(row.get("batt"), "stage percent power_flags error publications")
    if result and (result["stage"]!=8 or result["percent"]>100 or not result["publications"]):
        result["percent"]=None
        result["power_flags"]=None
    if "braw" in row:
        raw = named(row["braw"], "reject rejectedCount infoBytes unit design full designMv cycles "
                                 "statusBytes state capacity rate mv powerState source deciK")
        # Empty or contended telemetry is all zero. It cannot prove acceptance.
        raw["reject_name"] = label(BATTERY_REJECT, raw["reject"]) if any(row["braw"]) else None
        result = dict(result or {}, raw=raw)
    return result


def mouse(row):
    result = named(row.get("ss0_mouse"), "stage port speed error attaches packets published disconnects")
    if "ss0_dma" in row or "ss0_hub" in row:
        result = dict(result or {},
                      dma=named(row.get("ss0_dma"), "mode reason bank slot smr fsr offset actual"),
                      hub=named(row.get("ss0_hub"), "hubs ports scans resets route tt_slot tt_port flags"))
    return result


def segment(rows):
    if not rows:
        return None
    # The final heartbeat can be idle, after PM teardown or mid-submit.
    # Count comparable windows and retain the last complete GPU sample
    # with its own timestamp. Never infer presentation from fence cursors.
    paths = {}
    active = []
    last_running = None
    last_complete = None
    previous = None
    for row in rows:
        if row.get("fb_mdss",(0,))[0]==18 and "fb_irq" in row:
            last_running=dict(**platform_state(row),tick=row.get("tick"),us=row["us"],display=display(row),
                keyboard=keyboard(row),battery=battery(row),adreno=gpu(row),
                mouse=mouse(row),ss0_mouse=row.get("ss0_mouse"))
        delta = interval(previous, row)
        if delta and "activity" in delta:
            path = delta["activity"]
            paths[path] = paths.get(path, 0) + 1
            if "cb4_active" in delta:
                power = delta.get("adreno", {}).get("gpu_power", {})
                active.append(dict(start_us=delta["start_us"], end_us=delta["end_us"],
                                   effective_cp_mhz=power.get("effective_cp_mhz"), **delta["cb4_active"]))
        if all(key in row for key in ("gpu_reg", "gpu_submit", "gpu_fence", "gpu_recovery")):
            last_complete = row
        previous = row
    complete = None
    if last_complete is not None:
        complete = dict(us=last_complete["us"], tick=last_complete.get("tick"),
                        adreno=gpu(last_complete))
    return dict(start_us=rows[0]["us"], end_us=rows[-1]["us"], heartbeats=len(rows),
                activity_intervals=paths, cb4_active_intervals=active, last_complete_gpu=complete,
                last_running=last_running)


def shutdown(payload):
    # Multiple PM workers can have concurrent driver calls and ACK waits.
    pending, done, marks = {}, [], []
    for line in payload.splitlines():
        if b"Darwin Kernel Version " in line or b"bytes omitted]" in line:
            pending.clear()
            done.clear()
            marks.clear()
        match=re.fullmatch(rb"Yoga halt: at=(\d{1,20}) op=([\w-]+) target=(\w{0,48}) id=(\d{1,20}) begin=(\d{1,20}) us=(\d{1,20})",line)
        if not match:
            continue
        at,op,target,identity,begin,us=match.groups()
        event=dict(at=int(at),op=op.decode(),target=target.decode(),id=int(identity),us=int(us))
        key=(op,target,identity)
        if op in (b'requested',b'platform',b'timeout',b'psci',b'psci-return'):
            marks.append(event)
        elif int(begin):
            if pending.pop((*key,int(begin)),None):
                done.append(event)
        else:
            pending[(*key,int(at))]=event
    return dict(timeout=any(x['op']=='timeout' for x in marks),marks=marks,
                outstanding=list(pending.values()),completed=done)


def observed_bits(word, names):
    if word is None:
        return None
    return [name for i, name in enumerate(names.split()) if name != "-" and word & (1 << i)]


def summarize(payload):
    rows = []
    before, row, early, boundary = latest(payload, rows)
    delta = interval(before, row)
    if before and not delta:
        boundary = "incomparable_counters"
    counts = {key: row[key] for key in (
        "yinput_ticks ykb_cancel ykb_cancel_stage ykb_tail ykb_invalid ykb_empty ykb_filtered ykb_init_rc ykb_open "
        "ytp_frames ytp_evt gpu_wait gpu_ready gpu_na gpu_us gpu_sw gpu_guard gpu_wake "
        "fb_faults fb_rejected fb_retired fb_valid fb_vsync fb_late p0_bad fb_pulse fb_wash xr10_copies xr10_changed "
        "xr10_total_ticks xr10_map_ticks xr10_flush_ticks xr10_over_budget xr10_unstable"
    ).split() if key in row}
    return dict(us=row.get("us"), tick=row.get("tick"), boundary=boundary,
                **platform_state(row),shutdown=shutdown(payload),
                diagnostic=observed_bits(row.get("diag_bits") or None,
                    "collected csr_custom fs_disabled stock_visible board_visible board_running "
                    "host_running tty_present controller interface primary h4_ready wd_en0 airport_key "
                    "cwf_created wifi_added no_match cache_miss invalid_interface wifi_scan_issue "
                    "bt_ipc_issue bt_transport_issue denied log_ok"),
                battery=battery(row),
                mouse=mouse(row),
                segment=segment(rows), mdss_log=early, keyboard=keyboard(row), display=display(row), adreno=gpu(row),
                counters=counts, interval=delta,
                note="Null is unknown. Balanced totals do not prove all releases reached userspace. "
                     "DP3 measures timing, CB4 counts direct latches, XR10 counts GOP copies. "
                     "WS validation includes repeats. Effective CP MHz includes idle and clock gating. "
                     "HFI ACK reports a request. Neither value measures the PLL directly. "
                     "Adreno completion totals include kernel jobs. Metal initializer milestones are reported by userspace. "
                     "Fence counters do not establish Metal acceleration or application FPS.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--decoded", type=Path, help="decoded writer text, default stdin")
    source.add_argument("--snapshot", type=Path, help="local copy of YOGALOG1, verified by read-yoga-boot-log.py")
    parser.add_argument("--previous", action="store_true", help="older verified slot, possibly the same boot")
    args = parser.parse_args()
    if args.previous and not args.snapshot:
        parser.error("--previous requires --snapshot")
    info = {}
    try:
        if args.snapshot:
            reader = runpy.run_path(str(Path(__file__).with_name("read-yoga-boot-log.py")))
            seq, panic, payload = reader["read_log"](args.snapshot.read_bytes(), args.previous)
            info = dict(snapshot=seq, panic=bool(panic))
        else:
            payload = args.decoded.read_bytes() if args.decoded else sys.stdin.buffer.read()
    except (ValueError, OSError) as error:
        parser.exit(1, f"{error}\n")
    print(json.dumps({**info, **summarize(payload)}, indent=2))


if __name__ == "__main__":
    main()
