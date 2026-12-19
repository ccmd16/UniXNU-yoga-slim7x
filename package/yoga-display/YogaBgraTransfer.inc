// SPDX-License-Identifier: MIT
// A BGRA swap that already entered the paired GPU gate can still fall
// back to the firmware aperture (including a ticket lost between retries).
// Stage its complete colour plane so that publication never reads from a
// buffer the GPU may be updating. Boot-only CPU swaps use the stock path.
shadowValid=false;
const auto bgraCurrent=[&] {
    return primary && logicalPM && !directOn && !yogaPaused && !yogaStopping &&
        bootMapping && request==pendingSwapRequest() && isValidated(request) &&
        generation==yoga_scanout_generation() && frameTicket==PanelQueue::ticket();
};
const auto bgraError=[&](IOReturn error) {
    OSSafeReleaseNULL(source);
    native_legacy_transfer_observed(error,request,0);
};
if(!bgraCurrent() || !yogaProducer.read || !native_legacy_prepare_scanout()) {
    bgraError(kIOReturnNotReady);
    return;
}
if(!yogaProducer.validate()) {yogaRetryCapture();return;}
using BgraFrame=yoga::xr10::Frame;
if(length!=yoga::xr10::planeBytes || sourceStride!=yoga::xr10::pitch ||
   !BgraFrame::region(baseVA,mappedBytes-skip,length,4)) {
    bgraError(kIOReturnBadArgument);
    return;
}
if(!shadow || shadowBytes<length) {
    void *candidate=IOMallocAligned((vm_size_t)length,16384);
    if(!candidate) {bgraError(kIOReturnNoMemory);return;}
    if(shadow) IOFreeAligned(shadow,shadowBytes);
    shadow=candidate;
    shadowBytes=length;
}
const auto bgraDestination=bootMapping->getVirtualAddress();
if(!BgraFrame::region(uintptr_t(shadow),shadowBytes,length,4) ||
   !BgraFrame::region(bgraDestination,bootMapping->getLength(),length,4) ||
   !BgraFrame::distinct(uintptr_t(shadow),length,baseVA,length) ||
   !BgraFrame::distinct(uintptr_t(shadow),length,bgraDestination,length) ||
   !BgraFrame::distinct(baseVA,length,bgraDestination,length)) {
    bgraError(kIOReturnBadArgument);
    return;
}
const auto bgraStart=yogaXrTicks();
yoga::scanout::Prepare bgra{reinterpret_cast<const uint32_t *>(baseVA),
    static_cast<uint32_t *>(shadow),0,yoga::scanout::Input::Bgra};
const bool stablePixels=bgra.run(yoga_copy_stripes);
if(!bgraCurrent()) {bgraError(kIOReturnNotReady);return;}
if(!yogaProducer.validate() || !stablePixels) {yogaRetryCapture();return;}
if(!native_legacy_copy_pixels(reinterpret_cast<volatile void *>(bgraDestination),
        bootMapping->getLength(),video.v_rowBytes,shadow,shadowBytes,sourceStride,width,height)) {
    bgraError(kIOReturnBadArgument);
    return;
}
__asm__ volatile("dsb sy" ::: "memory");
if(!bgraCurrent()) {bgraError(kIOReturnNotReady);return;}
native_legacy_copy_timing_observed(yogaXrTicks()-bgraStart,length);
OSSafeReleaseNULL(source);
transferred=true;
countFormat(8);
obsPath(4);
native_legacy_transfer_observed(kIOReturnSuccess,request,length);
finishTransfer(request,false,mach_absolute_time());
