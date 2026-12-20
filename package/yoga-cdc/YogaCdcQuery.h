// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace yoga {
// Only this fixed set of published counters is visible. No register selector,
// HID payload, pixels, pointer, command interpreter or write operation.
struct LiveStatus {
    uint64_t us, writer, kbd, edges, irq, arm, hold, pointer, mdss, gate;
    uint64_t copies, changed, unstable, confirmed, globalAlias, fenceUnavailable;
};
extern "C" void yoga_live_status(LiveStatus *out);

struct CdcQuery {
    static constexpr unsigned MaxReply = 384;
    uint32_t id;
    unsigned used;
    bool invalid, answered;
    uint64_t last;

    void reset() { id=0; used=0; invalid=false; }

    // Exactly YQ1 SP [0-9a-f]{8} LF, even across bulk packet boundaries.
    // Limit work per poll; after a drop never accept a partial command suffix.
    bool consume(const uint8_t *bytes, unsigned mask, uint32_t tail, uint32_t head,
                 uint64_t now, uint32_t &answer) {
        if (head-tail > 64 || head-tail > mask+1u) {
            reset(); invalid=true;
            return false;
        }
        bool reply=false;
        for (;tail!=head;++tail) {
            const uint8_t c=bytes[tail&mask];
            if (c=='\n') {
                if (!invalid && used==12 && !reply && (!answered || now-last>=4800000)) {
                    // At most four snapshots per second at 19.2 MHz, including
                    // across DTR cycles. One admitted request per worker poll.
                    answer=id; reply=true; answered=true; last=now;
                }
                reset();
            } else if (!invalid) {
                if (used<4) invalid=c!="YQ1 "[used];
                else if (used>=12) invalid=true;
                else if (c>='0' && c<='9') id=(id<<4)|(c-'0');
                else if (c>='a' && c<='f') id=(id<<4)|(c-'a'+10);
                else invalid=true;
                ++used;
            }
        }
        return reply;
    }

    // Fixed ASCII frame between RS and US so a response does not consume a
    // newline in an interrupted kernel log record. Never inserted in disk logs.
    static unsigned format(uint8_t (&buf)[MaxReply], uint32_t token, const LiveStatus &s) {
        const uint64_t values[]={s.us,s.writer,s.kbd,s.edges,s.irq,s.arm,s.hold,s.pointer,
            s.mdss,s.gate,s.copies,s.changed,s.unstable,s.confirmed,s.globalAlias,s.fenceUnavailable};
        static_assert(14+sizeof(values)/sizeof(*values)*17<=MaxReply);
        unsigned n=0;
        buf[n++]=0x1e; buf[n++]='Y'; buf[n++]='A'; buf[n++]='1';
        auto hex=[&](uint64_t value,unsigned digits) {
            buf[n++]=' ';
            while (digits) buf[n++]="0123456789abcdef"[(value>>(4*--digits))&15];
        };
        hex(token,8);
        for (auto value:values) hex(value,16);
        buf[n++]=0x1f;
        return n;
    }
};
} // namespace yoga
