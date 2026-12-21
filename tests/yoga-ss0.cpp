// SPDX-License-Identifier: MIT
#include "../package/yoga-usb/YogaSs0Policy.h"
#include <cassert>
#include <cstdio>
#include <cstring>
using namespace yoga::mouse;
using namespace yoga::input;
struct Owner {
    unsigned calls=0, deny=0, step=0;
    uint8_t dev[18]={18,1,0,2,0,0,0,8,0x34,0x12,1,0,0,1,0,0,0,1};
    uint8_t config[34]={9,2,34,0,1,1,0,0x80,50, 9,4,0,0,1,3,1,2,0,
                        9,0x21,0x11,1,0,1,0x22,50,0, 7,5,0x81,3,8,0,10};
    bool exclusivePeripheralSlot(){return ++calls!=deny;}
    bool descriptor(unsigned type,uint8_t *p,unsigned n) {
        if(type==0x100){assert(n<=sizeof(dev));std::memcpy(p,dev,n);}
        else {assert(n<=sizeof(config));std::memcpy(p,config,n);}
        return true;
    }
    bool packet0(unsigned n){return n==8;}
    bool control(unsigned type,unsigned request,unsigned value,unsigned index) {
        assert(index==0);
        if(!step) assert(type==0 && request==9 && value==1);
        else assert(step==1 && type==0x21 && request==11 && value==0);
        ++step;
        return true;
    }
    UsbSpeed speed(){return UsbSpeed::Low;}
    bool configureInterrupt(const InterruptContext &ep){
        assert(step++==2 && ep.dci==3 && ep.interval==6 && ep.averageAndMaxPayload==0x80008);
        return true;
    }
    bool publish(unsigned v,unsigned p,unsigned r){assert(step++==3 && v==0x1234 && p==1 && r==256);return true;}
};
int main(){
    static_assert(windows[0]==0xa600000 && windows[1]==32768 && sid==0x1420);
    assert(!access(0xa600000,0xa000000,4) && !access(0xa600000,0xa800000,4));
    assert(access(0xa600000,0xa607ff8,8) && !access(0xa600000,0xa607ffc,8));
    assert(!access(0xa600000,0xa600001,4) && !access(0xa600000,0xa60c118,4));
    uint32_t words[1024]={};
    auto probe=[&](){return directDma([&](unsigned o,uint32_t &v){assert(o<4096);v=words[o/4];return true;});};
    words[8]=0x48000000|(15u<<9)|3;
    words[512]=0x800014a0;words[513]=0x80001460;words[514]=0x80001c00;
    words[770]=4;
    assert(probe());
    words[0]=1u<<10;assert(!probe());
    words[514]=0x80001420;assert(!probe()); // never enter a translated CB
    words[770]=1u<<16;assert(probe());
    words[513]=0x80001420;assert(!probe()); // alias
    words[513]=0;words[0]=8;assert(!probe());
    assert(!directDma([](unsigned,uint32_t &){return false;}));
    uint8_t buf[1024]; BootInput hid{};Owner good;
    assert(!enumerate(good,buf,hid) && good.step==4);
    for(unsigned i=1;i<=good.calls;i++){
        Owner busy;busy.deny=i;
        assert(enumerate(busy,buf,hid) && busy.step<4);
    }
    for(int i=0;i<6;i++){
        Owner bad;
        if(i==0)bad.config[16]=1; // keyboard
        if(i==1)bad.dev[4]=9; // hub
        if(i==2)bad.config[3]=255; // oversized descriptor
        if(i==3)bad.config[29]=1; // OUT
        if(i==4)bad.config[31]=9; // LS MPS
        if(i==5)bad.dev[7]=0;
        assert(enumerate(bad,buf,hid) && bad.step==0);
    }
    std::puts("PASS SS0-only stream, aperture, unplug at every admission, boot protocol and interrupt-IN");
}
