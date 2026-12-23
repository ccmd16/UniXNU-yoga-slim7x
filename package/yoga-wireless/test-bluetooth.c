// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic H4, QCA ROM and GCC/SE register fixtures. No radio or firmware required.
#include "X1EGeniUart.h"
#include "X1EQcaBt.h"
#include "YogaBtH4.h"
#include "YogaBtBootstrap.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t gcc[X1E_GCC_SIZE / 4], se[X1E_UART14_SIZE / 4], writes;
static uint64_t ticks;
static bool owned = true, stuck_rx, stuck_mode, stuck_cancel, loop;
static unsigned flip, reads, cancellations, count;
static uint8_t echo[16];
static bool owns_se(void *ctx) { (void)ctx; return owned; }
static uint32_t read_se(void *ctx, uint32_t off)
{
    (void)ctx;
    assert(!(off & 3) && off < sizeof(se));
    if (off == X1E_GENI_RX_FIFO) {
        uint32_t *wc = &se[X1E_GENI_RX_FIFO_STATUS / 4];
        assert(*wc && *wc <= 64);
        ++reads;
        if (!stuck_rx) --*wc;
        if (loop) return echo[count - *wc - 1];
    }
    return se[off / 4];
}
static void write_se(void *ctx, uint32_t off, uint32_t value)
{
    (void)ctx;
    ++writes;
    assert(!(off & 3) && off < sizeof(se) && (off < 0xc00 || off >= 0xe00));
    assert(!se[X1E_GENI_GSI_EVENT_EN / 4] && !(se[X1E_GENI_DMA_DEBUG_REG0 / 4] & 3u));
    if (off == X1E_GENI_DMA_MODE_EN && stuck_mode) return;
    if (off == X1E_GENI_S_CMD_CTRL) {
        assert(value == 4 && !(se[X1E_GENI_DMA_MODE_EN / 4] & 1u));
        ++cancellations;
        if (!stuck_cancel) se[X1E_GENI_STATUS / 4] &= ~0x1000u;
    }
    if (off == X1E_GENI_M_IRQ_CLEAR) se[X1E_GENI_M_IRQ_STATUS / 4] &= ~value;
    if (off == X1E_GENI_TX_FIFO && loop) {
        assert(se[X1E_UART_LOOPBACK_CFG / 4] == 3 && count <= 12);
        for (unsigned i = 0; i < 4; ++i) echo[count++] = (uint8_t)(value >> (8*i));
        se[X1E_GENI_RX_FIFO_STATUS / 4] += 4;
        if (count == sizeof(echo)) se[X1E_GENI_M_IRQ_STATUS / 4] = 0x41;
    }
    se[off / 4] = value;
}
static uint32_t read_gcc(void *ctx, uint32_t off)
{
    (void)ctx;
    assert(!(off & 3) && off < sizeof(gcc));
    return gcc[off / 4];
}
static void write_gcc(void *ctx, uint32_t off, uint32_t value)
{
    (void)ctx;
    assert(!(off & 3) && (off == X1E_GCC_VOTE2 ||
           (off >= X1E_GCC_RCGR_S6 && off <= X1E_GCC_RCGR_S6 + 20)));
    gcc[off / 4] = off == X1E_GCC_RCGR_S6 ? 0 : value;
}
static void delay(void *ctx, uint32_t t)
{
    (void)ctx;
    ticks += t;
    if (flip) { ++se[flip / 4]; flip = 0; }
}
static uint64_t now(void *ctx) { (void)ctx; return ticks; }
static void engine(void)
{
    static struct x1e_geni_uart u;
    const struct x1e_geni_uart_io io = {NULL, read_se, write_se, read_gcc, write_gcc, delay, now, owns_se};
    const unsigned version = 0x20050000u;
    assert(x1e_bt_disabled(0, 2) && x1e_bt_disabled(512, 0));
    assert(!x1e_bt_disabled(512, 2) && !x1e_bt_disabled(0, 1));
    assert(!x1e_bt_disabled(4, 0) && !x1e_bt_disabled(0, UINT32_MAX));
    gcc[X1E_GCC_VOTE2 / 4] = UINT32_MAX;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -EIO);
    gcc[X1E_GCC_VOTE2 / 4] = 0x123;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -ENXIO);
    assert(gcc[X1E_GCC_VOTE2 / 4] == (0x123 | X1E_GCC_QUP1_SE6_VOTES));
    assert(u.reject == X1E_PROTOCOL);
    se[X1E_GENI_FW_REVISION_RO / 4] = 0x205;
    se[X1E_GENI_HW_PARAM_0 / 4] = se[X1E_GENI_HW_PARAM_1 / 4] = 0x20100000;
    assert(x1e_geni_uart_init(&u, &io, 0x20040000u, 115200) == -ENXIO && u.reject == X1E_VERSION);
    assert(x1e_geni_uart_init(&u, &io, UINT32_MAX, 115200) == -ENXIO && u.reject == X1E_VERSION);
    owned = false;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -EBUSY && u.reject == X1E_OWNER);
    owned = true;
    const struct { unsigned off, value, reason; int error; } bad[] = {
        {X1E_GENI_STATUS, 1, X1E_TX, EBUSY},
        {X1E_GENI_STATUS, 0x1000, X1E_RX, EBUSY},
        {X1E_GENI_IF_DISABLE_RO, 1, X1E_FIFO, ENXIO},
        {X1E_GENI_TX_FIFO_STATUS, 1, X1E_TX, EBUSY},
        {X1E_GENI_RX_FIFO_STATUS, 17, X1E_MMIO, EIO},
        {X1E_GENI_GSI_EVENT_EN, 8, X1E_GSI, EBUSY},
        {X1E_GENI_DMA_DEBUG_REG0, 1, X1E_DMA, EBUSY},
        {X1E_GENI_DMA_DEBUG_REG0, 2, X1E_DMA, EBUSY},
        {X1E_GENI_DMA_DEBUG_REG0, UINT32_MAX, X1E_MMIO, EIO},
        {X1E_GENI_DMA_MODE_EN, UINT32_MAX, X1E_MMIO, EIO}
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        se[bad[i].off / 4] = bad[i].value;
        assert(x1e_geni_uart_init(&u, &io, version, 115200) == -bad[i].error);
        assert(u.reject == bad[i].reason);
        se[bad[i].off / 4] = 0;
    }
    flip = X1E_GENI_RX_FIFO_STATUS;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -EBUSY && u.reject == X1E_CHANGED);
    se[X1E_GENI_STATUS / 4] = 0x1000;
    se[X1E_GENI_S_CMD0 / 4] = 1u << 27;
    se[X1E_GENI_SE_IRQ_EN / 4] = 8;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -EBUSY && u.reject == X1E_RX);
    se[X1E_GENI_SE_IRQ_EN / 4] = 0;
    se[X1E_GENI_DMA_MODE_EN / 4] = 1;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -EBUSY && u.reject == X1E_DMA);
    se[X1E_GENI_DMA_MODE_EN / 4] = 0;
    flip = X1E_GENI_DMA_DEBUG_REG0;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -EBUSY && u.reject == X1E_DMA);
    se[X1E_GENI_DMA_DEBUG_REG0 / 4] = 0;
    assert(x1e_geni_uart_stop(&u) == -EBUSY);
    assert(!writes && !reads);
    stuck_cancel = true;
    const uint64_t start = ticks;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -ETIMEDOUT && u.reject == X1E_CANCEL);
    assert(writes == 1 && !reads && cancellations == 1 && ticks - start == 10100);
    stuck_cancel = false;
    se[X1E_GENI_RX_FIFO_STATUS / 4] = 3;
    assert(!x1e_geni_uart_init(&u, &io, version, 115200));
    assert(cancellations == 2 && reads == 3 && !u.rx_bytes && !u.rx_head && !u.reject);
    assert(u.status == 0x1000 && u.dma == 0x08000000 && u.fifo == 0x10100003);
    assert(se[X1E_GENI_SER_M_CLK_CFG / 4] == 0x41);
    assert(!x1e_geni_uart_set_baud(&u, 3200000));
    assert(se[X1E_GENI_SER_M_CLK_CFG / 4] == 0x11);
    assert(gcc[(X1E_GCC_RCGR_S6 + 8) / 4] == 64);
    assert(x1e_geni_uart_set_baud(&u, 3000000) == -EINVAL);
    assert(x1e_geni_uart_loopback_test(&u) == -ETIMEDOUT);
    loop = true;
    assert(!x1e_geni_uart_loopback_test(&u) && count == 16);
    loop = false;
    se[X1E_GENI_RX_FIFO_STATUS / 4] = UINT32_MAX;
    assert(!x1e_geni_uart_poll_rx(&u) && u.rx_overflows == 1);
    se[X1E_GENI_DMA_DEBUG_REG0 / 4] = 2;
    const unsigned before = writes;
    assert(x1e_geni_uart_stop(&u) == -EBUSY && writes == before);
    se[X1E_GENI_DMA_DEBUG_REG0 / 4] = 0;
    assert(!x1e_geni_uart_stop(&u));
    se[X1E_GENI_RX_FIFO_STATUS / 4] = 2;
    stuck_rx = true;
    reads = 0;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -EIO && u.reject == X1E_DRAIN);
    assert(reads == 2);
    stuck_rx = false;
    se[X1E_GENI_RX_FIFO_STATUS / 4] = 0;
    se[X1E_GENI_DMA_MODE_EN / 4] = 1;
    stuck_mode = true;
    assert(x1e_geni_uart_init(&u, &io, 0x30020001, 115200) == -EIO && u.reject == X1E_MODE);
    stuck_mode = false;
    assert(!x1e_geni_uart_init(&u, &io, 0x30020001, 115200));
    assert(u.dma == 0x10000 && !se[X1E_GENI_DMA_MODE_EN / 4] && u.oversampling == 16);
    se[X1E_GENI_HW_PARAM_0 / 4] = se[X1E_GENI_HW_PARAM_1 / 4] = 0x20400000;
    assert(x1e_geni_uart_init(&u, &io, 0x30090000, 115200) == -ENXIO && u.reject == X1E_FIFO);
    assert(!x1e_geni_uart_init(&u, &io, 0x300a0000, 115200) && u.fifo == 0x40400000);
    assert(se[X1E_GENI_RX_RFR_WATERMARK / 4] == 60);
}

