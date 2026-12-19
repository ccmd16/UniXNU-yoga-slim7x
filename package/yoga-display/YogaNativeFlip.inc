// SPDX-License-Identifier: MIT
// In NativeLegacyDisplay. The framebuffer workloop owns all request state.
// The GPU timer is disarmed by gpuWrote before a native submission. Reserve
// an independent drain timer before allowing a plane address to change.
using PanelStep = yoga::scanout::Step;
using PanelQueue = yoga::scanout::Channel<yoga::dpu::hamoa::Provider>;
const OriginalLegacySwapRequest *yogaRequest=nullptr;
IOTimerEventSource *yogaDrainTimer=nullptr;
uint64_t yogaStarted=0, yogaTicket=0, yogaRequestId=0, yogaGopRetry=0;
unsigned yogaEpoch=0, yogaPolls=0;
bool yogaRestoring=false, yogaAbandoned=false, yogaPaused=false, yogaStopping=false;

static void yogaDrainFired(OSObject *owner,IOTimerEventSource *) {
    auto *d=static_cast<NativeLegacyDisplay *>(owner);
    if(d->yogaRequest && d->yogaRestoring) d->yogaPanelTick();
}

bool yogaReserveDrain() {
    if(yogaDrainTimer) return true;
    auto *loop=getWorkLoop();
    if(!loop) return false;
    IOTimerEventSource *timer=IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::yogaDrainFired);
    if(!timer) return false;
    if(loop->addEventSource(timer)!=kIOReturnSuccess) { timer->release(); return false; }
    yogaDrainTimer=timer;
    return true;
}

void yogaReleaseDrain() {
    if(!yogaDrainTimer) return;
    yogaDrainTimer->cancelTimeout();
    if(auto *loop=getWorkLoop()) loop->removeEventSource(yogaDrainTimer);
    yogaDrainTimer->release();
    yogaDrainTimer=nullptr;
}

bool yogaCurrent() {
    return yogaRequest && !yogaPaused && !yogaStopping && primary && logicalPM && bootMapping &&
        yogaTicket && PanelQueue::ticket()==yogaTicket && yogaEpoch==yoga_scanout_generation() &&
        yogaRequest==pendingSwapRequest() && isValidated(yogaRequest) &&
        yogaRequestId && yogaRequestId==traceId(yogaRequest);
}

void yogaForget() {
    if(!yogaRequest) return;
    if(fenceTimer) fenceTimer->cancelTimeout();
    if(yogaDrainTimer) yogaDrainTimer->cancelTimeout();
    yogaRequest=nullptr;
    yogaTicket=yogaRequestId=0;
    transferred=false;
}

// A family cancellation cannot retry a canceled swap. The next live head
// must verify the firmware latch before using GOP. At PM/stop the board owner
// drains via unbindPanel; a suspended callback must never touch the controller.
void yogaCancelFlip() {
    const uint64_t ticket=yogaRequest?yogaTicket:PanelQueue::ticket();
    const bool valid=!yogaRequest || yogaEpoch==yoga_scanout_generation();
    yogaForget();
    yogaGopRetry=0;
    if(primary && ticket) {
        shadowValid=false;
        yogaAbandoned=!valid || yogaPaused || yogaStopping ||
            PanelQueue::restore(ticket)!=PanelStep::Firmware;
    }
    if(primary && (yogaStopping || yogaPaused) && yoga::dpu::hamoa::modeHeld()) {
        if(yogaStopping || !valid) yoga::dpu::hamoa::relinquishMode(this);
        else yoga::dpu::hamoa::logicalPower(this,bootMapping,false);
    }
}

void yogaPower(bool on) {
    if(yogaStopping) return;
    if(!on) {
        const auto fallback=yogaRequest?yogaRequestId:yogaGopRetry;
        __atomic_store_n(&yogaPaused,true,__ATOMIC_RELEASE);
        yogaCancelFlip();
        yogaGopRetry=fallback;
    } else if(yogaPaused) {
        if(primary && logicalPM && bootMapping)
            yoga::dpu::hamoa::logicalPower(this,bootMapping,true);
        else yoga::dpu::hamoa::relinquishMode(this);
        __atomic_store_n(&yogaPaused,false,__ATOMIC_RELEASE);
        if(primary && logicalPM && bootMapping && !transferred) kickSwapQueue();
    }
}

void yogaPanelFault() {
    native_legacy_transfer_observed(kIOReturnNotReady,yogaRequest,0);
    if(yogaCurrent()) yogaGopRetry=yogaRequestId;
    yogaAbandoned=true;
    yogaForget(); // keep the board registration and all scanout buffers pinned
}

