// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bootstrap XPC API from UniXNU/QcaBluetooth a4740937 and sqlsec c0d3d98.
// This helper never changes the system service, powers the chip or opens its TTY.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <os/log.h>
#include <stdbool.h>
#include <spawn.h>
#include <sys/wait.h>
#include <stdint.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <xpc/xpc.h>
#include "YogaBtBootstrap.h"

static int registry(struct yoga_bt_state *s)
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
    CFTypeRef fw = IORegistryEntryCreateCFProperty(node, CFSTR("YogaFirmware"), NULL, 0);
    CFTypeRef mfg = IORegistryEntryCreateCFProperty(node, CFSTR("YogaManufacturer"), NULL, 0);
    CFTypeRef up = IORegistryEntryCreateCFProperty(node, CFSTR("YogaH4Ready"), NULL, 0);
    IOObjectRelease(node);
    bool ok = up == kCFBooleanTrue && fw && CFGetTypeID(fw) == CFStringGetTypeID() &&
              CFStringGetCString((CFStringRef)fw, s->firmware, sizeof(s->firmware), kCFStringEncodingASCII) &&
              mfg && CFGetTypeID(mfg) == CFNumberGetTypeID() &&
              CFNumberGetValue((CFNumberRef)mfg, kCFNumberSInt32Type, &s->manufacturer);
    if (fw) CFRelease(fw);
    if (mfg) CFRelease(mfg);
    if (up) CFRelease(up);
    return ok ? 0 : EAGAIN;
}

static int query(int which, struct yoga_bt_state *s)
{
    static const char *const names[] = {
#define BT_NAME(name, which, bit) [which] = "kern." #name,
        YOGA_BT_QUERIES(BT_NAME)
#undef BT_NAME
    };
    if ((unsigned)which >= sizeof(names)/sizeof(names[0]) || !names[which]) return EINVAL;
    size_t length = sizeof(*s);
    if (sysctlbyname(names[which], s, &length, NULL, 0)) return errno;
    return length == sizeof(*s) ? 0 : EPROTO;
}

static void pause_retry(void) { usleep(100000); }

static void handle(xpc_object_t message)
{
    if (xpc_get_type(message) != XPC_TYPE_DICTIONARY) return;
    xpc_object_t reply = xpc_dictionary_create_reply(message);
    if (!reply) return;
    const char *id = xpc_dictionary_get_string(message, "kMsgId");
    xpc_object_t args = xpc_dictionary_get_value(message, "kMsgArgs");
    const char *script = args && xpc_get_type(args) == XPC_TYPE_DICTIONARY ?
                         xpc_dictionary_get_string(args, "script") : NULL;
    int which = yoga_bt_script(id, script);
    struct yoga_bt_state state;
    int error = yoga_bt_bootstrap(which, &state, query, registry, pause_retry);
    os_log(OS_LOG_DEFAULT, "Yoga H4 request %{public}d error %{public}d", which, error);
    xpc_dictionary_set_int64(reply, "result", error ? 1 : 0);
    if (!error) {
        xpc_dictionary_set_int64(reply, "manufacturer", state.manufacturer);
        xpc_dictionary_set_string(reply, "firmware", state.firmware);
    } else if (id && !strcmp(id, "RunCommand"))
        xpc_dictionary_set_string(reply, "output", "Unsupported controller command");
    xpc_connection_t remote = xpc_dictionary_get_remote_connection(message);
    if (remote) xpc_connection_send_message(remote, reply);
    xpc_release(reply);
}

// Only launchd's separate owner startup job has this argument. It does
// not own a Mach service. The regular BlueTool process never launches a job.
static int request_service(const char *target)
{
    char *const args[] = {"/bin/launchctl", "kickstart", (char *)target, NULL};
    char *const env[] = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin", NULL};
    pid_t pid = -1;
    int rc = posix_spawn(&pid, args[0], NULL, NULL, args, env);
    if (rc) return rc;
    if (pid <= 0) return ECHILD;
    // Do not stall launchd, the XPC listener or the UART worker on a slow
    // service. No kill, respawn loop or privileged bootstrap fallback.
    for (unsigned attempt = 0; attempt < 50; ++attempt) {
        int status = 0;
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid)
            return WIFEXITED(status) ? WEXITSTATUS(status) : EINTR;
        if (r < 0 && errno != EINTR) return errno;
        pause_retry();
    }
    return ETIMEDOUT;
}

static int start_jobs(void)
{
    struct yoga_bt_state state = {0};
    for (unsigned attempt = 0; ; ++attempt) {
        int rc = query(BT_LAUNCHER, &state);
        if (!rc) rc = (int)state.error;
        if (!rc) break;
        // The owner job can precede sysctl publication at startup.
        if (rc != ENOENT && rc != EAGAIN) return rc;
        if (attempt == 299) return ETIMEDOUT;
        pause_retry();
    }
    int rc = query(BT_H4_READY, &state);
    if (rc || state.error) return rc ? rc : (int)state.error;
    if (state.tty_open) {
        (void)query(BT_TTY_PRESENT, &state);
        return 0;
    }
    int tool = request_service("system/com.apple.BlueTool");
    rc = query(tool ? BT_TOOL_FAILED : BT_TOOL_KICKED, &state);
    os_log(OS_LOG_DEFAULT, "Yoga BlueTool kickstart=%{public}d", tool);
    if (rc || state.error) return rc ? rc : (int)state.error;
    if (state.tty_open) {
        (void)query(BT_TTY_PRESENT, &state);
        return tool;
    }
    // Even a demand-only BlueTool may be reachable through bluetoothd.
    int daemon = request_service("system/com.apple.bluetoothd");
    (void)query(daemon ? BT_DAEMON_FAILED : BT_DAEMON_KICKED, &state);
    os_log(OS_LOG_DEFAULT, "Yoga bluetoothd kickstart=%{public}d", daemon);
    return tool ? tool : daemon;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--start")) {
        int rc = start_jobs();
        os_log(OS_LOG_DEFAULT, "Yoga H4 starter result=%{public}d", rc);
        return rc ? 1 : 0;
    }
    struct yoga_bt_state state;
    int error = query(BT_STATE, &state);
    os_log(OS_LOG_DEFAULT, "Yoga H4 initial query error %{public}d",
           error ? error : (int)state.error);
    dispatch_queue_t queue = dispatch_queue_create("org.unixnu.yoga.bluetool", DISPATCH_QUEUE_SERIAL);
    xpc_connection_t listener = xpc_connection_create_mach_service(
        "com.apple.BlueTool", queue, XPC_CONNECTION_MACH_SERVICE_LISTENER);
    if (!listener) return 1;
    xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
        if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) return;
        struct yoga_bt_state connected = {0};
        (void)query(BT_XPC_PEER, &connected);
        xpc_connection_set_target_queue(peer, queue);
        xpc_connection_set_event_handler(peer, ^(xpc_object_t event) { handle(event); });
        xpc_connection_resume(peer);
    });
    xpc_connection_resume(listener);
    (void)query(BT_LISTENER, &state);
    dispatch_main();
}
