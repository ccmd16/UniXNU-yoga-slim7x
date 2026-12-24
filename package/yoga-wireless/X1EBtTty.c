// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from sqlsec/Snapdragon-Hackintosh c0d3d98. See NOTICE.bluetooth.
// X1EBtTty: Clean-room /dev/cu.BLTH BSD character device front end for macOS bluetoothd.

#include "X1EBtTty.h"
#include "YogaBtHost.h"

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/select.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <miscfs/devfs/devfs.h>
#include <string.h>

#define BT_IO_NDELAY 0x0010

#define BT_TTY_NAME "cu.BLTH"

static uint32_t launch_results[ReportCount];
static uint32_t last_diag;

uint32_t yoga_diag_status(void)
{
    return __atomic_load_n(&last_diag, __ATOMIC_RELAXED);
}

// The read-only queries share one snapshot. They cannot control hardware
// or open the TTY. A read proves neither identity nor XPC reply delivery.
static int bt_query(struct sysctl_oid *oid __unused, void *arg __unused,
                    int which, struct sysctl_req *req)
{
    struct yoga_bt_state state = {0};
    yoga_bt_read_state(&state);
    uint32_t host[8];
    yoga_bt_host(host);
    state.observations = host[0];
    state.listener_events = __atomic_load_n(launch_results + ListenerEvent, __ATOMIC_RELAXED);
    if (which == BT_UNSUPPORTED) state.error = ENOTSUP;
    int error = SYSCTL_OUT(req, &state, sizeof(state));
    if (req->oldptr) {
        yoga_bt_mark(which);
        if (error || (state.error && state.error != EAGAIN))
            yoga_bt_error(1, error ? error : (int)state.error, 0);
        else if (!state.error && (which == BT_BOOT || which == BT_INIT))
            yoga_bt_mark(5);
    }
    return error;
}
#define BT_QUERY(name, which, bit) \
    SYSCTL_OID_MANUAL(_kern, OID_AUTO, name, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, \
                      NULL, which, bt_query, "S,yoga_bt_state", "Yoga H4 bootstrap status");
YOGA_BT_QUERIES(BT_QUERY)
#undef BT_QUERY

