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
#include <time.h>
#ifndef __unused
#define __unused __attribute__((unused))
#endif
struct sysctl_oid { const char *name; int which, oid_number; };
struct sysctl_req { void *oldptr; };
#define OID_AUTO (-1)
#define SYSCTL_OID_MANUAL(p,no,key,kind,arg,which,fn,fmt,desc) \
    static struct sysctl_oid sysctl__kern_##key = {"kern." #key, which, no}
#define SYSCTL_OUT(req,p,n) (memcpy((req)->oldptr,p,n),0)
static struct sysctl_oid *nodes[13];
static unsigned registered;
static int boot_error,controller_open;
static void sysctl_register_oid(struct sysctl_oid *oid)
{ assert(registered < 13); oid->oid_number = 100 + registered; nodes[registered++] = oid; }
void yoga_bt_read_state(struct yoga_bt_state *s)
{ *s = (struct yoga_bt_state){boot_error, 29, "fixture",controller_open}; }
struct selinfo { int unused; };
struct proc { int unused; };
typedef int lck_grp_t, lck_mtx_t;
#define proc_pid(p) 0
#define wakeup(p) ((void)(p))
#define selwakeup(p) ((void)(p))
#define FREAD 1
#define FWRITE 2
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
static int early,denied;
static int sysctlbyname(const char *name, void *out, size_t *len, void *input, size_t bytes)
{
    assert(!input && !bytes && *len == sizeof(struct yoga_bt_state));
    if (early > 0) { --early; errno=ENOENT; return -1; }
    if (denied) { errno=EPERM; return -1; }
    struct sysctl_req req = {out};
    for (unsigned i=0; i<registered; i++)
        if (!strcmp(nodes[i]->name, name)) return bt_query(nodes[i], NULL, nodes[i]->which, &req);
    assert(0);
    return -1;
}
static int registry(struct yoga_bt_state *s) { (void)s; assert(0); return EIO; }
static int pauses,kicks,waits,spawn_error,exits[2],stall;
static void usleep(int n) { assert(n == 100000); ++pauses; }
static int posix_spawn(pid_t *child,const char *path,void *a,void *b,char *const argv[],char *const env[])
{
    assert(!a && !b && !strcmp(path,"/bin/launchctl") && !strcmp(argv[0],path));
    assert(!strcmp(argv[1],"kickstart") && !argv[3] && env[0] && !env[1]);
    assert(kicks<2 && !strcmp(argv[2],kicks?"system/com.apple.bluetoothd":"system/com.apple.BlueTool"));
    *child=300+kicks++;
    return spawn_error;
}
#include <sys/wait.h>
static pid_t fake_wait(pid_t pid,int *status,int options)
{
    assert(options==WNOHANG && pid>=300 && pid<302);
    ++waits;
    if(stall)return 0;
    *status=exits[pid-300]<<8;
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
#define xpc_get_type(d) ((d) != NULL)
static xpc_object_t xpc_dictionary_create_reply(xpc_object_t d)
{ assert(d == &msg); return &reply; }
#define xpc_dictionary_get_remote_connection(d) (d)
#define xpc_dictionary_get_value(d,k) (!strcmp(k,"kMsgArgs") ? (d) : NULL)
#define xpc_release(d) ((void)(d))
#define os_log(...) ((void)0)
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
    assert(registered == 13 && !query(BT_STATE, &state));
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
    controller_open=0;early=3;
    assert(!start_jobs() && kicks==2 && pauses==3 && waits==2);
    yoga_bt_host(v);
    assert(v[0] == (1023u|(1u<<15)|(1u<<16)|(1u<<17)|(1u<<21)|(1u<<23)));
    kicks=waits=0;exits[0]=113;
    assert(start_jobs()==113 && kicks==2 && waits==2);
    kicks=waits=0;exits[0]=0;exits[1]=3;
    assert(start_jobs()==3 && kicks==2 && waits==2);
    kicks=waits=0;spawn_error=EACCES;
    assert(start_jobs()==EACCES && kicks==2 && !waits);
    kicks=pauses=waits=spawn_error=0;stall=1;
    assert(start_jobs()==ETIMEDOUT && kicks==2 && pauses==100 && waits==100);
    assert(!query(BT_LISTENER,&state) && !query(BT_XPC_PEER,&state));
    yoga_bt_host(v);
    assert(v[0] == (1023u|(511u<<15)));
    puts("PASS Yoga launchd starter, hardware gate, no competing Mach service, TTY skip, two controlled starts and error paths");
}
"""
with tempfile.TemporaryDirectory() as work:
    output = Path(work) / 'bt-host'
    subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-Wall', '-Wextra',
                    '-Werror', '-I', radio, radio/'YogaBtH4.c',
                    '-x', 'c', '-', '-o', output], input=source, text=True, check=True)
    subprocess.run([output], check=True)
