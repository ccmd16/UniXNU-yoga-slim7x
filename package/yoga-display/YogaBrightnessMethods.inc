// SPDX-License-Identifier: MIT
// macOS 27.3 IOMFB backlight paths adapted from sqlsec/Snapdragon-Hackintosh
// c0d3d987 X1EGopDisplay.cpp and X1EBacklight.h. See ../yoga-dpu/LICENSE.sqlsec.
// Copyright (c) 2026 sqlsec and the Snapdragon Hackintosh contributors
IOReturn setProperties(OSObject *p) override {
    const auto status=yoga_backlight_properties(this,p);
    return status==kIOReturnUnsupported ? IOMobileFramebufferLegacy::setProperties(p) : status;
}
IOReturn set_brightness_gated(int value) override {
    if(primary) {
        const auto rc=yoga_backlight_gated(this,value);
        if(rc!=kIOReturnNotReady) return rc;
    }
    return IOMobileFramebufferLegacy::set_brightness_gated(value);
}
IOReturn swap_submit(IOMFBSwapRec *rec,IOUserClient *client,unsigned *out) override {
    // sqlsec's 26C60 record, NOT the separate queued IOMFBSwapIORequest.
    // The 26C5035r fixture agrees on the queue layout and both method slots.
    // The record fields still need validation on this OS build.
    constexpr unsigned present=0x354 + 96,nits=0x35e + 96;
    auto *bytes=reinterpret_cast<const uint8_t *>(rec);
    const bool marked=primary && bytes && bytes[present]==1;
    uint64_t bits=0;
    if(marked) __builtin_memcpy(&bits,bytes+nits,sizeof(bits));
    // Never use the borrowed record after the call, change a swap result,
    // or update the panel for a rejected frame.
    const auto rc=IOMobileFramebufferLegacy::swap_submit(rec,client,out);
    if(marked && rc==kIOReturnSuccess) yoga_backlight_swap(this,bits);
    return rc;
}
