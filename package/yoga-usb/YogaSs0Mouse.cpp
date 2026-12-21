// SPDX-License-Identifier: MIT
// 83ED SS0 only. Follow X1EUsbXhci's host-role and halted-controller
// checks, with our own USB2 boot-HID transport and isolated DMA.
#include "YogaSs0Domain.h"
#include "YogaSs0Host.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>

extern "C" {
bool yoga_safe_mmio_rd32(const volatile uint32_t *,uint32_t *,uint64_t *);
bool yoga_safe_mmio_wr32(volatile uint32_t *,uint32_t,uint64_t *);
bool yoga_halting(void);
uint64_t yoga_ptp_stage_snapshot(void);
__attribute__((weak,noinline)) void *yoga_mouse_open(void *,void *,uint32_t,uint32_t,uint32_t){return nullptr;}
__attribute__((weak,noinline)) bool yoga_mouse_emit(void *,uint32_t,int32_t,int32_t){return false;}
__attribute__((weak,noinline)) void yoga_mouse_close(void *){}
}
namespace {
using namespace yoga::mouse;
using namespace yoga::input;
uint32_t report[24],started;
void set(unsigned i,uint32_t v){__atomic_store_n(&report[i],v,__ATOMIC_RELEASE);}
uint32_t get(unsigned i){return __atomic_load_n(&report[i],__ATOMIC_ACQUIRE);}
void count(unsigned i){__atomic_add_fetch(&report[i],1u,__ATOMIC_RELAXED);}
uintptr_t base;
bool ioError;
bool safeRead(uintptr_t address,uint32_t &v) {
    uint64_t esr=0;
    return yoga_safe_mmio_rd32(reinterpret_cast<volatile uint32_t *>(address),&v,&esr) && !esr;
}
}
// The private C ring implementation can only reach this single 32 KiB aperture.
extern "C" uint32_t yoga_ss0_rd32(uintptr_t address) {
    uint32_t value;
    if(!ioError && access(base,address,4) && safeRead(address,value)) return value;
    ioError=true;return UINT32_MAX;
}
extern "C" void yoga_ss0_wr32(uintptr_t address,uint32_t v) {
    uint64_t esr=0;
    if(ioError || !access(base,address,4) ||
       !yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(address),v,&esr) || esr) ioError=true;
}
extern "C" void yoga_ss0_wr64(uintptr_t address,uint64_t v) {
    if(!access(base,address,8)) {ioError=true;return;}
    yoga_ss0_wr32(address,uint32_t(v));
    yoga_ss0_wr32(address+4,uint32_t(v>>32));
}
extern "C" void yoga_ss0_delay_us(uint64_t us) {
    if(us>=1000) IOSleep(unsigned(us/1000));
    if(us%1000) IODelay(unsigned(us%1000));
}
namespace {
struct Mouse {
    IOService *nub,*client;
    IOWorkLoop *loop;
    IOMemoryMap *host,*core,*gcc,*gr0;
    IOBufferMemoryDescriptor *arena;
    struct xhci x;
    struct xhci_device dev;
    uint8_t *bytes,*buf;
    unsigned dci,port,vid,pid,rev,buttons;
    int dx,dy;
    void *device;
    static constexpr unsigned capacity=Ss0Domain::bytes+Ss0Domain::tableBytes;
    static IOMemoryMap *map(uint64_t pa,uint64_t n,bool writable=false) {
        auto *md=IODeviceMemory::withRange(pa,n);
        if(!md) return nullptr;
        auto *m=md->map(IOOptionBits(kIOMapAnywhere)|IOOptionBits(kIOMapInhibitCache)|
                        (writable?0u:IOOptionBits(kIOMapReadOnly)));
        md->release();
        if(!m) return nullptr;
        IOByteCount span=0;
        if(!m->getVirtualAddress() || m->getLength()!=n ||
           m->getPhysicalSegment(0,&span,kIOMemoryMapperNone)!=pa || span<n ||
           bool(m->getMapOptions()&kIOMapReadOnly)==writable) {
            m->release();return nullptr;
        }
        return m;
    }
    static bool match(IOService *s,const char *key,const void *value,unsigned n) {
        const auto *p=OSDynamicCast(OSData,s->getProperty(key));
        return p && p->getLength()==n && p->getBytesNoCopy() && !memcmp(p->getBytesNoCopy(),value,n);
    }
    bool claim() {
        auto *d=IOService::nameMatching("y-ss0-mouse");
        if(!d) return false;
        auto *it=IOService::getMatchingServices(d);
        d->release();
        if(!it) return false;
        auto *s=OSDynamicCast(IOPlatformDevice,it->getNextObject());
        static constexpr char compat[]="lenovo,83ed-ss0-mouse";
        static constexpr uint32_t grant[]={0x15000000,sid,Ss0Domain::iova,Ss0Domain::bytes};
        client=IOService::getResourceService();
        if(s && client && !it->getNextObject() && !s->getProperty("reg") &&
           !s->getDeviceMemoryCount() && !s->isInactive() && !s->isOpen() &&
           match(s,"compatible",compat,sizeof(compat)) &&
           match(s,"ss0-windows",windows,sizeof(windows)) && match(s,"ss0-sid",&sid,sizeof(sid)) &&
           match(s,"ss0-dma",grant,sizeof(grant)) && s->open(client)) {nub=s;nub->retain();}
        it->release();
        return nub!=nullptr;
    }
    bool clocks() const {
        return !ioError && !nub->isInactive() && nub->isOpen(client) &&
            yoga::usbClocksReady([&](uint32_t offset,uint32_t &v) {
                return safeRead(gcc->getVirtualAddress()+offset,v);
            });
    }
    Ss0Domain dma;
    IOMemoryMap *gr1,*cb;
    unsigned selected;
    bool halted() const {
        if(!clocks()) return false;
        uint32_t mode=0;
        if(!safeRead(core->getVirtualAddress()+0x118,mode) || (mode&3u)!=1u) return false;
        const auto cap=xhci_rd32(base)&255u;
        return !ioError && cap>=0x20 && cap<=0xfc && !(cap&3) &&
               (xhci_rd32(base+cap+4)&1) && !(xhci_rd32(base+cap)&3u) && !ioError;
    }
    static void sync() {__asm__ volatile("dsb sy" ::: "memory");}
    static void delay(unsigned us) {IODelay(us);}
    bool select(unsigned b) {
        if(b<=4 || b>=128 || !halted()) return false;
        if(!gr1) gr1=map(0x15001000,4096,true);
        if(cb) cb->release();
        cb=map(0x15080000+4096*b,4096,true);selected=b;
        return gr1 && cb;
    }
    uintptr_t reg(uint32_t offset) const {
        if(offset&3) return 0;
        auto *m=offset<4096?gr0:offset<8192?gr1:
            (selected>4 && offset/4096==128+selected)?cb:nullptr;
        return m?m->getVirtualAddress()+(offset&4095):0;
    }
    bool read(uint32_t offset,uint32_t &v) {
        auto p=reg(offset);
        return p && safeRead(p,v);
    }
    bool write(uint32_t offset,uint32_t v) {
        const auto p=reg(offset);
        uint64_t esr=0;
        if(!p || !halted() || !yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(p),v,&esr)
           || esr) return false;
        sync();
        return true;
    }
    void dmaLog() {
        set(8,dma.mode);set(9,dma.error);set(10,dma.bank);set(11,dma.old.slot);
        set(12,dma.old.smr);set(13,dma.fsr);set(14,dma.at);set(15,dma.actual);
    }
    void stop() {
        if(x.op && clocks()) xhci_stop(&x);
        if(dma.mode==2) (void)dma.healthy(*this);
        if(!dma.close(*this)) set(23,get(23)|8u);
        dmaLog();
        // One boot-lifetime arena. Never recycle pins after a failed halt.
    }
    bool exclusivePeripheralSlot() {
        return !yoga_halting() && clocks() && port && (xhci_portsc(&x,port)&3)==3 && !ioError;
    }
    bool descriptor(unsigned value,uint8_t *p,unsigned n) {
        return xhci_control(&x,&dev,0x80,6,value,0,p,n,500)==int(n) && !ioError;
    }
    bool packet0(unsigned n) {return !yoga_ss0_packet0(&x,&dev,n) && !ioError;}
    UsbSpeed speed() const {return static_cast<UsbSpeed>(dev.speed);}
    bool control(unsigned type,unsigned request,unsigned value,unsigned index) {
        return !xhci_control(&x,&dev,type,request,value,index,nullptr,0,500) && !ioError;
    }
    bool configureInterrupt(const InterruptContext &ep) {
        dci=ep.dci;
        return !yoga_ss0_interrupt(&x,&dev,dci,ep.info0,ep.info1,ep.averageAndMaxPayload) && !ioError;
    }
    enum Action { Open, Send, Close };
    static IOReturn event(OSObject *,void *ctx,void *op,void *,void *) {
        auto &m=*static_cast<Mouse *>(ctx);
        const auto action=*static_cast<Action *>(op);
        if(action==Open) {
            m.device=yoga_mouse_open(m.nub,m.loop,m.vid,m.pid,m.rev);
            if(!m.device) return kIOReturnNotReady;
        } else if(action==Send) {
            if(!yoga_mouse_emit(m.device,m.buttons,m.dx,m.dy)) return kIOReturnNotReady;
        } else if(m.device) {
            yoga_mouse_close(m.device);
            m.device=nullptr;
        }
        return kIOReturnSuccess;
    }
    bool dispatch(Action action) {
        return loop->runAction(event,nub,this,&action)==kIOReturnSuccess;
    }
    bool publish(unsigned vendor,unsigned product,unsigned version) {
        vid=vendor;pid=product;rev=version;
        return dispatch(Open);
    }
    struct Dock {
        Hub info;
        xhci_device slot;
        unsigned parent,upstream;
    };
    // Keep EP0, contexts and the entire parent chain alive for TT traffic.
    static constexpr unsigned maxHubs=6;
    Dock docks[maxHubs];
    unsigned hubs,mouseHub,mousePort;
    BootInput hid;
    xhci_device *target;
    uint8_t *packet;
    static void sleepMs(unsigned n) {IOSleep(n);}
    bool request(unsigned kind,unsigned req,unsigned value,unsigned index,uint8_t *data,unsigned len) {
        if(data && (kind&0x80)) memset(data,0,len);
        return exclusivePeripheralSlot() && target && target->slot &&
            xhci_control(&x,target,kind,req,value,index,data,len,500)==int(len) && !ioError;
    }
    bool configureHub(unsigned ports,unsigned think,bool multi) {
        return exclusivePeripheralSlot() && !yoga_ss0_hub(&x,target,ports,think,multi) && !ioError;
    }
    // Probe one device on a fresh slot. Hub slots stay pinned, unrelated
    // functions are left unconfigured. A retired slot must be disabled by
    // hardware before its arena can be used again.
    unsigned probe(const UsbRoute &route,unsigned parent,unsigned downstream) {
        const auto mark=x.dma_used;
        const auto words=slotWords(route);
        dev={};
        target=&dev;
        if(yoga_ss0_address(&x,&dev,words.dw0,words.dw1,words.dw2) || ioError) return 8;
        HubConfig cfg{};
        auto err=enumerate(*this,buf,hid,&cfg);
        if(err==hubFound && hubs<maxHubs) {
            auto &dock=docks[hubs];
            dock.info={};dock.info.route=route;
            err=startHub(*this,cfg,dock.info,buf);
            if(!err) {
                dock.slot=dev;dock.parent=parent;dock.upstream=downstream;
                set(16,++hubs);set(17,get(17)+dock.info.ports);
                dev={};
                return 0;
            }
        } else if(!err) {
            mouseHub=parent;mousePort=downstream;
            set(2,dev.speed);set(3,0);count(4);set(0,5);
            set(20,route.route);set(21,route.ttSlot);set(22,route.ttPort);
            set(23,(route.multiTt?1u:0u)|(route.depth?2u:0u));
            return 0;
        }
        if(ioError || !exclusivePeripheralSlot() || yoga_ss0_disable(&x,&dev) || ioError) return 46;
        x.dma_used=mark;
        // A non-mouse device must not keep an address reused by a future slot.
        if(downstream && (err==11 || err==12 || err==13 || err==15)) {
            target=&docks[parent].slot;
            return request(0x23,1,1,downstream,nullptr,0)?0u:47u;
        }
        return err==hubFound?48:err;
    }
    unsigned scan() {
        count(18);
        for(unsigned h=0;h<hubs && !device;h++) {
            auto &dock=docks[h];auto &info=dock.info;
            for(unsigned p=1;p<=info.ports && !device;p++) {
                target=&dock.slot;
                unsigned v;
                if(!status(*this,p,buf,v,true)) return 49;
                const unsigned bit=1u<<p;
                if((info.children&bit) && ((v&3)!=3 || (v&0x10000))) return 50;
                if(v&0x10000) {
                    if(!request(0x23,1,16,p,nullptr,0)) return 51;
                    info.known&=~bit;
                }
                if(!(v&1)) {info.known&=~bit;continue;}
                if(info.known&bit) continue;
                UsbSpeed child{};
                if(!resetChild(*this,p,buf,child)) return 52;
                count(19);
                UsbRoute route{};
                if(!downstreamRoute(info.route,dock.slot.slot,p,child,info.multi,route)) return 53;
                const auto oldHubs=hubs;
                if(const auto err=probe(route,h,p)) return err;
                info.known|=bit;
                if(hubs!=oldHubs) info.children|=bit;
            }
        }
        return 0;
    }
    bool attached() {
        auto p=mousePort,h=mouseHub;
        while(p) {
            auto &dock=docks[h];target=&dock.slot;
            unsigned v;
            if(!status(*this,p,buf,v) || (v&0x10003)!=3) return false;
            p=dock.upstream;h=dock.parent;
        }
        return true;
    }
    unsigned serve() {
        set(16,0);set(17,0);set(23,0);
        hubs=0;
        UsbRoute route{};
        const auto speed=UsbSpeed((xhci_portsc(&x,port)>>10)&15);
        if(ioError || !rootRoute(port,speed,route) || unsigned(speed)>3) return 8;
        set(2,unsigned(speed));
        if(const auto err=probe(route,0,0)) return err;
        unsigned tick=0;
        while(!device && exclusivePeripheralSlot()) {
            if(!dma.healthy(*this) || (!(tick++%5) && !dma.same(*this,dma.routed))) return 4;
            if(const auto err=scan()) return err;
            if(!device) IOSleep(200);
        }
        tick=0;
        while(device && exclusivePeripheralSlot()) {
            if(!(tick++%128)) {
                if(!dma.healthy(*this) || (tick%1024==1 && !dma.same(*this,dma.routed))) return 4;
                if(!attached()) return 50;
            }
            if(xhci_post(&x,&dev,dci,packet,hid.packetBytes)<0 || ioError) return 21;
            const int n=xhci_reap(&x,&dev,dci,hid.packetBytes);
            if(n<0 || n>hid.packetBytes || ioError) return 22;
            if(n>=3) {
                count(5);
                buttons=packet[0]&7u;dx=int8_t(packet[1]);dy=int8_t(packet[2]);
                if(dx!=-128 && dy!=-128) {
                    if(!dispatch(Send)) return 23;
                    count(6);
                }
            }
            IOSleep(1);
        }
        return 0;
    }
    unsigned acquire() {
        if(!claim()) return 1;
        loop=IOWorkLoop::workLoop();
        gcc=map(windows[4],windows[5]);
        if(!loop || !gcc || !clocks()) return 2;
        host=map(windows[0],windows[1],true);
        core=map(windows[2],windows[3]);
        gr0=map(0x15000000,4096,true);
        if(!host || !core || !gr0) return 3;
        base=host->getVirtualAddress();
        const auto probe=yoga::readPeripheralUsb([&](unsigned off,uint32_t &v){
            return clocks() && safeRead(off<4096?base+off:core->getVirtualAddress()+(off-0xc000),v);
        });
        // Never reset an already running controller, even with the right SID.
        if(probe.state!=yoga::UsbPortState::Halted) return 30+unsigned(probe.state);
        const auto options=IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryPhysicallyContiguous)|
            IOOptionBits(kIOMapInhibitCache)|IOOptionBits(kIOMemoryMapperNone);
        arena=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,options,capacity,65536);
        if(!arena || arena->prepare()!=kIOReturnSuccess) return 5;
        IOByteCount span=0;
        const auto bus=arena->getPhysicalSegment(0,&span,kIOMemoryMapperNone);
        bytes=static_cast<uint8_t *>(arena->getBytesNoCopy());
        if(!bus || bus>=(1ull<<40)-capacity || (bus&65535) || !bytes || span<capacity) return 5;
        const bool ready=dma.open(*this,bus,reinterpret_cast<uint64_t *>(bytes+Ss0Domain::bytes));
        dmaLog();
        if(!ready) return 4;
        return 0;
    }
    unsigned operate() {
        const auto init=acquire();
        if(init) return init;
        unsigned retries=0;
        while(!yoga_halting()) {
            if(!halted() || !dma.same(*this,dma.routed) || !dma.healthy(*this)) return 4;
            set(0,2);
            if(xhci_init(&x,base,bytes,dma.bus,Ss0Domain::bytes) || ioError) return 6;
            buf=xhci_alloc(&x,1024,1024);
            packet=xhci_alloc(&x,64,64);
            if(!buf || !packet) return 5;
            set(0,3);
            port=0;
            unsigned idle=0;
            while(!yoga_halting() && clocks() && xhci_running(&x)) {
                if(!dma.healthy(*this) || (!(idle++%12) && !dma.same(*this,dma.routed))) return 4;
                port=yoga_ss0_usb2(&x);
                if(port || ioError) break;
                IOSleep(80);
            }
            if(yoga_halting()) break;
            if(ioError || !port || !clocks()) return 7;
            if(!dma.same(*this,dma.routed) || !dma.healthy(*this)) return 4;
            set(1,port);set(0,4);set(3,0);
            const auto error=serve();
            if(device) {
                (void)dispatch(Close);
                retries=0;
            }
            if(yoga_halting()) break;
            if(ioError || !clocks()) return 7;
            if(error==4) return 4;
            set(3,error);set(0,6);
            xhci_stop(&x);
            if(ioError || !halted()) return 24;
            // Rebuild this SS0 tree after downstream disconnect. Bound
            // retries for a stuck EP0 or descriptor, never reset SS1/SS2.
            if(!hubs || (error && ++retries>3)) {
                while(!yoga_halting() && clocks() && (xhci_portsc(&x,port)&1u)) IOSleep(100);
                retries=0;
            }
            if(!clocks()) return 7;
            count(7);
            IOSleep(100);
        }
        return 0;
    }
};
Mouse mouse{};
void mouseMain(void *,wait_result_t) {
    const auto error=mouse.operate();
    mouse.stop();
    set(3,error);set(0,error?7:8);
    thread_terminate(current_thread());
}
}
extern "C" void yoga_ss0_start(void) {
    // The paired publisher is registered before it can qualify a PTP descriptor.
    if(yoga_halting() || !(yoga_ptp_stage_snapshot()&(1ull<<60)) ||
       __atomic_exchange_n(&started,1u,__ATOMIC_ACQ_REL)) return;
    set(0,1);
    thread_t t;
    if(kernel_thread_start(mouseMain,nullptr,&t)==KERN_SUCCESS) thread_deallocate(t);
    else {set(3,25);set(0,7);}
}
extern "C" void yoga_ss0_sample(uint32_t *out) {
    for(unsigned i=0;i<8;++i) out[i]=__atomic_load_n(&report[i],__ATOMIC_ACQUIRE);
}

extern "C" void yoga_ss0_detail(uint32_t *dma,uint32_t *hub) {
    for(unsigned i=0;i<8;++i) {dma[i]=get(8+i);hub[i]=get(16+i);}
}
