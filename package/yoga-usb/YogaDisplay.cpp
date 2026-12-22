// SPDX-License-Identifier: BSD-2-Clause-Patent
// Board lifecycle for UniXNU GopFramebuffer on macOS 26C5035r.
// Based on UniXNU-sheng LegacyDisplayProbe.cpp, without the SM8550 DPU.
#define YOGA_DISPLAY_LINK 1
#include "YogaXr10Scanout.h"
#include "../yoga-dpu/YogaDp3Monitor.h"
#include "../yoga-display/YogaPanelSession.h"
#include "../yoga-display/YogaDisplayState.inc"
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/task.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
#include <sys/proc.h>

#include <kern/thread.h>
#include <IOKit/IOLocks.h>
#include "YogaFlushPool.h"
#include "../yoga-dpu/YogaMdssPlatform.h"
#include "../yoga-dpu/YogaPanelIrq.h"
#include "../yoga-dpu/YogaBacklight.h"

namespace {
yoga::FlushPool stripes{};
IOService *pending;
IOService *starting;
IOMemoryMap *bootConsole;
bool initialized;
PE_Video panel;
unsigned offered, retired, copied, rejected, faults, clients, stage, lastHz;
unsigned opens, validated, invalidSurfaces, powerEvents, vsyncs, missed;
unsigned lastPower = UINT32_MAX;
unsigned scanoutGeneration, stripedCopies, unstableCopies;
unsigned fenceStats[17], planeBad;
uint64_t planeBase,planeOffset,planePitch,planeElement;
uint64_t xr10FirstUs, sourceLayout, xr10Copies, xr10Ticks, xr10StoredBytes;
uint64_t xr10TotalTicks, xr10Changed, xr10Slow, xr10MapTicks, xr10FlushTicks;
uint64_t xr10PathSlow, xr10SparedBytes, xr10RawCopies;
unsigned gopWcRequested;
uint64_t largeCopies, largeTicks, largeBytes;
uint64_t fenceUs, submitUs;
unsigned fenceMax, fenceLong, submitLong, clockFlags, clockHz;
unsigned intervals[4], brightRises, shortPulses;
yoga::Xr10Pulse pulse{};
unsigned washSamples, washTop, washBody, washBoth, washReturns;
unsigned wakeStats[4];
uint64_t washInput[yoga::WashInput::Count];
yoga::Xr10Wash wash{};
bool valid(const PE_Video &v) {
    return v.v_baseAddr && v.v_width && v.v_height && v.v_depth == 32 &&
           !v.v_rotate && v.v_width <= 16384 && v.v_height <= 16384 &&
           v.v_rowBytes >= 4 * v.v_width && v.v_rowBytes <= 131072 &&
           v.v_baseAddr <= UINT64_MAX - uint64_t(v.v_rowBytes) * v.v_height;
}
unsigned count(unsigned &counter) { return __atomic_add_fetch(&counter, 1u, __ATOMIC_RELAXED); }
unsigned sample(const unsigned &counter) { return __atomic_load_n(&counter, __ATOMIC_RELAXED); }
}

// Native platform handoff only. The owner must already hold the route,
// kernel mappings and power references. Neither the IOCatalogue nor GOP
// geometry alone authorizes these operations.
namespace yoga::dpu::hamoa {
bool firmwareCurrent(uint64_t address) {
    PE_Video v{};
    return address==::panel.v_baseAddr && !PE_current_console(&v) && valid(v) &&
           v.v_baseAddr==address && v.v_width==xr10::width && v.v_height==xr10::height &&
           v.v_rowBytes==xr10::pitch && v.v_display==1;
}
}
namespace yoga::scanout {
static PanelSession session;
bool bindPanel(const dpu::hamoa::Binding &binding,const dpu::hamoa::Platform &platform,
               IOMemoryMap *mdp,IOMemoryMap *ahb,IOMemoryMap *link,const Backing *backing) {
    if(!dpu::hamoa::firmwareCurrent(binding.display)) return false;
    const dpu::hamoa::MapOptions options{uint32_t(kIOMapCacheMask),uint32_t(kIOMapInhibitCache),
        uint32_t(kIOMapReadOnly),uint32_t(kIOMemoryMapperNone)};
    return session.connect(binding,platform,mdp,ahb,link,kernel_task,options,binding.display,backing);
}
uint64_t boundEpoch() {return session.epoch();}
bool unbindPanel(uint64_t epoch) {return session.disconnect(epoch);}
} // namespace yoga::scanout

