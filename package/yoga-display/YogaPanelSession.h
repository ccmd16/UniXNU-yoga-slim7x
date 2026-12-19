// SPDX-License-Identifier: MIT
#pragma once
#include "../yoga-dpu/YogaHamoaMdss.h"
#include "YogaScanoutChannel.h"

class IOMemoryMap;
namespace yoga::scanout {
// Called only by the internal platform resource owner on the display workloop.
// A registration holds power, mappings, route and SMMU domain until release.
// No boot argument, device tree byte array or user client can manufacture one.
class PanelSession final {
    using Device=dpu::hamoa::Provider;
    using Queue=Channel<Device>;
    Device device{};
    bool installed=false;
public:
    template<class Map,class Task>
    bool connect(const dpu::hamoa::Binding &binding,const dpu::hamoa::Platform &platform,
                 Map *mdp,Map *ahb,Map *link,Task task,dpu::hamoa::MapOptions options,
                 uint64_t console,const Backing *backing) {
        if(device.epoch() || !console || (console&4095u) ||
           dpu::hamoa::canPresent(binding.held)!=bool(backing) ||
           (backing && backing->consolePa!=console)) return false;
        if(!device.acquire(binding,platform,mdp,ahb,link,task,options)) return false;
        if(!backing) return true;
        installed=Queue::attach(device,*backing);
        // On concurrent observation, detach may be busy. The caller retains
        // the grant whenever epoch() is nonzero, even on partial failure.
        if(!installed) (void)device.detach(binding.epoch);
        return installed;
    }
    uint64_t epoch() const {return device.epoch();}
    bool disconnect(uint64_t generation) {
        if(!generation || generation!=epoch()) return false;
        if(installed) {
            const auto status=Queue::restore();
            if(status==Step::Restoring) return false;
            if(status==Step::Blocked) {
                // Provider only allows this when the owner proves that the
                // engine is quiescent. Don't unbind during a frame callback.
                if(!Queue::detachStopped(device,generation)) return false;
                installed=false;
                return true;
            }
            if(status!=Step::Firmware || !Queue::detach(device)) return false;
            installed=false;
        }
        return device.detach(generation);
    }
};
// The caller keeps all resources until unbind succeeds, even if an
// interrupted attach left only a timing registration (check boundEpoch).
bool bindPanel(const dpu::hamoa::Binding &,const dpu::hamoa::Platform &,
               IOMemoryMap *,IOMemoryMap *,IOMemoryMap *,const Backing *);
uint64_t boundEpoch();
bool unbindPanel(uint64_t epoch);
} // namespace yoga::scanout
