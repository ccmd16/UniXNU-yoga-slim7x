// SPDX-License-Identifier: MIT
// Synthetic SS1 registers and USB events. No host ports or disk devices.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

using thread_t = void *;
using wait_result_t = int;
constexpr int KERN_SUCCESS = 0;
static uint64_t mockTicks;
static bool enabled = true, gap;
static bool queryOptIn;
static bool PE_parse_boot_argn(const char *name, unsigned *value, size_t size)
{
    assert(size == sizeof(*value));
    if (!enabled || (strcmp(name, "yoga-usb-cdc") && !(queryOptIn && !strcmp(name, "ycq")))) return false;
    *value = 1;
    return true;
}
static void *current_thread() { return nullptr; }
static void thread_terminate(thread_t) {}
static void thread_deallocate(thread_t) {}
static void IOSleep(unsigned) { assert(false); }
static int kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *t)
{
    *t = nullptr;
    return KERN_SUCCESS; // drive the actual poll() synchronously
}
#include "console.cpp"

static uint32_t regs[0x10000 / 4], qs[2], fifo[10];
static unsigned maps, reads, writes, failStatus;
static bool powered = true;
static size_t logBytes;
static unsigned queries;
static constexpr unsigned kEventCount = 0xc40c / 4, kDsts = 0xc70c / 4;