static bool transmit;
static unsigned emitted;
static uint8_t frame[32];
static int emit(void *ctx, bool tx, const uint8_t *bytes, size_t n)
{
    (void)ctx;
    assert(n <= sizeof(frame));
    ++emitted;
    transmit = tx;
    memcpy(frame, bytes, n);
    return 0;
}
static void framing(void)
{
    struct yoga_h4 h = {0};
    const uint8_t command[] = {1, 3, 12, 0};
    const uint8_t vendor[] = {1, 0, 0xfc, 1, 0x1e};
    const uint8_t rx[] = {0xfd, 4, 14, 4, 1, 3, 12, 0};
    const uint8_t acl[] = {2, 1, 0, 3, 0, 0xfc, 0xfd, 0xfe};
    const uint8_t bad[] = {2, 0, 0, 1, 16};
    for (size_t i = 0; i < sizeof(command); ++i)
        assert(!yoga_h4_feed(&h, true, command+i, 1, emit, NULL));
    assert(emitted == 1 && transmit && !memcmp(frame, command, sizeof(command)));
    assert(!yoga_h4_feed(&h, true, vendor, sizeof(vendor), emit, NULL));
    assert(emitted == 2 && !transmit && frame[6] == 1);
    assert(!yoga_h4_feed(&h, false, rx, sizeof(rx), emit, NULL));
    assert(emitted == 4 && !transmit && !memcmp(frame, rx+1, sizeof(rx)-1));
    assert(!yoga_h4_feed(&h, false, acl, sizeof(acl), emit, NULL));
    assert(emitted == 5 && !memcmp(frame, acl, sizeof(acl)));
    assert(yoga_h4_feed(&h, false, bad, sizeof(bad), emit, NULL) == -EMSGSIZE);
}