namespace yoga::dpu::hamoa {
extern "C" unsigned yoga_scanout_generation();
bool cb4Active() {return bootPanel.nativeCB();}
void startPanelEvents(IOService *display,IOService *nub,IOMemoryMap *map,uint32_t rate) {
    vblankOwner.start(display,nub,map,rate);
    backlightStart(display,nub);
}
bool stopPanelEvents() {
    const bool masked=vblankOwner.stop();
    return backlightStop() && masked;
}
void samplePanelEvents(uint32_t *irq,uint32_t *bl,uint32_t *input) {
    vblankOwner.irq.sample(irq);
    backlightSample(bl);
    backlightInputSample(input);
}
bool cb4Pending() {return bootPanel.pendingCB();}
bool cb4Firmware() {return bootPanel.firmwareCB();}
Direct cb4Present(IOMemoryDescriptor *memory,OSObject *surface,uint64_t skip,bool wide,
                  void *ctx,bool (*current)(void *),uint64_t &token) {
    const auto result=bootPanel.presentCB(memory,surface,skip,wide,ctx,current,&token);
    if(result==Direct::Visible) dp3::observe(yoga_scanout_generation);
    return result;
}
uint64_t cb4TakeLatch(uint64_t token,OSObject *surface,IOMemoryDescriptor *mem,bool wide) {
    const auto stamp=bootPanel.takeLatch(token,surface,mem,wide);
    if(stamp) dp3::observe(yoga_scanout_generation);
    return stamp;
}
bool modeHeld() {return bootPanel.active() || bootPanel.parked();}
void relinquishMode(IOService *owner) {bootPanel.stop(owner);}
void logicalPower(IOService *owner,IOMemoryMap *view,bool on) {bootPanel.logicalPower(owner,view,on);}
}

extern "C" {
uint32_t yoga_mdss_status(void) {return yoga::dpu::hamoa::bootPanel.status();}
static uint32_t mdssGate() {return yoga::dpu::hamoa::bootPanel.clockStatus();}
bool yoga_flush_stripes(uintptr_t address,uint64_t bytes,yoga::FlushPool::Flush op) {
    return stripes.run(address,bytes,op);
}
bool yoga_copy_stripes(uintptr_t address,uint64_t bytes,yoga::FlushPool::Task fn,void *arg) {
    if (!stripes.run(address,bytes,nullptr,fn,arg)) return false;
    count(stripedCopies);
    return true;
}
uint64_t xhci_now_us(void);
unsigned yoga_wash_input_state();
extern kmod_info_t g_kernel_kmod_info;
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern volatile int native_iogpu_load_status;
extern void yoga_software_aes_probe(void);
extern void yoga_ethernet_probe(void);
void native_legacy_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
IOService *native_legacy_display_allocate(void);

void native_legacy_display_probe(void) {
    if (initialized) return;
    initialized = true;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) { IOLog("Yoga FB: no loader context\n"); return; }
    native_legacy_display_static_init();
    auto rc = OSMetaClass::postModLoad(handle);
    if (rc || PE_current_console(&panel) || !valid(panel)) {
        IOLog("Yoga FB: registration=%x or unsupported GOP\n", (unsigned)rc);
        return;
    }
    IOService *display = native_legacy_display_allocate();
    if (!display || !display->metaCast("IOMobileFramebufferLegacy") ||
        !display->metaCast("IOMobileFramebuffer") || !display->init()) {
        if (display) display->release();
        IOLog("Yoga FB: display init failed\n");
        return;
    }
    pending = display;
    IOLog("Yoga FB: pending %ux%u stride=%u\n", (unsigned)panel.v_width,
          (unsigned)panel.v_height, (unsigned)panel.v_rowBytes);
}

// Stable startup value until the workloop adopts a measured CB4 cadence.
// No direct controller access on a firmware-framebuffer-only handoff.
unsigned native_legacy_refresh_hz(void) {
    unsigned hz=0;
    PE_parse_boot_argn("vsync",&hz,sizeof(hz));
    return yoga::dpu::rateForStart(hz);
}

