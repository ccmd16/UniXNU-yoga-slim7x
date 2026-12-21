// SPDX-License-Identifier: MIT
// Inside NativeLegacyDisplay::kickOnce, before any CPU source mapping. Both
// the private DPU slot and the firmware shadow use this same producer stamp.
yoga::producer::Guard yogaProducer{};
const auto yogaRetryCapture=[&](bool capturedDelta=false) {
#if defined(YOGA_IOSURFACE_PROVIDER)
    // Only packed firmware output owns a repair bitmap. A DPU ticket,
    // reset, power change, stale mapping or failed rearm discards it.
    const bool reusable=xr10 && !frameTicket && xr10ShadowLayout.raw() &&
        (capturedDelta || shadowValid) && generation==shadowGeneration;
#else
    (void)capturedDelta;
#endif
    shadowValid=false;
    if(xr10) yoga_xr10_unstable();
    OSSafeReleaseNULL(source);
#if defined(YOGA_IOSURFACE_PROVIDER)
    if(yogaProducer.result!=yoga::producer::Check::Reset) {
        yoga_xr10_fence(yogaProducer.unavailable?9:yogaProducer.changed?8:10);
        if(yogaProducer.changed) yoga_xr10_fence(14+unsigned(yogaProducer.movement));
    }
    if(!yogaPaused && !yogaStopping && !yogaRequest && !directOn && !fenceFor &&
       primary && logicalPM && bootMapping && fenceTimer &&
       request==pendingSwapRequest() && isValidated(request) &&
       frameTicket==PanelQueue::ticket() && generation==yoga_scanout_generation()) {
        transferred=true;
        fenceFor=request;
        if(yogaProducer.result==yoga::producer::Check::Reset) {
            // A faulted request has no valid replacement fence. The family
            // owns cancellation, as in the pre-copy gpuWrote() path.
            if(!yogaInvalid) yoga_xr10_fence(5);
            yogaInvalid=true;
            return;
        }
        // Retry with a new target while retaining the original fault and
        // recovery epochs. No waits on the GPU worker or display loop.
        fenceCaptured=false;
        fenceSlow=false;
        fenceSince=0;
        const auto error=fenceTimer->setTimeoutUS(1000);
        if(error==kIOReturnSuccess) {
            if(reusable) {
                shadowValid=true;
                yoga_xr10_fence(capturedDelta?12:11);
            }
            return;
        }
        transferred=false;
        fenceFor=nullptr;
        native_legacy_transfer_observed(error,request,0);
        return;
    }
#endif
    native_legacy_transfer_observed(kIOReturnNotReady,request,0);
};
#if defined(YOGA_IOSURFACE_PROVIDER)
if(xr10 || slotBgra) {
    yogaProducer.target=yogaCaptured;
    yogaProducer.context=&yogaSurfaceKey;
    yogaProducer.read=yoga::producer::Surface::poll;
    yoga_xr10_fence(yoga::producer::identified(yogaCaptured)?6:7);
    // If the workloop was yielded, a recycled descriptor cannot inherit
    // another buffer's writer stamp, even if its fence has now completed.
    bool yielded=fenceSince!=0;
#if defined(YOGA_DISPLAY_LINK)
    yielded=yielded || yogaCbRecheck;
    yogaCbRecheck=false;
#endif
    if(yielded && yogaSurfaceKey.words[3]) {
        yoga::producer::Surface mapped{};
        mapped.identify<IOByteCount>(memory,kIOMemoryMapperNone);
        if(!mapped.same(yogaSurfaceKey)) yogaProducer.result=yoga::producer::Check::Retry;
    }
    if(!traceGpuComplete || !fenceCaptured || yogaCaptured.issued!=fenceTarget ||
       !yogaProducer.validate()) {
        yogaRetryCapture();
        return;
    }
}
#endif

#if defined(YOGA_IOSURFACE_PROVIDER) && defined(YOGA_DISPLAY_LINK)
// Validate the same producer after wiring, immediately before CTL.
// This board's b3a8 colour plane is BGR10A2 UNORM. Do not apply the XR
// transfer function to it just because the transport is ten bits wide.
if((xr10 || slotBgra) && !frameTicket) {
    using yoga::dpu::hamoa::Direct;
    auto current=[&]() {
        return !yogaPaused && !yogaStopping && primary && logicalPM && bootMapping &&
            request==pendingSwapRequest() && isValidated(request) &&
            generation==yoga_scanout_generation() && yogaProducer.validate();
    };
    const bool eligible=yoga::dpu::hamoa::cb4Active() && !directOn && !gpuBypass && !fenceFor && traceGpuComplete &&
        width==yoga::xr10::width && height==yoga::xr10::height &&
        sourceStride==yoga::xr10::pitch && video.v_rowBytes==yoga::xr10::pitch &&
        (!xr10 || colour.valid(width,height,allocation)) &&
        allocation<=memory->getLength() && skip<=allocation &&
        yoga::dpu::hamoa::kBytes<=allocation-skip;
    if(eligible && !yogaReserveDrain()) {
        native_legacy_transfer_observed(kIOReturnNotReady,request,0);
        return;
    }
    uint64_t serial=0;
    const auto result=eligible?yoga::dpu::hamoa::cb4Present(memory,surface,skip,xr10,&current,
        [](void *ctx){return (*static_cast<decltype(current)*>(ctx))();},serial):Direct::Gop;
    if(result==Direct::Visible) {
        shadowValid=false;
        noteScanTaken(request,memory);
        transferred=true;
        countFormat(slotBgra?8:9);
        native_legacy_transfer_observed(kIOReturnSuccess,request,yoga::dpu::hamoa::kBytes);
        finishTransfer(request,false,mach_absolute_time());
        return;
    }
    if(result==Direct::Pending) {yogaWaitCB(request,true,serial,xr10);return;}
    if(result==Direct::Retry) {yogaRetryCapture();return;}
    if(result==Direct::Blocked) {
        shadowValid=false;
        native_legacy_transfer_observed(kIOReturnNotReady,request,0);
        return;
    }
    if(!yoga::dpu::hamoa::cb4Firmware()) {
        if(yoga::dpu::hamoa::cb4Active()) yogaWaitCB(request,true);
        else native_legacy_transfer_observed(kIOReturnNotReady,request,0);
        return;
    }
    if(!current()) {yogaRetryCapture();return;}
}
#endif