extern "C" uintptr_t yoga_cdc_map_mmio(uintptr_t base, size_t size)
{
    assert((base == kCore && size == 65536) ||
           ((base == kGcc || base == (kQscratch & ~uintptr_t(4095))) && size == 4096));
    ++maps;
    return base;
}
extern "C" uint64_t yoga_cdc_dma_address(const void *addr)
{
    const auto offset = static_cast<const uint8_t *>(addr) - dma;
    assert(offset >= 0 && size_t(offset) < sizeof(dma));
    return 0x110000000ull + offset + ((gap && offset == 4096) ? 4096 : 0);
}
extern "C" size_t yoga_bootlog_read(uint64_t *pos, uint8_t *out, size_t n)
{
    assert(*pos <= logBytes);
    if (n > logBytes - *pos) n = logBytes - *pos;
    memset(out, 'A', n);
    *pos += n;
    return n;
}
extern "C" bool yoga_bootlog_caught_up(uint64_t pos) { return pos == logBytes; }
extern "C" void yoga_live_status(yoga::LiveStatus *out)
{
    ++queries;
    out->writer = 123;
}
extern "C" void qdwc3_delay_us(uint64_t us) { mockTicks += us * 20; }
extern "C" uint32_t qdwc3_rd(uintptr_t a)
{
    if (a == kGcc + 8) return powered ? 0x10000 : 0;
    if (a == kGcc + 0x18 || a == kGcc + 0x8c) return 1;
    assert(powered);
    if (a == kQscratch + 0x10 || a == kQscratch + 0x30) return qs[a == kQscratch + 0x30];
    assert(a >= kCore && a < kCore + 0x10000 && !(a & 3));
    ++reads;
    return regs[(a - kCore) / 4];
}
extern "C" void qdwc3_wr(uintptr_t a, uint32_t value)
{
    ++writes;
    assert(powered);
    if (a == kQscratch + 0x10 || a == kQscratch + 0x30) {
        qs[a == kQscratch + 0x30] = value;
        return;
    }
    assert(a >= kCore && a < kCore + 0x10000 && !(a & 3));
    const unsigned off = unsigned(a - kCore);
    if (off == 0xc704) {
        regs[kDsts] = (value & (1u << 31)) ? 0 : (1u << 22);
        value &= ~(1u << 30);
    }
    if (off == 0xc40c) {
        assert(regs[kEventCount] >= value);
        regs[kEventCount] -= value;
        return;
    }
    if (off >= 0xc800 && off % 16 == 12) {
        const auto ep = (off - 0xc800) / 16;
        assert(ep == 0 || ep == 1 || ep == 3 || ep == 4 || ep == 5);
        assert((value & 15) != 5); // no CLEARSTALL on unused or unhalted endpoints
        if ((value & 15) == 1) fifo[ep] = (regs[off / 4 - 1] >> 17) & 0x1f;
        value = failStatus << 12;
    }
    regs[off / 4] = value;
}
static void event(uint32_t word)
{
    assert(!regs[kEventCount]);
    memcpy(gadget.events + gadget.event_offset, &word, 4);
    regs[kEventCount] = 4;
    poll(true);
}
static void complete(unsigned ep, uint32_t remaining = 0)
{
    assert(gadget.ep[ep].in_progress);
    memcpy(gadget.ep[ep].trb + 8, &remaining, 4);
    event((ep << 1) | (1u << 6));
}
static void control(uint8_t type, uint8_t request, uint8_t value)
{
    const uint8_t packet[] = {type, request, value, 0, 0, 0, 0, 0};
    memcpy(gadget.ep[0].buffer, packet, sizeof(packet));
    complete(0);
    event((3u << 6) | 2); // EP0 IN not ready, status stage
    complete(1);
}
static const uint8_t *descriptor(uint8_t type, uint8_t index, uint8_t expected)
{
    const uint8_t packet[] = {0x80, 6, index, type, 0, 0, 255, 0};
    memcpy(gadget.ep[0].buffer, packet, sizeof(packet));
    complete(0);
    event((3u << 6) | 2); // EP0 IN data
    assert(gadget.ep[1].trb[8] == expected);
    const auto *bytes = gadget.ep[1].buffer;
    complete(1);
    event(3u << 6); // EP0 OUT status
    complete(0);
    return bytes;
}
static void lineCoding()
{
    const uint8_t set[] = {0x21, 0x20, 0, 0, 0, 0, 7, 0};
    const uint8_t line[] = {0x00, 0xc2, 1, 0, 0, 0, 8};
    memcpy(gadget.ep[0].buffer, set, sizeof(set));
    complete(0);
    event(3u << 6);
    memcpy(gadget.ep[0].buffer, line, sizeof(line));
    complete(0, 64 - sizeof(line));
    event((3u << 6) | 2);
    complete(1);
    assert(!memcmp(gadget.pipe[0].line_coding, line, sizeof(line)));
}
static void sendData(const char *text)
{
    size_t len = strlen(text);
    assert(len <= 512);
    memcpy(gadget.ep[4].buffer, text, len);
    complete(4, unsigned(512 - len));
}
static void enumerate()
{
    event(0x101); // bus reset
    event(0x201); // connect done
    const auto *device = descriptor(1, 0, 18);
    assert(device[4] == 2 && device[5] == 2 && device[16] == 3);
    assert(device[8] == 9 && device[9] == 0x12 && device[10] == 0x6d && device[11] == 0x31);
    control(0, 5, 7);
    const auto *config = descriptor(2, 0, 67);
    assert(config[2] == 67 && config[4] == 2 && config[55] == 2 && config[62] == 0x82);
    constexpr char serial[] = "YOGA-UNIXNU-CDC";
    const auto *id = descriptor(3, 3, 2 * sizeof(serial));
    for (unsigned i = 0; i < sizeof(serial)-1; ++i)
        assert(id[2+i*2] == serial[i] && !id[3+i*2]);
    control(0, 9, 1);
    lineCoding();
    assert(!qdwc3_ready(&gadget, 0) && !gadget.ep[5].in_progress && !gadget.ep[4].in_progress);
    control(0x21, 0x22, 1);
    assert(online && gadget.ep[4].in_progress);
}
int main()
{
    // Same synthetic vector as the PowerShell listener. Test byte order,
    // fixed framing, field count and packed IRQ/counter layout on the wire.
    const yoga::LiveStatus vector{30,0x5602,0x1c00000020ull,0xd0000000dull,
        0x100000008000dull,0x2000500080a0full,0x640001,4463,0xb15,0xe000046,
        1691,1473,368,0,239,129};
    const char expected[]="\x1eYA1 012345ab 000000000000001e 0000000000005602 0000001c00000020 "
        "0000000d0000000d 000100000008000d 0002000500080a0f 0000000000640001 000000000000116f "
        "0000000000000b15 000000000e000046 000000000000069b 00000000000005c1 0000000000000170 "
        "0000000000000000 00000000000000ef 0000000000000081\x1f";
    uint8_t frame[yoga::CdcQuery::MaxReply];
    assert(yoga::CdcQuery::format(frame,0x012345ab,vector)==sizeof(expected)-1);
    assert(!memcmp(frame,expected,sizeof(expected)-1));
    enabled = false;
    yoga_cdc_start();
    assert(!maps && !active);
    enabled = true;
    powered = false;
    yoga_cdc_start();
    assert(!active && !reads && !writes);
    powered = true;
    regs[kCoreId / 4] = 0x33313130;
    regs[kGlobalControl / 4] = 1u << 12;
    regs[0] = 0x30;
    regs[1] = 2u << 24;
    regs[0x440 / 4] = 1;
    yoga_cdc_start();
    assert(!active && !writes);
    regs[kGlobalControl / 4] = kPeripheral;
    gap = true;
    yoga_cdc_start();
    assert(!active && !writes);
    gap = false;
    failStatus = 1;
    yoga_cdc_start();
    assert(!active && gadget.stats.init_step == 6 && gadget.stats.last_command_status == 0x90001);
    failStatus = 0;
    yoga_cdc_start();
    assert(active && !queriesEnabled && gadget.stats.init_step == 8);
    assert(fifo[3] == 1 && fifo[4] == 0 && fifo[5] == 2);
    assert(gadget.pipe[0].ep_in == 5 && gadget.pipe[0].ep_out == 4);
    logBytes = 512;
    enumerate();
    assert(cursor == logBytes && gadget.ep[5].in_progress && !yoga_cdc_panic());
    complete(5);
    assert(gadget.ep[5].in_progress && !yoga_cdc_panic()); // wait for ZLP
    complete(5);
    assert(gadget.ep[0].in_progress && yoga_cdc_panic()); // no EP0 dependency
    logBytes += 7000;
    poll(true);
    poll(true);
    auto &tx = gadget.pipe[0].device2host;
    assert(tx.head != tx.tail);
    control(0x21, 0x22, 0);
    assert(!online && !cursor && tx.head == tx.tail);
    complete(5);
    assert(!gadget.ep[5].in_progress);
    control(0x21, 0x22, 1);
    complete(4, 506); // completion from the previous reader
    assert(gadget.stats.dropped_rx == 6 && !gadget.stats.rx_bytes);
    complete(4, 505);
    assert(gadget.stats.rx_bytes == 7);
    event(1); // disconnect while data queued
    assert(!online && !cursor && tx.head == tx.tail);
    logBytes = 11;
    enumerate();
    assert(gadget.ep[5].in_progress && tx.head == tx.tail && cursor == 11);
    const unsigned before = reads;
    powered = false;
    assert(!yoga_cdc_panic() && !active && reads == before);
    powered = true;
    regs[kEventCount] = 4100;
    qdwc3_poll(&gadget);
    assert(gadget.stats.overflow && !qdwc3_ready(&gadget, 0));
    const unsigned stopped = reads;
    qdwc3_poll(&gadget);
    assert(reads == stopped);
    regs[kEventCount] = 0;
    yoga_cdc_start();
    logBytes = 0;
    enumerate();
    sendData("YQ1 00000001\n");
    assert(!gadget.ep[5].in_progress && !queries);
    event(0x101);
    queryOptIn = true;
    yoga_cdc_start();
    assert(queriesEnabled);
    enumerate();
    sendData("YQ1 0000");
    control(0x21, 0x22, 0);
    control(0x21, 0x22, 1);
    sendData("0001\n"); // old OUT TRB
    sendData("0001\n"); // new OUT TRB may not complete a pre-DTR command
    assert(!queries);
    sendData("YQ1 ABCDEFFF\n");
    sendData("YQ1 12345678;\n");
    sendData("YQ1 12345678\r\n");
    sendData("YQ1 123456789\n");
    sendData("YQ1 ");
    sendData("1234567800000000000000000000000000000000000000000000000000000000000000");
    sendData("YQ1 12345678\n");
    assert(!queries);
    sendData("YQ1 12");
    sendData("345abc\n");
    assert(queries == 1 && gadget.ep[5].in_progress);
    assert(!memcmp(gadget.ep[5].buffer,"\x1eYA1 12345abc ",14));
    complete(5);
    sendData("YQ1 00000002\n");
    assert(queries == 1 && !gadget.ep[5].in_progress);
    mockTicks += 19200000;
    sendData("YQ1 00000003\n");
    assert(queries == 2 && gadget.ep[5].in_progress);
    complete(5, 1);
    assert(gadget.stats.transfer_errors == 1 && !active);
    yoga_cdc_start();
    event(0xaaaaaaaa);
    assert(!active && gadget.stats.dma_mismatch);
    yoga_cdc_start();
    enumerate();
    event((1u << 12) | (1u << 6) | (4u << 1)); // endpoint bus error
    assert(!active && gadget.stats.transfer_errors);
    puts("PASS: CDC guards, FIFO/status, descriptors, DTR, IN/ZLP drain, reconnect, stale OUT, clocks, DMA, queries");
}