void native_legacy_display_late_probe(void) {
    IOService *display = pending;
    if (!display) { IOLog("Yoga FB: no pending display at IOBSD\n"); return; }
    pending = nullptr;
    auto rc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
    auto *match = IOService::serviceMatching("IOSurfaceRoot");
    auto *root = match ? IOService::waitForMatchingService(match, 5000000000ULL) : nullptr;
    if (match) match->release();
    PE_Video v = {};
    if (rc || !root || PE_current_console(&v) || !valid(v) ||
        panel.v_baseAddr != v.v_baseAddr || panel.v_rowBytes != v.v_rowBytes ||
        panel.v_width != v.v_width || panel.v_height != v.v_height) {
        IOLog("Yoga FB: check IOSurface=%x root=%u and GOP handoff\n", (unsigned)rc, unsigned(root != nullptr));
        if (root) root->release();
        display->release();
        return;
    }
    root->release();
    (void)yoga::dpu::bindGop(v.v_width,v.v_height,v.v_rowBytes,v.v_depth,v.v_rotate);
    stripes.start();
    IOLog("Yoga FB: %u cache workers\n",stripes.workers);
    // Report stock IOGPUFamily load status (AppleDisplayManager is not in the
    // 26C5035r prelinked closure; never manufacture a synthetic manager).
    IOLog("Yoga panel: IOGPUFamily load=%x\n", (unsigned)native_iogpu_load_status);
    auto *parent = IOService::getResourceService();
    auto *tree = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    auto *nub = new IOService;
    auto *mem = IODeviceMemory::withRange(v.v_baseAddr, uint64_t(v.v_rowBytes) * v.v_height);
    auto *array = OSArray::withCapacity(1);
    const char type[] = "display-subsystem";
    auto *data = OSData::withBytes(type, sizeof(type));
    bool attached = false, running = false, dt = false, matched = false, linked = false;
    if (parent && tree && nub && mem && array && data && nub->init() &&
        array->setObject(mem) && nub->setProperty("device_type", data)) {
        nub->setDeviceMemory(array);
        nub->setName("NativeGOPFramebuffer");
        if (v.v_width == 2944 && v.v_height == 1840) {
            uint32_t dpi = 239;
            nub->setProperty("dot-pitch", &dpi, sizeof(dpi));
        }
        attached = nub->attach(parent);
        running = attached && nub->start(parent);
        if (running) {
            nub->setName("gop-display", gIODTPlane);
            dt = nub->attachToParent(tree, gIODTPlane);
            SInt32 score = 0;
            matched = dt && display->probe(nub, &score) == display;
            linked = matched && display->attach(nub);
        }
    }
    starting=linked?display:nullptr;
    bool started = linked && display->start(nub);
    starting=nullptr;
    if (started) {
        if(bootConsole && v.v_display==1 && v.v_width==yoga::xr10::width &&
           v.v_height==yoga::xr10::height && v.v_rowBytes==yoga::xr10::pitch) {
            auto adopt=[](OSObject *owner,void *arg,void *,void *,void *)->IOReturn {
                yoga::dpu::hamoa::bootPanel.start(static_cast<IOService *>(owner),panel.v_baseAddr,
                                                   static_cast<IOMemoryMap *>(arg));
                return kIOReturnSuccess;
            };
            if(auto *loop=display->getWorkLoop()) loop->runAction(adopt,display,bootConsole);
        }
        // Publish the fully attached DT provider for catalogue matching.
        nub->registerService();
    }
    if(bootConsole) {bootConsole->release();bootConsole=nullptr;}
    IOLog("Yoga FB: IOSurface ready nub=%u dt=%u match=%u start=%u\n",
          unsigned(running), unsigned(dt), unsigned(matched), unsigned(started));
    if (!started) {
        if (linked) display->detach(nub);
        if (dt) nub->detachFromParent(tree, gIODTPlane);
        if (running) nub->stop(parent);
        if (attached) nub->detach(parent);
        display->release();
        if (nub) nub->release();
    }
    if (tree) tree->release();
    if (mem) mem->release();
    if (array) array->release();
    if (data) data->release();
    // Unblock AppleImage4 (/defaults expert lock) and IOTimeSyncFamily/clocksyncd (WindowServer).
    yoga_software_aes_probe();
    yoga_ethernet_probe();
}

