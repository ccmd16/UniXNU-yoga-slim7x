// SPDX-License-Identifier: MIT
// NativeLegacyDisplay has already started its software timer when INTF5
// finishes calibration. Reuse that event source on the owning workloop.
// Keep the boot hook unchanged and publish the same integer Hz as the timer.
unsigned yogaMeasuredHz=0;
bool yogaRetryRefresh=false;
void yogaFollowRate(uint32_t milliHz) {
    if(!yoga::dpu::panel::supported(milliHz) || !primary || !bootMapping ||
       !vsyncTimer || yogaStopping || yogaPaused || !getWorkLoop() || !getWorkLoop()->inGate()) return;
    const unsigned hz=(milliHz+500u)/1000u;
    if(vsyncHz==hz && __atomic_load_n(&yogaMeasuredHz,__ATOMIC_ACQUIRE)==hz && !yogaRetryRefresh) return;
    uint64_t interval=0;
    nanoseconds_to_absolutetime(1000000000ull/hz,&interval);
    if(!interval) return;
    if(vsyncArmed) vsyncTimer->cancelTimeout();
    vsyncArmed=false;
    vsyncPllAnchor=measuredPeriod=lastConfirmedLatchAbs=0;
    periodEst.reset();
    vsyncHz=hz;
    vsyncInterval=interval;
    __atomic_store_n(&yogaMeasuredHz,hz,__ATOMIC_RELEASE);
    // A failed property update must not revoke a working scanout. Allow
    // a fresh PM acquisition to republish even at the same rate.
    yogaRetryRefresh=!native_legacy_set_refresh_properties(this);
    native_legacy_vsync_observed(yogaRetryRefresh?7:6,hz);
    armVsync();
}
