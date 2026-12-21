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

// Return a separate result for hubs: never send a HID request to a hub.
constexpr unsigned hubFound=9;
struct Hub {
    input::UsbRoute route{};
    unsigned ports{},known{},children{};
    bool multi{};
};
struct HubConfig {
    uint8_t config{},iface{};
    bool multi{};
};
inline bool hubConfig(const uint8_t *p,unsigned n,HubConfig &out) {
    if(n<18 || p[0]!=9 || p[1]!=2 || input::little16(p+2)!=n || p[4]!=1 || !p[5]) return false;
    bool base=false,alt=false;
    for(unsigned i=9;i<n;) {
        if(n-i<2 || p[i]<2 || p[i]>n-i) return false;
        const auto *d=p+i;i+=d[0];
        if(d[1]!=4) continue;
        if(d[0]!=9 || d[5]!=9 || d[6]!=0 || !d[4]) return false;
        if(!d[3]) {
            if(base || d[7]>1) return false;
            base=true;out.config=p[5];out.iface=d[2];
        } else if(d[3]==1 && d[7]==2 && base && d[2]==out.iface) alt=true;
    }
    out.multi=alt;
    return base;
}

template<class Owner> unsigned enumerate(Owner &host,uint8_t *buf, input::BootInput &hid,HubConfig *hub=nullptr) {
    auto get=[&](unsigned value,unsigned size) {
        for(unsigned i=0;i<size;++i) buf[i]=0;
        return host.exclusivePeripheralSlot() && host.descriptor(value,buf,size);
    };
    if(!get(0x100,8) || buf[0]!=18 || buf[1]!=1 || !host.packet0(buf[7])) return 10;
    if(!get(0x100,18) || buf[0]!=18 || buf[1]!=1 || !buf[17]) return 11;
    const bool hubClass=buf[4]==9;
    const bool multiCapable=hubClass && buf[6]==2;
    const auto vid=input::little16(buf+8),pid=input::little16(buf+10),rev=input::little16(buf+12);
    if(!vid || vid==0xffff || !get(0x200,9) || buf[0]!=9 || buf[1]!=2) return 12;
    const auto len=input::little16(buf+2);
    if(len<9 || len>1024 || !get(0x200,len)) return 13;
    if(hub && hubConfig(buf,len,*hub)) {
        hub->multi=hub->multi && multiCapable && host.speed()==input::UsbSpeed::High;
        return hubFound;
    }
    if(hubClass || !input::usbBootInput(buf,len,hid,input::BootInput::Mouse)) return 13;
    const auto speed=host.speed();
    if(speed!=input::UsbSpeed::Full && speed!=input::UsbSpeed::Low && speed!=input::UsbSpeed::High) return 14;
    const auto state=input::configureBootHid(host,hid,speed);
    if(state!=input::HidBootStart::Ready) return 15+unsigned(state);
    return host.exclusivePeripheralSlot() && host.publish(vid,pid,rev)?0:20;
}

// USB 2.0 11.24. Hub EP0 requests only, no USB3 hub or class storage I/O.
template<class Owner> unsigned startHub(Owner &h,const HubConfig &cfg,Hub &hub,uint8_t *buf) {
    if(hub.route.depth>=5 || (hub.route.speed!=input::UsbSpeed::High &&
       hub.route.speed!=input::UsbSpeed::Full)) return 40;
    if(!h.request(0,9,cfg.config,0,nullptr,0)) return 41;
    if(cfg.multi && !h.request(1,11,1,cfg.iface,nullptr,0)) return 42;
    if(!h.request(0xa0,6,0x2900,0,buf,7) || buf[1]!=0x29 || !buf[2] || buf[2]>15 ||
       buf[0]<7+2*((buf[2]+8)/8)) return 43;
    hub.ports=buf[2];hub.multi=cfg.multi;
    const unsigned ttt=hub.route.speed==input::UsbSpeed::High?(buf[3]>>5)&3:0;
    const unsigned wait=unsigned(buf[5])*2+100;
    if(!h.configureHub(hub.ports,ttt,hub.multi)) return 44;
    for(unsigned p=1;p<=hub.ports;p++)
        if(!h.request(0x23,3,8,p,nullptr,0)) return 45;
    h.sleepMs(wait);
    return 0;
}
template<class Owner> bool status(Owner &h,unsigned port,uint8_t *data,unsigned &v,bool scanning=false) {
    if(!port || port>15 || !h.request(0xa3,0,0,port,data,4)) return false;
    v=input::little16(data)|(unsigned(input::little16(data+2))<<16);
    return !(v&8) && ((v&0x100) || (scanning && !(v&1))); // tolerate unused unpowered ports
}
template<class Owner> bool resetChild(Owner &h,unsigned p,uint8_t *buf,input::UsbSpeed &speed) {
    unsigned v=0;
    h.sleepMs(100); // debounce, then confirm this is still the same connection
    if(!status(h,p,buf,v) || !(v&1) || (v&(1u<<16))) return false;
    if((v&(1u<<20)) && !h.request(0x23,1,20,p,nullptr,0)) return false;
    if(!h.request(0x23,3,4,p,nullptr,0)) return false;
    for(unsigned i=0;i<25;i++) {
        h.sleepMs(20);
        if(!status(h,p,buf,v) || !(v&1) || (v&(1u<<16))) return false;
        if((v&0x13)!=3 || !(v&(1u<<20))) continue;
        if(!h.request(0x23,1,20,p,nullptr,0) || (v&0x600)==0x600) return false;
        speed=(v&512)?input::UsbSpeed::Low:(v&1024)?input::UsbSpeed::High:input::UsbSpeed::Full;
        h.sleepMs(10);
        return true;
    }
    return false;
}
}
