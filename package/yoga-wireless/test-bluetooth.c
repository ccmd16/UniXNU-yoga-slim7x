// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic H4, QCA ROM and GCC/SE register fixtures. No radio or firmware required.
#include "X1EGeniUart.h"
#include "X1EQcaBt.h"
#include "YogaBtH4.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t gcc[X1E_GCC_SIZE / 4], se[X1E_UART14_SIZE / 4], writes;
static uint64_t ticks;
static uint32_t read_se(void *ctx, uint32_t off)
{
    (void)ctx;
    assert(!(off & 3) && off < sizeof(se));
    return se[off / 4];
}
static void write_se(void *ctx, uint32_t off, uint32_t value)
{
    (void)ctx;
    ++writes;
    assert(!(off & 3) && off < sizeof(se) && (off < 0xc00 || off >= 0xe00));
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
static void delay(void *ctx, uint32_t t) { (void)ctx; ticks += t; }
static uint64_t now(void *ctx) { (void)ctx; return ticks; }
static void engine(void)
{
    static struct x1e_geni_uart u;
    const struct x1e_geni_uart_io io = {NULL, read_se, write_se, read_gcc, write_gcc, delay, now};
    const unsigned version = 0x20050000u;
    gcc[X1E_GCC_VOTE2 / 4] = UINT32_MAX;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -EIO);
    gcc[X1E_GCC_VOTE2 / 4] = 0x123;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -ENXIO);
    assert(gcc[X1E_GCC_VOTE2 / 4] == (0x123 | X1E_GCC_QUP1_SE6_VOTES));
    se[X1E_GENI_FW_REVISION_RO / 4] = 2 << 8;
    se[X1E_GENI_HW_PARAM_0 / 4] = se[X1E_GENI_HW_PARAM_1 / 4] = 16 << 16;
    se[X1E_GENI_STATUS / 4] = 1;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -EBUSY);
    se[X1E_GENI_STATUS / 4] = 0;
    se[X1E_GENI_DMA_MODE_EN / 4] = 1;
    assert(x1e_geni_uart_init(&u, &io, version, 115200) == -EBUSY);
    se[X1E_GENI_DMA_MODE_EN / 4] = 0;
    assert(!writes);
    assert(!x1e_geni_uart_init(&u, &io, version, 115200));
    assert(se[X1E_GENI_SER_M_CLK_CFG / 4] == 0x41);
    assert(!x1e_geni_uart_set_baud(&u, 3200000));
    assert(se[X1E_GENI_SER_M_CLK_CFG / 4] == 0x11);
    assert(gcc[(X1E_GCC_RCGR_S6 + 8) / 4] == 64);
    assert(x1e_geni_uart_set_baud(&u, 3000000) == -EINVAL);
    assert(x1e_geni_uart_loopback_test(&u) == -ETIMEDOUT);
    se[X1E_GENI_RX_FIFO_STATUS / 4] = UINT32_MAX;
    assert(!x1e_geni_uart_poll_rx(&u) && u.rx_overflows == 1);
    assert(!x1e_geni_uart_stop(&u));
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
int main(void)
{
    engine();
    framing();
    assert(!simulate(Good) && nvm[16] == 0x80 && nvm[31] == 1);
    assert(!simulate(LostSpeed));
    assert(simulate(BadRom) == -ENXIO && !segments);
    assert(simulate(BadBoard) == -ENXIO && segments == 2);
    assert(simulate(BadStatus) == -EIO && segments == 2);
    assert(simulate(WrongAddress) == -EIO);
    assert(simulate(NoReply) == -ETIMEDOUT);
    assert(simulate(Missing) == -ENOENT && !segments);
    puts("Yoga Bluetooth: FIFO admission, H4 framing and QCA boot fixtures PASS");
    return 0;
}
