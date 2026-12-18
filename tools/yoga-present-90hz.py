#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Evaluate 90 Hz steady-state proof, not CPU copy counters or software vsync.

Use one drained, chronological monotonic event stream from a continuous
unique-frame animation. CSV columns: sequence,time_ns,phase,frame,origin.
Sequences must cover every record in this export without gaps. Use isolated
steady-state clips with the first record vblank and last record vblank.
Physical events must come from the DPU or equivalent hardware timing.
"""
import argparse
import csv
import json
import math
from pathlib import Path

PERIOD_NS = 1_000_000_000 / 90
PHASE = {
    "vblank": "panel", "latched": "panel", "render_begin": "compositor",
    "gpu_done": "gpu", "present_submit": "driver",
}

def percentiles(values):
    v = sorted(values)
    return {f"p{p}_ms": round(v[math.ceil(p*len(v)/100)-1]/1_000_000, 4)
            for p in (50, 95, 99)} if v else {}

def inspect(rows, mode_hz, minimum_s=60):
    frames, blanks = {}, []
    start, active, seq, latest = None, None, None, -1
    last_phase=None
    for row in rows:
        try:
            index, t = int(row["sequence"]), int(row["time_ns"])
            phase, frame, origin = row["phase"], row["frame"], row["origin"]
        except (ValueError, KeyError) as e:
            raise ValueError("bad event row") from e
        if t < 0 or t < latest or index < 0 or (seq is not None and index != seq+1):
            raise ValueError("trace gap or out-of-order event")
        latest, seq, last_phase = t, index, phase
        if phase not in PHASE or PHASE[phase] != origin:
            raise ValueError(f"unverified phase source: {phase}={origin}")
        if phase == "vblank":
            if frame or (blanks and t == blanks[-1][0]):
                raise ValueError("invalid hardware vblank")
            if start is None:
                start = t
            blanks.append([t, None])
            active = t
            continue
        if active is None or not frame:
            raise ValueError("events must lie inside the hardware capture window")
        times = frames.setdefault(frame,{})
        if phase in times:
            raise ValueError(f"duplicate {phase} event")
        if phase == "latched":
            if blanks[-1][1] is not None or t-active > PERIOD_NS/2:
                raise ValueError("latch not correlated with a unique hardware vblank")
            blanks[-1][1] = frame
        times[phase] = t
    if len(blanks)<2 or last_phase!="vblank" or blanks[-1][0] != latest or blanks[-1][1] is not None:
        raise ValueError("finish capture at a closing hardware vblank, before its latch")
    span = blanks[-1][0]-start
    intervals = [b[0]-a[0] for a,b in zip(blanks,blanks[1:])]
    hz = len(intervals)*1_000_000_000/span
    render, gpu_to_latch, submit_to_latch, latched_times = [], [], [], []
    incomplete = 0
    for f in frames.values():
        keys = ("render_begin","gpu_done","present_submit","latched")
        # Permit one warm-up latch whose start was outside this capture.
        warmup = set(f)=={"latched"} and f["latched"]==start
        if all(k in f for k in keys):
            render_from, gpu, submit, visible = (f[k] for k in keys)
            if not (render_from <= gpu <= visible and render_from <= submit <= visible):
                raise ValueError("frame phase timestamps are inconsistent")
            render.append(gpu-render_from)
            gpu_to_latch.append(visible-gpu)
            submit_to_latch.append(visible-submit)
            latched_times.append(visible)
        elif not warmup:
            # The only expected incomplete lifecycle is work started in the
            # trailing pipeline. Never silently accept a dangling completion.
            drain_tail=("latched" not in f and "render_begin" in f
                        and f["render_begin"]>=latest-2*PERIOD_NS
                        and all(t>=f["render_begin"] for t in f.values()))
            if not drain_tail: incomplete += 1
    latched_times.sort()
    steps = [b-a for a,b in zip(latched_times,latched_times[1:])]
    missed_slots = sum(s[1] is None for s in blanks[:-1])
    late_panel = sum(t > PERIOD_NS*1.05 for t in intervals)
    render_over = sum(t > PERIOD_NS for t in render)
    # Conservative evidence gate for this workload. 90 nominal is not sufficient.
    select99 = lambda values: sorted(values)[math.ceil(0.99*len(values))-1]
    approved = (mode_hz == 90 and span >= minimum_s*1_000_000_000 and abs(hz-90)<=0.9
                and not incomplete and not missed_slots and not late_panel and render
                and select99(render) <= PERIOD_NS and steps
                and select99(steps) <= PERIOD_NS*1.05)
    return {"observed_s": round(span/1_000_000_000,3), "hardware_mode_hz": mode_hz,
            "hardware_vblank_hz": round(hz,3), "active_slots": len(intervals),
            "missing_content_slots": missed_slots, "late_hardware_slots": late_panel,
            "incomplete_frames": incomplete, "render_deadline_misses": render_over,
            "steady_90hz_pass": bool(approved), "render_begin_to_gpu_done": percentiles(render),
            "gpu_done_to_visible_latch": percentiles(gpu_to_latch),
            "present_submit_to_visible_latch": percentiles(submit_to_latch),
            "hardware_vblank_spacing": percentiles(intervals),
            "distinct_visible_frames_spacing": percentiles(steps)}

def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("trace", type=Path)
    args.add_argument("--hardware-mode-hz", type=int, required=True,
                      help="readback from hardware, not the userspace-requested rate")
    args.add_argument("--min-seconds", type=int, default=60)
    ns = args.parse_args()
    if ns.min_seconds < 1:
        args.error("min-seconds must be at least 1")
    with ns.trace.open(newline="") as src:
        result = inspect(csv.DictReader(src),ns.hardware_mode_hz,ns.min_seconds)
    print(json.dumps(result,indent=2))
    return 0 if result["steady_90hz_pass"] else 1

if __name__ == "__main__":
    raise SystemExit(main())
