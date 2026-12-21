// SPDX-License-Identifier: MIT
// Single-client GLINK v1 for the 83ED firmware's existing lite ADSP.
// See YogaBattery.h for the pinned battery protocol reference.
#pragma once
#include "YogaBattery.h"

namespace yoga_batt {

// Only one worker may call this object. No DSP boot, transport reset, clock
// vote, interrupt grab, RX clear or charger settings. Never attach to an edge
// with a previous AP cursor. Require an unsolicited remote VERSION first.
struct Link {
    Layout layout;
    uint32_t head, tail, peer, intent, sentIntent, expected, nextQuery;
    uint32_t filled, remaining, rxPrefix[11];
    uint32_t ticks, deadline, completed;
    bool ready, opened, acknowledged, offered, requested, inflight, reuse;
    Info info;
    Sample sample;
    Raw raw;
    uint32_t replies, failures;

    enum Command : uint32_t {
        Version=0, VersionAck=1, Open=2, Close=3, OpenAck=4, Intent=5, Done=6,
        Need=7, Grant=8, Data=9, Continue=12, Notify=13, Reuse=14, Signals=15
    };
    static constexpr uint32_t local=1, bufferBytes=2048;
    static uint32_t header(uint32_t command, uint32_t cid) { return command|(cid<<16); }
    static uint32_t align8(uint32_t n) { return (n+7)&~7u; }

    template<class Bus>
    Error check(Bus &b, uint32_t &available, uint32_t &space) const {
        const auto d=layout.desc.offset;
        uint32_t remoteTail, localHead, localTail, remoteHead;
        if (!b.read(d,remoteTail) || !b.read(d+4,localHead) ||
            !b.read(d+8,localTail) || !b.read(d+12,remoteHead)) return Access;
        if (localHead!=head || localTail!=tail || (!ready && remoteTail)) return Owned;
        if (remoteTail>=layout.tx.size || remoteHead>=layout.rx.size ||
            ((remoteTail|remoteHead)&7)) return Format;
        available=(layout.rx.size+remoteHead-tail)%layout.rx.size;
        const auto used=(layout.tx.size+head-remoteTail)%layout.tx.size;
        if (layout.tx.size-used<16) return Format;
        space=layout.tx.size-used-16; // GLINK full + read-notify reservations
        b.barrier();
        return Good;
    }

    template<class Bus>
    Error send(Bus &b, const uint32_t *words, uint32_t bytes) {
        uint32_t avail, room;
        Error err=check(b,avail,room);
        if (err) return err;
        if (room<bytes) return Channel;
        for (uint32_t i=0; i<bytes; i+=4)
            if (!b.write(layout.tx.offset+(head+i)%layout.tx.size,words[i/4])) return Access;
        b.barrier();
        head=(head+bytes)%layout.tx.size;
        if (!b.write(layout.desc.offset+4,head) || !b.kick()) return Access;
        return Good;
    }
    template<class Bus>
    Error command(Bus &b, Command op, uint32_t cid, uint32_t value) {
        const uint32_t words[]={header(op,cid),value};
        return send(b,words,sizeof(words));
    }

    Error message(uint32_t length) {
        const auto *p=rxPrefix;
        if (length<12) return Packet;
        if (p[0]!=batteryOwner || p[1]!=1 || !expected || p[2]!=expected) return Good;
        Reject reason;
        ++replies;
        if (expected==infoOp) {
            const auto rejected=raw.rejected;
            raw={};
            raw.rejected=rejected;
            reason=decodeInfo(p+3,length-12,info,raw);
            nextQuery=statusOp;
        } else {
            reason=decodeStatus(p+3,length-12,info,sample,raw);
            nextQuery=0;
            if (!reason) {
                ++completed;
                failures=0;
            }
        }
        expected=0;
        deadline=ticks+100;
        raw.reject=reason;
        if (!reason) return Good;
        ++raw.rejected;
        if (reason==InfoSize || reason==StatusSize) return Packet;
        // A transient gauge reading must not poison the next pair. Consume
        // the frame and retry INFO at the normal cadence. Bound stale data.
        nextQuery=0;
        return ++failures>=3 ? Measurement : Good;
    }

