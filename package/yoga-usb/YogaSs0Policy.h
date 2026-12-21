// SPDX-License-Identifier: MIT
#pragma once
#include "YogaUsbNativePath.h"
#include "YogaPeripheralProbe.h"

namespace yoga::mouse {
// Yoga 83ED controllers as wired in x1e80100.dtsi and sqlsec c0d3d987
// X1EUsbXhci.cpp. Host slot 1 there is SS0. No controller index argument.
constexpr uint64_t windows[]={0xa600000,0x8000,0xa60c000,0x1000,0x139000,0x1000};
constexpr uint32_t sid=0x1420;
static_assert(windows[0]==kUsbProbeResources[0].controller &&
              windows[4]==kUsbProbeResources[0].gccPage);
inline bool access(uintptr_t base,uintptr_t p,unsigned length) {
    return base && (length==4 || length==8) && !(p&3u) && p>=base && p-base<=windows[1]-length;
}

// SS0 may use its own uncached pinned physical arena only if the inherited
// stream is already untranslated. GR0 is read-only. Do not borrow CB4,
// choose a new bank, change SMRs, or invalidate anybody else's translations.
template<class Read> bool directDma(Read rd) {
    uint32_t cr,id;
    if(!rd(0,cr) || !rd(0x20,id) || (cr&9u) || (id&0x48000000u)!=0x48000000u ||
       ((id>>9)&15u)<13 || !(id&255) || (id&255)>128) return false;
    bool matched=false;
    for(unsigned i=0;i<(id&255u);i++) {
        uint32_t match,route;
        if(!rd(0x800+i*4,match)) return false;
        const auto mask=(match>>16)&0x7fffu;
        if(!(match>>31) || ((match^sid)&0x7fffu&~mask)) continue;
        if(matched || match&0x8000u || !rd(0xc00+i*4,route) || ((route>>16)&3u)!=1) return false;
        matched=true;
    }
    return matched || !(cr&(1u<<10)); // USFCFG faults unmatched streams
}

template<class Owner> unsigned enumerate(Owner &host,uint8_t *buf, input::BootInput &hid) {
    auto get=[&](unsigned value,unsigned size) {
        for(unsigned i=0;i<size;++i) buf[i]=0;
        return host.exclusivePeripheralSlot() && host.descriptor(value,buf,size);
    };
    if(!get(0x100,8) || buf[0]!=18 || buf[1]!=1 || !host.packet0(buf[7])) return 10;
    if(!get(0x100,18) || buf[0]!=18 || buf[1]!=1 || !buf[17] || buf[4]==9) return 11;
    const auto vid=input::little16(buf+8),pid=input::little16(buf+10),rev=input::little16(buf+12);
    if(!vid || vid==0xffff || !get(0x200,9) || buf[0]!=9 || buf[1]!=2) return 12;
    const auto len=input::little16(buf+2);
    if(len<9 || len>1024 || !get(0x200,len) ||
       !input::usbBootInput(buf,len,hid) || hid.protocol!=input::BootInput::Mouse) return 13;
    const auto speed=host.speed();
    if(speed!=input::UsbSpeed::Full && speed!=input::UsbSpeed::Low && speed!=input::UsbSpeed::High) return 14;
    const auto state=input::configureBootHid(host,hid,speed);
    if(state!=input::HidBootStart::Ready) return 15+unsigned(state);
    return host.exclusivePeripheralSlot() && host.publish(vid,pid,rev)?0:20;
}
}
