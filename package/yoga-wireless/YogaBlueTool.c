// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bootstrap XPC API from UniXNU/QcaBluetooth a4740937 and sqlsec c0d3d98.
// This helper never changes the system service, powers the chip or opens its TTY.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <xpc/xpc.h>

static int query(char *build, size_t capacity, int32_t *manufacturer)
{
    CFMutableDictionaryRef match = IOServiceNameMatching("bluetooth");
    if (!match) return ENOMEM;
    // A device-tree nub can have the same name long before UART boot.
    const void *key = CFSTR("YogaH4Ready");
    const void *value = kCFBooleanTrue;
    CFDictionaryRef ready = CFDictionaryCreate(kCFAllocatorDefault, &key, &value, 1,
                                               &kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
    if (!ready) { CFRelease(match); return ENOMEM; }
    CFDictionarySetValue(match, CFSTR("IOPropertyMatch"), ready);
    CFRelease(ready);
    io_service_t node = IOServiceGetMatchingService(kIOMainPortDefault, match);
    if (!node) return EAGAIN;
    CFMutableDictionaryRef properties = NULL;
    kern_return_t result = IORegistryEntryCreateCFProperties(node, &properties,
                                                             kCFAllocatorDefault, 0);
    IOObjectRelease(node);
    if (result != KERN_SUCCESS || !properties) return EIO;
    CFTypeRef up = CFDictionaryGetValue(properties, CFSTR("YogaH4Ready"));
    CFTypeRef fw = CFDictionaryGetValue(properties, CFSTR("YogaFirmware"));
    CFTypeRef mfg = CFDictionaryGetValue(properties, CFSTR("YogaManufacturer"));
    bool ok = up == kCFBooleanTrue && fw && CFGetTypeID(fw) == CFStringGetTypeID() &&
              CFStringGetCString((CFStringRef)fw, build, (CFIndex)capacity, kCFStringEncodingASCII) &&
              build[0] && mfg && CFGetTypeID(mfg) == CFNumberGetTypeID() &&
              CFNumberGetValue((CFNumberRef)mfg, kCFNumberSInt32Type, manufacturer);
    CFRelease(properties);
    return ok ? 0 : EAGAIN;
}

static void handle(xpc_object_t message)
{
    if (xpc_get_type(message) != XPC_TYPE_DICTIONARY) return;
    xpc_object_t reply = xpc_dictionary_create_reply(message);
    if (!reply) return;
    const char *id = xpc_dictionary_get_string(message, "kMsgId");
    int error = ENOTSUP;
    char build[96] = {0};
    int32_t mfg = 0;
    if (id && !strcmp(id, "RunBuiltinScript")) {
        xpc_object_t args = xpc_dictionary_get_value(message, "kMsgArgs");
        const char *script = args && xpc_get_type(args) == XPC_TYPE_DICTIONARY ?
                             xpc_dictionary_get_string(args, "script") : NULL;
        if (script && (!strcmp(script, "boot") || !strcmp(script, "init"))) {
            for (unsigned retry = 0; retry < 150; ++retry) {
                error = query(build, sizeof(build), &mfg);
                if (error != EAGAIN) break;
                usleep(100000);
            }
        }
    }
    xpc_dictionary_set_int64(reply, "result", error ? 1 : 0);
    if (!error) {
        xpc_dictionary_set_int64(reply, "manufacturer", mfg);
        xpc_dictionary_set_string(reply, "firmware", build);
    }
    xpc_connection_t remote = xpc_dictionary_get_remote_connection(message);
    if (remote) xpc_connection_send_message(remote, reply);
    xpc_release(reply);
}

int main(void)
{
    dispatch_queue_t queue = dispatch_queue_create("org.unixnu.yoga.bluetool", DISPATCH_QUEUE_SERIAL);
    xpc_connection_t listener = xpc_connection_create_mach_service(
        "com.apple.BlueTool", queue, XPC_CONNECTION_MACH_SERVICE_LISTENER);
    if (!listener) return 1;
    xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
        if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) return;
        xpc_connection_set_target_queue(peer, queue);
        xpc_connection_set_event_handler(peer, ^(xpc_object_t event) { handle(event); });
        xpc_connection_resume(peer);
    });
    xpc_connection_resume(listener);
    dispatch_main();
}
