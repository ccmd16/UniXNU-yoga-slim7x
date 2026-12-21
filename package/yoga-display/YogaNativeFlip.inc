// SPDX-License-Identifier: MIT
// In NativeLegacyDisplay. The framebuffer workloop owns all request state.
// The GPU timer is disarmed by gpuWrote before a native submission. Reserve
// an independent drain timer before allowing a plane address to change.
using PanelStep = yoga::scanout::Step;
using PanelInput = yoga::scanout::Input;
PanelInput yogaInput=PanelInput::Xr10;
using PanelQueue = yoga::scanout::Channel<yoga::dpu::hamoa::Provider>;
const OriginalLegacySwapRequest *yogaRequest=nullptr;
IOTimerEventSource *yogaDrainTimer=nullptr;
uint64_t yogaStarted=0, yogaTicket=0, yogaRequestId=0, yogaGopRetry=0;
uint64_t yogaPrepareUs=0, yogaSubmittedUs=0, yogaMeasuredId=0;
unsigned yogaEpoch=0, yogaPolls=0;
bool yogaCbRecheck=false;
uint64_t yogaCbSerial=0;
bool yogaCbWide=false;
bool yogaAwaitingIrq=false;
bool yogaRestoring=false, yogaAbandoned=false, yogaPaused=false, yogaStopping=false;

static void yogaDrainFired(OSObject *owner,IOTimerEventSource *) {
    auto *d=static_cast<NativeLegacyDisplay *>(owner);
    if(d->yogaRequest && (d->yogaRestoring || !d->yogaTicket)) d->yogaPanelTick();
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
    yogaMeasuredId=0;
    if(fenceTimer) fenceTimer->cancelTimeout();
    if(yogaDrainTimer) yogaDrainTimer->cancelTimeout();
    yogaRequest=nullptr;
    yogaCbSerial=0;
    yogaAwaitingIrq=false;
    yogaTicket=yogaRequestId=0;
    transferred=false;
}

// A family cancellation cannot retry a canceled swap. The next live head
// must verify the firmware latch before using GOP. At PM/stop the board owner
// drains via unbindPanel; a suspended callback must never touch the controller.
void yogaCancelFlip() {
    yogaCbRecheck=false;
    if(primary && !yoga::dpu::hamoa::cb4Firmware()) yogaAbandoned=true;
    if(yogaRequest && !yogaTicket && fenceFor==yogaRequest) fenceFor=nullptr;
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
                     uint64_t console,const uint32_t *src,uint64_t bytes,yoga::xr10::Dispatch dispatch,
                     PanelInput input=PanelInput::Xr10,yoga::producer::Guard *producer=nullptr) {
    if(input==PanelInput::Blank) producer=nullptr;
    const auto id=traceId(r);
    auto owned=[&] {
        return primary && logicalPM && bootMapping && generation==yoga_scanout_generation() &&
            !yogaPaused && !yogaStopping && r==pendingSwapRequest() && isValidated(r) &&
            id && id==traceId(r) && ticket && ticket==PanelQueue::ticket();
    };
    if(!owned() || (producer && !producer->ok())) return PanelStep::Blocked;
    if(yogaGopRetry==id || !yogaReserveDrain()) return PanelQueue::restore(ticket);
    // Ring::queue calls this before starting a writer, after conversion
    // and after cache maintenance. A pure restore has no producer to poll.
    auto current=[&] { return owned() && (!producer || producer->validate()); };
    const auto started=nowUs();
    bool recapture=false;
    const auto step=PanelQueue::queue(console,src,bytes,dispatch,current,ticket,input,&recapture);
    // A changed pixel at a sample site can itself abort Prepare::run
    // before the post-copy current() call. Classify that race too, after
    // the writer has been dropped but before the caller can start a drain.
    if(step==PanelStep::Blocked && producer && producer->ok() && current() &&
       recapture && producer->read)
        producer->result=yoga::producer::Check::Retry;
    if(step==PanelStep::Submitted) {
        yogaPrepareUs=started;
        yogaSubmittedUs=nowUs();
        yogaMeasuredId=id;
    }
    return step;
}

