// SPDX-License-Identifier: MIT
#pragma once
#include "YogaVblank.h"
#include <IOKit/IOInterruptEventSource.h>
extern "C" IOReturn armcpu_spi_attach(uint32_t,bool,void (*)(void *),void *,uint32_t *,uint64_t *);
extern "C" IOReturn armcpu_spi_mask(uint32_t,bool);
namespace yoga::dpu::hamoa {
// ArmCpu retains this static context for life. No IOService or mapping
// can be released until all entered handlers have left the admission gate.
struct PanelIrq {
    Vblank irq{};
    bool attached{}, changed{};
    uintptr_t base{};
    IOInterruptEventSource *source{};
    IOWorkLoop *loop{};
    static uint64_t micros(uint64_t ticks) {
        uint64_t ns=0;
        absolutetime_to_nanoseconds(ticks,&ns);
        return ns/1000;
    }
    bool read(unsigned o,uint32_t &value) const {
        return base && BootMode::read(reinterpret_cast<volatile uint32_t *>(base+o),value)
            && value!=UINT32_MAX;
    }
    bool write(unsigned o,uint32_t value) const {
        uint64_t esr=0;
        return base && yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(base+o),value,&esr) && !esr;
    }
    void signal() {source->interruptOccurred(nullptr,nullptr,0);}
    void mask() {
        __atomic_store_n(&irq.online,0u,__ATOMIC_SEQ_CST);
        (void)armcpu_spi_mask(Vblank::spi,true);
    }
    static void top(void *arg) {
        auto &p=*static_cast<PanelIrq *>(arg);
        if(p.irq.enter()) p.irq.handle(p,mach_absolute_time());
        else (void)armcpu_spi_mask(Vblank::spi,true);
        p.irq.leave();
    }
    static void bottom(OSObject *owner,IOInterruptEventSource *sender,int);
    bool stop() {
        if(!source) return true;
        if(attached) mask();
        if(!irq.close()) return false;
        if(changed) {
            uint32_t enabled=0;
            if(!read(Vblank::enable,enabled) ||
               !write(Vblank::enable,enabled&~Vblank::bit) || !write(Vblank::clear,Vblank::bit))
                irq.state(Vblank::Access);
        }
        changed=false;
        if(irq.state()==Vblank::Live || irq.state()==Vblank::Trial) irq.state(Vblank::Stopped);
        source->disable();
        if(loop->removeEventSource(source)!=kIOReturnSuccess) return false;
        source->release();
        source=nullptr;loop=nullptr;base=0;
        return true;
    }
    void start(IOService *owner,IOService *nub,IOMemoryMap *map,uint32_t rate) {
        constexpr uint32_t desc[]={Vblank::spi,23,0xae00000,0x1000};
        constexpr uint64_t topMap[]={desc[2],desc[3]};
        if(source || !BootMode::matches(nub,"mdss-vsync",desc,sizeof(desc)) ||
           !map || map->getLength()<0x1c || (map->getMapOptions()&kIOMapReadOnly)) {
            irq.state(Vblank::Foreign);return;
        }
        auto *summary=BootMode::map(topMap);
        uint32_t pending=0,enabled=0,flags=0;
        const bool ok=summary && BootMode::word(summary,0x10,pending);
        if(summary) summary->release();
        if(!ok) {irq.state(Vblank::Access);return;}
        if(!irq.begin(pending,rate)) return;
        base=map->getVirtualAddress();
        if(!read(Vblank::enable,enabled) || !read(Vblank::status,flags) ||
           (enabled&flags&~Vblank::bit)) {irq.state(Vblank::Foreign);return;}
        loop=owner->getWorkLoop();
        source=IOInterruptEventSource::interruptEventSource(owner,bottom);
        if(!source || !loop || loop->addEventSource(source)!=kIOReturnSuccess) {
            if(source) source->release();
            source=nullptr;irq.state(Vblank::NoSource);return;
        }
        source->enable();
        if(!attached) {
            uint32_t readback=0;uint64_t router=0;
            if(armcpu_spi_attach(Vblank::spi,false,top,this,&readback,&router)!=kIOReturnSuccess) {
                irq.state(Vblank::NoRoute);stop();return;
            }
            attached=true;
        }
        mask();
        // ArmCpu enables the line on initial registration. Discard any
        // firmware edge, publish the event source, then unmask explicitly.
        changed=!(enabled&Vblank::bit);
        uint32_t rb=0;
        if(!write(Vblank::clear,Vblank::bit) ||
           (changed && !write(Vblank::enable,enabled|Vblank::bit)) ||
           !read(Vblank::enable,rb) || !(rb&Vblank::bit)) {
            irq.state(Vblank::Access);stop();return;
        }
        __atomic_store_n(&irq.online,1u,__ATOMIC_SEQ_CST);
        if(armcpu_spi_mask(Vblank::spi,false)!=kIOReturnSuccess) {
            irq.state(Vblank::NoRoute);stop();
        }
    }
};
static PanelIrq vblankOwner{};
inline void PanelIrq::bottom(OSObject *owner,IOInterruptEventSource *sender,int) {
    auto &p=vblankOwner;
    if(sender!=p.source || p.irq.state()!=Vblank::Live || !bootPanel.nativeCB()) return;
    p.irq.add(3);
    dispatchPanelVblank(static_cast<IOService *>(owner),__atomic_load_n(&p.irq.edge,__ATOMIC_ACQUIRE));
}
unsigned vblankDelay() {
    return vblankOwner.irq.delay(vblankOwner,mach_absolute_time());
}
void panelWakeStat(bool watchdog) { vblankOwner.irq.add(watchdog?7:6); }
}
