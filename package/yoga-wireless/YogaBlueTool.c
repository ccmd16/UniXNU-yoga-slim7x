// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bootstrap XPC API from UniXNU/QcaBluetooth a4740937 and sqlsec c0d3d98.
// System launchd registers the resident Mach service. The separate one-shot
// job covers a missed daemon startup. Only bluetoothd opens the TTY.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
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

static int report(unsigned step, uint32_t result)
{
    uint32_t word = (step << 24) | result;
    return sysctlbyname(YOGA_BT_JOB_OID, NULL, NULL, &word, sizeof(word)) ? errno : 0;
}

static unsigned xpc_issue(xpc_object_t object)
{
    if (!object) return ListenerCreateFailed;
    if (object == XPC_ERROR_CONNECTION_INVALID) return ConnectionInvalid;
    if (object == XPC_ERROR_CONNECTION_INTERRUPTED) return ConnectionInterrupted;
    if (object == XPC_ERROR_TERMINATION_IMMINENT) return TerminationImminent;
    return xpc_get_type(object) == XPC_TYPE_ERROR ? OtherXpcError : UnexpectedObject;
}

// Run on a separate serial queue. A launchd job can precede the H4
// worker's OID registration. Do not stall the listener or lose that first
// event while the kernel is publishing the read and report OIDs.
static int observe(int which, struct yoga_bt_state *state)
{
    for (unsigned i = 0; ; ++i) {
        int rc = query(which, state);
        if (rc != ENOENT && (rc || (state->observations & 1u))) return rc;
        if (i == 299) return ETIMEDOUT;
        pause_retry();
    }
}

static bool listener_failed(const struct yoga_bt_state *s)
{
    const unsigned terminal = (1u << (ListenerCreateFailed - 1)) | (1u << (ConnectionInvalid - 1));
    return ((s->listener_events >> 8) & terminal) != 0;
}

// Only the first terminal failure of this listener before any successful
// peer can trigger KeepAlive recovery. Read the old mask before publishing
// this event. Never log dictionaries, addresses or XPC error strings.
static bool record_issue(unsigned step, unsigned reason)
{
    struct yoga_bt_state state = {0};
    int which = step == PeerEvent ? BT_XPC_PEER :
                reason == ListenerCreateFailed ? BT_STATE : BT_LISTENER;
    int rc = observe(which, &state);
    int saved = report(step, reason);
    os_log(OS_LOG_DEFAULT, "Yoga XPC source=%{public}u reason=%{public}u query=%{public}d report=%{public}d",
           step, reason, rc, saved);
    return !rc && !saved && step == ListenerEvent && !listener_failed(&state) &&
           !(state.observations & ((1u << BT_XPC_PEER) | (1u << 5))) && !state.tty_open &&
           (reason == ConnectionInvalid || reason == ListenerCreateFailed);
}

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

