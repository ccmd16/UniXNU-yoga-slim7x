// SPDX-License-Identifier: MIT
// Host simulation of the production service, workloop, guarded register IO
// and native AUX FIFO. No OS or hardware state is read.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using IOReturn=int;
enum {kIOReturnSuccess,kIOReturnNotReady,kIOReturnUnsupported,kIOReturnBadArgument};
struct OSObject {
    unsigned refs=1;
    virtual ~OSObject()=default;
    void retain() {++refs;}
    void release() {if(!--refs) delete this;}
};
OSObject boolean;
OSObject *kOSBooleanTrue=&boolean;
#define OSDynamicCast(T,obj) dynamic_cast<T *>(obj)
struct OSNumber:OSObject {
    uint64_t value;
    static OSNumber *withNumber(uint64_t v,unsigned) {auto *n=new OSNumber;n->value=v;return n;}
    uint64_t unsigned64BitValue() {return value;}
};
struct OSDictionary:OSObject {
    std::map<std::string,OSObject *> items;
    ~OSDictionary() override {for(auto &kv:items) kv.second->release();}
    static OSDictionary *withCapacity(unsigned) {return new OSDictionary;}
    OSObject *getObject(const char *k) {auto it=items.find(k);return it==items.end()?nullptr:it->second;}
    void remove(const char *k) {auto *v=getObject(k);if(v)v->release();items.erase(k);}
    bool setObject(const char *k,OSObject *v) {v->retain();remove(k);items[k]=v;return true;}
    unsigned getCount() {return unsigned(items.size());}
};
struct IOService:OSObject {
    OSDictionary props;
    bool valid=true;
    bool isOpen(IOService *s) {return s && valid;}
    bool isInactive() {return !valid;}
    unsigned getPowerState(){return 1;}
    bool setProperty(const char *k,OSObject *v) {return props.setObject(k,v);}
    bool setProperty(const char *k,uint32_t v,unsigned bits) {
        auto *n=OSNumber::withNumber(v,bits);props.setObject(k,n);n->release();return true;
    }
    OSObject *getProperty(const char *k) {return props.getObject(k);}
    void removeProperty(const char *k) {props.remove(k);}
};
struct IOTimerEventSource:OSObject {
    using Action=void (*)(OSObject *,IOTimerEventSource *);
    Action cb{};
    unsigned delay=0,arms=0;
    static IOTimerEventSource *timerEventSource(OSObject *,Action f) {
        auto *t=new IOTimerEventSource;t->cb=f;return t;
    }
    int setTimeoutMS(unsigned ms) {delay=ms;++arms;return kIOReturnSuccess;}
    void cancelTimeout(){delay=0;}
    void tick(){assert(delay);delay=0;cb(nullptr,this);}
};
struct IOWorkLoop:OSObject {
    bool blocked=false;
    static IOWorkLoop *workLoop(){return new IOWorkLoop;}
    int addEventSource(IOTimerEventSource *){return kIOReturnSuccess;}
    int removeEventSource(IOTimerEventSource *){return blocked?kIOReturnNotReady:kIOReturnSuccess;}
};
struct IOMemoryMap:OSObject {
    uint64_t base{},len{};
    uintptr_t getVirtualAddress(){return uintptr_t(base);}
    uint64_t getLength(){return len;}
};
unsigned elapsed=0;
void IODelay(unsigned us){elapsed+=us;}
bool yoga_safe_mmio_wr32(volatile uint32_t *,uint32_t,uint64_t *);
namespace yoga::dpu::hamoa {
struct BootMode {
    static constexpr uint64_t clocks[]={0xaf08000,0x2000,0x127000,0x1000};
    static bool board(IOService *s){return s!=nullptr;}
    static bool matches(IOService *,const char *,const void *,unsigned);
    static IOMemoryMap *map(const uint64_t *range,bool wr=false) {
        assert(wr==(range[0]==0xaea0020 || range[0]==0xaea0230));
        auto *m=new IOMemoryMap;m->base=range[0];m->len=range[1];return m;
    }
    static BootMode running(IOMemoryMap *,IOMemoryMap *){return {};}
    bool ready(){return true;}
    static bool word(IOMemoryMap *,uint32_t,uint32_t &);
};
struct Panel {bool live=true;bool auxAllowed(){return live;}} bootPanel;
}
#define YOGA_BACKLIGHT_FIXTURE
#include "../package/yoga-dpu/YogaBacklight.h"
using namespace yoga::dpu::hamoa;
using namespace yoga::dpu::hamoa::backlight;
struct Bus {
    uint8_t dpcd[0x725]{};
    uint32_t intr=1u|(1u<<26),ctrl=0,tx=0,reply=done;
    bool grant=true,clock=true,trap=false,ignore=false,stopOnGo=false;
    std::vector<uint8_t> bytes;
    unsigned reads=0,writes=0,panelWrites=0,idx=0;
} bus;
bool BootMode::matches(IOService *,const char *key,const void *data,unsigned len) {
    constexpr uint64_t expected[]={0xaea0020,4,0xaea0230,12};
    return bus.grant && !std::strcmp(key,"mdss-edp-aux") && len==sizeof(expected) &&
        !std::memcmp(expected,data,len);
}
bool BootMode::word(IOMemoryMap *m,uint32_t off,uint32_t &v) {
    assert(off+4<=m->len);
    ++bus.reads;
    if(m->base==clocks[0]) {assert(off==0xa0);v=bus.clock?1u:1u<<31;return true;}
    if(bus.trap) return false;
    switch(m->base+off) {
        case 0xaea0020:v=bus.intr;break;
        case 0xaea0230:v=bus.ctrl;break;
        case 0xaea0234:v=bus.idx?uint32_t(bus.bytes.at(bus.idx-1))<<8:0;++bus.idx;break;
        case 0xaea0238:v=bus.tx;break;
        default:assert(false);
    }
    return true;
}
bool yoga_safe_mmio_wr32(volatile uint32_t *p,uint32_t value,uint64_t *esr) {
    assert(!*esr);
    ++bus.writes;
    switch(reinterpret_cast<uintptr_t>(p)) {
        case 0xaea0020:
            assert((value&masks)==(1u<<26) && !(value&2u));
            bus.intr&=~((value>>1)&(done|errors));break;
        case 0xaea0230:assert(value<=1);bus.ctrl=value;break;
        case 0xaea0234:
            if(value==0x80000001u) {bus.idx=0;break;}
            if(value>>31) bus.bytes.clear();
            bus.bytes.push_back(uint8_t(value>>8));break;
        case 0xaea0238: {
            bus.tx=value;
            if(!value) break;
            assert(value==go && bus.ctrl==1 && bus.bytes.size()>=4);
            const unsigned addr=(unsigned(bus.bytes[1])<<8)|bus.bytes[2], n=bus.bytes[3]+1;
            assert(addr+n<=sizeof(bus.dpcd));
            if(bus.bytes[0]==0x80) {
                assert(addr==0x722 && n==(bus.dpcd[0x702]&4?2u:1u) && bus.bytes.size()==n+4);
                if(!bus.ignore) std::memcpy(bus.dpcd+addr,bus.bytes.data()+4,n);
                ++bus.panelWrites;
            } else {
                assert(bus.bytes[0]==0x90 && bus.bytes.size()==4);
                bus.bytes.assign(bus.dpcd+addr,bus.dpcd+addr+n);
            }
            if(bus.stopOnGo) {bus.stopOnGo=false;assert(!backlightStop());}
            bus.intr|=bus.reply;
            break;
        }
        default:assert(false);
    }
    return true;
}
IOService display,nub;
void prepare(unsigned bits=11) {
    assert(backlightStop());
    assert(display.refs==1 && nub.refs==1 && !display.props.getCount());
    bus=Bus{};
    bus.dpcd[0x701]=5;bus.dpcd[0x702]=bits==8?2:6;
    bus.dpcd[0x720]=1;bus.dpcd[0x721]=2;
    bus.dpcd[0x722]=bits==8?128:1;bus.dpcd[0x723]=0;
    bus.dpcd[0x724]=uint8_t(bits);
}
void start(State expected=Ready) {
    backlightStart(&display,&nub);
    assert(!bus.writes);
    if(ctl.timer) ctl.timer->tick();
    uint32_t sample[5];backlightSample(sample);
    assert(sample[0]==expected && !bus.panelWrites);
    assert((display.getProperty("backlight-control")!=nullptr)==(expected==Ready));
}
int request(uint64_t value,const char *key="brightness") {
    OSDictionary d;
    auto *n=OSNumber::withNumber(value,64);
    d.setObject(key,n);n->release();
    return yoga_backlight_properties(&display,&d);
}
int main() {
    for(unsigned bits=8;bits<=16;++bits) {
        prepare(bits);start();
        assert(ctl.maximum==(1u<<bits)-1);
        assert(request(1,"other")==kIOReturnUnsupported && request(UINT64_MAX)==kIOReturnBadArgument);
        assert(request(high+1,"brightness-nits")==kIOReturnBadArgument);
        const auto appliedBefore=ctl.applied;
        for(unsigned i=0;i<=65536;++i) assert(request(i)==kIOReturnSuccess);
        assert(!bus.panelWrites && ctl.timer->delay==33 && ctl.timer->arms==2);
        ctl.timer->tick();
        assert(ctl.raw==ctl.maximum && bus.panelWrites==1 && ctl.applied==appliedBefore+1);
        assert(request(0,"brightness-nits")==kIOReturnSuccess);
        ctl.timer->tick();
        assert(ctl.raw==level(low,ctl.maximum) && ctl.raw>0 && bus.panelWrites==2);
        assert(bus.intr==(1u|(1u<<26)) && !bus.ctrl && !bus.tx);
    }
    prepare();bus.grant=false;start(NoGrant);
    prepare();bus.clock=false;start(Power);assert(!bus.writes);
    prepare();bus.tx=go;start(Busy);assert(!bus.writes);
    prepare();bus.trap=true;start(Fault);assert(!bus.writes);
    prepare();bus.reply=done|defer;start(AuxError);
    prepare();bus.reply=0;elapsed=0;start(Timeout);assert(elapsed<=4200 && !bus.tx && !bus.ctrl);
    prepare(17);start(Unsupported);
    prepare();bus.dpcd[0x721]=1;start(Unsupported);
    prepare();bus.dpcd[0x702]=2;start(Unsupported);
    prepare();start();bus.ignore=true;
    const auto before=ctl.applied;
    assert(!request(sliderMax));ctl.timer->tick();
    assert(ctl.state==Mismatch && ctl.applied==before && ctl.raw==256 && !display.props.getCount());
    prepare();start();bus.stopOnGo=true;
    assert(!request(20000));ctl.timer->tick();
    assert(!bus.panelWrites && !bus.tx && !bus.ctrl && request(1)==kIOReturnNotReady);
    prepare();start();assert(!request(28000));
    ctl.loop->blocked=true;
    assert(!backlightStop() && ctl.irq && ctl.aux && display.refs==2 && nub.refs==2);
    assert(request(28000)==kIOReturnNotReady);
    ctl.loop->blocked=false;
    assert(backlightStop());
    assert(!bus.panelWrites && !display.props.getCount() && !ctl.timer && !ctl.loop);
    std::puts("PASS DP3 AUX 8..16 bits, 589833 coalesced slider inputs, floor, readback, faults and drain");
}
