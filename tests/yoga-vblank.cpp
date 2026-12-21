// SPDX-License-Identifier: MIT
#include "../package/yoga-dpu/YogaVblank.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
using yoga::dpu::hamoa::Vblank;
struct Bus {
    uint32_t flags=0,wakes=0,masks=0,acks=0;
    bool readable=true,writable=true;
    bool read(unsigned off,uint32_t &v){assert(off==Vblank::status);v=flags;return readable;}
    bool write(unsigned off,uint32_t v) {
        assert(off==Vblank::clear && v==Vblank::bit);
        if(!writable) return false;
        ++acks;flags&=~v;return true;
    }
    static uint64_t micros(uint64_t t){return t;}
    void mask(){++masks;}
    void signal(){++wakes;}
};
int main() {
    Bus b;
    Vblank v{};
    assert(!v.begin(0x10,90000) && !v.begin(0,0));
    assert(v.begin(1,90000));
    v.online=1;
    assert(v.enter() && !v.close());
    v.leave();assert(v.close());
    assert(!v.enter());v.leave();
    for(unsigned i=1;i<=90;i++){
        b.flags=Vblank::bit|0x400u;v.handle(b,i*11111u);
        assert(b.flags==0x400u);
    }
    assert(b.acks==90 && b.wakes==89 && !b.masks);
    assert(v.delay(b,1000000)==16666 && v.delay(b,1100000)==500);
    b.flags=Vblank::bit;v.handle(b,1033333);
    assert(v.stats[4]==1 && v.stats[5]==33343);
    for(int i=0;i<4;++i) v.handle(b,1044444);
    assert(v.state()==Vblank::Storm && b.masks==1 && b.acks==91);
    assert(v.begin(0,90000));
    for(unsigned i=1;i<=5;i++) {b.flags=Vblank::bit;v.handle(b,i*99);}
    assert(v.state()==Vblank::Storm && b.masks==2);
    for(bool read:{false,true}) {
        b.readable=read;b.writable=false;b.flags=Vblank::bit;
        v.handle(b,2000000);assert(v.state()==Vblank::Access);
    }
    assert(b.masks==4);
    puts("PASS INTF5-only W1C, two-edge qualification, lag, IRQ storms, faults and draining");
}
