// SPDX-License-Identifier: MIT
#include "YogaInputWire.h"
#include "YogaPeripheralProbe.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace yoga;
using namespace yoga::input;

struct Registers {
    UsbPortState expected = UsbPortState::Running;
    unsigned reads = 0, last = 0;
    unsigned fail = ~0u, option = 0;
    bool operator()(unsigned reg, uint32_t &value) {
        ++reads;
        last = reg;
        if (reg == fail) return false;
        switch (reg) {
            case kDwc3Id: value = (expected == UsbPortState::BadCore ? 0xffffffffu : 0x55333000u); break;
            case kDwc3Gsts: value = (expected == UsbPortState::NotHost ? 0u : 1u); break;
            case 0: value = (expected == UsbPortState::BadXhci && option == 0 ? 0x01000004u : 0x01000040u); break;
            case 4: value = option == 1 ? 0xff000020u : 0x02000020u; break;
            case 0x44: value = option == 2 ? 1u<<12 : (expected == UsbPortState::Halted ? 1u : 0u); break;
            case 0x440: value = option == 3 ? 0xffffffffu : (1u<<9) | 1u; break;
            case 0x450: value = option == 4 ? 3u : 0u; break;
            default: assert(false); return false;
        }
        return true;
    }
};

static void usb() {
    for (unsigned i=0;i<3;++i)
        for (unsigned flags=0;flags<8;++flags) {
            const bool requested=flags&1, cdcWanted=flags&2, cdcLive=flags&4;
            assert(permitUsbProbe(i,requested,cdcWanted,cdcLive)==
                (i<2 && requested && (i==0 || (!cdcWanted && !cdcLive))));
        }
    for (unsigned kind=0;kind<7;++kind) {
        unsigned calls=0;
        assert(usbClocksReady([&](unsigned off,uint32_t &val){
            ++calls;
            if (off==8) val=kind==1 ? 0xffffu : kind==2 ? 0x18000u : 0x10000u;
            else if (off==0x18) val=kind==3 ? 0x80000001u : kind==4 ? 0u : 1u;
            else if (off==0x8c) val=kind==5 ? 0x80000001u : kind==6 ? 0u : 1u;
            else assert(false);
            return true;
        })==(kind==0));
        assert(calls==(kind==1 || kind==2 ? 1u : kind==3 || kind==4 ? 2u : 3u));
    }
    for (UsbPortState kind : {UsbPortState::BadCore, UsbPortState::NotHost, UsbPortState::BadXhci,
                              UsbPortState::Halted, UsbPortState::Running}) {
        Registers r{kind};
        auto probe = readPeripheralUsb([&](unsigned o, uint32_t &v){return r(o,v);});
        assert(probe.state == kind);
        if (kind == UsbPortState::Running || kind == UsbPortState::Halted) {
            assert(r.reads == 7 && probe.ports == 2 && probe.powered == 1 && probe.attached == 1 && !probe.enabled);
            r.option = 4; r.reads = 0;
            const auto mixed = readPeripheralUsb([&](unsigned o, uint32_t &v){return r(o,v);});
            assert(r.reads == 7 && mixed.ports == 2 && mixed.powered == 1 && mixed.attached == 2 && mixed.enabled == 1);
        } else {
            assert(probe.ports == 0 && probe.powered == 0 && probe.attached == 0);
            assert(r.last == (kind == UsbPortState::BadCore ? kDwc3Id : kind == UsbPortState::NotHost ? kDwc3Gsts : 0));
        }
    }
    for (unsigned failed : {kDwc3Id,kDwc3Gsts,0u,4u,0x44u,0x440u,0x450u}) {
        Registers r;
        r.fail = failed;
        auto probe = readPeripheralUsb([&](unsigned o, uint32_t &v){return r(o,v);});
        assert(probe.state == UsbPortState::Unavailable && probe.failedAt == failed &&
               probe.ports == 0 && probe.attached == 0);
        assert(r.last == failed);
    }
    for (unsigned option=1;option<4;++option) {
        Registers r;
        r.option = option;
        auto probe = readPeripheralUsb([&](unsigned o, uint32_t &v){return r(o,v);});
        assert(probe.ports == 0 && probe.state ==
              (option == 3 ? UsbPortState::Unavailable : UsbPortState::BadXhci));
    }
}

