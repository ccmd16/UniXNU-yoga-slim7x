#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Summarize Yoga writer counters from read-yoga-boot-log.py stdout or a local snapshot.

All totals come from the last complete heartbeat. Only the last adjacent interval
can show *new* activity. The CB4 fault register contains a device IOVA.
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

# YogaBootLog.cpp checkpoint. Unknown fields are deliberately discarded.
SIZES = {
    **dict.fromkeys("tick yinput_ticks xr10_copies xr10_changed xr10_total_ticks xr10_map_ticks "
                    "xr10_flush_ticks xr10_over_budget".split(), (64,)),
    **dict.fromkeys("ykb_frames ytp_frames yinput_denial yinput_endpoint ykb_open fb_gen fb_faults "
                    "fb_rejected fb_retired gpu_wait gpu_ready gpu_na xr10_unstable p0_bad".split(), (32,)),
    **dict.fromkeys("ykb_state ykb_why ykb_init_rc ykb_cancel ykb_empty ykb_invalid ykb_filtered".split(), (16,)),
    "ykb_down": (32,), "ykb_up": (32,), "ykb_irq": (16,)*4, "ykb_hold": (16,)*4,
    "ykb_recheck": (16, 16, 16, 8, 8), "ykb_cancel_stage": (16,)*3, "ykb_tail": (16,),
    "ykb_arm": (8, 8, 16, 16, 16),
    "ykb_tlmm": (32, 32, 16, 16), "ykb_led": (16,)*4,
    "ykb_sync": (16,)*4, "ypoll_us": (24, 24, 16), "ytp_evt": (8, 8, 16, 16, 16),
    "fb_mdss": (8,)*4, "fb_flip": (32,)*5, "fb_dp3": (32,)*5,
    "fb_cb4": (32, 32, 32, 32, 32, 64),
    "fb_gate": (32,), "fb_clk": (32, 32), "xr10_retry": (32,)*3,
    "gpu_move": (32,)*3,
    "fb_native": (64,)*6, "gpu_guard": (32,)*5,
    "fb_pulse": (32,)*2, "fb_wash": (32,)*5,
    "gpu_sw": (32,)*3, "gpu_wake": (32,)*4, "gpu_us": (64, 32, 32),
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
        if not sep or name in result or len(items) != len(SIZES[name]):
            return None
        if any(not item.isdigit() or len(item) > 20 or int(item) >= 1 << bits
               for item, bits in zip(items, SIZES[name])):
            return None
        result[name] = int(value) if len(items) == 1 else tuple(map(int, items))
    return result if result else None


def latest(payload):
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
        row = fields(body[len(WRITER):]) if (full and t is not None and
                body.startswith(WRITER) and len(line) != 2046 and len(line) < 4094 and
                b" record_omitted=" not in body) else None
        if row is not None:
            row["us"] = t
            if row == last:
                continue
        if row is None or (last and t == last["us"]):
            last = prior = None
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
                  dp3=named(dp, "status frames milli_hz samples gaps"),
                  flips=named(flip, "installed queued confirmed gop_restored refused"))
    if "fb_gate" in row:
        result["clock_gate"] = clock_gate(row["fb_gate"], "fb_cb4" in row)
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
        result["cb4"] = cb
    if "fb_clk" in row:
        result["timer"] = named(row["fb_clk"], "configured_hz flags")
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


def interval(a, b):
    if a is None:
        return None
    # Never subtract states, last values, DP3's resettable observation span,
    # or records across display generations. No interpolation across holes.
    window = dict(start_us=a["us"], end_us=b["us"])
    for key in ("ykb_frames", "ykb_down", "ykb_up", "yinput_ticks", "ytp_frames", "ykb_irq", "ykb_tlmm",
                "fb_flip", "fb_cb4", "gpu_wait", "gpu_ready", "gpu_na", "gpu_guard", "xr10_copies", "xr10_changed",
                "gpu_move", "xr10_retry", "ykb_cancel_stage"):
        if key not in a or key not in b:
            continue
        if key.startswith(("fb_", "gpu_", "xr10_")) and ("fb_gen" not in a or a["fb_gen"] != b.get("fb_gen")):
            continue
        if key == "ykb_irq":
            delta = [y-x for x, y in zip(a[key][1:], b[key][1:])]
        elif key in ("fb_cb4", "ykb_tlmm"):
            count = 3 if key == "fb_cb4" else 2
            delta = [y-x for x, y in zip(a[key][:count], b[key][:count])]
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
    if "xr10_changed" in window:
        if "xr10_copies" not in window:
            del window["xr10_changed"]
        elif (window["xr10_changed"] > window["xr10_copies"] or
              any(row["xr10_changed"] > row["xr10_copies"] for row in (a, b))):
            return None
    if (window.get("ykb_up", 0) and keyboard(a)["balance"] is not None and
            keyboard(b)["balance"] == "balanced"):
        window["release_observed_balanced_at_end"] = True
    return window if len(window) > 2 else None


def summarize(payload):
    before, row, early, boundary = latest(payload)
    delta = interval(before, row)
    if before and not delta:
        boundary = "incomparable_counters"
    counts = {key: row[key] for key in (
        "yinput_ticks ykb_cancel ykb_cancel_stage ykb_tail ykb_invalid ykb_empty ykb_filtered ykb_init_rc ykb_open "
        "ytp_frames ytp_evt gpu_wait gpu_ready gpu_na gpu_us gpu_sw gpu_guard gpu_wake "
        "fb_faults fb_rejected fb_retired p0_bad fb_pulse fb_wash xr10_copies xr10_changed "
        "xr10_total_ticks xr10_map_ticks xr10_flush_ticks xr10_over_budget xr10_unstable"
    ).split() if key in row}
    return dict(us=row.get("us"), tick=row.get("tick"), boundary=boundary,
                mdss_log=early, keyboard=keyboard(row), display=display(row),
                counters=counts, interval=delta,
                note="Null is unknown. Balanced totals do not prove all releases reached userspace. "
                     "DP3 measures timing, CB4 counts direct latches, XR10 counts GOP copies. "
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