bool native_legacy_gop_mapping_observed(IOService *fb, IOMemoryMap *map, uint32_t w, uint32_t h) {
    const bool validMap=map && w == panel.v_width && h == panel.v_height &&
        map->getPhysicalAddress() == panel.v_baseAddr && map->getVirtualAddress() &&
        map->getLength() == uint64_t(panel.v_rowBytes) * h;
    if(validMap && fb && fb==starting) {
        map->retain();
        if(bootConsole) bootConsole->release();
        bootConsole=map;
    }
    return validMap;
}
bool native_legacy_prepare_scanout(void) {
    return !ml_at_interrupt_context() && ml_get_interrupts_enabled();
}
bool native_legacy_gpu_offer(void *, IOMemoryDescriptor *mem, uint64_t stride,
                             uint32_t w, uint32_t h, uint32_t fmt) {
    if (count(offered) == 1)
        IOLog("Yoga GPU: IOSurface %ux%u fmt=%x stride=%llu bytes=%llu no owned ring, CPU fallback\n",
              w, h, fmt, stride, mem ? (uint64_t)mem->getLength() : 0ULL);
    // Never acknowledge a GPU handoff without a mapped surface and a completion path.
    return false;
}
void native_legacy_transfer_observed(IOReturn rc, const void *, uint64_t bytes) {
    if (rc || !bytes) {
        if (count(faults) <= 3) IOLog("Yoga FB: transfer=%x bytes=%llu\n", (unsigned)rc, bytes);
    } else if (count(copied) == 1) IOLog("Yoga FB: first GOP copy bytes=%llu\n", bytes);
}
void native_legacy_registration_observed(IOService *) { IOLog("Yoga FB: registered\n"); }
void native_legacy_swap_stage(unsigned s) { __atomic_store_n(&stage, s, __ATOMIC_RELAXED); }
void native_legacy_client_enter(task_t, uint32_t type) {
    if (count(opens) <= 12)
        IOLog("Yoga FB: request pid=%d type=%u\n", (int)proc_selfpid(), (unsigned)type);
}
void native_legacy_client_observed(IOReturn rc, IOUserClient *) {
    if (!rc) count(clients);
    if (sample(opens) <= 12) IOLog("Yoga FB: open=%x pid=%d\n", (unsigned)rc, (int)proc_selfpid());
}
unsigned yoga_scanout_generation() {
    return __atomic_load_n(&scanoutGeneration,__ATOMIC_ACQUIRE);
}
void native_legacy_pm_observed(unsigned event, IOReturn rc, unsigned long ordinal) {
    if (event == 4 && !rc &&
        __atomic_exchange_n(&lastPower,(unsigned)ordinal,__ATOMIC_RELAXED)!=(unsigned)ordinal)
        __atomic_add_fetch(&scanoutGeneration,1u,__ATOMIC_RELEASE);
    if (count(powerEvents) <= 8)
        IOLog("Yoga FB: pm event=%u ordinal=%lu result=%x\n", event, ordinal, (unsigned)rc);
}
void native_legacy_frame_observed(unsigned,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t) {}
void native_legacy_frame_colors_observed(const uint32_t *,const uint64_t *,uint64_t) {}
void native_legacy_swap_validation_observed(bool ok,unsigned why,const void *,const void *) {
    if (ok) count(validated);
    if (!ok && count(rejected) <= 3) IOLog("Yoga FB: rejected swap reason=%u\n", why);
}
void native_legacy_surface_rejected(uint64_t w, uint64_t h, uint32_t fmt, uint32_t planes,
                                    uint64_t stride, uint64_t allocation, uint64_t bytes) {
    if (count(invalidSurfaces) <= 3)
        IOLog("Yoga FB: rejected surface %llux%llu fmt=%x planes=%u stride=%llu allocation=%llu bytes=%llu\n",
              w, h, fmt, planes, stride, allocation, bytes);
}
void native_legacy_copy_timing_observed(uint64_t,uint64_t) {}
void yoga_gop_mapped(bool requested) {
    __atomic_add_fetch(&scanoutGeneration,1u,__ATOMIC_RELEASE);
    __atomic_store_n(&gopWcRequested, unsigned(requested), __ATOMIC_RELEASE);
}
void yoga_xr10_copy_observed(uint64_t ticks, uint64_t bytes, uint64_t mapTicks,
                             uint64_t flushTicks, uint64_t sparedBytes, bool rawShadow)
{
    if (!__atomic_load_n(&xr10FirstUs, __ATOMIC_RELAXED)) {
        uint64_t unset = 0;
        const uint64_t now = xhci_now_us();
        __atomic_compare_exchange_n(&xr10FirstUs, &unset, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&xr10Ticks, ticks, __ATOMIC_RELAXED);
    __atomic_store_n(&xr10StoredBytes, bytes, __ATOMIC_RELAXED);
    __atomic_add_fetch(&xr10TotalTicks, ticks, __ATOMIC_RELAXED);
    __atomic_add_fetch(&xr10MapTicks, mapTicks, __ATOMIC_RELAXED);
    __atomic_add_fetch(&xr10FlushTicks, flushTicks, __ATOMIC_RELAXED);
    // Compare like-sized updates, independently of cursor-only intervals.
    if (bytes >= 11776ull*1840*9/10) {
        __atomic_add_fetch(&largeTicks,ticks,__ATOMIC_RELAXED);
        __atomic_add_fetch(&largeBytes,bytes,__ATOMIC_RELAXED);
        __atomic_add_fetch(&largeCopies,1,__ATOMIC_RELEASE);
    }
    if (bytes) __atomic_add_fetch(&xr10Changed, 1, __ATOMIC_RELAXED);
    // More than one 60 Hz budget, not proof that a vblank was missed.
    if (ticks > 19200000u / 60u) __atomic_add_fetch(&xr10Slow, 1, __ATOMIC_RELAXED);
    if (mapTicks + flushTicks + ticks > 19200000u / 60u)
        __atomic_add_fetch(&xr10PathSlow, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&xr10SparedBytes, sparedBytes, __ATOMIC_RELAXED);
    if (rawShadow) __atomic_add_fetch(&xr10RawCopies, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&xr10Copies, 1, __ATOMIC_RELEASE);
}
void yoga_xr10_unstable() {
    __atomic_add_fetch(&unstableCopies,1u,__ATOMIC_RELAXED);
}
void yoga_gop_wake(unsigned index) {
    if(index<4) count(wakeStats[index]);
}
void yoga_xr10_fence(unsigned index) {
    if(index<sizeof(fenceStats)/sizeof(fenceStats[0])) __atomic_add_fetch(&fenceStats[index],1u,__ATOMIC_RELAXED);
}
// The sole GOP copy writer runs under the upstream command gate. Completion
// measures source validation through the memory store, inclusive of GPU wait.
void yoga_xr10_presented(unsigned waitUs,uint64_t validatedUs,int band,const uint32_t *rawShadow) {
    yoga::dpu::dp3::observe(yoga_scanout_generation);
    __atomic_add_fetch(&fenceUs,waitUs,__ATOMIC_RELAXED);
    __atomic_add_fetch(&submitUs,validatedUs,__ATOMIC_RELAXED);
    if(waitUs>sample(fenceMax)) __atomic_store_n(&fenceMax,waitUs,__ATOMIC_RELAXED);
    if(waitUs>=16000) count(fenceLong);
    if(validatedUs>=33334) count(submitLong);
    const auto now=xhci_now_us();
    if(pulse.previous && now>pulse.previous) {
        const auto gap=now-pulse.previous;
        count(intervals[gap<=20000?0:gap<=40000?1:gap<=120000?2:3]);
    }
    const auto event=pulse.next(now,band);
    if(event==yoga::Xr10Pulse::Rise) count(brightRises);
    if(event==yoga::Xr10Pulse::Pulse) count(shortPulses);
    if(!rawShadow) {
        wash={};
        return;
    }
    const auto flags=wash.next(now,yoga::Xr10LightFrame::sample(rawShadow));
    const unsigned state=yoga_wash_input_state();
    // One writer. Keep each denominator and event count coherent for the logger.
    const uint64_t entry=__atomic_load_n(&washInput[state],__ATOMIC_RELAXED);
    if (uint32_t(entry)!=UINT32_MAX) {
        const uint64_t rise=(flags&yoga::Xr10Wash::Both)?(1ull<<32):0;
        __atomic_store_n(&washInput[state],entry+1+rise,__ATOMIC_RELAXED);
    }
    count(washSamples);
    if(flags&yoga::Xr10Wash::Top) count(washTop);
    if(flags&yoga::Xr10Wash::Body) count(washBody);
    if(flags&yoga::Xr10Wash::Both) count(washBoth);
    if(flags&yoga::Xr10Wash::Return) count(washReturns);
}
void yoga_source_observed(uint32_t format,uint32_t planes) {
    __atomic_store_n(&sourceLayout,(uint64_t(planes)<<32)|format,__ATOMIC_RELEASE);
}
void yoga_colour_observed(uint64_t base,uint64_t offset,uint64_t pitch,uint64_t element,bool ok) {
    __atomic_store_n(&planeBase,base,__ATOMIC_RELAXED);
    __atomic_store_n(&planeOffset,offset,__ATOMIC_RELAXED);
    __atomic_store_n(&planePitch,pitch,__ATOMIC_RELAXED);
    __atomic_store_n(&planeElement,element,__ATOMIC_RELAXED);
    if(!ok) count(planeBad);
}
void yoga_display_sample(yoga::DisplaySample *out)
{
    out->copies = __atomic_load_n(&xr10Copies, __ATOMIC_ACQUIRE);
    out->first = __atomic_load_n(&xr10FirstUs, __ATOMIC_RELAXED);
    out->lastTicks = __atomic_load_n(&xr10Ticks, __ATOMIC_RELAXED);
    out->lastBytes = __atomic_load_n(&xr10StoredBytes, __ATOMIC_RELAXED);
    out->totalTicks = __atomic_load_n(&xr10TotalTicks, __ATOMIC_RELAXED);
    out->changed = __atomic_load_n(&xr10Changed, __ATOMIC_RELAXED);
    out->slow = __atomic_load_n(&xr10Slow, __ATOMIC_RELAXED);
    out->mapTicks = __atomic_load_n(&xr10MapTicks, __ATOMIC_RELAXED);
    out->flushTicks = __atomic_load_n(&xr10FlushTicks, __ATOMIC_RELAXED);
    out->pathSlow = __atomic_load_n(&xr10PathSlow, __ATOMIC_RELAXED);
    out->sparedBytes = __atomic_load_n(&xr10SparedBytes, __ATOMIC_RELAXED);
    out->rawCopies = __atomic_load_n(&xr10RawCopies, __ATOMIC_RELAXED);
    out->striped=sample(stripedCopies);
    out->unstable=sample(unstableCopies);
    out->generations=sample(scanoutGeneration);
    out->nativeCostValid=yoga::scanout::timing.snapshot(out->nativeCost);
    static_assert(sizeof(out->flips)/sizeof(out->flips[0])==yoga::scanout::Count);
    for(unsigned i=0;i<yoga::scanout::Count;++i)
        out->flips[i]=yoga::scanout::read(yoga::scanout::Metric(i));
    const auto dp3=yoga::dpu::dp3::snapshot(out->generations);
    out->dp3[0]=dp3.status;
    out->dp3[1]=dp3.frames;
    out->dp3[2]=dp3.milliHz;
    out->dp3[3]=dp3.samples;
    out->dp3[4]=dp3.gaps;
    out->unavailable=sample(fenceStats[0]);
    out->waits=sample(fenceStats[1]);
    out->ready=sample(fenceStats[2]);
    for(unsigned i=0;i<3;++i) out->retirement[i]=sample(fenceStats[3+i]);
    for(unsigned i=0;i<5;++i) out->capture[i]=sample(fenceStats[6+i]);
    for(unsigned i=0;i<3;++i) out->retry[i]=sample(fenceStats[11+i]);
    for(unsigned i=0;i<3;++i) out->movement[i]=sample(fenceStats[14+i]);
    out->mdssGate=mdssGate();
    yoga::dpu::hamoa::bootPanel.sample(*out);
    const auto layout=__atomic_load_n(&sourceLayout,__ATOMIC_ACQUIRE);
    out->source[0]=uint32_t(layout);
    out->source[1]=uint32_t(layout>>32);
    out->planeBad=sample(planeBad);
    out->gopWcRequested=sample(gopWcRequested);
    out->largeCopies=__atomic_load_n(&largeCopies,__ATOMIC_ACQUIRE);
    out->largeTicks=__atomic_load_n(&largeTicks,__ATOMIC_RELAXED);
    out->largeBytes=__atomic_load_n(&largeBytes,__ATOMIC_RELAXED);
    out->planeBase=__atomic_load_n(&planeBase,__ATOMIC_RELAXED);
    out->planeOffset=__atomic_load_n(&planeOffset,__ATOMIC_RELAXED);
    out->planePitch=__atomic_load_n(&planePitch,__ATOMIC_RELAXED);
    out->planeElement=__atomic_load_n(&planeElement,__ATOMIC_RELAXED);
    out->validated = sample(validated);
    out->retired = sample(retired);
    out->rejected = sample(rejected);
    out->faults = sample(faults);
    out->vsyncs = sample(vsyncs);
    out->late = sample(missed);
    out->fenceUs=__atomic_load_n(&fenceUs,__ATOMIC_RELAXED);
    out->submitUs=__atomic_load_n(&submitUs,__ATOMIC_RELAXED);
    out->fenceMax=sample(fenceMax);
    out->fenceLong=sample(fenceLong);
    out->submitLong=sample(submitLong);
    out->clockFlags=sample(clockFlags);
    out->clockHz=sample(clockHz);
    for(unsigned i=0;i<4;++i) out->intervals[i]=sample(intervals[i]);
    out->brightRises=sample(brightRises);
    out->shortPulses=sample(shortPulses);
    for (unsigned i=0;i<yoga::WashInput::Count;i++)
        out->washInput[i]=__atomic_load_n(&washInput[i],__ATOMIC_RELAXED);
    out->washSamples=sample(washSamples);
    out->washTop=sample(washTop);
    out->washBody=sample(washBody);
    out->washBoth=sample(washBoth);
    out->washReturns=sample(washReturns);
    for(unsigned i=0;i<4;++i) out->wakes[i]=sample(wakeStats[i]);
}
void native_legacy_retirement_observed(IOService *) { count(retired); }
void native_legacy_gpu_fallback_observed(int) { count(faults); }
void native_legacy_vsync_observed(unsigned event,unsigned hz) {
    if(event<=7) __atomic_fetch_or(&clockFlags,1u<<event,__ATOMIC_RELAXED);
    __atomic_store_n(&clockHz,hz,__ATOMIC_RELAXED);
    if (event == 1) count(vsyncs);
    if (event == 3) count(missed);
    __atomic_store_n(&lastHz,hz,__ATOMIC_RELAXED);
}
__attribute__((noreturn)) void native_legacy_backend_guard(unsigned slot,void *,void *) {
    panic("Yoga FB: unsupported Legacy slot %u", slot);
}
// Live Adreno740 (libAdreno740.a) provides native_adreno_fences*, display watch,
// and native_gpu_trace_* hooks. GPU direct-scanout handoff stays disabled until
// NativeGOPPresenter + AdrenoMetal userland bundle arrive in the next round.
IOReturn native_gop_handoff_call(uint32_t, task_t, const void *, size_t, void *, size_t) {
    return kIOReturnUnsupported;
}
IOMemoryDescriptor *native_gop_handoff_memory(void) { return nullptr; }
void yoga_display_report(void) {
    IOLog("Yoga FB: clients=%u offers=%u copies=%u retired=%u rejected=%u errors=%u stage=%u hz=%u\n",
          sample(clients),sample(offered),sample(copied),sample(retired),sample(rejected),sample(faults),sample(stage),sample(lastHz));
    IOLog("Yoga FB: requests=%u power=%u vsync=%u late=%u validated=%u invalidSurfaces=%u\n",
          sample(opens),sample(lastPower),sample(vsyncs),sample(missed),sample(validated),sample(invalidSurfaces));
}
}
