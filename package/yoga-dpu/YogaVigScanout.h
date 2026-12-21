// SPDX-License-Identifier: BSD-2-Clause-Patent AND MIT
// XnuDisplay via xnulinux / Droid-VM. BSD terms reproduced in YogaDpuSmmu.h.
// Adapted from sqlsec/Snapdragon-Hackintosh f3b09b6423285ada8f43e8861f366564e156e82c
// X1EGopDisplay.cpp, X1EDpu10Bit.h and X1EDpuPcc.h. See LICENSE.sqlsec.
// Copyright (c) 2026 sqlsec and the Snapdragon Hackintosh contributors
#pragma once
#include <stdint.h>
#include "YogaPanelClock.h"

namespace yoga::dpu::hamoa {
// Only the inherited, unscaled, linear dual VIG layout. No timing writes.
// All accesses go through the panel's guarded MDP mapping, on its workloop.
struct VigScanout {
    static constexpr uint32_t flush=0x15018, vig=3, dspp=1u<<29, frame=0x390ac;
    static constexpr uint32_t bgra=0x237ff, xr=0x276ff, unpack=0x03020001;
    static constexpr uint32_t width=2944, height=1840, pitch=width*4, bytes=pitch*height;
    // Linux dpu_hw_ctl.c fetch_tbl and catalog/dpu_9_2_x1e80100.h:
    // VIG0..3 at 16..19, DMA0..5 at 0..5. A third fetcher could lose
    // its mapping on the CB4 switch. Preserve the entire word on adoption.
    static constexpr uint32_t fetchActive=0x150fc, fetchPair=3u<<16;
    // INTF0..8 are the nine X1E interfaces. Only DP3 on INTF5 may
    // consume a CTL0 update on this board.
    static constexpr uint32_t intfActive=0x150f4;
    static constexpr bool validRoute(uint32_t value) {
        return (value & 0x1ffu)==(1u<<5);
    }
    static constexpr bool validFetch(uint32_t value) {
        return (value & ((15u<<16)|63u))==fetchPair;
    }
    // dpu_hw_sspp.c and mdp_format.c: linear interleaved AR24/XR24.
    // Four tight 8-bit components have no padding for ALIGN_MSB to shift.
    // C3 enable is optional, but XRGB still unpacks the fourth element.
    static constexpr bool validBgra(uint32_t format) {
        constexpr uint32_t optional=(1u<<8)|(1u<<18);
        return (format&~optional)==(bgra&~optional);
    }
    static constexpr bool validUnpack(uint32_t format,uint32_t pattern) {
        return validBgra(format) && pattern==unpack;
    }
    static constexpr bool validOperation(uint32_t operation) {
        // Preserve PE_OVERRIDE, IGC enable/ROM and dormant BWC quality.
        // BWC_EN, flips, deinterlace and unknown modes remain forbidden.
        constexpr uint32_t inherited=(1u<<31)|(7u<<16)|(3u<<1);
        return !(operation&~inherited);
    }
    static constexpr uint32_t pipe(unsigned i) {return 0x4000+i*0x2000;}
    static constexpr uint32_t pcc(unsigned i) {return 0x55700+i*0x2000;}
    struct Firmware {
        uint32_t address, stride, format, pattern, operation, ubwc, fetch, size, x, delta, pcc[13];
    } saved[2]{};
    struct Issue { uint32_t stage,offset,expected,actual; } issue{};
    uint32_t boot{}, front{}, lastFlush{}, activePipes{}, attempted{};
    uint32_t observedFrame{};
    bool pccSaved{};
    bool reject(uint32_t stage,uint32_t off,uint32_t expected,uint32_t actual) {
        if(!issue.stage) issue={stage,off,expected,actual};
        return false;
    }
    template<class Bus> bool read(Bus &b,uint32_t off,uint32_t &value) {
        if(!b.rd(off,value)) return reject(7,off,0,0);
        if(off==flush) lastFlush=value;
        return true;
    }
    template<class Bus> bool write(Bus &b,uint32_t off,uint32_t value) {
        if(!b.wr(off,value)) return reject(7,off,value,0);
        if(off==flush) lastFlush=value;
        return true;
    }
    bool xrActive{}, decoding{}, dirty{}, colourDirty{}, valid{};
    bool attemptedWide{}, bootAttempt{};
    struct Transaction {
        uint32_t mask, address, before;
        bool wide, decode, restoring;
    } pending{};
    uint64_t started{};
    unsigned waits{};
    enum class Result { Ready, Visible, Pending, Retry, Fault };
    template<class Bus> Result wait(Bus &b) {
        const auto now=b.us();
        if(!waits) started=now;
        if(++waits>128 || now-started>=50000) {
            if(lastFlush) reject(8,flush,0,lastFlush);
            else reject(8,frame,pending.before+1,pending.before);
            return Result::Fault;
        }
        return Result::Pending;
    }
    template<class Bus> Result idle(Bus &b) {
        uint32_t busy=0;
        if(!read(b,flush,busy)) return Result::Fault;
        if(busy) return wait(b);
        waits=0;
        return Result::Ready;
    }
    template<class Bus> bool eq(Bus &b,uint32_t off,uint32_t expect) {
        uint32_t word=0;
        return read(b,off,word) && (word==expect || reject(6,off,expect,word));
    }
    template<class Bus> bool layout(Bus &b,uint32_t address,bool wide,bool recovering=false) {
        if(!eq(b,fetchActive,activePipes)) return false;
        for(unsigned h=0;h<2;++h) {
            const auto v=pipe(h);
            const auto &s=saved[h];
            if(!eq(b,v,s.size) || !eq(b,v+8,s.x) || !eq(b,v+12,s.size)) return false;
            // A partial store can leave either pipe at an old or new
            // address. Never overwrite a foreign plane during rollback.
            uint32_t addr=0,format=0;
            if(!read(b,v+0x14,addr)) return false;
            if(addr!=address+s.delta && !(recovering &&
               ((bootAttempt && addr==boot+s.delta) || addr==attempted+s.delta)))
                return reject(6,v+0x14,address+s.delta,addr);
            if(!eq(b,v+0x24,s.stride) || !read(b,v+0x30,format)) return false;
            const auto expected=wide?xr:s.format;
            if(format!=expected && !(recovering &&
               ((bootAttempt && format==s.format) || format==(attemptedWide?xr:s.format))))
                return reject(6,v+0x30,expected,format);
            if(!eq(b,v+0x34,s.pattern) ||
               !eq(b,v+0x38,s.operation) || !eq(b,v+0x44,s.ubwc) || !eq(b,v+0x48,s.fetch))
                return false;
        }
        return true;
    }
    template<class Bus> Result adopt(Bus &b,uint64_t console) {
        if(valid || dirty || !console || console>UINT32_MAX-bytes+1ull ||
           (console&4095)) return Result::Fault;
        const auto ready=idle(b);
        if(ready!=Result::Ready) return ready;
        if(!read(b,fetchActive,activePipes)) return Result::Fault;
        if(!validFetch(activePipes)) {
            reject(6,fetchActive,fetchPair,activePipes);
            return Result::Fault;
        }
        // Prove exact, contiguous coverage of every row. Each pipe must
        // fetch its own span with no scaling. The right pipe may divide
        // the split between an address displacement and an X crop.
        uint32_t start=0;
        for(unsigned h=0;h<2;++h) {
            auto &s=saved[h];
            const auto v=pipe(h);
            if(!read(b,v,s.size) || !read(b,v+8,s.x) || !read(b,v+0x14,s.address) ||
               !read(b,v+0x24,s.stride) || !read(b,v+0x30,s.format) ||
               !read(b,v+0x34,s.pattern) || !read(b,v+0x38,s.operation) ||
               !read(b,v+0x44,s.ubwc) || !read(b,v+0x48,s.fetch)) return Result::Fault;
            const auto span=s.size&0xffffu;
            if((s.size>>16)!=height || !span || (h ? span!=width-start : span>=width))
                reject(6,v,(height<<16)|(h?width-start:width/2),s.size);
            if(s.x>start) reject(6,v+8,start,s.x);
            if(issue.stage) return Result::Fault;
            s.delta=(start-s.x)*4;
            if(s.address!=console+s.delta) reject(6,v+0x14,uint32_t(console)+s.delta,s.address);
            if((s.stride&0xffffu)!=pitch) reject(6,v+0x24,pitch,s.stride);
            if(!validBgra(s.format)) reject(6,v+0x30,bgra,s.format);
            if(!validUnpack(s.format,s.pattern)) reject(6,v+0x34,unpack,s.pattern);
            if(!validOperation(s.operation)) reject(6,v+0x38,0,s.operation);
            if(issue.stage) return Result::Fault;
            start+=span;
        }
        if(!layout(b,uint32_t(console),false)) return Result::Fault;
        const auto stable=idle(b);
        if(stable!=Result::Ready) return stable;
        boot=front=saved[0].address;
        valid=true;
        return Result::Ready;
    }
    // DPU PCC v6, signed S3.15. XR10 codes 384 and 894 represent black
    // and white. The two halves latch with the same CTL transaction.
    static constexpr uint32_t coefficient(unsigned i) {
        return i==0 ? 1u : i<=3 ? (0u-(384*32768+255)/510)&0x3ffffu :
               (i==4 || i==8 || i==12) ? (1023*32768+255)/510 : 0u;
    }
    template<class Bus> Result commit(Bus &b,uint32_t addr,bool wide,bool restoring,bool decode=false) {
        const bool colour=decode!=decoding || colourDirty;
        uint32_t before=0;
        if(!read(b,frame,before)) return Result::Fault;
        if(!restoring || !dirty) {
            attempted=addr;
            attemptedWide=wide;
        }
        bootAttempt=restoring;
        dirty=true;
        if(colour) colourDirty=true;
        for(unsigned h=0;h<2;++h) {
            if(colour) {
                for(unsigned i=1;i<=13;++i) {
                    const unsigned j=i%13; // enable last
                    const auto value=decode?coefficient(j):saved[h].pcc[j];
                    if(!write(b,pcc(h)+4*j,value) || !eq(b,pcc(h)+4*j,value)) return Result::Fault;
                }
                if(!write(b,0x1513c+4*h,1u<<4)) return Result::Fault;
            }
            const auto format=wide?xr:saved[h].format;
            if((wide!=xrActive || (restoring && attemptedWide)) &&
               !write(b,pipe(h)+0x30,format)) return Result::Fault;
            if(!write(b,pipe(h)+0x14,restoring?saved[h].address:addr+saved[h].delta)) return Result::Fault;
        }
        b.barrier();
        const uint32_t mask=vig|(colour?dspp:0);
        if(!write(b,flush,mask)) return Result::Fault;
        b.barrier();
        pending={mask,addr,before,wide,decode,restoring};
        // A frame edge during the two address stores cannot retire this
        // request. The first admissible edge is after CTL_FLUSH was issued.
        if(!read(b,frame,pending.before)) return Result::Fault;
        return wait(b);
    }
    // One observation per callback. A timer firing cannot prove a latch.
    template<class Bus> Result poll(Bus &b,bool draining=false) {
        if(!pending.mask) return Result::Fault;
        uint32_t busy=0,now=0;
        if((!draining && !pending.restoring && !b.healthy()) ||
           !read(b,flush,busy) || !read(b,frame,now)) return Result::Fault;
        if((busy&pending.mask) || now==pending.before) return wait(b);
        // Apply the same frame proof while draining. An unsigned wrap is
        // valid, a reset must not retire a still-reachable DMA mapping.
        const auto stamp=b.us();
        if(stamp<started || !panel::plausible(now-pending.before,stamp-started,b.cadenceMilliHz())) {
            reject(6,frame,pending.before+1,now);
            return Result::Fault;
        }
        if(!layout(b,pending.address,pending.wide)) {
            // Flush is drained, but a bad readback cannot retire this
            // frame. Keep dirty set for a separate firmware transaction.
            pending={};
            waits=0;
            return Result::Fault;
        }
        observedFrame=now;
        front=pending.address;
        xrActive=pending.wide;
        decoding=pending.decode;
        dirty=colourDirty=false;
        pending={};
        waits=0;
        return Result::Visible;
    }
    template<class Bus,class Current> Result present(Bus &b,uint32_t addr,bool wide,Current current,bool decode=false) {
        // Preserve an inherited calibration. The ordinary b3a8 path does
        // not need to program the PCC, even when firmware left it on.
        if(!valid || dirty || addr<0x10000000u || addr>0x18000000u-bytes ||
           (addr&0x01ffffffu) || (decode && !wide) || !b.healthy()) return Result::Fault;
        // The paired UNORM path never touches PCC. Capture its state only
        // before an explicit XR-range conversion, never as an adoption gate.
        if(decode && !pccSaved) {
            for(unsigned h=0;h<2;++h) {
                for(unsigned i=0;i<13;++i)
                    if(!read(b,pcc(h)+4*i,saved[h].pcc[i])) return Result::Fault;
                if(saved[h].pcc[0]) {
                    reject(6,pcc(h),0,saved[h].pcc[0]);
                    return Result::Fault;
                }
            }
            pccSaved=true;
        }
        const bool same=addr==front && wide==xrActive && decode==decoding;
        if(!same) {
            const auto ready=idle(b);
            if(ready!=Result::Ready) return ready;
        }
        if(!layout(b,front,xrActive)) return Result::Fault;
        if(!current()) return Result::Retry;
        if(same) return Result::Visible;
        return commit(b,addr,wide,false,decode);
    }
    template<class Bus> Result restore(Bus &b) {
        if(!valid) return dirty?Result::Fault:Result::Visible;
        if(pending.mask) {
            // A failed or cancelled frame may still be fetching. Wait for
            // its bits to drain before issuing a separate boot transaction.
            const auto done=poll(b,true);
            if(done!=Result::Visible) return done;
        }
        const auto ready=idle(b);
        if(ready!=Result::Ready) return ready;
        if(!layout(b,front,xrActive,dirty)) return Result::Fault;
        if(!dirty && front==boot && !xrActive) return Result::Visible;
        // A partially written transaction is dirty even if front still says GOP.
        return commit(b,boot,false,true);
    }
};
} // namespace yoga::dpu::hamoa
