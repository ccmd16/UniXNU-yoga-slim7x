// SPDX-License-Identifier: MIT
// X1E80100 INTF5 / DP3 boot mode. See dpu_hw_intf.c, dpu_hw_ctl.c and
// sqlsec f3b09b64 X1EGopDisplay.cpp::initDpuVsync. One sample per timer
// callback. No sleeps on the framebuffer gate and no mode programming.
#pragma once
#include "YogaPanelClock.h"
#include "YogaVigScanout.h"

namespace yoga::dpu::hamoa {
struct Intf5Counters {
    static constexpr uint32_t base=0x39000, enable=base+0xa8, frame=base+0xac, line=base+0xb0;
    enum Phase : uint32_t { None, Probe, Write, Verify, Measure, Measured,
                            Stalled, Access, WrongMode, WrongRate };
    enum : uint32_t { TriedEnable=1, Flushed=2, FrameMoved=4, LineMoved=8 };
    // Raw firmware values are separate from the legacy fb_intf5 group.
    // Keep them even when the first probe fails before reading a counter.
    enum Issue : uint32_t { Good, EngineOff, Period, Geometry, Changed, Route, Fetch, InvalidAccess };
    panel::Timing mode{};
    uint32_t te=0,route=0,pipes=0,valid=0;
    Issue issue=Good;
    enum Step { Initial, Inspect, Settle, Latch, Drain };
    Step step=Initial;
    unsigned polls=0, delayMs=0;
    uint32_t enBefore=0,enAfter=0,l0=0,l1=0,f0=0,f1=0,actions=0;
    bool waiting() const {return step!=Initial;}
    bool observed() const {return actions&FrameMoved;}

    // Some firmware leaves EN low even though the counters are live.
    // A changing line is a hint. Require a real frame edge before using
    // a non-echoing counter and then measure a full calibration interval.
    static constexpr unsigned probeMs=panel::delayMs(panel::kMinMilliHz,1)+1;
    Status later(Step next,unsigned ms) {
        step=next;
        delayMs=ms;
        return Status::Waiting;
    }
    template<class Bus> Status probe(Bus &b,bool direct) {
        uint32_t en=0;
        if(!b.rd(enable,en)) return Status::ReadFailed;
        enAfter=en;
        if(step==Initial) {
            enBefore=en;
            if(!direct && (en&3u)==3u) return Status::Ready;
        }
        const auto modeStatus=b.readBootTiming(step!=Initial);
        if(modeStatus!=Status::Ready) return modeStatus;
        if(!b.rd(frame,f1) || !b.rd(line,l1)) return Status::ReadFailed;
        // A disabled LINE_COUNT may still contain a stale value. Validate
        // live lines against the sampled period only once the beam is read.
        if(step==Initial) {
            f0=f1;l0=l1;
            return later(Inspect,1);
        }
        if(l1!=l0 && l1<mode.lines() && l0<mode.lines()) actions|=LineMoved;
        if(f1!=f0) actions|=FrameMoved;
        if(step==Drain) {
            uint32_t busy=0;
            if(!b.rd(0x15018,busy)) return Status::ReadFailed;
            if(busy&(1u<<31))
                return ++polls<60 ? later(Drain,1) : Status::CountersOff;
        }
        const bool echo=(en&3u)==3u;
        if(observed() || (!direct && echo)) return Status::Ready;
        if(step==Inspect) {
            if(!polls && (echo || (actions&LineMoved))) {
                polls=1;
                return later(Inspect,probeMs);
            }
            if(!echo) {
                if(direct) {
                    uint32_t busy=0;
                    if(!b.rd(0x15018,busy)) return Status::ReadFailed;
                    if(busy) return ++polls<60 ? later(Inspect,1) : Status::CountersOff;
                    const auto path=b.checkIntf5Route();
                    if(path!=Status::Ready) return path;
                }
                if(!b.writableMdp() || !b.wr(enable,3)) return Status::ReadFailed;
                b.barrier();
                actions|=TriedEnable;
                polls=0;
                return later(Settle,1);
            }
        }
        if(step==Settle && !polls) {
            polls=1;
            return later(Settle,probeMs);
        }
        if(step==Drain || !direct) return Status::CountersOff;

        // A shadowed register may require an interface flush. Only issue
        // the single INTF5 bit on an idle CTL0 exclusively routed to DP3.
        // Do not flush other pending planes, clocks or timing registers.
        uint32_t busy=0;
        if(!b.rd(0x15018,busy)) return Status::ReadFailed;
        if(busy) return ++polls<60 ? later(Latch,1) : Status::CountersOff;
        const auto path=b.checkIntf5Route();
        if(path!=Status::Ready) return path;
        if(!b.wr(0x15110,1u<<5)) return Status::ReadFailed;
        b.barrier();
        if(!b.wr(0x15018,1u<<31)) return Status::ReadFailed;
        b.barrier();
        actions|=Flushed;
        polls=0;
        return later(Drain,probeMs);
    }
};
} // namespace yoga::dpu::hamoa
