#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the bootstrap, sysctl and character-device handlers with no SDK or device."""
import os
from pathlib import Path
import subprocess
import tempfile

radio = Path(__file__).resolve().parents[1] / 'package/yoga-wireless'
tty = (radio / 'X1EBtTty.c').read_text()
helper = (radio / 'YogaBlueTool.c').read_text()


def section(source, begin, end):
    start = source.index(begin)
    return source[start:source.index(end, start)]


# Stub only the OS boundaries. Use the real readiness polling, reply handler,
# sysctl registrations, tty admission, ioctls and telemetry implementation.
source = r"""
#include "YogaBtBootstrap.h"
#include "X1EBtTty.h"
#include <assert.h>
#include <stdio.h>
#include <stdarg.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#ifndef __unused
#define __unused __attribute__((unused))
#endif
struct sysctl_oid { const char *name; int which, oid_number; };
struct sysctl_req { void *oldptr, *newptr; size_t newlen; };
#define SYSCTL_IN(req,p,n) (memcpy(p,(req)->newptr,n),0)
#define OID_AUTO (-1)
#define SYSCTL_OID_MANUAL(p,no,key,kind,arg,which,fn,fmt,desc) \
    static struct sysctl_oid sysctl__kern_##key = {"kern." #key, which, no}
#define SYSCTL_OUT(req,p,n) (memcpy((req)->oldptr,p,n),0)
static struct sysctl_oid *nodes[21];
static unsigned registered;
static int boot_error,controller_open;
static void sysctl_register_oid(struct sysctl_oid *oid)
{ assert(registered < 21); oid->oid_number = 100 + registered; nodes[registered++] = oid; }
void yoga_bt_read_state(struct yoga_bt_state *s)
{ *s = (struct yoga_bt_state){boot_error, 29, "fixture",controller_open,0,0}; }
struct selinfo { int unused; };
struct proc { int unused; };
typedef int lck_grp_t, lck_mtx_t;
#define proc_pid(p) 0
#define wakeup(p) ((void)(p))
#define selwakeup(p) ((void)(p))
#ifndef FREAD
#define FREAD 1
#endif
#ifndef FWRITE
#define FWRITE 2
#endif
#define PZERO 0
#define PCATCH 1
static void lck_mtx_lock(int *v) { assert(!*v); *v = 1; }
static void lck_mtx_unlock(int *v) { assert(*v); *v = 0; }
static int wake_result, sleep_result;
static int msleep(void *channel, int *lock, int flags, const char *name, struct timespec *limit)
{
    int *state = channel;
    assert(*lock && flags == PCATCH && !strcmp(name, "x1ebtopen"));
    assert(limit->tv_sec == 30 && *state < 0);
    *state = wake_result;
    return sleep_result;
}
""" + section(tty, '#define BT_TTY_NAME', 'static void tty_fifo_put') + \
    section(tty, 'static void tty_wake_readers_locked', 'static int bt_tty_read') + \
    section(tty, 'static int bt_tty_ioctl', 'static int bt_eno_stop') + r"""
static int early,denied,simulate,listener_wait,script_done,peer,script_after;
static int sysctlbyname(const char *name, void *out, size_t *len, void *input, size_t bytes)
{
    if (!strcmp(name,YOGA_BT_JOB_OID)) {
        assert(!out && !len && input && bytes == 4);
        struct sysctl_req payload = { NULL, input, bytes };
        int rc=bt_launch_result(NULL,NULL,0,&payload);
        if (rc) {errno=rc;return -1;}
        return 0;
    }
    assert(!input && !bytes && *len == sizeof(struct yoga_bt_state));
    if (early > 0) { --early; errno=ENOENT; return -1; }
    if (denied) { errno=EPERM; return -1; }
    struct sysctl_req req = {.oldptr=out};
    for (unsigned i=0; i<registered; i++)
        if (!strcmp(nodes[i]->name, name)) {
            int rc=bt_query(nodes[i], NULL, nodes[i]->which, &req);
            if(simulate) {
                struct yoga_bt_state *s=out;
                s->observations=1u;
                if(listener_wait>=0) {
                    if(listener_wait) --listener_wait;
                    else s->observations|=1u<<BT_LISTENER;
                }
                if(peer) s->observations|=1u<<BT_XPC_PEER;
                if(script_after && --script_after==0) script_done=1;
                if(script_done) s->observations|=1u<<5;
            }
            return rc;
        }
    assert(0);
    return -1;
}
static int registry(struct yoga_bt_state *s) { (void)s; assert(0); return EIO; }
enum { MaxCommands=24 };
static int pauses,kicks,waits,spawn_error,exits[MaxCommands],stall,actions[MaxCommands],identity;
static int path_error;
#define lstat fake_stat
static int fake_stat(const char *path,struct stat *st) {
    memset(st,0,sizeof(*st));
    if (!strcmp(path,"/Library/UniXNUWireless/org.unixnu.yoga.bluetool.plist")) {
        if (path_error==ENOENT) {errno=ENOENT;return -1;}
        st->st_mode = path_error==EINVAL ? S_IFLNK : S_IFREG|0644;
        if (path_error==EPERM) st->st_uid=501;
    } else if (!strcmp(path,"/private/var/ngpu/Wireless/BlueTool")) {
        st->st_mode=S_IFREG|0755;
    } else {
        assert(!strcmp(path,"/Library/UniXNUWireless") || !strcmp(path,"/private/var/ngpu") ||
               !strcmp(path,"/private/var/ngpu/Wireless"));
        st->st_mode=S_IFDIR|0755;
    }
    return 0;
}
#define getuid() identity
#define geteuid() identity
typedef int posix_spawn_file_actions_t;
static int posix_spawn_file_actions_init(int *files) { *files=0; return 0; }
static int posix_spawn_file_actions_addopen(int *files, int fd, const char *path, int flags, int mode) {
    assert(!*files && fd==STDOUT_FILENO && !strcmp(path,"/dev/null") && flags==O_WRONLY && mode==0);
    ++*files;
    return 0;
}
static int posix_spawn_file_actions_adddup2(int *files, int from, int to) {
    assert(*files==1 && from==STDOUT_FILENO && to==STDERR_FILENO);
    ++*files;
    return 0;
}
static void posix_spawn_file_actions_destroy(int *files) {assert(*files==2);}
#define usleep fake_usleep
static void usleep(int n) { assert(n == 100000); ++pauses; }
#define posix_spawn fake_spawn
static int posix_spawn(pid_t *child,const char *path,void *a,void *b,char *const argv[],char *const env[])
{
    assert(!b && !strcmp(path,"/bin/launchctl") && !strcmp(argv[0],path));
    assert(kicks<MaxCommands && env[0] && !env[1]);
    const char *stock="system/com.apple.BlueTool";
    const char *board="system/org.unixnu.yoga.bluetool";
    if (!strcmp(argv[1],"print")) {
        assert(a && *(int *)a==2 && !argv[3]);
        assert(!strcmp(argv[2],board) || !strcmp(argv[2],stock));
        actions[kicks]=!strcmp(argv[2],board)?ProbeBoard:ProbeStock;
    } else if (!strcmp(argv[1],"enable")) {
        assert(!a && !strcmp(argv[2],board) && !argv[3]);
        actions[kicks]=EnableBoard;
    } else if (!strcmp(argv[1],"bootstrap")) {
        assert(!a && !strcmp(argv[2],"system") && !argv[4]);
        assert(!strcmp(argv[3],"/Library/UniXNUWireless/org.unixnu.yoga.bluetool.plist"));
        actions[kicks]=BootstrapBoard;
    } else if (!strcmp(argv[1],"kickstart")) {
        assert(!a && !strcmp(argv[2],"-k"));
        assert(!strcmp(argv[3],"system/com.apple.bluetoothd") && !argv[4]);
        actions[kicks]=RestartHost;
    } else {
        assert(!a && !strcmp(argv[2],stock) && !argv[3]);
        assert(!strcmp(argv[1],"disable") || !strcmp(argv[1],"bootout"));
        actions[kicks]=!strcmp(argv[1],"disable")?DisableStock:ReleaseStock;
    }
    *child=300+kicks++;
    return spawn_error;
}
#include <sys/wait.h>
static pid_t fake_wait(pid_t pid,int *status,int options)
{
    assert(options==WNOHANG && pid>=300 && pid<300+MaxCommands);
    ++waits;
    if(stall)return 0;
    *status=exits[pid-300]<0 ? -exits[pid-300] : exits[pid-300]<<8;
    return pid;
}
#define waitpid fake_wait
typedef struct dictionary {
    const char *id, *script;
    int result, manufacturer;
    int output, firmware, sent;
} *xpc_object_t, *xpc_connection_t;
static struct dictionary msg, reply;
#define XPC_TYPE_DICTIONARY 1
#define XPC_TYPE_ERROR 2
static struct dictionary invalid_event, interrupted_event, terminating_event, other_error, unexpected;
#define XPC_ERROR_CONNECTION_INVALID (&invalid_event)
#define XPC_ERROR_CONNECTION_INTERRUPTED (&interrupted_event)
#define XPC_ERROR_TERMINATION_IMMINENT (&terminating_event)
static int xpc_get_type(xpc_object_t d) {
    assert(d);
    if (d==&unexpected) return 3;
    if (d==&msg || d==&reply) return XPC_TYPE_DICTIONARY;
    return XPC_TYPE_ERROR;
}
static xpc_object_t xpc_dictionary_create_reply(xpc_object_t d)
{ assert(d == &msg); return &reply; }
#define xpc_dictionary_get_remote_connection(d) (d)
#define xpc_dictionary_get_value(d,k) (!strcmp(k,"kMsgArgs") ? (d) : NULL)
#define xpc_release(d) ((void)(d))
#define xpc_retain(d) (d)
#define os_log(...) ((void)0)
typedef unsigned io_iterator_t, io_object_t, io_service_t;
typedef const char *CFMutableDictionaryRef, *CFStringRef, *CFURLRef;
typedef struct dictionary *SecCodeRef, *SecStaticCodeRef;
#define IO_OBJECT_NULL 0
#define kIOMainPortDefault 0
#define kIOServicePlane "IOService"
#define KERN_SUCCESS 0
#define kCFURLPOSIXPathStyle 0
#define kSecCSDefaultFlags 0
#define CFSTR(s) (s)
#define CFEqual(a,b) (strcmp(a,b)==0)
static int hci_case, ctl_next, child_next, live;
static CFMutableDictionaryRef IOServiceMatching(const char *name) {
    assert(!strcmp(name,"IOBluetoothHCIController"));
    return name;
}
static int IOServiceGetMatchingServices(int port, CFMutableDictionaryRef match, io_iterator_t *it) {
    assert(!port && match && !live);
    ctl_next=child_next=0;
    if (!hci_case) return 1;
    *it=1; ++live; return 0;
}
static io_object_t IOIteratorNext(io_iterator_t it) {
    assert(it==1 || it==2);
    if (it==1 && hci_case>1 && ctl_next++==0) { ++live; return 3; }
    if (it==2 && child_next++ < (hci_case==4 ? 2 : 1)) { ++live; return 3+child_next; }
    return 0;
}
static int IORegistryEntryGetChildIterator(io_service_t s, const char *plane, io_iterator_t *it) {
    assert(s==3 && !strcmp(plane,"IOService"));
    if (hci_case==2) return 1;
    *it=2; ++live; return 0;
}
static int IOObjectConformsTo(io_object_t child,const char *name) {
    assert(!strcmp(name,"IOBluetoothHCIUserClient"));
    return child==5;
}
static void IOObjectRelease(io_object_t obj) { assert(obj && live>0); --live; }
static int sender;
static int SecCodeCreateWithXPCMessage(xpc_object_t m, unsigned flags, SecCodeRef *code) {
    assert(!flags && m==&msg);
    if (!sender) return 1;
    *code=m; ++live; return 0;
}
static int SecCodeCopyPath(SecStaticCodeRef code,unsigned flags,CFURLRef *url) {
    assert(!flags && code==&msg);
    if (sender==1) return 1;
    *url=sender==3 ? "/usr/sbin/bluetoothd" : "/tmp/bluetoothd";
    ++live; return 0;
}
static CFStringRef CFURLCopyFileSystemPath(CFURLRef url, int style) {
    assert(!style && url); ++live; return url;
}
static void CFRelease(const void *obj) { assert(obj && live>0); --live; }
static const char *xpc_dictionary_get_string(xpc_object_t d, const char *key)
{
    if (!strcmp(key,"kMsgId")) return d->id;
    assert(!strcmp(key,"script")); return d->script;
}
static void xpc_dictionary_set_int64(xpc_object_t d, const char *k, int64_t n)
{
    if (!strcmp(k,"result")) d->result = n;
    else { assert(!strcmp(k,"manufacturer")); d->manufacturer = n; }
}
static void xpc_dictionary_set_string(xpc_object_t d, const char *k, const char *v)
{
    if (!strcmp(k,"firmware")) { assert(!strcmp(v,"fixture")); d->firmware++; }
    else { assert(!strcmp(k,"output") && *v); d->output++; }
}
static void xpc_connection_send_message(xpc_connection_t c, xpc_object_t d)
{ assert(c == &msg && d == &reply); d->sent++; }
""" + section(helper, 'static int query(', 'int main(int argc,') + r"""
static void request(const char *id, const char *script, int error)
{
    msg = (struct dictionary){.id=id,.script=script};
    reply = (struct dictionary){.result=-1};
    handle(&msg);
    assert(reply.sent == 1 && reply.result == error);
    assert(reply.manufacturer == (error ? 0 : 29) && reply.firmware == !error);
}
int main(void)
{
    (void)g_tty_grp;
    (void)g_tty_inited;
    const char *id = "RunBuiltinScript";
    struct yoga_bt_state state;
    uint32_t v[8];
    yoga_bt_register();
    assert(registered == 21 && !query(BT_STATE, &state));
    assert(query(-1,&state)==EINVAL && query(11,&state)==EINVAL);
    boot_error = EAGAIN;
    request(id,"boot",1);
    boot_error = ENXIO;
    request(id,"init",1);
    yoga_bt_host(v);
    assert(v[0] == 15 && v[1] == (1u<<16 | ENXIO));
    boot_error = 0;
    request(id,"boot",0);
    request(id,"init",0);
    request("RunCommand","boot",1);
    assert(reply.output == 1);
    yoga_bt_host(v);
    assert(v[0] == 63 && v[1] == (1u<<16 | ENOTSUP));
    wake_result = -1;
    sleep_result = EWOULDBLOCK;
    assert(bt_tty_open(0,0,0,NULL) == ETIMEDOUT && !g_tty.open);
    sleep_result = 0;
    assert(bt_tty_open(0,0,0,NULL) == EAGAIN && !g_tty.open);
    wake_result = ENXIO;
    assert(bt_tty_open(0,0,0,NULL) == ENXIO && !g_tty.open_gen);
    g_tty.boot_state = -1;
    wake_result = 0;
    assert(!bt_tty_open(0,0,0,NULL) && g_tty.open_gen == 1);
    assert(bt_tty_open(0,0,0,NULL) == EBUSY);
    struct bt_termios64 attrs = {.c_ospeed=3200000};
    assert(!bt_tty_ioctl(0,BT_TIOCSETA,(char *)&attrs,0,NULL));
    assert(g_tty.termios.c_ispeed == 3200000);
    attrs.c_ospeed = 115200;
    assert(bt_tty_ioctl(0,BT_TIOCSETA,(char *)&attrs,0,NULL) == EINVAL);
    assert(g_tty.termios.c_ospeed == 3200000);
    assert(!bt_tty_close(0,0,0,NULL) && !g_tty.open && !g_tty_lock);
    yoga_bt_host(v);
    assert(v[0] == 1023 && v[1] == (3u<<16 | EINVAL) && v[2] == BT_TIOCSETA);
    puts("PASS Yoga H4 bootstrap reply, read-only queries, bounded TTY open and ioctl failures");
    pauses=0;
    denied=1;
    assert(start_jobs()==EPERM && !kicks && !pauses);
    denied=0;
    boot_error=EIO;
    assert(start_jobs()==EIO && !kicks && !pauses);
    boot_error=EAGAIN;
    assert(start_jobs()==ETIMEDOUT && !kicks && pauses==299);
    pauses=0;
    boot_error=0;controller_open=1;
    assert(!start_jobs() && !kicks && !pauses);
    controller_open=0;simulate=1;identity=501;
    assert(start_jobs()==EPERM && !kicks);
    identity=0;early=3;listener_wait=5;
    uint32_t results[JobCount], trace[4];
    bool kicked;
    for (hci_case=0;hci_case<=4;hci_case++) {
        assert(hci_snapshot()==((2u<<hci_case)-1u) && !live);
    }
    hci_case=3;
    for (sender=0;sender<=3;sender++) {
        unsigned expected=sender==3 ? BtBluetoothd : sender==2 ? BtOtherSender : BtUnknownSender;
        assert(sender_class(&msg)==expected && !live);
    }
    script_handled=false; // new listener process after the script fixture
    // Invalid Data files must not cause the serving job to be removed.
    path_error=ENOENT;
    assert(start_jobs()==ENOENT && !kicks);
    path_error=EINVAL;
    assert(start_jobs()==EINVAL && !kicks);
    path_error=EPERM;
    assert(start_jobs()==EPERM && !kicks);
    path_error=0;
    // #160: a protected stock owner survives. Preserve 150 and do not
    // bootstrap the board, spin up a broken listener or restart the host.
    const int blocked[]={ProbeStock, DisableStock, ReleaseStock, ProbeStock};
    exits[2]=150;
    assert(start_jobs()==150 && kicks==4 && !memcmp(actions,blocked,sizeof blocked));
    yoga_bt_launch(results);
    assert(results[ReleaseStock]==(JobExit<<16|150));
    assert(!results[EnableBoard] && !results[BootstrapBoard] && !results[RestartHost]);
    yoga_bt_xpc(trace);
    assert(trace[0]==(JobExit<<16) && !trace[1] && !trace[2] && !trace[3]);
    yoga_bt_host(v);
    assert(v[1]==(7u<<16|150));
    uint32_t previous_error=v[1];
    // A spawn error, even with the same numeric value as the missing-label
    // exit status, never means that the job is absent.
    kicks=waits=0;spawn_error=113;
    assert(start_jobs()==113 && kicks==1 && !waits);
    yoga_bt_xpc(trace);
    assert(trace[0]==(JobErrno<<16|113));
    kicks=waits=spawn_error=0;exits[0]=150;
    assert(start_jobs()==150 && kicks==1 && waits==1);
    // Seed suppressed the stock service. Exactly one bootstrap; the
    // starter never restarts bluetoothd. Watchdog belongs to the listener.
    const int cold[]={ProbeStock,ProbeBoard,EnableBoard,BootstrapBoard,ProbeBoard};
    kicks=waits=0;exits[0]=exits[1]=113;exits[2]=0;listener_wait=5;
    assert(!start_jobs() && kicks==5 && waits==5 && !memcmp(actions,cold,sizeof cold));
    yoga_bt_xpc(trace);
    assert(trace[0]==(JobExit<<16|113) && trace[1]==(JobExit<<16) && !trace[2] && !trace[3]);
    yoga_bt_host(v);
    assert(v[1]==previous_error); // diagnostic print 113 left real error intact
    yoga_bt_launch(results);
    assert(results[EnableBoard]==(JobExit<<16) && results[BootstrapBoard]==(JobExit<<16));
    assert(!results[RestartHost] && !results[5] && !results[6] && !results[7]);
    assert(!restart_if_missed(&kicked) && kicked && kicks==6 && actions[5]==RestartHost);
    yoga_bt_host(v);
    assert(v[6]==(15u<<18));
    hci_case=4;
    observe_bits(BtAfterShift,hci_snapshot());
    sender=3;
    observe_bits(BtSenderShift,BtDictionary|sender_class(&msg));
    yoga_bt_host(v);
    assert(v[6]==((15u<<18)|(31u<<23)|(3u<<28)) && !live);
    assert(report(YOGA_BT_OBSERVE_STEP,1u<<14)==EINVAL);
    yoga_bt_observe(0x3ffu|BtRegistryChecked);
    yoga_bt_host(v);
    assert(v[6]==((15u<<18)|(31u<<23)|(3u<<28)|(1u<<10)) && !yoga_diag_status());
    puts("PASS before/after HCI snapshots and XPC sender flags isolated from HCI progress");
    assert(!launch_results[5]);
    // The common stock loaded case: wait for disappearance, then register.
    const int sequence[]={ProbeStock,DisableStock,ReleaseStock,ProbeStock,ProbeStock,
                          ProbeBoard,EnableBoard,BootstrapBoard,ProbeBoard};
    kicks=waits=0;exits[0]=exits[1]=0;exits[4]=exits[5]=113;
    assert(!start_jobs() && kicks==9 && waits==9 && !memcmp(actions,sequence,sizeof sequence));
    assert(!restart_if_missed(&kicked) && kicked && kicks==10 && actions[9]==RestartHost);
    yoga_bt_launch(results);
    assert(results[ReleaseStock]==(JobExit<<16) && results[RestartHost]==(JobExit<<16));
    yoga_bt_xpc(trace);
    assert(trace[0]==(JobExit<<16|113) && trace[1]==(JobExit<<16));
    // A failed bootout concurrent with removal leaves no owner.
    kicks=0;exits[2]=5;exits[3]=113;exits[5]=0;
    assert(!start_jobs() && kicks==8 && actions[6]==BootstrapBoard && actions[7]==ProbeBoard);
    yoga_bt_launch(results);
    assert(results[ReleaseStock]==(JobExit<<16|5));
    kicks=0;memset(exits,0,sizeof exits);
    assert(start_jobs()==EBUSY && kicks==14 && actions[13]==ProbeStock);
    // Failed registration, or no observed listener, does not trigger a
    // destructive host restart. Keep the exact bootstrap status.
    kicks=0;exits[0]=exits[1]=113;exits[2]=1;
    assert(start_jobs()==1 && kicks==3 && actions[2]==EnableBoard);
    kicks=0;exits[2]=0;exits[3]=5;
    assert(start_jobs()==5 && kicks==4 && actions[3]==BootstrapBoard);
    yoga_bt_launch(results);
    assert(results[BootstrapBoard]==(JobExit<<16|5));
    kicks=0;exits[3]=0;listener_wait=-1;
    assert(start_jobs()==ETIMEDOUT && kicks==5);
    // Re-running the starter is idempotent for an existing owner.
    kicks=0;exits[1]=0;listener_wait=0;
    assert(!start_jobs() && kicks==2 && actions[1]==ProbeBoard);
    kicks=0;script_after=1;
    assert(!restart_if_missed(&kicked) && !kicked && !kicks);
    assert(!start_jobs() && !kicks); // script already handled
    script_done=0;script_handled=true;
    assert(!restart_if_missed(&kicked) && !kicked && !kicks);
    script_handled=false;controller_open=1;
    assert(!restart_if_missed(&kicked) && !kicked && !kicks);
    controller_open=0;listener_invalid=true;
    assert(restart_if_missed(&kicked)==EIO && !kicked && !kicks);
    listener_invalid=false;
    // Distinguish client invalidation from a terminal listener error.
    early=4;
    assert(!record_issue(PeerEvent,xpc_issue(XPC_ERROR_CONNECTION_INVALID)) && !early);
    assert(!record_issue(ListenerEvent,xpc_issue(XPC_ERROR_CONNECTION_INTERRUPTED)));
    assert(!record_issue(ListenerEvent,xpc_issue(XPC_ERROR_TERMINATION_IMMINENT)));
    assert(!record_issue(ListenerEvent,xpc_issue(&other_error)));
    assert(!record_issue(ListenerEvent,xpc_issue(&unexpected)));
    yoga_bt_xpc(trace);
    assert(trace[2]==((4u<<16)|(0x3cu<<8)|UnexpectedObject));
    assert(trace[3]==((1u<<16)|(2u<<8)|ConnectionInvalid));
    assert(!query(BT_STATE,&state) && !listener_failed(&state));
    // Early launch before registration must still retain the first INVALID.
    early=5;
    assert(record_issue(ListenerEvent,xpc_issue(XPC_ERROR_CONNECTION_INVALID)) && !early);
    assert(!query(BT_STATE,&state) && listener_failed(&state));
    assert(!record_issue(ListenerEvent,xpc_issue(XPC_ERROR_CONNECTION_INVALID)));
    assert(!record_issue(ListenerEvent,xpc_issue(NULL)));
    yoga_bt_xpc(trace);
    assert(trace[2]==((7u<<16)|(0x3fu<<8)|ListenerCreateFailed));
    for (unsigned i=0; i<65536; ++i) assert(!report(PeerEvent,ConnectionInterrupted));
    yoga_bt_xpc(trace);
    assert(trace[3]==((65535u<<16)|(6u<<8)|ConnectionInterrupted));
    assert(trace[2]==((7u<<16)|(0x3fu<<8)|ListenerCreateFailed));
    launch_results[ListenerEvent]=0;
    peer=1;
    assert(!record_issue(ListenerEvent,xpc_issue(XPC_ERROR_CONNECTION_INVALID)));
    peer=0;
    launch_results[ListenerEvent]=0;
    assert(record_issue(ListenerEvent,xpc_issue(NULL)));
    // A fresh resident after KeepAlive is not invalidated by historical
    // errors. Preserve the exact protected-host denial independently.
    kicks=waits=0;exits[0]=150;
    assert(restart_if_missed(&kicked)==150 && !kicked && kicks==1 && actions[0]==RestartHost);
    yoga_bt_launch(results);
    assert(results[RestartHost]==(JobExit<<16|150));
    kicks=waits=0;spawn_error=EACCES;
    assert(restart_if_missed(&kicked)==EACCES && !kicked && kicks==1 && !waits);
    yoga_bt_launch(results);
    assert(results[RestartHost]==(JobErrno<<16|EACCES));
    kicks=pauses=waits=spawn_error=0;stall=1;
    assert(request_service(RestartHost)==ETIMEDOUT && kicks==1 && pauses==50 && waits==50);
    kicks=stall=0;exits[0]=-9;
    assert(request_service(ReleaseStock)==9);
    yoga_bt_launch(results);
    assert(results[ReleaseStock]==(JobSignal<<16|9));
    uint32_t invalid=ReportCount<<24;
    struct sysctl_req bad={NULL,&invalid,4};
    assert(bt_launch_result(NULL,NULL,0,&bad)==EINVAL);
    invalid=ListenerEvent<<24;
    assert(bt_launch_result(NULL,NULL,0,&bad)==EINVAL);
    invalid=(PeerEvent<<24)|(UnexpectedObject+1);
    assert(bt_launch_result(NULL,NULL,0,&bad)==EINVAL);
    bad.newlen=3;
    assert(bt_launch_result(NULL,NULL,0,&bad)==EINVAL);
    assert(!query(BT_LISTENER,&state) && !query(BT_XPC_PEER,&state));
    yoga_bt_host(v);
    assert(v[0]&(1u<<BT_LISTENER_ERROR));
    assert(v[0]&(1u<<BT_LISTENER_TIMEOUT));
    assert(v[1]==(7u<<16 | 9));
    puts("PASS H4 stock release ordering, protected exit 150, board bootstrap, per-listener watchdog and XPC errors");
    uint32_t before[ReportCount], host_after[8];
    memcpy(before,launch_results,sizeof before);
    assert(YOGA_DIAG_STEP==64u && !yoga_diag_status());
    assert(!report(64,0x812345) && yoga_diag_status()==0x812345);
    assert(!report(64,0xffffff) && yoga_diag_status()==0xffffff);
    assert(report(63,1)==EINVAL && report(65,1)==EINVAL && yoga_diag_status()==0xffffff);
    invalid=64u<<24;
    assert(bt_launch_result(NULL,NULL,0,&bad)==EINVAL && yoga_diag_status()==0xffffff);
    assert(!report(64,0) && !yoga_diag_status());
    yoga_bt_host(host_after);
    assert(!memcmp(before,launch_results,sizeof before) && !memcmp(v,host_after,sizeof v));
    puts("PASS /var/diag 24-bit result isolated from Bluetooth telemetry");
}
"""
# Compile the actual listener blocks as well as exercising the extracted
# state machine. This fixture declares SDK boundaries without running launchd.
listener = r"""
typedef void *dispatch_queue_t;
#define DISPATCH_QUEUE_SERIAL NULL
#define DISPATCH_TIME_NOW 0
#define NSEC_PER_SEC 1000000000ull
extern uint64_t dispatch_time(uint64_t, int64_t);
extern void dispatch_after(uint64_t, dispatch_queue_t, void (^)(void));
#define XPC_CONNECTION_MACH_SERVICE_LISTENER 1
#define XPC_TYPE_CONNECTION 4
extern dispatch_queue_t dispatch_queue_create(const char *, void *);
extern void dispatch_main(void) __attribute__((noreturn));
extern void dispatch_async(dispatch_queue_t, void (^)(void));
extern xpc_connection_t xpc_connection_create_mach_service(const char *, dispatch_queue_t, uint64_t);
extern void xpc_connection_set_event_handler(xpc_connection_t, void (^)(xpc_object_t));
extern void xpc_connection_set_target_queue(xpc_connection_t, dispatch_queue_t);
extern void xpc_connection_resume(xpc_connection_t);
#define main yoga_bluetool_entry
""" + helper[helper.index('int main(int argc,'):]
subprocess.run(['clang', '-fblocks', '-fsyntax-only', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                '-I', radio, '-x', 'c', '-'], input=source + listener, text=True, check=True)
with tempfile.TemporaryDirectory() as work:
    output = Path(work) / 'bt-host'
    subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-Wall', '-Wextra',
                    '-Werror', '-I', radio, radio/'YogaBtH4.c',
                    '-x', 'c', '-', '-o', output], input=source, text=True, check=True)
    subprocess.run([output], check=True)

    # Exercise the same kernel writes and OSData comparisons without a live
    # registry. A failed or stale property must affect only its own evidence.
    transport = (radio / 'YogaBluetooth.cpp').read_text()
    snapshot = r"""
#include "YogaBtHost.h"
#include <cassert>
#include <cstring>
#include <map>
#include <string>
uint8_t address[6]={2,3,4,5,6,7};
uint32_t observed;
void yoga_bt_observe(uint32_t flags) { observed=flags; }
struct OSData {
    std::string value;
    unsigned getLength() const {return value.size();}
    const void *getBytesNoCopy() const {return value.data();}
    void release() {}
};
#define OSDynamicCast(type,o) (o)
constexpr int gIODTPlane=1;
struct IORegistryEntry {
    std::map<std::string,OSData> data;
    std::string fail,stale;
    bool present=true;
    static IORegistryEntry *fromPath(const char *path,int plane);
    bool setProperty(const char *key,const void *p,unsigned n) {
        if (fail==key) return false;
        data[key].value.assign((const char*)p,n);
        if (stale==key) data[key].value[0]^=1;
        return true;
    }
    OSData *copyProperty(const char *key) {return data.count(key)?&data.at(key):nullptr;}
    void release() {}
} chosen,dt,service;
using IOService=IORegistryEntry;
IORegistryEntry *IORegistryEntry::fromPath(const char *path,int plane) {
    assert(plane==gIODTPlane);
    assert(!strcmp(path,"/chosen") || !strcmp(path,"/arm-io/bluetooth"));
    auto &node=!strcmp(path,"/chosen")?chosen:dt;
    return node.present?&node:nullptr;
}
""" + section(transport, 'bool matchesData(', 'bool publish()') + r"""
int main() {
    uint32_t enc=1,baud=3200000;
    service.setProperty("transport-encoding",&enc,4);
    service.setProperty("transport-speed",&baud,4);
    service.setProperty("local-mac-address",address,6);
    recordTransport(&service,enc,baud);
    assert(observed==(0xffu<<10));
    chosen.fail="mac-address-bluetooth0";
    dt.stale="transport-speed";
    recordTransport(&service,enc,baud);
    assert(observed==((0xffu<<10) & ~(BtChosenAddress|BtDtSpeed)));
    dt.present=chosen.present=false;
    service.data["local-mac-address"].value.pop_back();
    recordTransport(&service,enc,baud);
    assert(observed==BtRegistryChecked);
}
"""
    subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-I', radio,
                    '-x', 'c++', '-', '-o', output], input=snapshot, text=True, check=True)
    subprocess.run([output], check=True)
    print("PASS H4 registry transport readback, missing nodes, failed and stale properties")