// Report descriptors representing real HID grammar, not captured user input.
constexpr uint8_t keyboard[] = {
    0x05,1,0x09,6,0xa1,1,0x85,1,
    0x75,1,0x95,8,0x81,2,  // modifier byte
    0x75,8,0x95,1,0x81,1,  // constant byte
    0x75,1,0x95,5,0x91,2,  // keyboard LEDs, not an input count
    0x75,8,0x95,6,0x81,0,  // key array
    0x85,2,0x75,16,0x95,1,0x81,0,0xc0, // consumer control
};
constexpr uint8_t trackpad[] = {
    0x05,0x0d,0x09,0x05,0xa1,1,0x85,0x13,
    0x75,3,0x95,1,0x81,2,0xa4,
    0x75,16,0x95,2,0x81,2,0xb4,
    0x81,2,0x75,2,0x95,1,0x81,3,0xc0,
};
static void word(uint8_t *at, uint16_t n) { at[0]=uint8_t(n); at[1]=uint8_t(n>>8); }

static void i2c() {
    for (const auto hw : {kYogaKeyboard, kYogaTouchpad}) {
        auto *fixture=hw.address==kYogaKeyboard.address ? keyboard : trackpad;
        auto n=hw.address==kYogaKeyboard.address ? sizeof(keyboard) : sizeof(trackpad);
        uint8_t h[30]{};
        word(h,30);word(h+2,0x100);word(h+4,n);word(h+6,0x1234);word(h+8,0x2000);word(h+10,32);
        uint8_t buffer[128]{};
        HidDescriptor hid{};
        unsigned messages=0;
        auto read=[&](uint8_t addr,uint16_t reg,uint8_t *raw,size_t len){
            assert(addr==hw.address);
            if (messages++%2==0) {
                assert(reg==hw.descriptorRegister && len==sizeof(h));
                memcpy(raw,h,len);
            } else {
                assert(reg==0x1234 && len==n);
                memcpy(raw,fixture,len);
            }
            return true;
        };
        assert(enumerateI2cHid(hw,read,buffer,sizeof(buffer),hid));
        assert(messages==2 && hid.reportBytes==n && hid.inputBytes==32);
        Layout layout{};
        assert(inputLayout(buffer,n,layout) && layout.numbered);
        const unsigned id=hw.address==kYogaKeyboard.address ? 1 : 0x13;
        assert(layout.bytes[id]==(id==1 ? 9 : 6));
        if(id==1) assert(layout.bytes[2]==3);
        uint8_t frame[32]{};
        size_t bytes = 9;
        assert(i2cInputFrame(frame,32,hid,layout,bytes)==Frame::ResetAcknowledged && !bytes);
        word(frame,layout.bytes[id]+2);
        frame[2]=uint8_t(id);
        assert(i2cInputFrame(frame,32,hid,layout,bytes)==Frame::Input && bytes==layout.bytes[id]);
        assert(i2cInputFrame(frame,3,hid,layout,bytes)==Frame::Invalid && !bytes);
        frame[2]=0xff;
        assert(i2cInputFrame(frame,32,hid,layout,bytes)==Frame::Invalid && !bytes);
        frame[2]=0;
        assert(i2cInputFrame(frame,32,hid,layout,bytes)==Frame::Invalid);
        word(frame,0xffffu);
        assert(i2cInputFrame(frame,32,hid,layout,bytes)==Frame::Invalid);
        unsigned calls = 0;
        const auto never=[&](uint8_t,uint16_t,uint8_t *,size_t){ ++calls;return false; };
        assert(!enumerateI2cHid({0x40,1},never,buffer,sizeof(buffer),hid) && !calls);
        assert(!enumerateI2cHid({hw.address,0x404},never,buffer,sizeof(buffer),hid) && !calls);
        assert(!enumerateI2cHid(hw,never,buffer,sizeof(buffer),hid) && calls==1);
        calls=0;
        const auto cut=[&](uint8_t,uint16_t,uint8_t *raw,size_t len){if (++calls==1){memcpy(raw,h,len);return true;} return false;};
        HidDescriptor unchanged{8,9,10,11};
        assert(!enumerateI2cHid(hw,cut,buffer,sizeof(buffer),unchanged) && calls==2 && unchanged.inputBytes==11);
        assert(!decodeHidDescriptor(h,sizeof(h)-1,unchanged));
        word(h+10,kMaxInput+1);
        assert(!decodeHidDescriptor(h,sizeof(h),unchanged));
        for(size_t len=0;len<n;++len) assert(!inputLayout(buffer,len,layout));
    }
    constexpr uint8_t unnumbered[]={0xa1,1,0x75,8,0x95,3,0x81,2,0xc0};
    Layout plain{};
    assert(inputLayout(unnumbered,sizeof(unnumbered),plain) && !plain.numbered && plain.bytes[0]==3);
    constexpr uint8_t badPush[]={0xa1,1,0xa4,0xc0};
    constexpr uint8_t overflow[]={0xa1,1,0x76,0,8,0x96,0,8,0x81,2,0xc0};
    constexpr uint8_t mixedId[]={0xa1,1,0x75,8,0x95,1,0x81,2,0x85,2,0x81,2,0xc0};
    constexpr uint8_t badLong[]={0xfe,5,1,2};
    assert(!inputLayout(badPush,sizeof(badPush),plain));
    assert(!inputLayout(overflow,sizeof(overflow),plain));
    assert(!inputLayout(mixedId,sizeof(mixedId),plain));
    assert(!inputLayout(badLong,sizeof(badLong),plain));
    // Deterministic adversarial descriptor/truncated frame fixtures.
    uint32_t r=17;
    uint8_t bytes[64];
    for (unsigned iteration=0; iteration<12000; ++iteration) {
        for (auto &b : bytes) { r ^= r<<13; r ^= r>>17; r ^= r<<5; b=uint8_t(r); }
        const auto n=(r>>16)&63u;
        Layout shape{};
        if(inputLayout(bytes,n,shape)){
            size_t payload=0;
            const HidDescriptor h{uint16_t(n),1,2,sizeof(bytes)};
            if(i2cInputFrame(bytes,n,h,shape,payload)==Frame::Input)
                assert(payload>0 && payload+2<=n);
        }
    }
}