// No bootstrap of a second copy. A print exit status only describes
// whether a job label was observable, not who owns a particular port.
static int request_service(enum job_action action)
{
    static char *const commands[][5] = {
        [DisableStock] = {"/bin/launchctl", "disable", "system/com.apple.BlueTool"},
        [ReleaseStock] = {"/bin/launchctl", "bootout", "system/com.apple.BlueTool"},
        [RestartHost]  = {"/bin/launchctl", "kickstart", "-k", "system/com.apple.bluetoothd"},
        [KickBoard] = {"/bin/launchctl", "kickstart", "system/org.unixnu.yoga.bluetool"},
        [ProbeStock]   = {"/bin/launchctl", "print", "system/com.apple.BlueTool"},
        [ProbeBoard]   = {"/bin/launchctl", "print", "system/org.unixnu.yoga.bluetool"},
    };
    char *const *args = commands[action];
    char *const env[] = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin", NULL};
    bool probe = action == ProbeStock || action == ProbeBoard;
    pid_t pid = -1;
    int rc;
    if (probe) {
        posix_spawn_file_actions_t files;
        rc = posix_spawn_file_actions_init(&files);
        if (!rc) {
            rc = posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
            if (!rc) rc = posix_spawn_file_actions_adddup2(&files, STDOUT_FILENO, STDERR_FILENO);
            if (!rc) rc = posix_spawn(&pid, args[0], &files, NULL, args, env);
            posix_spawn_file_actions_destroy(&files);
        }
    } else {
        rc = posix_spawn(&pid, args[0], NULL, NULL, args, env);
    }
    unsigned kind = JobErrno;
    if (!rc) {
        rc = ETIMEDOUT;
        for (unsigned attempt = 0; attempt < (probe ? 10u : 50u); ++attempt) {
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
    int saved = report(action, (kind << 16) | (uint16_t)rc);
    os_log(OS_LOG_DEFAULT, "Yoga launch step=%{public}u kind=%{public}u code=%{public}d report=%{public}d",
           (unsigned)action, kind, rc, saved);
    (void)saved;
    return rc;
}

static bool host_ready(struct yoga_bt_state *state)
{
    if (state->tty_open) {
        (void)query(BT_TTY_PRESENT, state);
        return true;
    }
    return (state->observations & (1u << 5)) != 0; // boot/init returned a ready controller
}

static int handoff(void)
{
    // The seed disables the stock job. Check for a surviving label before
    // trying to release it, without assuming a failed plist bootout means
    // anyone owns the endpoint.
    if (!request_service(ProbeStock)) {
        request_service(DisableStock);
        int stop = request_service(ReleaseStock);
        struct yoga_bt_state state;
        (void)query(stop ? BT_RELEASE_ERROR : BT_RELEASED, &state);
        request_service(ProbeStock);
    }
    request_service(ProbeBoard);

    // Match the 83ED watchdog grace period. The normal resident can service
    // a request immediately while this separate process waits.
    struct yoga_bt_state s;
    bool nudged = false;
    for (unsigned i = 0; i <= 30; ++i) {
        int rc = query(BT_STATE, &s);
        if (rc || s.error) return rc ? rc : (int)s.error;
        if (host_ready(&s)) return 0;
        if (i == 30) break;
        if (!nudged && !(s.observations & (1u << BT_XPC_PEER)) &&
            (listener_failed(&s) || (i == 10 && !(s.observations & (1u << BT_LISTENER))))) {
            // No -k: never kill a running or already recovered service.
            request_service(KickBoard);
            nudged = true;
        }
        pause_retry();
    }
    if (!(s.observations & (1u << BT_LISTENER))) (void)query(BT_LISTENER_TIMEOUT, &s);
    int rc = request_service(RestartHost);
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
    return host_ready(&state) ? 0 : handoff();
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--start")) {
        int rc = start_jobs();
        os_log(OS_LOG_DEFAULT, "Yoga H4 starter result=%{public}d", rc);
        return rc ? 1 : 0;
    }
    if (argc != 1) return 1;
    dispatch_queue_t queue = dispatch_queue_create("org.unixnu.yoga.bluetool", DISPATCH_QUEUE_SERIAL);
    dispatch_queue_t audit = dispatch_queue_create("org.unixnu.yoga.bluetool.events", DISPATCH_QUEUE_SERIAL);
    xpc_connection_t listener = xpc_connection_create_mach_service(
        "com.apple.BlueTool", queue, XPC_CONNECTION_MACH_SERVICE_LISTENER);
    if (!listener) {
        if (record_issue(ListenerEvent, ListenerCreateFailed)) return 1;
        // Repeated failure: the first retry is already recorded. Do not
        // enter a crash/relaunch loop or transfer the job back to stock.
        dispatch_main();
    }
    static bool accepted;
    xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
        if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) {
            const unsigned reason = xpc_issue(peer);
            dispatch_async(audit, ^{
                if (record_issue(ListenerEvent, reason) && !__atomic_load_n(&accepted, __ATOMIC_ACQUIRE))
                    _exit(1); // one fresh listener via KeepAlive, never a bootout
            });
            return;
        }
        __atomic_store_n(&accepted, true, __ATOMIC_RELEASE);
        dispatch_async(audit, ^{
            struct yoga_bt_state state;
            (void)observe(BT_XPC_PEER, &state);
        });
        xpc_connection_set_target_queue(peer, queue);
        xpc_connection_set_event_handler(peer, ^(xpc_object_t event) {
            if (xpc_get_type(event) == XPC_TYPE_DICTIONARY) {
                handle(event);
            } else {
                const unsigned reason = xpc_issue(event);
                dispatch_async(audit, ^{ (void)record_issue(PeerEvent, reason); });
            }
        });
        xpc_connection_resume(peer);
    });
    xpc_connection_resume(listener);
    dispatch_async(audit, ^{
        struct yoga_bt_state state;
        (void)observe(BT_LISTENER, &state);
    });
    dispatch_main();
}
