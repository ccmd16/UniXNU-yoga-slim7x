// SPDX-License-Identifier: MIT
// X1E80100 INTF5 / DP3 boot mode. See dpu_hw_intf.c, dpu_hw_ctl.c and
// sqlsec f3b09b64 X1EGopDisplay.cpp::initDpuVsync. One sample per timer
// callback. No sleeps on the framebuffer gate and no mode programming.
#pragma once
#include "YogaPanelClock.h"

namespace yoga::dpu::hamoa {
struct Intf5Counters {
    static constexpr uint32_t base=0x39000, enable=base+0xa8, frame=base+0xac, line=base+0xb0;
    enum Phase : uint32_t { None, Probe, Write, Verify, Measure, Measured,
                            Stalled, Access, WrongMode, WrongRate };
    enum : uint32_t { TriedEnable=1, Flushed=2, FrameMoved=4, LineMoved=8 };
    enum Step { Initial, Inspect, Settle, Latch, Drain };
    Step step=Initial;
    unsigned polls=0, delayMs=0;
    uint32_t enBefore=0,enAfter=0,l0=0,l1=0,f0=0,f1=0,actions=0;
    bool waiting() const {return step!=Initial;}
    bool observed() const {return actions&FrameMoved;}

    // Some firmware leaves EN low even though the counters are live.
    // A changing line is a hint. Require a real frame edge before using
    // a non-echoing counter and then measure the full 60 Hz interval.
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
        uint32_t te=0,hs=0,vs=0;
        if(!b.rd(base,te) || !b.rd(base+8,hs) || !b.rd(base+12,vs)) return Status::ReadFailed;
        if(!(te&1u) || hs!=((1512u<<16)|16u) || vs!=1512u*2880u)
            return Status::Fingerprint;
        if(!b.rd(frame,f1) || !b.rd(line,l1)) return Status::ReadFailed;
        if(l1>=2880u) return Status::Unstable;
        if(step==Initial) {
            f0=f1;l0=l1;
            return later(Inspect,1);
        }
        if(l1!=l0) actions|=LineMoved;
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
                return later(Inspect,20);
            }
            if(!echo) {
                if(!b.writableMdp() || !b.wr(enable,3)) return Status::ReadFailed;
                b.barrier();
                actions|=TriedEnable;
                polls=0;
                return later(Settle,1);
            }
        }
        if(step==Settle && !polls) {
            polls=1;
            return later(Settle,20);
        }
        if(step==Drain || !direct) return Status::CountersOff;

        // A shadowed register may require an interface flush. Only issue
        // the single INTF5 bit on an idle CTL0 exclusively routed to DP3.
        // Do not flush other pending planes, clocks or timing registers.
        uint32_t route=0,pipes=0,busy=0;
        if(!b.rd(0x150f4,route) || !b.rd(0x150fc,pipes) || !b.rd(0x15018,busy))
            return Status::ReadFailed;
        if(route!=(1u<<5) || pipes!=0x30000u) return Status::CountersOff;
        if(busy) return ++polls<60 ? later(Latch,1) : Status::CountersOff;
        const auto mode=b.checkIntf5Route();
        if(mode!=Status::Ready) return mode;
        if(!b.wr(0x15110,1u<<5)) return Status::ReadFailed;
        b.barrier();
        if(!b.wr(0x15018,1u<<31)) return Status::ReadFailed;
        b.barrier();
        actions|=Flushed;
        polls=0;
        return later(Drain,20);
    }
};
} // namespace yoga::dpu::hamoa
