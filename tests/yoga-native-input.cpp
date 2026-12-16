// SPDX-License-Identifier: MIT
#include "YogaGeniHid.h"
#include "YogaUsbNativePath.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

using namespace yoga::input;

struct MockGeni {
    bool owns=true, ready=true, noDone=false, busError=false, loseOnCommand=false, shortFifo=false;
    uint64_t time=17;
    uint32_t n=0, moved=0, op=0, address=0, registerAddress=0;
    unsigned writes=0, commands=0, acks=0, resets=0;
    uint8_t feed[256]{};
    static constexpr uint8_t desc[9]={0xa1,1,0x75,8,0x95,8,0x81,2,0xc0};
    static void word(uint8_t *at,unsigned x){at[0]=uint8_t(x);at[1]=uint8_t(x>>8);}
    bool exclusive() {return owns;}
    uint64_t micros() {return time;}
    void pause(){time+=20;}
    bool read(unsigned off,uint32_t &v) {
        assert(owns);
        v=0;
        switch(off) {
            case 0x68:v=0x302;return true;
            case 0x48:v=ready?77:0;return true;
            case 0x260: case 0x284:v=0x7f8fe;return true;
            case 0x264: case 0x288:v=0xffefe;return true;
            case 0xe24: case 0xe28:v=(32u<<24)|(16u<<16);return true;
            case 0x610:
                v=op ? (noDone ? 0 : busError ? 1u<<10 : 1u) : 0;
                return true;
            case 0x804:
                if(op!=2)return true;
                if(shortFifo && !moved) v=1;
                else if (!shortFifo) {
                    unsigned available=(n-moved+3)/4;
                    v=available>16?16:available;
                }
                return true;
            case 0x780:
                assert(op==2 && n<=sizeof(feed) && moved<n);
                for(unsigned b=0;b<4 && moved<n;++b) v|=uint32_t(feed[moved++])<<(b*8);
                return true;
            default:return true;
        }
    }
    bool write(unsigned off,uint32_t v) {
        assert(owns);
        ++writes;
        switch(off) {
            case 0x26c: assert(v==2); n=v;return true;
            case 0x270: n=v;moved=0;return true;
            case 0x600:
                op=v>>27;
                address=(v>>9)&0x7f;
                ++commands;
                assert(address==0x3a || address==0x2c);
                assert((op==1 && (v&4u)) || (op==2 && !(v&4u)));
                if(loseOnCommand) owns=false;
                if(op==2){
                    memset(feed,0,sizeof(feed));
                    if(n==30 && (registerAddress==1 || registerAddress==0x20)) {
                        word(feed,30);word(feed+2,0x100);word(feed+4,sizeof(desc));
                        word(feed+6,0x1234);word(feed+8,0x5678);word(feed+10,16);
                    } else if(registerAddress==0x1234 && n==sizeof(desc)) {
                        memcpy(feed,desc,n);
                    } else if(n==16) {
                        word(feed,10);feed[4]=4;
                    }
                }
                return true;
            case 0x700:
                assert(op==1 && n==2);
                registerAddress=v;
                return true;
            case 0x618:
                assert(v==1);
                op=0;
                ++acks;
                return true;
            default:
                ++resets;assert(false);return false;
        }
    }
};

static void i2c() {
    for (const auto endpoint : {kYogaKeyboard,kYogaTouchpad}) {
        MockGeni io;GeniHid bus(io);uint8_t desc[64]{}, input[16]{};
        HidDescriptor hid{};Layout layout{};
        assert(bus.enumerate(endpoint,desc,sizeof(desc),hid,layout));
        assert(hid.inputBytes==16 && hid.reportRegister==0x1234 && io.commands==4 && io.acks==4);
        size_t n=0;
        assert(bus.readInput(endpoint,hid,layout,input,sizeof(input),n)==Frame::Input);
        assert(n==8 && input[4]==4 && io.commands==5 && io.acks==5 && !io.resets);
    }
    for(unsigned kind=0;kind<6;++kind) {
        MockGeni io;GeniHid bus(io);uint8_t raw[32]{};
        io.owns=kind!=0;io.ready=kind!=1;io.noDone=kind==2;
        io.busError=kind==3;io.loseOnCommand=kind==4;io.shortFifo=kind==5;
        assert(!bus.readRegister(kYogaKeyboard,1,raw,30));
        if(kind<2) assert(!io.writes && !bus.failed());
        else {
            assert(bus.failed() && !io.resets);
            const unsigned old=io.writes;
            io.owns=true;io.noDone=false;
            assert(!bus.readRegister(kYogaKeyboard,1,raw,30) && io.writes==old);
        }
    }
    MockGeni io;GeniHid bus(io);uint8_t raw[32]{};
    assert(!bus.readRegister({0x77,1},1,raw,30) && !io.writes);
}

