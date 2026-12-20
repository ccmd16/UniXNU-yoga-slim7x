// SPDX-License-Identifier: MIT
// Inside the pinned NativeLegacyDisplay::kickOnce, after the upstream producer
// fence and source cache maintenance. Keep IOKit lifetime operations here.
if(gpuBypass && !native_legacy_prepare_scanout()) {
    OSSafeReleaseNULL(source);
    native_legacy_transfer_observed(kIOReturnNotReady,request,0);
    return;
}
unsigned diff=0;
PE_parse_boot_argn("fb-xr10-diff",&diff,sizeof(diff));
const bool packed=xr10RawEnabled && diff==1 &&
    width==yoga::xr10::width && height==yoga::xr10::height &&
    video.v_rowBytes==yoga::xr10::pitch && sourceStride==yoga::xr10::pitch;
const uint64_t need=packed?yoga::xr10::workspace:length;
// A paired scalar capture needs scratch space even with differential copies
// disabled. Untracked boot profiles retain their original allocation policy.
const bool pairedXr10=yogaProducer.read!=nullptr;
if((diff==1 || pairedXr10) && need<=(64ull<<20) && (!shadow || shadowBytes<need)) {
    // An earlier BGRA frame may have allocated just the pixel storage.
    if(void *larger=IOMallocAligned((vm_size_t)need,16384)) {
        if(shadow) IOFreeAligned(shadow,shadowBytes);
        shadow=larger;
        shadowBytes=need;
        shadowValid=false;
    }
}
const bool canShadow=diff==1 && shadow && shadowBytes>=length;
const bool useRaw=packed && canShadow && shadowBytes>=need;
const yoga::Xr10ShadowLayout layout{width,height,sourceStride,video.v_rowBytes};
const auto active=[&] {
    return primary && logicalPM && bootMapping && request==pendingSwapRequest() && isValidated(request);
};
const auto current=[&] {
    return active() && generation==yoga_scanout_generation();
};
const auto defer=[&] {
    // Untracked or stale mapping. Do not retire or reuse this candidate.
    yoga_xr10_unstable();
    OSSafeReleaseNULL(source);
    if(fenceTimer && !directOn && active()) {
        fenceFor=request;
        fenceCaptured=false;
        fenceSince=0;
        fenceSlow=false;
        transferred=true;
        const auto status=fenceTimer->setTimeoutUS(16000);
        if(status==kIOReturnSuccess) return;
        transferred=false;
        fenceFor=nullptr;
        native_legacy_transfer_observed(status,request,0);
        return;
    }
    native_legacy_transfer_observed(kIOReturnNotReady,request,0);
};
const bool prior=xr10ShadowLayout.usable(canShadow && shadowValid &&
    generation==shadowGeneration,useRaw,layout);
shadowValid=false; // Re-arm only with a proven, same-generation repair map.
if(!current()) {defer();return;}
const auto copyStart=yogaXrTicks();
const auto *src=reinterpret_cast<const uint32_t *>(baseVA);
auto *dst=reinterpret_cast<volatile uint32_t *>(bootMapping->getVirtualAddress());
auto *raw=static_cast<uint32_t *>(shadow);
uint64_t stored=0;
int band=-1;
if(useRaw) {
    const yoga::xr10::Frame frame{src,mappedBytes-skip,dst,bootMapping->getLength(),raw,shadowBytes};
    using Result=yoga::xr10::Frame::Result;
    const auto result=frame.present(prior,yoga_copy_stripes,
        [&] {return current() && yogaProducer.validate();},stored,band,pairedXr10);
    if(result==Result::HeaderChanged) {
        if(pairedXr10) {
            yoga_xr10_fence(13);
            if(yogaProducer.validate()) yogaProducer.result=yoga::producer::Check::Retry;
            yogaRetryCapture(prior);
        } else defer();
        return;
    }
    if(!yogaProducer.ok()) {yogaRetryCapture(prior && result==Result::Stale);return;}
    if(result==Result::Stale) {defer();return;}
    if(result==Result::Invalid) stored=UINT64_MAX;
} else if(pairedXr10) {
    // Conversion can race a newer write to the same IOSurface. Do not touch
    // the live aperture until every visible pixel is private and rechecked.
    // A failed raw workspace upgrade may still leave a usable BGRA shadow.
    if(!raw || shadowBytes<length) {
        OSSafeReleaseNULL(source);
        native_legacy_transfer_observed(kIOReturnNoMemory,request,0);
        return;
    }
    const uint64_t stagedPitch=uint64_t(width)*sizeof(uint32_t);
    stored=yoga::copyXr10Rows(raw,shadowBytes,stagedPitch,
        src,mappedBytes-skip,sourceStride,width,height,nullptr,false);
    if(stored!=UINT64_MAX) {
        if(!yogaProducer.validate()) {yogaRetryCapture();return;}
        if(!current()) {defer();return;}
        if(!native_legacy_copy_pixels(dst,bootMapping->getLength(),video.v_rowBytes,
                                     raw,shadowBytes,stagedPitch,width,height))
            stored=UINT64_MAX;
    }
} else {
    if(!yogaProducer.validate()) {yogaRetryCapture();return;}
    stored=yoga::copyXr10Rows(dst,bootMapping->getLength(),video.v_rowBytes,
        src,mappedBytes-skip,sourceStride,width,height,canShadow?raw:nullptr,prior);
}
if(stored==UINT64_MAX) {
    OSSafeReleaseNULL(source);
    native_legacy_transfer_observed(kIOReturnBadArgument,request,0);
    return;
}
__asm__ volatile("dsb sy" ::: "memory");
if(!current()) {defer();return;}
yoga_xr10_copy_observed(yogaXrTicks()-copyStart,stored,mapEnd-mapStart,flushEnd-flushStart,
                        mappedBytes-flushBytes,useRaw);
xr10ShadowLayout=useRaw?layout:yoga::Xr10ShadowLayout{};
shadowGeneration=generation;
shadowValid=canShadow && generation==yoga_scanout_generation();
yoga_xr10_presented(traceGpuComplete?lastFenceWaitUs:0,sinceValidated(request),
    prior && shadowValid?band:-1,useRaw && prior && shadowValid?raw:nullptr);
if(!current()) {
    shadowValid=false;
    defer();
    return;
}
OSSafeReleaseNULL(source);
transferred=true;
countFormat(9);
obsPath(5);
native_legacy_transfer_observed(kIOReturnSuccess,request,length);
finishTransfer(request,false,mach_absolute_time());