void yogaAwait(const OriginalLegacySwapRequest *r,unsigned generation,PanelStep step,uint64_t ticket,
               PanelInput input=PanelInput::Xr10) {
    shadowValid=false;
    yogaInput=input;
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

// A CB4 flip has no copy-channel ticket. Keep the queue head and the
// original GPU target until both VIGs latch. The board owns the DMA pins.
void yogaWaitCB(const OriginalLegacySwapRequest *request,bool keepFence,uint64_t serial=0,bool wide=false) {
    shadowValid=false;
    const auto id=traceId(request);
    const auto delay=serial?yoga::dpu::hamoa::vblankDelay():500u;
    if(!yogaRequest && !yogaPaused && !yogaStopping && primary && logicalPM && bootMapping &&
       request==pendingSwapRequest() && isValidated(request) && id && yogaReserveDrain() &&
       yogaDrainTimer->setTimeoutUS(delay)==kIOReturnSuccess) {
        yogaTicket=0;
        yogaAwaitingIrq=delay>500;
        yogaCbSerial=serial;
        yogaCbWide=wide;
        yogaRequest=request;
        yogaRequestId=id;
        yogaEpoch=yoga_scanout_generation();
        yogaStarted=nowUs();
        yogaPolls=0;
        yogaRestoring=false;
        transferred=true;
        if(keepFence) fenceFor=request;
        return;
    }
    native_legacy_transfer_observed(kIOReturnNotReady,request,0);
}

bool yogaNeedFirmware(const OriginalLegacySwapRequest *request) {
    if(primary && !yoga::dpu::hamoa::cb4Firmware()) {
        if(yoga::dpu::hamoa::cb4Active()) yogaWaitCB(request,false);
        else native_legacy_transfer_observed(kIOReturnNotReady,request,0);
        return true;
    }
    yogaAbandoned=false;
    const uint64_t ticket=PanelQueue::ticket();
    if(!ticket) return false;
    if(yogaPaused || yogaStopping) return true;
    const auto step=PanelQueue::restore(ticket);
    if(step==PanelStep::Firmware) { yogaAbandoned=false; return false; }
    yogaAwait(request,yoga_scanout_generation(),step,ticket);
    return true;
}

#if defined(YOGA_IOSURFACE_PROVIDER)
// Both producer fences were satisfied before CTL. A latched slot retains
// the IOSurface and its prepared descriptor continuously. Check the same
// writer and reset epochs once here, without wiring and importing it again.
bool yogaFinishCB() {
    const auto *r=yogaRequest;
    if(!yogaCbSerial || fenceFor!=r || !traceGpuComplete || !fenceCaptured ||
       yogaInvalid || !yogaEpochHeld || yogaCaptured.issued!=fenceTarget ||
       !yoga::producer::identified(yogaCaptured)) return false;
    OSObject *surface=nullptr;
    memcpy(&surface,reinterpret_cast<const unsigned char *>(r)+kRequestSurfaces,sizeof(surface));
    auto *memory=surface?native_legacy_surface_descriptor(surface):nullptr;
    yoga::producer::Snapshot sample{};
    if(!memory || !yoga::producer::Surface::poll(&yogaSurfaceKey,sample) ||
       yoga::producer::verify(yogaCaptured,sample,true)!=yoga::producer::Check::Stable) return false;
    const auto stamp=yoga::dpu::hamoa::cb4TakeLatch(yogaCbSerial,surface,memory,yogaCbWide);
    if(!stamp) return false;
    fenceFor=nullptr;
    yogaCbRecheck=false;
    yogaForget();
    noteScanTaken(r,memory);
    transferred=true;
    countFormat(yogaCbWide?9:8);
    native_legacy_transfer_observed(kIOReturnSuccess,r,yoga::dpu::hamoa::kBytes);
    finishTransfer(r,false,stamp);
    return true;
}
#endif

void yogaPanelTick(bool fromEdge=false) {
    if(!yogaRequest) return;
    const uint64_t now=nowUs();
    if(!yogaTicket) {
        const bool valid=!yogaPaused && !yogaStopping && primary && logicalPM && bootMapping &&
            yogaEpoch==yoga_scanout_generation() && yogaRequest==pendingSwapRequest() &&
            isValidated(yogaRequest) && yogaRequestId==traceId(yogaRequest);
        if(valid && now>=yogaStarted && now-yogaStarted<100000 && ++yogaPolls<200) {
            if(yogaAwaitingIrq && !fromEdge) yoga::dpu::hamoa::panelWakeStat(true);
            yogaAwaitingIrq=false;
            if(!yoga::dpu::hamoa::cb4Pending()) {
#if defined(YOGA_IOSURFACE_PROVIDER)
                if(yogaFinishCB()) {
                    if(fromEdge) yoga::dpu::hamoa::panelWakeStat(false);
                    return;
                }
#endif
                // Recheck the descriptor even if the GPU was ready immediately.
                yogaCbRecheck=fenceFor==yogaRequest;
                yogaForget();
                kickSwapQueue();
                return;
            }
            if(yogaDrainTimer->setTimeoutUS(500)==kIOReturnSuccess) return;
        }
        if(fenceFor==yogaRequest) fenceFor=nullptr;
        if(valid) native_legacy_transfer_observed(kIOReturnNotReady,yogaRequest,0);
        yogaAbandoned=true;
        yogaForget();
        return;
    }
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
    const auto visible=nowUs();
    yoga::dpu::dp3::observe(yoga_scanout_generation);
    if(!yogaCurrent()) { yogaPanelFault(); return; }
    if(yogaMeasuredId && yogaMeasuredId==yogaRequestId)
        yoga::scanout::timing.record(yogaInput,yogaPrepareUs,yogaSubmittedUs,visible);
    yogaMeasuredId=0;
    const auto *r=yogaRequest;
    yogaRequest=nullptr;
    yogaTicket=yogaRequestId=0;
    yogaAbandoned=false;
    if(yogaInput!=PanelInput::Blank) countFormat(yogaInput==PanelInput::Bgra?8:9);
    finishTransfer(r,false,mach_absolute_time());
}