    template<class Bus>
    Error receive(Bus &b, uint32_t available) {
        const auto read=[&](uint32_t pos,uint32_t &v) {
            return pos<available && b.read(layout.rx.offset+(tail+pos)%layout.rx.size,v);
        };
        uint32_t h, arg;
        if (!read(0,h) || !read(4,arg)) return Access;
        const uint32_t op=h&65535, cid=h>>16;
        uint32_t size=8;
        Error err=Good;
        if (!ready) {
            if (op!=Version || cid!=1) return NoVersion;
            reuse=arg&1;
            if ((err=command(b,Version,1,reuse))) return err;
            ready=true;
            err=command(b,VersionAck,1,reuse);
        } else if (op==VersionAck && cid==1) {
            if (arg!=uint32_t(reuse)) return Channel;
        } else if (op==Open) {
            const uint32_t n=arg&65535;
            if (!n || n>128 || available<8+align8(n)) return Packet;
            size+=align8(n);
            bool match=n==sizeof(channelName);
            for (uint32_t i=0; match && i<n; i+=4) {
                uint32_t word;
                if (!read(8+i,word)) return Access;
                for (uint32_t j=0; j<4 && i+j<n; ++j)
                    if (uint8_t(word>>(8*j))!=uint8_t(channelName[i+j])) match=false;
            }
            // Unsolicited opens for other services remain unacknowledged.
            if (match) {
                if (!cid || peer) return Channel;
                peer=cid;
                err=command(b,OpenAck,cid,0);
            }
        } else if (op==OpenAck && cid==local && opened) {
            acknowledged=true;
        } else if (op==Notify) {
            if (!b.kick()) return Access;
        } else if (!peer || cid!=peer) {
            return Channel; // foreign live channel or remote restart
        } else if (op==Intent) {
            if (!arg || arg>64 || available<8+8*arg) return Packet;
            size+=8*arg;
            for (uint32_t i=0; i<arg; ++i) {
                uint32_t bytes, id;
                if (!read(8+8*i,bytes) || !read(12+8*i,id)) return Access;
                if (!intent && id && bytes>=16 && !(inflight && id==sentIntent))
                    intent=id;
            }
            if (intent) requested=false;
        } else if (op==Done || op==Reuse) {
            if (!inflight || sentIntent!=arg) return Channel;
            inflight=false;
            if (op==Reuse && !intent) intent=arg;
        } else if (op==Need) {
            err=command(b,Grant,local,offered && !filled && arg<=bufferBytes);
        } else if (op==Data || op==Continue) {
            if (!offered || arg!=1 || (op==Data)!=(filled==0) || available<16) return Packet;
            uint32_t part, left;
            if (!read(8,part) || !read(12,left)) return Access;
            if (!part || part>bufferBytes-filled || left>bufferBytes-filled-part ||
                (filled && part+left!=remaining) || 16+align8(part)>available) return Packet;
            size=16+align8(part);
            // The prefix contains all measurements. Do not copy serials or UIDs.
            for (uint32_t i=0; i<part && filled+i<sizeof(rxPrefix); i+=4) {
                uint32_t v;
                if (!read(16+i,v)) return Access;
                auto *dst=reinterpret_cast<uint8_t *>(rxPrefix);
                for (uint32_t j=0; j<4 && i+j<part && filled+i+j<sizeof(rxPrefix); ++j)
                    dst[filled+i+j]=uint8_t(v>>(8*j));
            }
            filled+=part;
            remaining=left;
            if (!left) {
                err=command(b,reuse ? Reuse : Done,local,1);
                if (!err) err=message(filled);
                filled=0;
                offered=reuse;
            }
        } else if (op!=Signals && !(op==Grant && arg==1)) return Channel;
        if (err) return err;
        uint32_t avail, space;
        if ((err=check(b,avail,space))) return err;
        if (avail<size) return Owned;
        tail=(tail+size)%layout.rx.size;
        b.barrier();
        if (!b.write(layout.desc.offset+8,tail)) return Access;
        return Good;
    }

    // 100 ms ticks. Bound work even if the DSP continuously writes frames.
    template<class Bus>
    Error step(Bus &b) {
        if (++ticks==1) { deadline=100; nextQuery=infoOp; }
        if (int32_t(ticks-deadline)>=0) return ready ? Timeout : NoVersion;
        for (unsigned n=0; n<16; ++n) {
            uint32_t avail, room;
            Error err=check(b,avail,room);
            if (err) return err;
            if (!avail) break;
            if (room<32) return Good;
            if ((err=receive(b,avail))) return err;
        }
        if (!ready) return Good;
        uint32_t avail, room;
        Error err=check(b,avail,room);
        if (err || avail || room<32) return err;
        if (!opened) {
            uint32_t frame[8]={header(Open,local),sizeof(channelName)};
            static_assert(sizeof(channelName)<=sizeof(frame)-8,"open name");
            __builtin_memcpy(frame+2,channelName,sizeof(channelName));
            opened=true;
            return send(b,frame,sizeof(frame));
        }
        if (!peer || !acknowledged) return Good;
        if (!offered) {
            const uint32_t offer[]={header(Intent,local),1,bufferBytes,1};
            offered=true;
            return send(b,offer,sizeof(offer));
        }
        if (expected || inflight) return Good;
        if (!nextQuery && int32_t(deadline-ticks)<=50) nextQuery=infoOp;
        if (!nextQuery) return Good;
        if (!intent) {
            if (requested) return Good;
            requested=true;
            return command(b,Need,local,16);
        }
        const uint32_t request[]={header(Data,local),intent,16,0,batteryOwner,1,nextQuery,0};
        expected=nextQuery;
        sentIntent=intent;
        intent=0;
        inflight=true;
        return send(b,request,sizeof(request));
    }
};
} // namespace yoga_batt