void yogaDrain() {
    if(!yogaCurrent()) { yogaPanelFault(); return; }
    if(!yogaRestoring) {
        yogaRestoring=true;
        yogaPolls=0;
        yogaStarted=nowUs();
    }
    auto step=PanelQueue::restore(yogaTicket);
    if(!yogaCurrent()) { yogaPanelFault(); return; }
    if(step==PanelStep::Firmware) {
        // Retry only this still-validated head, bypassing native queue on
        // every producer-fence retry for the same request.
        yogaGopRetry=yogaRequestId;
        yogaForget();
        yogaAbandoned=false;
        kickSwapQueue();
        return;
    }
    if(step==PanelStep::Restoring && yogaDrainTimer &&
       yogaDrainTimer->setTimeoutUS(500)==kIOReturnSuccess) return;
    yogaPanelFault();
}

void yogaArmPanel() {
    if(fenceTimer && fenceTimer->setTimeoutUS(500)==kIOReturnSuccess) return;
    native_legacy_transfer_observed(kIOReturnNotReady,yogaRequest,0);
    yogaDrain();
}

PanelStep yogaSubmit(uint64_t ticket,const OriginalLegacySwapRequest *r,unsigned generation,
                     uint64_t console,const uint32_t *src,uint64_t bytes,yoga::xr10::Dispatch dispatch) {
    const auto id=traceId(r);
    auto current=[&] {
        return primary && logicalPM && bootMapping && generation==yoga_scanout_generation() &&
            !yogaPaused && !yogaStopping && r==pendingSwapRequest() && isValidated(r) &&
            id && id==traceId(r) && ticket && ticket==PanelQueue::ticket();
    };
    if(!current()) return PanelStep::Blocked;
    if(yogaGopRetry==id || !yogaReserveDrain()) return PanelQueue::restore(ticket);
    return PanelQueue::queue(console,src,bytes,dispatch,current,ticket);
}

void yogaAwait(const OriginalLegacySwapRequest *r,unsigned generation,PanelStep step,uint64_t ticket) {
    shadowValid=false;
    yogaRequest=r;
    yogaRequestId=traceId(r);
    yogaTicket=ticket;
    yogaEpoch=generation;
    yogaPolls=0;
    yogaStarted=nowUs();
    yogaRestoring=false;
    transferred=true;
    if(!yogaCurrent()) { yogaPanelFault(); return; }
    if(step==PanelStep::Submitted) { yogaArmPanel(); return; }
    if(step!=PanelStep::Restoring) native_legacy_transfer_observed(kIOReturnNotReady,r,0);
    yogaDrain();
}

bool yogaNeedFirmware(const OriginalLegacySwapRequest *request) {
    const uint64_t ticket=PanelQueue::ticket();
    if(!ticket) return false;
    if(yogaPaused || yogaStopping) return true;
    const auto step=PanelQueue::restore(ticket);
    if(step==PanelStep::Firmware) { yogaAbandoned=false; return false; }
    yogaAwait(request,yoga_scanout_generation(),step,ticket);
    return true;
}

void yogaPanelTick() {
    if(!yogaRequest) return;
    const uint64_t now=nowUs();
    if(!yogaCurrent() || now<yogaStarted) { yogaPanelFault(); return; }
    // Start draining before Provider's 100 ms per-flip deadline. A clock
    // jump past it cannot release buffers without a confirmed fetch stop.
    // Also cap callback counts if the monotonic clock stops advancing.
    ++yogaPolls;
    if(yogaRestoring) {
        if(now-yogaStarted>=100000 || yogaPolls>=200) { yogaPanelFault(); return; }
        yogaDrain();
        return;
    }
    if(now-yogaStarted>=50000 || yogaPolls>=100) {
        native_legacy_transfer_observed(kIOReturnNotReady,yogaRequest,0);
        yogaDrain();
        return;
    }
    const auto step=PanelQueue::poll(yogaTicket);
    if(!yogaCurrent()) { yogaPanelFault(); return; }
    if(step==PanelStep::Submitted) { yogaArmPanel(); return; }
    if(step!=PanelStep::Visible) { yogaDrain(); return; }
    yoga::dpu::dp3::observe(yoga_scanout_generation);
    if(!yogaCurrent()) { yogaPanelFault(); return; }
    const auto *r=yogaRequest;
    yogaRequest=nullptr;
    yogaTicket=yogaRequestId=0;
    yogaAbandoned=false;
    countFormat(9);
    finishTransfer(r,false,mach_absolute_time());
}
