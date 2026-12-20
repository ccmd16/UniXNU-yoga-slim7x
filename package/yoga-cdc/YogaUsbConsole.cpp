// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "YogaCdcQuery.h"

extern "C" {
#include "qcom-dwc3.h"
size_t yoga_bootlog_read(uint64_t *cursor, uint8_t *out, size_t capacity);
bool yoga_bootlog_caught_up(uint64_t cursor);
uintptr_t yoga_cdc_map_mmio(uintptr_t base, size_t size);
uint64_t yoga_cdc_dma_address(const void *address);
}

namespace {
// Yoga SS1 topology and clock guards from Snapintosh-X1E's yoga-usb-console.
constexpr uintptr_t kCore = 0x0a800000;
constexpr uintptr_t kQscratch = 0x0a8f8800;
constexpr uintptr_t kGcc = 0x001a1000;
constexpr uintptr_t kGlobalControl = 0xc110;
constexpr uintptr_t kCoreId = 0xc120;
constexpr uint32_t kRoleMask = 3u << 12;
constexpr uint32_t kPeripheral = 2u << 12;
constexpr unsigned kPageBytes = 4096;

alignas(kPageBytes) uint8_t dma[QDWC3_ARENA_SIZE];
qdwc3 gadget;
qdwc3_saved saved;
uintptr_t core, scratch, gcc;
uint32_t hs, ss;
uint64_t cursor;
unsigned reported;
bool active, polling, queriesEnabled, online;
yoga::CdcQuery query;

uint32_t readCore(uintptr_t offset) { return qdwc3_rd(core + offset); }
void writeCore(uintptr_t offset, uint32_t value) { qdwc3_wr(core + offset, value); }

bool clocksOn()
{
    const uint32_t power = qdwc3_rd(gcc + 0x08);
    const uint32_t master = qdwc3_rd(gcc + 0x18);
    const uint32_t bus = qdwc3_rd(gcc + 0x8c);
    return (power & ((1u << 16) | (1u << 15))) == (1u << 16) &&
           !((master | bus) & (1u << 31)) && master && bus;
}

uint64_t ticks()
{
    uint64_t value;
    asm volatile("mrs %0, cntvct_el0" : "=r"(value));
    return value;
}

void stopPolling(bool workerContext, const char *reason)
{
    __atomic_store_n(&active, false, __ATOMIC_RELEASE);
    if (!workerContext) return; // Never call printf from the panic drain.
    const auto &s = gadget.stats;
    printf("Yoga CDC: stopped reason=%s cmd=%#x dma=%u overflow=%u transfer=%u\n",
           reason, s.last_command_status, unsigned(s.dma_mismatch), unsigned(s.overflow),
           unsigned(s.transfer_errors));
}

// Emit only the first observation of each milestone. In particular, a CDC
// status message must not trigger an unbounded stream of TX notifications.
void reportProgress()
{
    const auto &s = gadget.stats;
    const unsigned seen = (s.resets ? 1u : 0u) | (s.connects ? 2u : 0u) |
        (s.setups ? 4u : 0u) | (s.address ? 8u : 0u) | (s.configured ? 16u : 0u) |
        (gadget.pipe[0].ready ? 32u : 0u) | (online ? 64u : 0u) | (s.tx_complete ? 128u : 0u) |
        (s.disconnects ? 256u : 0u) | (s.dropped_rx ? 512u : 0u);
    if (!(seen & ~reported)) return;
    reported |= seen;
    printf("Yoga CDC: reset=%u connect=%u setup=%u addr=%u cfg=%u dtr=%u online=%u in_done=%u disconnect=%u drop=%u\n",
           unsigned(s.resets), unsigned(s.connects), unsigned(s.setups), s.address, s.configured,
           unsigned(gadget.pipe[0].ready), unsigned(online), unsigned(s.tx_complete),
           unsigned(s.disconnects), unsigned(s.dropped_rx));
}

void poll(bool allowQuery)
{
    if (!clocksOn()) return stopPolling(allowQuery, "clocks");
    if ((readCore(kGlobalControl) & kRoleMask) != kPeripheral)
        return stopPolling(allowQuery, "role");
    const auto &s = gadget.stats;
    const uint64_t resets = s.resets, disconnects = s.disconnects;
    const uint64_t lines = s.line_changes, drops = s.dropped_rx;
    qdwc3_poll(&gadget);
    if (qdwc3_failed(&gadget)) return stopPolling(allowQuery, "engine");
    const bool newReader = resets != s.resets || disconnects != s.disconnects ||
                           lines != s.line_changes;
    if (newReader) cursor = 0;
    const bool ready = qdwc3_ready(&gadget, 0) && !qdwc3_link_down(&gadget);
    const bool boundary = newReader || drops != s.dropped_rx || online != ready;
    online = ready;
    if (allowQuery) reportProgress();
    auto &rx = gadget.pipe[0].host2device;
    if (boundary || !online || !allowQuery || !queriesEnabled) {
        query.reset();
    } else {
        auto &tx = gadget.pipe[0].device2host;
        uint32_t id=0;
        if (query.consume(rx.data, rx.size-1, rx.tail, rx.head, ticks(), id) &&
            tx.size >= yoga::CdcQuery::MaxReply &&
            tx.head-tx.tail <= tx.size-yoga::CdcQuery::MaxReply) {
            yoga::LiveStatus sample{};
            yoga::yoga_live_status(&sample);
            uint8_t frame[yoga::CdcQuery::MaxReply];
            const unsigned length=yoga::CdcQuery::format(frame,id,sample);
            if (qdwc3_write(&gadget,0,frame,length)!=length || qdwc3_failed(&gadget))
                return stopPolling(allowQuery,"query");
        }
    }
    rx.tail = rx.head;
    if (!online) return;
    uint8_t chunk[2048];
    uint64_t next = cursor;
    const size_t count = yoga_bootlog_read(&next, chunk, sizeof(chunk));
    if (count) cursor = next - count + qdwc3_write(&gadget, 0, chunk, count);
    if (qdwc3_failed(&gadget)) stopPolling(allowQuery, "write");
}

void worker(void *, wait_result_t)
{
    while (__atomic_load_n(&active, __ATOMIC_ACQUIRE)) {
        if (!__atomic_exchange_n(&polling, true, __ATOMIC_ACQUIRE)) {
            poll(true);
            __atomic_store_n(&polling, false, __ATOMIC_RELEASE);
        }
        IOSleep(5);
    }
    thread_terminate(current_thread());
}

void restoreController()
{
    if (gadget.stats.init_step >= 2) qdwc3_stop(&gadget);
    qdwc3_wr(scratch + 0x10, hs);
    qdwc3_wr(scratch + 0x30, ss);
    writeCore(kGlobalControl, saved.gctl);
}
}