static const uint8_t address[] = {2, 0, 1, 2, 3, 4};
static uint8_t patch[300] = {1, 40, 1, [14]=3, [19]=2};
static uint8_t nvm[32] = {2, 28, [4]=17, [6]=3, [16]=0x80, [19]=27, [21]=1, [31]=1};
static uint8_t reply[64];
static unsigned remaining, cursor, segments;
enum scenario { Good, BadRom, BadBoard, LostSpeed, BadStatus, WrongAddress, NoReply, Missing };
static enum scenario scenario;
static int send_packet(void *ctx, const uint8_t *p, size_t n, uint32_t timeout)
{
    (void)ctx; (void)timeout;
    assert(n >= 4 && p[0] == 1 && n == (size_t)p[3]+4 && remaining == 0);
    memset(reply, 0, sizeof(reply));
    reply[0] = 4; reply[1] = 14; reply[3] = 1;
    reply[4] = p[1]; reply[5] = p[2];
    cursor = 0;
    if (scenario == NoReply) return 0;
    unsigned len = 4;
    switch (p[1] | (p[2] << 8)) {
    case 0xfc00:
        reply[7] = p[4]; len = 5;
        switch (p[4]) {
        case 0x19:
            len = 18; reply[9] = 0x21; reply[16] = scenario == BadRom ? 3 : 2;
            reply[20] = 0x40;
            break;
        case 0x1e:
            assert(p[5] + 6u == n);
            if (++segments == 1) return 0;
            if (scenario == BadStatus) reply[6] = 1;
            if (segments == 3) assert(!p[6+16] && p[6+17] == 17 && !p[6+31]);
            break;
        case 0x23: len = 8; reply[9] = 1; reply[10] = scenario == BadBoard ? 0 : 0x12; break;
        case 0x20: len = 7; reply[8] = 1; reply[9] = 'A'; break;
        default: assert(0);
        }
        break;
    case 0xfc48: if (scenario == LostSpeed) return 0; break;
    case 0xfc14: assert(n == 10 && !memcmp(p+4, address, 6)); break;
    case 0x1009:
        len = 10;
        for (unsigned i = 0; i < 6; i++) reply[7+i] = address[5-i];
        if (scenario == WrongAddress) reply[7] ^= 1;
        break;
    case 0x1001: len = 12; reply[7] = 12; reply[11] = 29; break;
    case 0x1003: len = 12; break;
    case 0xfc17: case 0x0c03: break;
    default: assert(0);
    }
    reply[2] = (uint8_t)len;
    remaining = len + 3;
    return 0;
}
static size_t receive(void *ctx, uint8_t *out, size_t n, uint32_t timeout)
{
    (void)ctx; assert(n);
    if (!remaining) { ticks += timeout; return 0; }
    --remaining;
    *out = reply[cursor++];
    return 1;
}
static int rate(void *ctx, uint32_t baud) { (void)ctx; assert(baud == 3200000); return 0; }
static void flow(void *ctx, bool on) { (void)ctx; (void)on; }
static int firmware(void *ctx, const char *name, const uint8_t **bytes, size_t *size)
{
    (void)ctx;
    if (scenario == Missing) return -ENOENT;
    if (!strcmp(name, "hmtbtfw20.tlv")) { *bytes = patch; *size = sizeof(patch); }
    else { assert(!strcmp(name, "hmtnv20.b112")); *bytes = nvm; *size = sizeof(nvm); }
    return 0;
}
static void *allocate(void *ctx, size_t n) { (void)ctx; return malloc(n); }
static void release(void *ctx, void *p, size_t n) { (void)ctx; (void)n; free(p); }
static int simulate(enum scenario test)
{
    struct x1e_qca_bt_info info;
    const struct x1e_qca_bt_ops ops = {NULL, send_packet, receive, rate, flow, NULL,
                                       delay, now, firmware, allocate, release, NULL};
    segments = remaining = 0; scenario = test;
    int e = x1e_qca_bt_boot(&ops, 3200000, address, &info);
    if (!e) assert(info.rampatch_segs == 2 && info.nvm_segs == 1 && info.manufacturer == 29);
    return e;
}

