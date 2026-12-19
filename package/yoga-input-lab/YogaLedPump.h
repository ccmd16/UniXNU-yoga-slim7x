// SPDX-License-Identifier: MIT
#pragma once
// Serialized by the QUP work loop. Only an explicit output request can
// schedule a transfer. A deferred request has not touched the controller.
struct YogaLedPump {
    unsigned sent=0, rejected=0, faults=0, deferred=0;
    unsigned attempts=0;
    uint8_t desired=0, applied=0;
    bool known=false;

    template<class Write>
    unsigned tick(bool changed,uint8_t bits,Write write,unsigned ok,unsigned busy,unsigned invalid) {
        if (changed) {
            desired=bits;
            attempts=known && bits==applied ? 0 : 8;
        }
        if (!attempts) return ok;
        const unsigned result=write(desired);
        if (result==busy) {
            ++deferred;
            if (!--attempts) ++rejected;
            return ok;
        }
        attempts=0;
        if (result==invalid) { ++rejected; return ok; }
        if (result!=ok) { ++faults; return result; }
        ++sent;
        known=true;
        applied=desired;
        return ok;
    }
    uint64_t counters() const {
        auto sat=[](unsigned n)->uint64_t {return n>65535?65535:n;};
        return sat(sent) | (sat(rejected)<<16) | (sat(faults)<<32) | (sat(deferred)<<48);
    }
};
