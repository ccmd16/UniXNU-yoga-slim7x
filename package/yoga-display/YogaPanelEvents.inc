// SPDX-License-Identifier: MIT
// Public NativeLegacyDisplay methods called on its own workloop (VBL)
// or via IORegistry (only queue the requested brightness).
IOReturn setProperties(OSObject *p) override {
    const auto status=yoga_backlight_properties(this,p);
    return status==kIOReturnUnsupported ? IOMobileFramebufferLegacy::setProperties(p) : status;
}
void yogaPanelEdge(uint64_t stamp) {
    if(!stamp || yogaStopping || yogaPaused || !logicalPM || !primary || !bootMapping) return;
    // Never fabricate a swap or consume a firmware/restore wait on an IRQ.
    if(yogaRequest && !yogaTicket && yogaCbSerial) yogaPanelTick(true);
    if(yogaStopping || yogaPaused || !vsyncTimer || !vsyncInterval || !vsyncWanted()) return;
    const auto now=mach_absolute_time();
    if(now<stamp || now-stamp>=vsyncInterval) return;
    if(vsyncArmed) vsyncTimer->cancelTimeout();
    vsyncArmed=true;
    vsyncNext=stamp+2*vsyncInterval;
    vsyncTimer->wakeAtTime(vsyncNext);
    native_legacy_vsync_notify(this,stamp,mach_continuous_time()-(now-stamp),vsyncInterval);
    native_legacy_vsync_observed(1,vsyncHz);
    if(timedKickDeferred) {timedKickDeferred=false;kickSwapQueue();}
}
