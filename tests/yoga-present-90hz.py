#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
from pathlib import Path
from runpy import run_path

inspect=run_path(str(Path(__file__).resolve().parents[1]/"tools/yoga-present-90hz.py"))["inspect"]

def make(hz=90, missing=None, late=False):
    events=[]
    def emit(t,phase,origin,frame=""):
        events.append((t,phase,frame,origin))
    for i in range(hz+1):
        t=round(i*1_000_000_000/hz)
        emit(t,"vblank","panel")
        if i==hz:
            break
        frame=str(i)
        if i!=missing:
            emit(t,"latched","panel",frame)
        if i:
            emit(t-7_000_000-(6_000_000 if late and 1<i<11 else 0),"render_begin","compositor",frame)
            emit(t-1_000_000,"gpu_done","gpu",frame)
            emit(t-3_000_000,"present_submit","driver",frame)
    rank={p:i for i,p in enumerate(("vblank","latched","render_begin","present_submit","gpu_done"))}
    events.sort(key=lambda e:(e[0],rank[e[1]]))
    return [dict(sequence=i,time_ns=t,phase=phase,frame=frame,origin=origin)
            for i,(t,phase,frame,origin) in enumerate(events)]

perfect=inspect(make(),90,1)
assert perfect["steady_90hz_pass"], perfect
assert perfect["render_begin_to_gpu_done"]==dict(p50_ms=6.0,p95_ms=6.0,p99_ms=6.0)
assert perfect["hardware_vblank_hz"]==90.0
assert perfect["distinct_visible_frames_spacing"]["p99_ms"]==11.1111
miss=inspect(make(missing=38),90,1)
assert not miss["steady_90hz_pass"] and miss["missing_content_slots"]==1
slow=inspect(make(late=True),90,1)
assert not slow["steady_90hz_pass"] and slow["render_begin_to_gpu_done"]["p99_ms"]==12
assert not inspect(make(),60,1)["steady_90hz_pass"]
assert not inspect(make(hz=60),90,1)["steady_90hz_pass"]
# An unmatched GPU completion from the middle must not disappear from proof.
orphan=make()
where=next(i for i,r in enumerate(orphan) if int(r["time_ns"])>=400000000)
orphan.insert(where,dict(orphan[where],phase="gpu_done",origin="gpu",frame="orphan"))
for i,r in enumerate(orphan): r["sequence"]=i
broken=inspect(orphan,90,1)
assert not broken["steady_90hz_pass"] and broken["incomplete_frames"]==1
# The single warmup latch is allowed, not an impossible extra completion for it.
bad_warm=make()
i=next(i for i,r in enumerate(bad_warm) if int(r["time_ns"])>=300000000)
bad_warm.insert(i,dict(bad_warm[i],phase="gpu_done",origin="gpu",frame="0"))
for i,r in enumerate(bad_warm): r["sequence"]=i
assert not inspect(bad_warm,90,1)["steady_90hz_pass"]
# A queued render beginning inside the drain tail is not an unmatched completion.
tail=make()
tail.insert(-1,dict(tail[-1],time_ns=tail[-1]["time_ns"]-1,
                    phase="render_begin",origin="compositor",frame="next"))
for i,r in enumerate(tail): r["sequence"]=i
assert inspect(tail,90,1)["steady_90hz_pass"]
for bad in ("gap","copy","timer","after-closing"):
    trace=make()
    if bad=="gap":
        del trace[25]
    elif bad=="after-closing":
        trace.append(dict(trace[-1],sequence=trace[-1]["sequence"]+1,phase="render_begin",
                          origin="compositor",frame="after-close"))
    elif bad=="copy":
        trace[1]["origin"]="cpu_copy"
    else:
        trace[0]["origin"]="timer"
    try:
        inspect(trace,90,1)
    except ValueError:
        pass
    else:
        raise AssertionError(f"invalid evidence accepted: {bad}")
print("PASS: 90 Hz qualification rejects false mode, missing frames, slow rendering and software-only evidence")