struct MockHost {
    unsigned calls=0, checks=0, failAt=10, losesAt=10;
    bool exclusivePeripheralSlot(){return ++checks!=losesAt;}
    bool control(unsigned type,unsigned request,unsigned value,unsigned index) {
        ++calls;
        if(calls==1)assert(type==0 && request==9 && value==1 && index==0);
        else assert(calls==2 && type==0x21 && request==0xb && value==0 && index==7);
        return calls!=failAt;
    }
    bool configureInterrupt(const InterruptContext &ep) {
        assert(++calls==3 && ep.dci==7 && ep.interval==6 && ep.info0==(6u<<16) &&
               ep.info1==((3u<<1)|(7u<<3)|(8u<<16)) && ep.averageAndMaxPayload==0x80008u);
        return calls!=failAt;
    }
};

static void usb() {
    UsbRoute top{}, single{}, multi{}, leaf{};
    assert(!rootRoute(0,UsbSpeed::High,top));
    assert(rootRoute(4,UsbSpeed::High,top));
    assert(downstreamRoute(top,8,14,UsbSpeed::Full,true,multi));
    assert(multi.route==14 && multi.rootPort==4 && multi.depth==1 &&
           multi.ttSlot==8 && multi.ttPort==14 && multi.multiTt);
    assert(downstreamRoute(top,8,5,UsbSpeed::Low,false,single));
    assert(single.ttSlot==8 && single.ttPort==5 && !single.multiTt);
    assert(downstreamRoute(multi,9,3,UsbSpeed::Low,false,leaf));
    assert(leaf.route==0x3e && leaf.ttSlot==8 && leaf.ttPort==14);
    const auto ctx=slotWords(leaf);
    assert(ctx.dw0==(0x3e|(2u<<20)|(1u<<25)|(1u<<27)) && ctx.dw1==(4u<<16) && ctx.dw2==0xe08);
    assert(!downstreamRoute(top,8,1,UsbSpeed::Super,false,leaf));
    assert(!downstreamRoute(top,8,16,UsbSpeed::Full,false,leaf));
    assert(!downstreamRoute(multi,8,1,UsbSpeed::High,false,leaf));
    assert(rootRoute(4,UsbSpeed::Super,top));
    for(unsigned i=0;i<5;++i) {assert(downstreamRoute(top,8,15,UsbSpeed::Super,false,leaf));top=leaf;}
    assert(leaf.route==0xfffff && !leaf.ttSlot && !downstreamRoute(leaf,8,1,UsbSpeed::Super,false,top));
    BootInput kbd{1,7,0x83,10,BootInput::Keyboard,8};
    InterruptContext it{};
    assert(bootInterrupt(kbd,UsbSpeed::Full,it) && it.interval==6 && it.dci==7);
    kbd.interval=16;
    assert(bootInterrupt(kbd,UsbSpeed::High,it) && it.interval==15);
    kbd.interval=17;
    assert(!bootInterrupt(kbd,UsbSpeed::High,it));
    kbd.interval=10;
    MockHost ok;
    assert(configureBootHid(ok,kbd,UsbSpeed::Low)==HidBootStart::Ready);
    for(unsigned i=1;i<=3;++i) {
        MockHost host;host.losesAt=i;
        assert(configureBootHid(host,kbd,UsbSpeed::Full)==HidBootStart::Unowned && host.calls==i-1);
    }
    for (const auto expected : {HidBootStart::ConfigureFailed,HidBootStart::ProtocolFailed,HidBootStart::EndpointFailed}) {
        MockHost host;host.failAt=unsigned(expected)-1;
        assert(configureBootHid(host,kbd,UsbSpeed::Full)==expected && host.calls==host.failAt);
    }
}

int main() {
    i2c();
    usb();
    puts("PASS: guarded GENI FIFO descriptor/input transactions, USB2 hub TT routes and HID interrupt endpoint initialization");
}
