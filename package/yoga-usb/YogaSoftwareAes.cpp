// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS: registers the software AES-CBC provider (UniXNU drivers/SoftwareAES, NativeAES,
// an IOAESAccelerator of IOCryptoAcceleratorFamily). AppleImage4 starts on /defaults and
// waits indefinitely for an IOAESAccelerator service while holding its expert lock; without
// one, /defaults never finishes matching and IOKit never goes quiet (blocking configd,
// clocksyncd, and WindowServer). Adapted from UniXNU-sheng SoftwareAesProbe.cpp.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/OSKextLib.h>
#include <kern/thread.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void native_aes_static_init(void) __asm__("__GLOBAL__sub_I_NativeAES.cpp");
extern "C" volatile int yoga_software_aes_state = 0;

namespace {

void fail(int step)
{
    yoga_software_aes_state = -step;
    IOLog("Yoga AES: not started (%d)\n", -step);
    thread_terminate(current_thread());
}

void worker(void *, wait_result_t)
{
    const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IOCryptoAcceleratorFamily");
    if (loaded != kOSReturnSuccess && loaded != kOSKextReturnStartStopError) fail(1);
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) fail(2);
    native_aes_static_init();
    if (OSMetaClass::postModLoad(handle)) fail(3);
    OSObject *object = OSMetaClass::allocClassWithName("NativeAES");
    IOService *aes = OSDynamicCast(IOService, object);
    IOService *parent = IOService::getResourceService();
    if (!aes || !parent || !aes->init()) { OSSafeReleaseNULL(object); fail(4); }
    if (!aes->attach(parent)) { aes->release(); fail(5); }
    // NativeAES::start runs NIST known-answer tests and registers only when they pass.
    if (!aes->start(parent)) { aes->detach(parent); aes->release(); fail(6); }
    aes->release();
    yoga_software_aes_state = 1;
    IOLog("Yoga AES: IOAESAccelerator registered\n");
    thread_terminate(current_thread());
}

}  // namespace

extern "C" void yoga_software_aes_probe(void)
{
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else yoga_software_aes_state = -7;
}
