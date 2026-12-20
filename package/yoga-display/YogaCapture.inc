// SPDX-License-Identifier: MIT
// Inside NativeLegacyDisplay::kickOnce, with the source map retained. Both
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
    if(fenceSince && yogaSurfaceKey.words[3]) {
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