static void usbWire() {
    uint8_t fixture[]={
        9,2,34,0,1,1,0,0x80,50,
        9,4,7,0,1,3,1,1,0,
        9,0x21,0x11,0x01,0,1,0x22,31,0,
        7,5,0x83,3,8,0,10
    };
    BootInput end{};
    assert(usbBootInput(fixture,sizeof(fixture),end));
    assert(end.configuration==1 && end.interfaceNumber==7 && end.endpoint==0x83 &&
           end.interval==10 && end.protocol==BootInput::Keyboard && end.packetBytes==8);
    for(size_t i=0;i<sizeof(fixture);++i) assert(!usbBootInput(fixture,i,end));
    fixture[16]=2; fixture[31]=4;
    assert(usbBootInput(fixture,sizeof(fixture),end) && end.protocol==BootInput::Mouse);
    fixture[30]=2;
    assert(!usbBootInput(fixture,sizeof(fixture),end)); // bulk (not interrupt)
    fixture[30]=3;
    fixture[29]=0x03;
    assert(!usbBootInput(fixture,sizeof(fixture),end)); // output
    fixture[29]=0x83;
    fixture[12]=1;
    assert(!usbBootInput(fixture,sizeof(fixture),end)); // alternate not initially active
    fixture[12]=0;
    fixture[14]=9;
    assert(!usbBootInput(fixture,sizeof(fixture),end)); // hub not a HID
    fixture[14]=3;
    fixture[24]=0xff;
    assert(!usbBootInput(fixture,sizeof(fixture),end)); // subordinate descriptor not report
    fixture[24]=0x22;
    fixture[27]=2;
    assert(!usbBootInput(fixture,sizeof(fixture),end)); // truncated endpoint structure
}

int main() {
    usb();
    i2c();
    usbWire();
    puts("PASS: SS0 guarded reads, separate xHCI/link states, strict HID-over-I2C descriptors and report boundaries");
}
