// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdint>
#include "../package/yoga-input-lab/YogaLedPump.h"
int main() {
    YogaLedPump pump;
    enum {ok=0, busy=7, invalid=8, lost=9};
    unsigned calls=0, value=999, status=ok;
    auto step=[&](bool received, uint8_t bits=0){
        return pump.tick(received,bits,[&](uint8_t b) {
            ++calls;value=b;return status;
        },ok,busy,invalid);
    };
    assert(step(false)==ok && calls==0);
    assert(step(true,0)==ok && calls==1 && value==0);
    assert(step(true,0)==ok && calls==1);
    status=busy;
    assert(step(true,2)==ok && calls==2);
    assert(step(true,0)==ok && calls==2 && !pump.attempts);
    assert(step(true,2)==ok);
    for(unsigned i=0;i<10;++i) assert(step(false)==ok);
    assert(calls==10 && pump.rejected==1 && pump.deferred==9);
    status=ok;
    assert(step(true,3)==ok && calls==11 && value==3);
    status=invalid;
    assert(step(true,1)==ok && calls==12 && pump.rejected==2);
    assert(step(false)==ok && calls==12);
    status=lost;
    assert(step(true,1)==lost && calls==13 && pump.faults==1 && !pump.attempts);
    assert(pump.counters()==0x0009000100020002ULL);
}