static struct yoga_bt_state sample;
static int query_error, registry_error;
static unsigned attempts, retries, fallback, pending;
static int query(int which, struct yoga_bt_state *s)
{
    assert(which >= BT_BOOT && which <= BT_UNSUPPORTED);
    assert(!s->error && !s->manufacturer && !s->firmware[0]);
    ++attempts;
    *s = sample;
    if (attempts <= pending) s->error = EAGAIN;
    return query_error;
}
static int registry(struct yoga_bt_state *s)
{
    assert(!s->error && !s->manufacturer && !s->firmware[0]);
    ++fallback;
    *s = sample;
    return registry_error;
}
static void pause_retry(void) { ++retries; }
static int bootstrap(const char *id, const char *script)
{
    struct yoga_bt_state s;
    attempts = retries = fallback = 0;
    int e = yoga_bt_bootstrap(yoga_bt_script(id, script), &s, query, registry, pause_retry);
    if (!e) assert(s.manufacturer == 29 && !strcmp(s.firmware, "fixture"));
    return e;
}
static void scripts(void)
{
    const char *id = "RunBuiltinScript";
    assert(yoga_bt_script(id, "init") == BT_INIT && yoga_bt_script(id, "boot") == BT_BOOT);
    sample = (struct yoga_bt_state){0, 29, "fixture", 0, 0, 0};
    pending = 2;
    assert(!bootstrap(id, "boot") && attempts == 3 && retries == 2 && !fallback);
    pending = 150;
    assert(bootstrap(id, "init") == ETIMEDOUT && attempts == 150 && retries == 149);
    pending = 0;
    sample.error = EIO;
    assert(bootstrap(id, "boot") == EIO && attempts == 1 && !fallback);
    sample.error = 0;
    query_error = EPERM;
    assert(!bootstrap(id, "init") && fallback == 1);
    query_error = ENOENT;
    registry_error = EAGAIN;
    assert(bootstrap(id, "boot") == ETIMEDOUT && fallback == 150);
    assert(bootstrap(id, "deepsleep") == ENOTSUP && !fallback);
    query_error = registry_error = 0;
    assert(bootstrap(NULL, NULL) == ENOTSUP && bootstrap(id, NULL) == ENOTSUP);
    assert(bootstrap("RunCommand", "boot") == ENOTSUP && bootstrap(id, "BOOT") == ENOTSUP);
    sample.manufacturer = 0;
    assert(bootstrap(id, "boot") == EPROTO);
    sample.manufacturer = 29;
    memset(sample.firmware, 'a', sizeof(sample.firmware));
    assert(bootstrap(id, "boot") == EPROTO);
    sample.firmware[1] = '\n';
    sample.firmware[2] = 0;
    assert(bootstrap(id, "boot") == EPROTO);
}
static int accepted(void *ctx, bool tx, const uint8_t *p, size_t n)
{
    yoga_bt_frame(p, n, !tx && ctx != NULL);
    return 0;
}
static void host_trace(void)
{
    struct yoga_h4 parser = {0};
    uint32_t v[9] = {[8]=0x11223344}, previous[8];
    const uint8_t vendor[] = {1, 0x48, 0xfc, 0};
    assert(!yoga_h4_feed(&parser, true, vendor, sizeof(vendor), accepted, &parser));
    yoga_bt_host(v);
    assert(v[0] == (1u<<14) && v[7] == 0xfc48 && !v[3] && !v[4] && !v[5]);
    const uint8_t scan[] = {1,1,4,5,0x33,0x8b,0x9e,8,0, 1,0x0c,0x20,2,1,0};
    const uint8_t result[] = {4,15,4,12,1,1,4, 4,14,4,1,0x0c,0x20,0};
    assert(!yoga_h4_feed(&parser, true, scan, sizeof(scan), accepted, &parser));
    assert(!yoga_h4_feed(&parser, false, result, sizeof(result), accepted, NULL));
    yoga_bt_host(v);
    assert(v[0] == 0x7000 && v[3] == 0x200c && v[4] == 0x0e00200c && v[5] == 0x0f0c0401 && v[6] == 3);
    const uint8_t inquiry[18] = {4,2,15,1}, adv[15] = {4,0x3e,12,2,1};
    const uint8_t connect[17] = {1,5,4,13}, connected[22] = {4,0x3e,19,1,0};
    const uint8_t auth[6] = {4,6,3}, pairing[9] = {4,0x31,6};
    const uint8_t encryption[7] = {4,8,4,0,0,0,1}, ssp[10] = {4,0x36,7};
    const uint8_t denied[10] = {4,0x36,7,5};
    yoga_bt_frame(inquiry,sizeof(inquiry),0);
    yoga_bt_frame(adv,sizeof(adv),0);
    yoga_bt_frame(connect,sizeof(connect),0);
    yoga_bt_frame(connected,sizeof(connected),0);
    yoga_bt_frame(pairing,sizeof(pairing),0);
    yoga_bt_frame(denied,sizeof(denied),0);
    yoga_bt_host(v);
    assert(v[5] == 0x36050000 && v[6] == 127);
    yoga_bt_frame(auth,sizeof(auth),0);
    yoga_bt_frame(encryption,sizeof(encryption),0);
    yoga_bt_frame(ssp,sizeof(ssp),0);
    yoga_bt_host(v);
    assert(v[6] == 1023 && v[8] == 0x11223344);
    memcpy(previous, v, sizeof(previous));
    const uint8_t key[26] = {4,0x18,23,0xaa}, acl[8] = {2,0,0,3,0,1,2,3};
    yoga_bt_frame(key,sizeof(key),0);
    yoga_bt_frame(acl,sizeof(acl),0);
    yoga_bt_host(v);
    assert(!memcmp(v, previous, sizeof(previous)));
}
int main(void)
{
    engine();
    framing();
    scripts();
    host_trace();
    assert(!simulate(Good) && nvm[16] == 0x80 && nvm[31] == 1);
    assert(!simulate(LostSpeed));
    assert(simulate(BadRom) == -ENXIO && !segments);
    assert(simulate(BadBoard) == -ENXIO && segments == 2);
    assert(simulate(BadStatus) == -EIO && segments == 2);
    assert(simulate(WrongAddress) == -EIO);
    assert(simulate(NoReply) == -ETIMEDOUT);
    assert(simulate(Missing) == -ENOENT && !segments);
    puts("Yoga Bluetooth: FIFO, H4, QCA loader, bootstrap and scan/pairing traces PASS");
    return 0;
}
