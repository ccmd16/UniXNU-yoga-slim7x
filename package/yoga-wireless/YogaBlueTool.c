// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bootstrap XPC API from UniXNU/QcaBluetooth a4740937 and sqlsec c0d3d98.
// The one-shot job hands the Mach service to our signed helper. Only bluetoothd opens the TTY.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <os/log.h>
#include <stdbool.h>
#include <spawn.h>
#include <sys/stat.h>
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

// Commands have constant targets. Never interpolate launchd arguments from
// XPC messages. Disable persists in the active Data environment until enable.
#define BOARD_PLIST "/Library/UniXNUWireless/org.unixnu.yoga.bluetool.plist"
#define STOCK_PLIST "/System/Library/LaunchDaemons/com.apple.BlueTool.plist"
static int request_service(enum job_action action)
{
    static char *const commands[JobCount][5] = {
        [DisableStock]   = {"/bin/launchctl", "disable", "system/com.apple.BlueTool"},
        [ReleaseStock]   = {"/bin/launchctl", "bootout", "system", STOCK_PLIST},
        [EnableBoard]    = {"/bin/launchctl", "enable", "system/org.unixnu.yoga.bluetool"},
        [BootstrapBoard] = {"/bin/launchctl", "bootstrap", "system", BOARD_PLIST},
        [RestartHost]    = {"/bin/launchctl", "kickstart", "-k", "system/com.apple.bluetoothd"},
        [ReleaseBoard]   = {"/bin/launchctl", "bootout", "system", BOARD_PLIST},
        [EnableStock]    = {"/bin/launchctl", "enable", "system/com.apple.BlueTool"},
        [RestoreStock]   = {"/bin/launchctl", "bootstrap", "system", STOCK_PLIST},
    };
    char *const *args = commands[action];
    char *const env[] = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin", NULL};
    pid_t pid = -1;
    int rc = posix_spawn(&pid, args[0], NULL, NULL, args, env);
    unsigned kind = JobErrno;
    if (!rc) {
        rc = ETIMEDOUT;
        for (unsigned attempt = 0; attempt < 50; ++attempt) {
            int status;
            pid_t r = waitpid(pid, &status, WNOHANG);
            if (r == pid) {
                kind = WIFEXITED(status) ? JobExit : JobSignal;
                rc = WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status);
                break;
            }
            if (r < 0 && errno != EINTR) { rc = errno; break; }
            pause_retry();
        }
    }
    uint32_t report = ((unsigned)action << 24) | (kind << 16) | (uint16_t)rc;
    int saved = sysctlbyname(YOGA_BT_JOB_OID, NULL, NULL, &report, sizeof(report)) ? errno : 0;
    os_log(OS_LOG_DEFAULT, "Yoga launch step=%{public}u kind=%{public}u code=%{public}d report=%{public}d",
           (unsigned)action, kind, rc, saved);
    (void)saved;
    return rc;
}

static int trusted_path(const char *path, bool directory)
{
    struct stat s;
    if (lstat(path, &s)) return errno;
    if (s.st_uid || (s.st_mode & (S_IWGRP | S_IWOTH))) return EPERM;
    return (directory ? S_ISDIR(s.st_mode) : S_ISREG(s.st_mode)) ? 0 : EINVAL;
}

static int handoff(void)
{
    struct yoga_bt_state s = {0};
    int rc = trusted_path("/Library/UniXNUWireless", true);
    if (!rc) rc = trusted_path(BOARD_PLIST, false);
    if (!rc) rc = trusted_path("/private/var/ngpu", true);
    if (!rc) rc = trusted_path("/private/var/ngpu/Wireless", true);
    if (!rc) rc = trusted_path("/private/var/ngpu/Wireless/BlueTool", false);
    if (rc) {
        (void)query(BT_SERVICE_INVALID, &s);
        return rc;
    }
    // launchctl can return a nonzero status when the stock job has
    // already left the domain. Always try our own job, as on 83ED.
    request_service(DisableStock);
    int stop = request_service(ReleaseStock);
    (void)query(stop ? BT_RELEASE_ERROR : BT_RELEASED, &s);
    request_service(EnableBoard);
    const int start = request_service(BootstrapBoard);
    rc = query(start ? BT_TOOL_FAILED : BT_TOOL_KICKED, &s);
    if (start) rc = start;
    // A successful bootstrap accepts a plist, not necessarily the Mach
    // check-in. Wait for the signed process before restarting bluetoothd.
    for (unsigned i = 0; !rc; ++i) {
        if (s.error) { rc = (int)s.error; break; }
        if (s.tty_open) { (void)query(BT_TTY_PRESENT, &s); return 0; }
        if (s.observations & (1u << BT_LISTENER_ERROR)) { rc = EIO; break; }
        if (s.observations & (1u << BT_LISTENER)) break;
        if (i == 50) {
            (void)query(BT_LISTENER_TIMEOUT, &s);
            rc = ETIMEDOUT;
            break;
        }
        pause_retry();
        rc = query(BT_STATE, &s);
    }
    // A listener error can arrive just after resume. Check the next
    // state once, without the former three-second delay.
    if (!rc) {
        pause_retry();
        rc = query(BT_STATE, &s);
        if (!rc && s.error) rc = (int)s.error;
        if (!rc && s.tty_open) { (void)query(BT_TTY_PRESENT, &s); return 0; }
        if (!rc && (s.observations & (1u << BT_LISTENER_ERROR))) rc = EIO;
    }
    if (rc) {
        if (!start) request_service(ReleaseBoard);
        int restore = request_service(EnableStock);
        int reload = request_service(RestoreStock);
        if (!restore) restore = reload;
        (void)query(restore ? BT_RESTORE_ERROR : BT_RESTORED, &s);
        os_log(OS_LOG_DEFAULT, "Yoga BlueTool startup=%{public}d rollback=%{public}d", rc, restore);
        return rc;
    }
    rc = request_service(RestartHost);
    (void)query(rc ? BT_DAEMON_FAILED : BT_DAEMON_KICKED, &s);
    os_log(OS_LOG_DEFAULT, "Yoga bluetoothd restart=%{public}d", rc);
    return rc;
}

static int start_jobs(void)
{
    if (getuid() || geteuid()) return EPERM;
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
    return handoff();
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--start")) {
        int rc = start_jobs();
        os_log(OS_LOG_DEFAULT, "Yoga H4 starter result=%{public}d", rc);
        return rc ? 1 : 0;
    }
    if (argc != 1) return 1;
    struct yoga_bt_state state = {0};
    int error = query(BT_STATE, &state);
    os_log(OS_LOG_DEFAULT, "Yoga H4 initial query error %{public}d",
           error ? error : (int)state.error);
    dispatch_queue_t queue = dispatch_queue_create("org.unixnu.yoga.bluetool", DISPATCH_QUEUE_SERIAL);
    xpc_connection_t listener = xpc_connection_create_mach_service(
        "com.apple.BlueTool", queue, XPC_CONNECTION_MACH_SERVICE_LISTENER);
    if (!listener) { (void)query(BT_LISTENER_ERROR, &state); return 1; }
    xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
        struct yoga_bt_state connected = {0};
        if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) {
            (void)query(BT_LISTENER_ERROR, &connected);
            return;
        }
        (void)query(BT_XPC_PEER, &connected);
        xpc_connection_set_target_queue(peer, queue);
        xpc_connection_set_event_handler(peer, ^(xpc_object_t event) { handle(event); });
        xpc_connection_resume(peer);
    });
    xpc_connection_resume(listener);
    (void)query(BT_LISTENER, &state);
    dispatch_main();
}