extern "C" uint32_t qdwc3_rd(uintptr_t address)
{
    const uint32_t value = *reinterpret_cast<volatile uint32_t *>(address);
    asm volatile("dsb osh" ::: "memory");
    return value;
}

extern "C" void qdwc3_wr(uintptr_t address, uint32_t value)
{
    asm volatile("dsb oshst" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(address) = value;
    asm volatile("dsb osh" ::: "memory");
}

extern "C" void qdwc3_delay_us(uint64_t microseconds)
{
    const uint64_t start = ticks();
    const uint64_t duration = (microseconds * 96 + 4) / 5; // 19.2 MHz
    while (ticks() - start < duration) asm volatile("yield");
}

extern "C" void yoga_cdc_start(void)
{
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("yoga-usb-cdc", &enabled, sizeof(enabled)) || enabled != 1) return;
    unsigned mode = 0;
    queriesEnabled = PE_parse_boot_argn("ycq", &mode, sizeof(mode)) && mode == 1;

    gcc = yoga_cdc_map_mmio(kGcc, kPageBytes);
    if (!gcc || !clocksOn()) {
        printf("Yoga CDC: left-front controller clocks unavailable\n");
        return;
    }
    core = yoga_cdc_map_mmio(kCore, 0x10000);
    scratch = yoga_cdc_map_mmio(kQscratch & ~(kPageBytes - 1ULL), kPageBytes);
    if (!core || !scratch) {
        printf("Yoga CDC: register mapping failed\n");
        return;
    }
    scratch += kQscratch & (kPageBytes - 1);
    const uint32_t id = readCore(kCoreId);
    const uint32_t gctl = readCore(kGlobalControl);
    const uint32_t role = gctl & kRoleMask;
    if ((id >> 16) != 0x3331 || (role != kPeripheral && role != (1u << 12))) {
        printf("Yoga CDC: unsupported left-front core id=%#x role=%u\n", id, role >> 12);
        return;
    }

    // The SS1 controller is DMA-coherent. Verify this kernel's static arena
    // occupies a single physical range before providing any address to it.
    const uint64_t bus = yoga_cdc_dma_address(dma);
    if (!bus) {
        printf("Yoga CDC: DMA arena address unavailable\n");
        return;
    }
    for (size_t off = kPageBytes; off < sizeof(dma); off += kPageBytes) {
        if (yoga_cdc_dma_address(dma + off) != bus + off) {
            printf("Yoga CDC: DMA arena is not physically contiguous\n");
            return;
        }
    }

    saved = {readCore(0xc100), readCore(0xc104), gctl, readCore(0xc12c),
             readCore(0xc11c), readCore(0xc19c), readCore(0xc200), readCore(0xc2c0),
             readCore(0xc630), readCore(0xc700), id};
    hs = qdwc3_rd(scratch + 0x10);
    ss = qdwc3_rd(scratch + 0x30);
    if (role != kPeripheral) {
        // Match the tested SS1 host-to-device transition. Leave USB media
        // alone if either logical port on this controller is attached.
        const uint32_t cap = readCore(0) & 0xff;
        if (id != 0x33313130 || cap != 0x30 || readCore(4) >> 24 != 2 ||
            ((readCore(cap + 0x400) | readCore(cap + 0x410)) & 1u)) {
            printf("Yoga CDC: left-front host is attached or unrecognized\n");
            return;
        }
        const uint32_t command = readCore(cap);
        writeCore(cap, command & ~1u);
        for (unsigned i = 0; i < 1000 && !(readCore(cap + 4) & 1u); ++i) qdwc3_delay_us(100);
        if (!(readCore(cap + 4) & 1u)) {
            writeCore(cap, command);
            printf("Yoga CDC: left-front host did not halt\n");
            return;
        }
        writeCore(kGlobalControl, (gctl & ~kRoleMask) | kPeripheral);
        qdwc3_delay_us(50000);
    }
    const int status = qdwc3_takeover(&gadget, core, scratch, &saved, dma, bus, sizeof(dma));
    if (status) {
        restoreController();
        printf("Yoga CDC: device start failed at step %u (%d) cmd=%#x\n",
               gadget.stats.init_step, status, gadget.stats.last_command_status);
        return;
    }
    __atomic_store_n(&active, true, __ATOMIC_RELEASE);
    thread_t thread;
    if (kernel_thread_start(worker, nullptr, &thread) != KERN_SUCCESS) {
        __atomic_store_n(&active, false, __ATOMIC_RELEASE);
        restoreController();
        printf("Yoga CDC: could not start poll thread\n");
        return;
    }
    thread_deallocate(thread);
    printf("Yoga CDC: left-front debug port started queries=%u\n", unsigned(queriesEnabled));
}

extern "C" bool yoga_cdc_active(void)
{
    return __atomic_load_n(&active, __ATOMIC_ACQUIRE);
}

extern "C" bool yoga_cdc_panic(void)
{
    if (!yoga_cdc_active() ||
        __atomic_exchange_n(&polling, true, __ATOMIC_ACQUIRE)) return false;
    const uint64_t start = ticks();
    bool drained = false;
    // Allow the x86 reader to open the device if this panic follows enumeration.
    while (__atomic_load_n(&active, __ATOMIC_RELAXED) && ticks() - start < 57600000) {
        poll(false);
        if (!yoga_cdc_active()) break;
        const auto &pipe = gadget.pipe[0];
        if (online && yoga_bootlog_caught_up(cursor) &&
            pipe.device2host.head == pipe.device2host.tail &&
            !gadget.ep[pipe.ep_in].in_progress && !gadget.ep[pipe.ep_in].zlp_pending) {
            drained = true;
            break;
        }
        qdwc3_delay_us(1000);
    }
    __atomic_store_n(&polling, false, __ATOMIC_RELEASE);
    return drained;
}