// A root-only numeric report from the signed helper or /var/diag.
// Neither UART nor launchd commands can be issued through this OID.
void yoga_bt_xpc(uint32_t *out)
{
    for (unsigned i=JobCount; i<ReportCount; ++i)
        out[i-JobCount] = __atomic_load_n(launch_results+i, __ATOMIC_RELAXED);
}
void yoga_bt_launch(uint32_t *out)
{
    for (unsigned i=0; i<JobCount; ++i)
        out[i] = __atomic_load_n(launch_results+i, __ATOMIC_RELAXED);
}
static int bt_launch_result(struct sysctl_oid *oid __unused, void *arg __unused,
                           int which __unused, struct sysctl_req *req)
{
    uint32_t word;
    if (req->newlen != sizeof(word)) return EINVAL;
    int rc = SYSCTL_IN(req, &word, sizeof(word));
    if (rc) return rc;
    unsigned step = word >> 24;
    if (step == YOGA_DIAG_STEP) {
        __atomic_store_n(&last_diag, word & 0xffffffu, __ATOMIC_RELAXED);
        return 0;
    }
    if (step == YOGA_BT_OBSERVE_STEP) {
        // Userspace supplies only the upper 14 observation bits. Never
        // permit an observation to mark hardware progress or job success.
        if (word & 0xffc000u) return EINVAL;
        yoga_bt_observe((word & 0x3fffu) << BtBeforeShift);
        return 0;
    }
    if (step >= ReportCount) return EINVAL;
    if (step == ListenerEvent || step == PeerEvent) {
        unsigned event = word & 0xffffffu;
        if (!event || event > UnexpectedObject) return EINVAL;
        uint32_t *slot = launch_results + step;
        uint32_t last = __atomic_load_n(slot, __ATOMIC_RELAXED);
        uint32_t next;
        do {
            uint32_t count = last >> 16;
            if (count < 65535) ++count;
            next = (count << 16) | (last & 0xff00u) | (1u << (event + 7)) | event;
        } while (!__atomic_compare_exchange_n(slot, &last, next, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
        if (step == ListenerEvent) yoga_bt_mark(BT_LISTENER_ERROR);
        return 0;
    }
    __atomic_store_n(launch_results+step, word & 0xffffffu, __ATOMIC_RELAXED);
    if (step < JobCount && (word & 65535u)) yoga_bt_error(6u+step, word & 65535u, 0);
    return 0;
}
SYSCTL_OID_MANUAL(_kern, OID_AUTO, yoga_bt_launch_result, CTLTYPE_INT | CTLFLAG_WR | CTLFLAG_LOCKED,
                  NULL, 0, bt_launch_result, "I", "Yoga Bluetooth job outcome");

void yoga_bt_register(void)
{
    struct sysctl_oid *nodes[] = {
#define BT_NODE(name, which, bit) &sysctl__kern_##name,
        YOGA_BT_QUERIES(BT_NODE)
#undef BT_NODE
    };
    for (size_t i = 0; i < sizeof(nodes)/sizeof(nodes[0]); ++i) {
        sysctl_register_oid(nodes[i]);
        // XNU writes back the assigned number after accepting the OID ABI.
        if (nodes[i]->oid_number == OID_AUTO) {
            yoga_bt_error(1, ENOENT, 0);
            return;
        }
    }
    sysctl_register_oid(&sysctl__kern_yoga_bt_launch_result);
    yoga_bt_mark(0);
}

// macOS arm64 64-bit termios ioctl & ABI constants
#define BT_TIOCGETA    0x40487413u
#define BT_TIOCSETA    0x80487414u
#define BT_TIOCSETAW   0x80487415u
#define BT_TIOCSETAF   0x80487416u
#define BT_TIOCEXCL    0x2000740du
#define BT_TIOCNXCL    0x2000740eu
#define BT_TIOCFLUSH   0x80047410u
#define BT_TIOCDRAIN   0x2000745eu
#define BT_TIOCOUTQ    0x40047473u
#define BT_TIOCMGET    0x4004746au
#define BT_TIOCMSET    0x8004746du
#define BT_TIOCMBIS    0x8004746cu
#define BT_TIOCMBIC    0x8004746bu
#define BT_TIOCSDTR    0x20007479u
#define BT_TIOCCDTR    0x20007478u
#define BT_FIONREAD    0x4004667fu
#define BT_FIONBIO     0x8004667eu
#define BT_FIOASYNC    0x8004667du
#define BT_IOSSIOSPEED 0x80085402u

struct bt_termios64 {
    uint64_t c_iflag;
    uint64_t c_oflag;
    uint64_t c_cflag;
    uint64_t c_lflag;
    uint8_t  c_cc[20];
    uint32_t pad;
    uint64_t c_ispeed;
    uint64_t c_ospeed;
};
_Static_assert(sizeof(struct bt_termios64) == 72, "macOS arm64 termios64 ABI");

static lck_grp_t *g_tty_grp;
static lck_mtx_t g_tty_lock;
static bool g_tty_inited;

static struct {
    void (*wake_cb)(void *);
    void (*open_cb)(void *, uint32_t);
    void (*log_cb)(void *, const char *, ...);
    void *cb_ctx;

    int major;
    void *node;
    bool open;
    bool closing;
    bool rsel_used;
    bool wsel_used;
    struct selinfo rsel;
    struct selinfo wsel;
    struct bt_termios64 termios;
    uint32_t speed;

    uint8_t rx[X1E_BT_TTY_FIFO_SIZE];
    uint32_t rx_head;
    uint32_t rx_len;

    uint8_t tx[X1E_BT_TTY_FIFO_SIZE];
    uint32_t tx_head;
    uint32_t tx_len;

    int boot_state; // -1 pending, 0 ready, >0 errno
    uint32_t open_gen;
    uint64_t opens;
    uint64_t closes;
    uint64_t rx_pushed;
    uint64_t rx_dropped;
    uint64_t tx_popped;
    uint64_t ioctls;
    uint32_t last_unknown_ioctl;
} g_tty = {
    .major = -1,
    .speed = 3200000u,
    .boot_state = -1,
};

static void tty_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void tty_log(const char *fmt, ...)
{
    if (!g_tty.log_cb)
        return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_tty.log_cb(g_tty.cb_ctx, "%s", buf);
}

static void tty_kick_worker(void)
{
    if (g_tty.wake_cb)
        g_tty.wake_cb(g_tty.cb_ctx);
}

static void tty_termios_default(void)
{
    memset(&g_tty.termios, 0, sizeof(g_tty.termios));
    // 8N1, CREAD, RTS/CTS
    g_tty.termios.c_cflag = 0x300u | 0x800u | 0x8000u | 0x10000u | 0x20000u;
    g_tty.termios.c_ispeed = g_tty.speed;
    g_tty.termios.c_ospeed = g_tty.speed;
}

static void tty_fifo_put(uint8_t *fifo, uint32_t head, uint32_t *len, const uint8_t *src, uint32_t n)
{
    uint32_t cur = *len;
    uint32_t at = (head + cur) % X1E_BT_TTY_FIFO_SIZE;
    uint32_t first = X1E_BT_TTY_FIFO_SIZE - at;
    if (first > n)
        first = n;
    memcpy(fifo + at, src, first);
    if (n > first)
        memcpy(fifo, src + first, n - first);
    __atomic_store_n(len, cur + n, __ATOMIC_RELEASE);
}

static void tty_fifo_get(const uint8_t *fifo, uint32_t *head, uint32_t *len, uint8_t *dst, uint32_t n)
{
    uint32_t cur = *len;
    uint32_t first = X1E_BT_TTY_FIFO_SIZE - *head;
    if (first > n)
        first = n;
    memcpy(dst, fifo + *head, first);
    if (n > first)
        memcpy(dst + first, fifo, n - first);
    *head = (*head + n) % X1E_BT_TTY_FIFO_SIZE;
    __atomic_store_n(len, cur - n, __ATOMIC_RELEASE);
}

// Called with g_tty_lock held
static void tty_wake_readers_locked(void)
{
    wakeup(&g_tty.rx_len);
    if (g_tty.rsel_used) {
        g_tty.rsel_used = false;
        selwakeup(&g_tty.rsel);
    }
}

static void tty_wake_writers_locked(void)
{
    wakeup(&g_tty.tx_len);
    if (g_tty.wsel_used) {
        g_tty.wsel_used = false;
        selwakeup(&g_tty.wsel);
    }
}

static int tty_io_status_locked(void)
{
    if (!g_tty.open || g_tty.closing)
        return ENXIO;
    if (g_tty.boot_state < 0)
        return EAGAIN;
    return g_tty.boot_state ? EIO : 0;
}

static int bt_tty_open(dev_t dev __unused, int flags __unused, int devtype __unused, struct proc *p)
{
    yoga_bt_mark(6);
    lck_mtx_lock(&g_tty_lock);
    if (g_tty.open) {
        lck_mtx_unlock(&g_tty_lock);
        yoga_bt_error(2, EBUSY, 0);
        return EBUSY;
    }
    g_tty.open = true;
    g_tty.closing = false;
    g_tty.rx_head = 0;
    g_tty.rx_len = 0;
    g_tty.tx_head = 0;
    __atomic_store_n(&g_tty.tx_len, 0u, __ATOMIC_RELEASE);
    tty_termios_default();

    int error = 0;
    struct timespec timeout = {30, 0};
    if (g_tty.boot_state < 0)
        error = msleep(&g_tty.boot_state, &g_tty_lock, PZERO | PCATCH, "x1ebtopen", &timeout);

    int boot = g_tty.boot_state;
    if (error == EWOULDBLOCK) error = ETIMEDOUT;
    if (!error && boot != 0) error = boot > 0 ? boot : EAGAIN;
    if (error) {
        g_tty.open = false;
        lck_mtx_unlock(&g_tty_lock);
        yoga_bt_error(2, error, 0);
        tty_log("tty: open failed pid=%d boot=%d err=%d\n", p ? proc_pid(p) : -1, boot, error);
        return error;
    }

    uint32_t gen = ++g_tty.open_gen;
    yoga_bt_mark(7);
    g_tty.opens++;
    lck_mtx_unlock(&g_tty_lock);

    tty_log("tty: open /dev/" BT_TTY_NAME " pid=%d gen=%u\n", p ? proc_pid(p) : -1, gen);
    if (g_tty.open_cb)
        g_tty.open_cb(g_tty.cb_ctx, gen);
    tty_kick_worker();
    return 0;
}

static int bt_tty_close(dev_t dev __unused, int flags __unused, int devtype __unused, struct proc *p)
{
    yoga_bt_mark(8);
    lck_mtx_lock(&g_tty_lock);
    g_tty.closing = true;
    tty_wake_readers_locked();
    tty_wake_writers_locked();
    g_tty.open = false;
    g_tty.closing = false;
    g_tty.rx_head = 0;
    g_tty.rx_len = 0;
    g_tty.tx_head = 0;
    __atomic_store_n(&g_tty.tx_len, 0u, __ATOMIC_RELEASE);
    g_tty.closes++;
    lck_mtx_unlock(&g_tty_lock);

    tty_log("tty: close /dev/" BT_TTY_NAME " pid=%d\n", p ? proc_pid(p) : -1);
    tty_kick_worker();
    return 0;
}

static int bt_tty_read(dev_t dev __unused, struct uio *uio, int ioflag)
{
    yoga_bt_mark(10);
    uint8_t chunk[512];
    int error = 0;

    lck_mtx_lock(&g_tty_lock);
    while (!g_tty.rx_len) {
        error = tty_io_status_locked();
        if (error && error != EAGAIN)
            break;
        if (ioflag & BT_IO_NDELAY) {
            error = EAGAIN;
            break;
        }
        error = msleep(&g_tty.rx_len, &g_tty_lock, PZERO | PCATCH, "x1ebtread", NULL);
        if (error)
            break;
    }
    if (error) {
        lck_mtx_unlock(&g_tty_lock);
        if (error != EAGAIN) yoga_bt_error(4, error, 0);
        return error;
    }

    bool taken = false;
    while (g_tty.rx_len && uio_resid(uio) > 0) {
        user_ssize_t resid = uio_resid(uio);
        uint32_t avail = g_tty.rx_len < sizeof(chunk) ? g_tty.rx_len : (uint32_t)sizeof(chunk);
        uint32_t n = (user_ssize_t)avail < resid ? avail : (uint32_t)resid;
        tty_fifo_get(g_tty.rx, &g_tty.rx_head, &g_tty.rx_len, chunk, n);
        taken = true;
        lck_mtx_unlock(&g_tty_lock);
        error = uiomove((const char *)chunk, (int)n, uio);
        lck_mtx_lock(&g_tty_lock);
        if (error)
            break;
    }
    lck_mtx_unlock(&g_tty_lock);

    if (taken)
        tty_kick_worker();
    yoga_bt_error(4, error, 0);
    return error;
}

static int bt_tty_write(dev_t dev __unused, struct uio *uio, int ioflag)
{
    yoga_bt_mark(11);
    uint8_t chunk[512];
    int error = 0;

    while (uio_resid(uio) > 0 && !error) {
        user_ssize_t resid = uio_resid(uio);
        uint32_t n = resid < (user_ssize_t)sizeof(chunk) ? (uint32_t)resid : (uint32_t)sizeof(chunk);

        lck_mtx_lock(&g_tty_lock);
        while (!(error = tty_io_status_locked()) && n > X1E_BT_TTY_FIFO_SIZE - g_tty.tx_len) {
            if (ioflag & BT_IO_NDELAY) {
                error = EAGAIN;
                break;
            }
            error = msleep(&g_tty.tx_len, &g_tty_lock, PZERO | PCATCH, "x1ebtwrite", NULL);
            if (error)
                break;
        }
        lck_mtx_unlock(&g_tty_lock);
        if (error)
            break;

        error = uiomove((char *)chunk, (int)n, uio);
        if (error)
            break;

        lck_mtx_lock(&g_tty_lock);
        error = tty_io_status_locked();
        if (!error && n > X1E_BT_TTY_FIFO_SIZE - g_tty.tx_len)
            error = EIO;
        if (!error)
            tty_fifo_put(g_tty.tx, g_tty.tx_head, &g_tty.tx_len, chunk, n);
        lck_mtx_unlock(&g_tty_lock);

        if (!error)
            tty_kick_worker();
    }
    if (error != EAGAIN) yoga_bt_error(5, error, 0);
    return error;
}

static int bt_tty_select(dev_t dev __unused, int which, void *wql, struct proc *p)
{
    int ready = 0;
    lck_mtx_lock(&g_tty_lock);
    int status = tty_io_status_locked();
    if (which == FREAD) {
        if (g_tty.rx_len || (status && status != EAGAIN)) {
            ready = 1;
        } else {
            g_tty.rsel_used = true;
            selrecord(p, &g_tty.rsel, wql);
        }
    } else if (which == FWRITE) {
        if (g_tty.tx_len < X1E_BT_TTY_FIFO_SIZE || (status && status != EAGAIN)) {
            ready = 1;
        } else {
            g_tty.wsel_used = true;
            selrecord(p, &g_tty.wsel, wql);
        }
    }
    lck_mtx_unlock(&g_tty_lock);
    return ready;
}

static int bt_tty_ioctl(dev_t dev __unused, u_long cmd, caddr_t data, int fflag __unused, struct proc *p __unused)
{
    yoga_bt_mark(9);
    int error = 0;
    bool unknown = false;
    uint32_t ucmd = (uint32_t)cmd;

    lck_mtx_lock(&g_tty_lock);
    g_tty.ioctls++;
    switch (ucmd) {
    case BT_TIOCGETA:
        memcpy(data, &g_tty.termios, sizeof(g_tty.termios));
        break;
    case BT_TIOCSETA:
    case BT_TIOCSETAW:
    case BT_TIOCSETAF: {
        struct bt_termios64 settings;
        memcpy(&settings, data, sizeof(settings));
        // UART14 is switched by the loader. A TTY client cannot retune it.
        // POSIX zero input speed inherits the output rate.
        if (!settings.c_ispeed) settings.c_ispeed = settings.c_ospeed;
        if (settings.c_ispeed != g_tty.speed || settings.c_ospeed != g_tty.speed)
            error = EINVAL;
        else
            g_tty.termios = settings;
        break;
    }
    case BT_IOSSIOSPEED: {
        uint64_t req_speed = 0;
        memcpy(&req_speed, data, sizeof(req_speed));
        if (req_speed != g_tty.speed) { error = EINVAL; break; }
        g_tty.termios.c_ispeed = req_speed;
        g_tty.termios.c_ospeed = req_speed;
        break;
    }
    case BT_TIOCFLUSH: {
        int what = 0;
        memcpy(&what, data, sizeof(what));
        if (!what || (what & FREAD)) {
            g_tty.rx_head = 0;
            g_tty.rx_len = 0;
        }
        if (!what || (what & FWRITE)) {
            g_tty.tx_head = 0;
            __atomic_store_n(&g_tty.tx_len, 0u, __ATOMIC_RELEASE);
            tty_wake_writers_locked();
        }
        break;
    }
    case BT_TIOCOUTQ: {
        int n = (int)g_tty.tx_len;
        memcpy(data, &n, sizeof(n));
        break;
    }
    case BT_FIONREAD: {
        int n = (int)g_tty.rx_len;
        memcpy(data, &n, sizeof(n));
        break;
    }
    case BT_TIOCMGET: {
        error = ENOTTY;
        break;
    }
    case BT_TIOCDRAIN: {
        struct timespec timeout = {1, 0};
        while (g_tty.tx_len && !error && !tty_io_status_locked())
            error = msleep(&g_tty.tx_len, &g_tty_lock, PZERO | PCATCH, "x1ebtdrain", &timeout);
        if (error == EWOULDBLOCK)
            error = ETIMEDOUT;
        break;
    }
    case BT_TIOCEXCL: // Only one open is permitted.
    case BT_FIONBIO: // VFS supplies the nonblocking flag with each I/O.
        break;
    default:
        g_tty.last_unknown_ioctl = ucmd;
        unknown = true;
        error = ENOTTY;
        break;
    }
    lck_mtx_unlock(&g_tty_lock);

    if (unknown)
        tty_log("tty: unknown ioctl %#x\n", ucmd);
    yoga_bt_error(3, error, ucmd);
    return error;
}

static int bt_eno_stop(struct tty *tp __unused, int rw __unused) { return ENODEV; }
static int bt_eno_reset(int uban __unused) { return ENODEV; }
static int bt_eno_mmap(void) { return -1; }
static void bt_eno_strat(struct buf *bp __unused) {}
static int bt_eno_rsvd(void) { return ENODEV; }

static const struct cdevsw g_bt_cdevsw = {
    .d_open = bt_tty_open,
    .d_close = bt_tty_close,
    .d_read = bt_tty_read,
    .d_write = bt_tty_write,
    .d_ioctl = bt_tty_ioctl,
    .d_stop = (stop_fcn_t *)bt_eno_stop,
    .d_reset = (reset_fcn_t *)bt_eno_reset,
    .d_ttys = NULL,
    .d_select = bt_tty_select,
    .d_mmap = (mmap_fcn_t *)bt_eno_mmap,
    .d_strategy = (strategy_fcn_t *)bt_eno_strat,
    .d_reserved_1 = (rsvd_fcn_t *)bt_eno_rsvd,
    .d_reserved_2 = (rsvd_fcn_t *)bt_eno_rsvd,
    .d_type = 0,
};

static bool tty_make_node_once(void)
{
    lck_mtx_lock(&g_tty_lock);
    if (g_tty.major < 0) {
        g_tty.major = cdevsw_add(-1, &g_bt_cdevsw);
        if (g_tty.major >= 0 && cdevsw_setkqueueok(g_tty.major, &g_bt_cdevsw, 0) < 0) {
            (void)cdevsw_remove(g_tty.major, &g_bt_cdevsw);
            g_tty.major = -1;
        }
    }
    if (g_tty.major >= 0 && !g_tty.node)
        g_tty.node = devfs_make_node(makedev(g_tty.major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0600, BT_TTY_NAME);
    bool made = (g_tty.node != NULL);
    if (!made && g_tty.major >= 0) {
        (void)cdevsw_remove(g_tty.major, &g_bt_cdevsw);
        g_tty.major = -1;
    }
    lck_mtx_unlock(&g_tty_lock);
    return made;
}

int x1e_bt_tty_init(void (*wake_cb)(void *ctx),
                    void (*open_cb)(void *ctx, uint32_t open_gen),
                    void (*log_cb)(void *ctx, const char *fmt, ...),
                    void *ctx)
{
    if (!__atomic_load_n(&g_tty_inited, __ATOMIC_ACQUIRE)) {
        g_tty_grp = lck_grp_alloc_init("x1e.bt.tty", LCK_GRP_ATTR_NULL);
        if (!g_tty_grp) return ENOMEM;
        lck_mtx_init(&g_tty_lock, g_tty_grp, LCK_ATTR_NULL);
        __atomic_store_n(&g_tty_inited, true, __ATOMIC_RELEASE);
    }

    lck_mtx_lock(&g_tty_lock);
    g_tty.wake_cb = wake_cb;
    g_tty.open_cb = open_cb;
    g_tty.log_cb = log_cb;
    g_tty.cb_ctx = ctx;
    lck_mtx_unlock(&g_tty_lock);

    return tty_make_node_once() ? 0 : ENXIO;
}

void x1e_bt_tty_set_ready(int err_errno, uint32_t baud)
{
    if (!g_tty_inited)
        return;
    lck_mtx_lock(&g_tty_lock);
    g_tty.boot_state = err_errno;
    if (baud)
        g_tty.speed = baud;
    wakeup(&g_tty.boot_state);
    tty_wake_readers_locked();
    tty_wake_writers_locked();
    lck_mtx_unlock(&g_tty_lock);
}

bool x1e_bt_tty_is_open(void)
{
    if (!g_tty_inited)
        return false;
    lck_mtx_lock(&g_tty_lock);
    bool open = g_tty.open && !g_tty.closing;
    lck_mtx_unlock(&g_tty_lock);
    return open;
}

uint32_t x1e_bt_tty_open_gen(void)
{
    if (!g_tty_inited)
        return 0;
    lck_mtx_lock(&g_tty_lock);
    uint32_t gen = g_tty.open_gen;
    lck_mtx_unlock(&g_tty_lock);
    return gen;
}

size_t x1e_bt_tty_rx_space(void)
{
    if (!g_tty_inited)
        return 0;
    lck_mtx_lock(&g_tty_lock);
    size_t sp = (g_tty.open && !g_tty.closing && !g_tty.boot_state)
                    ? (X1E_BT_TTY_FIFO_SIZE - g_tty.rx_len)
                    : 0u;
    lck_mtx_unlock(&g_tty_lock);
    return sp;
}

size_t x1e_bt_tty_rx_push(const uint8_t *data, size_t len)
{
    if (!g_tty_inited || !data || !len)
        return 0;
    lck_mtx_lock(&g_tty_lock);
    if (!g_tty.open || g_tty.closing || g_tty.boot_state) {
        g_tty.rx_dropped += len;
        lck_mtx_unlock(&g_tty_lock);
        return 0;
    }
    uint32_t avail = X1E_BT_TTY_FIFO_SIZE - g_tty.rx_len;
    uint32_t n = (uint32_t)(len < avail ? len : avail);
    if (n) {
        tty_fifo_put(g_tty.rx, g_tty.rx_head, &g_tty.rx_len, data, n);
        g_tty.rx_pushed += n;
        tty_wake_readers_locked();
    }
    lck_mtx_unlock(&g_tty_lock);
    return n;
}

size_t x1e_bt_tty_tx_pending(void)
{
    // 无锁原子读：worker 线程在 assert_wait_timeout() 与 thread_block() 之间会调用此函数，
    // 若获取 lck_mtx_lock 可能再次进入 waitq 触发 "thread already waiting" panic。
    if (!__atomic_load_n(&g_tty_inited, __ATOMIC_ACQUIRE))
        return 0;
    return __atomic_load_n(&g_tty.tx_len, __ATOMIC_ACQUIRE);
}

size_t x1e_bt_tty_tx_pop(uint8_t *out, size_t max_len)
{
    if (!g_tty_inited || !out || !max_len)
        return 0;
    lck_mtx_lock(&g_tty_lock);
    uint32_t n = (uint32_t)(g_tty.tx_len < max_len ? g_tty.tx_len : max_len);
    if (n) {
        tty_fifo_get(g_tty.tx, &g_tty.tx_head, &g_tty.tx_len, out, n);
        g_tty.tx_popped += n;
        tty_wake_writers_locked();
    }
    lck_mtx_unlock(&g_tty_lock);
    return n;
}

void x1e_bt_tty_get_stats(struct x1e_bt_tty_stats *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    if (!g_tty_inited)
        return;
    lck_mtx_lock(&g_tty_lock);
    out->node_created = (g_tty.node != NULL);
    out->is_open = g_tty.open;
    out->boot_state = g_tty.boot_state;
    out->open_gen = g_tty.open_gen;
    out->speed = g_tty.speed;
    out->rx_len = g_tty.rx_len;
    out->tx_len = g_tty.tx_len;
    out->opens = g_tty.opens;
    out->closes = g_tty.closes;
    out->rx_pushed = g_tty.rx_pushed;
    out->rx_dropped = g_tty.rx_dropped;
    out->tx_popped = g_tty.tx_popped;
    out->ioctls = g_tty.ioctls;
    out->last_unknown_ioctl = g_tty.last_unknown_ioctl;
    lck_mtx_unlock(&g_tty_lock);
}
