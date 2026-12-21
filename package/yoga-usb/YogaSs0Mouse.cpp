// SPDX-License-Identifier: MIT
// 83ED SS0 only. Follow X1EUsbXhci's host-role and halted-controller
// checks, with our own USB2 boot-HID transport and no SMMU programming.
#include "YogaSs0Policy.h"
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
uint32_t report[8],started;
void set(unsigned i,uint32_t v){__atomic_store_n(&report[i],v,__ATOMIC_RELEASE);}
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
    uint64_t bus;
    uint8_t *bytes,*buf;
    unsigned dci,port,vid,pid,rev,buttons;
    int dx,dy;
    void *device;
    static constexpr unsigned capacity=256*1024;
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
        client=IOService::getResourceService();
        if(s && client && !it->getNextObject() && !s->getProperty("reg") &&
           !s->getDeviceMemoryCount() && !s->isInactive() && !s->isOpen() &&
           match(s,"compatible",compat,sizeof(compat)) &&
           match(s,"ss0-windows",windows,sizeof(windows)) && match(s,"ss0-sid",&sid,sizeof(sid)) &&
           s->open(client)) {nub=s;nub->retain();}
        it->release();
        return nub!=nullptr;
    }
    bool clocks() const {
        return !ioError && !nub->isInactive() && nub->isOpen(client) &&
            yoga::usbClocksReady([&](uint32_t offset,uint32_t &v) {
                return safeRead(gcc->getVirtualAddress()+offset,v);
            });
    }
    bool domain() const {
        return directDma([&](uint32_t offset,uint32_t &v){
            return safeRead(gr0->getVirtualAddress()+offset,v);
        });
    }
    bool exclusivePeripheralSlot() {
        return !yoga_halting() && clocks() && dev.slot && port && (xhci_portsc(&x,port)&3)==3 && !ioError;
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
    unsigned acquire() {
        if(!claim()) return 1;
        loop=IOWorkLoop::workLoop();
        gcc=map(windows[4],windows[5]);
        if(!loop || !gcc || !clocks()) return 2;
        host=map(windows[0],windows[1],true);
        core=map(windows[2],windows[3]);
        gr0=map(0x15000000,4096);
        if(!host || !core || !gr0) return 3;
        base=host->getVirtualAddress();
        const auto probe=yoga::readPeripheralUsb([&](unsigned off,uint32_t &v){
            return clocks() && safeRead(off<4096?base+off:core->getVirtualAddress()+(off-0xc000),v);
        });
        // Never reset an already running controller, even with the right SID.
        if(probe.state!=yoga::UsbPortState::Halted) return 30+unsigned(probe.state);
        if(!domain()) return 4;
        const auto options=IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryPhysicallyContiguous)|
            IOOptionBits(kIOMapInhibitCache)|IOOptionBits(kIOMemoryMapperNone);
        arena=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,options,capacity,65536);
        if(!arena || arena->prepare()!=kIOReturnSuccess) return 5;
        IOByteCount span=0;
        bus=arena->getPhysicalSegment(0,&span,kIOMemoryMapperNone);
        bytes=static_cast<uint8_t *>(arena->getBytesNoCopy());
        if(!bus || bus>=(1ull<<40)-capacity || (bus&65535) || !bytes || span<capacity) return 5;
        return 0;
    }
    unsigned operate() {
        const auto init=acquire();
        if(init) return init;
        // Never release or alias an arena that hardware may still reference.
        while(!yoga_halting()) {
            if(!clocks() || !domain()) return 4;
            uint32_t mode=0;
            if(!safeRead(core->getVirtualAddress()+0x118,mode) || (mode&3u)!=1u) return 30;
            const auto cap=xhci_rd32(base)&255u;
            if(ioError || cap<0x20 || cap>0xfc || (cap&3) ||
               !(xhci_rd32(base+cap+4)&1) || (xhci_rd32(base+cap)&3u) || ioError) return 38;
            set(0,2);
            if(xhci_init(&x,base,bytes,bus,capacity) || ioError) return 6;
            buf=xhci_alloc(&x,1024,1024);
            if(!buf) return 5;
            set(0,3);
            while(!yoga_halting() && clocks() && xhci_running(&x)) {
                port=xhci_wait_port(&x,1);
                if(port || ioError) break;
                IOSleep(80);
            }
            if(yoga_halting()) break;
            if(ioError || !port || !clocks() || !domain()) return 7;
            set(1,port);set(0,4);
            BootInput hid{};
            unsigned error=xhci_address_device(&x,&dev,port)?8u:0u;
            set(2,dev.speed);
            if(!error) error=enumerate(*this,buf,hid);
            set(3,error);
            if(!error) {
                count(4);set(0,5);
                while(exclusivePeripheralSlot()) {
                    if(xhci_post(&x,&dev,dci,buf,hid.packetBytes)<0 || ioError) {error=21;break;}
                    const int n=xhci_reap(&x,&dev,dci,hid.packetBytes);
                    if(n<0 || n>hid.packetBytes || ioError) {error=22;break;}
                    if(n>=3) {
                        count(5);
                        buttons=buf[0]&7u;dx=int8_t(buf[1]);dy=int8_t(buf[2]);
                        if(dx!=-128 && dy!=-128) {
                            if(!dispatch(Send)) {error=23;break;}
                            count(6);
                        }
                    }
                    IOSleep(1);
                }
            }
            if(device) (void)dispatch(Close);
            if(yoga_halting()) break;
            if(ioError || !clocks()) return 7;
            set(3,error);set(0,6);
            // Unsupported interfaces and stalled endpoints wait for unplug.
            while(!yoga_halting() && clocks() && (xhci_portsc(&x,port)&1u)) IOSleep(100);
            if(!clocks()) return 7;
            xhci_stop(&x);
            if(ioError || xhci_running(&x)) return 24;
            count(7);
        }
        return 0;
    }
};
Mouse mouse{};
void mouseMain(void *,wait_result_t) {
    const auto error=mouse.operate();
    if(mouse.x.op && mouse.clocks()) xhci_stop(&mouse.x);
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
