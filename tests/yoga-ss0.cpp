// SPDX-License-Identifier: MIT
#include "../package/yoga-usb/YogaSs0Domain.h"
#include <cassert>
#include <initializer_list>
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
struct Registers {
    uint32_t gr[2048]{},bank[1024]{},writes=0,stopAt=0;
    bool running=false;
    Registers() {
        gr[0]=1024;
        gr[8]=0x48000000|(15u<<9)|8;
        gr[9]=0x60000010;gr[10]=4096|0x22;
        gr[512]=0x800014a0;gr[513]=0x80001460;gr[514]=0x80001c00;
        gr[768]=15;gr[769]=9;gr[770]=4;
        gr[771]=0x20000;
        bank[0]=6;
    }
    bool read(unsigned off,uint32_t &v) {
        assert(!(off&3) && (off<8192 || off/4096==142));
        v=off<8192?gr[off/4]:bank[(off%4096)/4];
        return true;
    }
    bool select(unsigned b){assert(b==14);return true;}
    bool write(unsigned off,uint32_t v) {
        assert(!running && (off==0x80c || off==0xc0c || off==0x1038 || off==0x1838 || off/4096==142));
        if(++writes==stopAt) return false;
        if(off<8192) gr[off/4]=v;
        else bank[(off%4096)/4]=(off%4096)?v:(v|6);
        return true;
    }
    void sync(){}
    void delay(unsigned){}
    bool halted(){return !running;}
};
void domains(){
    alignas(4096) uint64_t tables[1536];
    constexpr uint64_t pa=0x123450000ull;
    for(unsigned path=0;path<5;path++){
        Registers io;
        if(path) {io.gr[515]=Ss0Domain::match;io.gr[771]=path==1?7:path==2?0x20000:0x10000;}
        if(path==4){io.gr[0]=0;io.gr[515]=0;}
        const auto old=io;
        Ss0Domain d{};
        assert(d.open(io,pa,tables));
        if(path>=3) assert(!io.writes && d.bus==pa && d.mode==1);
        else {
            assert(d.bus==0x40000000 && d.bank==14 && d.mode==2);
            assert(io.gr[515]==Ss0Domain::match && io.gr[771]==14);
            assert(tables[1]==pa+Ss0Domain::bytes+4096+3 && tables[512]==tables[1]+4096);
            for(unsigned i=0;i<1536;i++){
                if(i>=1024 && i<1088) assert(tables[i]==((pa+4096*(i-1024))|0x60000000000f43ull));
                else if(i!=1 && i!=512) assert(!tables[i]);
            }
            io.running=true;
            assert(d.healthy(io) && !d.close(io));
            io.running=false;
        }
        assert(d.close(io) && !memcmp(io.gr,old.gr,sizeof(io.gr)) && !memcmp(io.bank,old.bank,sizeof(io.bank)));
    }
    for(unsigned i=0;i<9;i++) {
        Registers io;
        io.gr[515]=Ss0Domain::match;io.gr[771]=7;
        if(i==0) io.gr[515]|=0x00400000; // aliases SS1
        if(i==1) io.gr[515]|=0x00800000; // aliases SS2
        if(i==2) io.gr[516]=Ss0Domain::match;
        if(i==3) io.gr[771]=4;
        if(i==4) io.gr[0]|=8;
        if(i==5) io.gr[8]|=255;
        if(i==6) io.running=true;
        if(i==7) io.gr[9]=0x60000005;
        if(i==8) io.gr[10]=4096;
        Ss0Domain d{};
        if(i==7) io.gr[768]=io.gr[769]=io.gr[771]=4;
        assert(!d.open(io,pa,tables) && d.error && !io.writes);
    }
    for(unsigned cut=1;cut<=12;cut++){
        Registers io;
        io.stopAt=cut;
        const auto old=io;
        Ss0Domain d{};
        assert(!d.open(io,pa,tables) && d.error==Ss0Domain::Write);
        assert(d.close(io) && !memcmp(io.gr,old.gr,sizeof(io.gr)) && !memcmp(io.bank,old.bank,sizeof(io.bank)));
    }
    Registers io;
    Ss0Domain d{};
    assert(d.open(io,pa,tables));
    io.bank[0x58/4]=2;
    assert(!d.healthy(io) && d.fsr==2);
    const auto writes=io.writes;
    io.bank[0x20/4]^=4096;
    assert(!d.close(io) && writes==io.writes);
    io.bank[0x20/4]^=4096;
    io.gr[516]=0x80001234;io.gr[772]=14;
    assert(!d.close(io) && writes==io.writes); // another owner, keep pins
}
struct Dock {
    unsigned powered=0,speed=512,clock=0,tried=0;
    bool alternate=false,configured=false,detach=false;
    bool request(unsigned t,unsigned r,unsigned v,unsigned p,uint8_t *b,unsigned n){
        if(t==0) return r==9 && v==1;
        if(t==1) {alternate=r==11 && v==1 && p==2;return alternate;}
        if(t==0xa0){
            assert(alternate && r==6 && v==0x2900 && n==7);
            b[0]=9;b[1]=0x29;b[2]=4;b[3]=64;b[5]=40;
            return true;
        }
        assert(configured);
        if(t==0x23 && r==3 && v==8) {powered|=1<<p;return true;}
        assert(powered==30 && p==3 && clock>=180);
        if(t==0x23 && r==3 && v==4) {tried=1;return true;}
        if(t==0x23 && r==1 && v==20) return tried>=2;
        assert(t==0xa3 && n==4);
        b[0]=detach?0:1;b[1]=uint8_t((256|speed)>>8);b[2]=b[3]=0;
        if(tried && tried++>=2){b[0]|=2;b[2]=16;}
        return true;
    }
    bool configureHub(unsigned p,unsigned think,bool multi){
        configured=p==4 && think==2 && multi;return configured;
    }
    void sleepMs(unsigned t){clock+=t;}
};
void hubTests() {
    uint8_t conf[]={9,2,41,0,1,1,0,0x80,50,9,4,2,0,1,9,0,1,0,7,5,129,3,1,0,12,
                    9,4,2,1,1,9,0,2,0,7,5,129,3,1,0,12};
    HubConfig cfg{};
    assert(hubConfig(conf,sizeof(conf),cfg) && cfg.multi && cfg.iface==2);
    conf[9]=0;assert(!hubConfig(conf,sizeof(conf),cfg));
    uint8_t buf[8];
    for(unsigned sp:{0u,512u,1024u,1536u}) {
        Hub hub{};Dock dock{};dock.speed=sp;
        assert(rootRoute(1,UsbSpeed::High,hub.route));
        assert(!startHub(dock,cfg,hub,buf) && hub.ports==4 && dock.clock==180);
        UsbSpeed speed{};
        assert(resetChild(dock,3,buf,speed)==(sp!=1536));
        if(sp==1536) continue;
        UsbRoute child{};
        assert(downstreamRoute(hub.route,7,3,speed,hub.multi,child));
        assert(child.route==3 && slotWords(child).dw2==(sp==1024?0u:0x307u));
        if(sp==0){
            UsbRoute grandchild{};
            assert(downstreamRoute(child,8,4,UsbSpeed::Low,false,grandchild));
            assert(grandchild.route==0x43 && grandchild.ttSlot==7 && grandchild.ttPort==3 && grandchild.multiTt);
        }
        dock.detach=true;assert(!resetChild(dock,3,buf,speed));
    }
    uint8_t composite[59];Owner o;
    std::memcpy(composite,o.config,34);
    composite[2]=59;composite[4]=2;composite[16]=1;
    std::memcpy(composite+34,o.config+9,25);composite[36]=1;composite[54]=0x82;
    BootInput m{};
    assert(usbBootInput(composite,59,m,BootInput::Mouse) && m.endpoint==0x82 && m.interfaceNumber==1);
}
int main(){
    static_assert(windows[0]==0xa600000 && windows[1]==32768 && sid==0x1420);
    assert(!access(0xa600000,0xa000000,4) && !access(0xa600000,0xa800000,4));
    assert(access(0xa600000,0xa607ff8,8) && !access(0xa600000,0xa607ffc,8));
    assert(!access(0xa600000,0xa600001,4) && !access(0xa600000,0xa60c118,4));
    domains();
    hubTests();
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
    std::puts("PASS SS0 isolated SMMU, 12 rollback cuts, USB2 dock, TT, composite HID, aperture, unplug at every admission, boot protocol and interrupt-IN");
}
