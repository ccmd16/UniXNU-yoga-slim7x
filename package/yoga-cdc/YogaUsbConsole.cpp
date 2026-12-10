// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

extern "C" {
#include "qcom-dwc3.h"
size_t yoga_bootlog_read(uint64_t *cursor, uint8_t *out, size_t capacity);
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
uint64_t cursor, resets, disconnects;
bool active, polling;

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

void poll()
{
    if (!clocksOn() || (readCore(kGlobalControl) & kRoleMask) != kPeripheral) {
        __atomic_store_n(&active, false, __ATOMIC_RELEASE);
        return;
    }
    qdwc3_poll(&gadget);
    if (gadget.stats.command_failures || gadget.stats.dma_mismatch || gadget.stats.overflow) {
        __atomic_store_n(&active, false, __ATOMIC_RELEASE);
        return;
    }
    if (resets != gadget.stats.resets || disconnects != gadget.stats.disconnects) {
        cursor = 0;
        resets = gadget.stats.resets;
        disconnects = gadget.stats.disconnects;
    }
    // This diagnostics path is output-only. Discard received CDC payloads.
    auto &rx = gadget.pipe[0].host2device;
    rx.tail = rx.head;
    if (!qdwc3_ready(&gadget, 0) || qdwc3_link_down(&gadget)) return;
    uint8_t chunk[2048];
    uint64_t next = cursor;
    const size_t count = yoga_bootlog_read(&next, chunk, sizeof(chunk));
    if (count) cursor = next - count + qdwc3_write(&gadget, 0, chunk, count);
}

void worker(void *, wait_result_t)
{
    while (__atomic_load_n(&active, __ATOMIC_ACQUIRE)) {
        if (!__atomic_exchange_n(&polling, true, __ATOMIC_ACQUIRE)) {
            poll();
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
    if (!bus) return;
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
        printf("Yoga CDC: device start failed at step %u (%d)\n", gadget.stats.init_step, status);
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
    printf("Yoga CDC: left-front debug port started\n");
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
        poll();
        uint8_t next;
        uint64_t probe = cursor;
        const auto &pipe = gadget.pipe[0];
        if (qdwc3_ready(&gadget, 0) && !qdwc3_link_down(&gadget) &&
            !yoga_bootlog_read(&probe, &next, 1) &&
            pipe.device2host.head == pipe.device2host.tail && !gadget.ep[pipe.ep_in].in_progress) {
            drained = true;
            break;
        }
        qdwc3_delay_us(1000);
    }
    __atomic_store_n(&polling, false, __ATOMIC_RELEASE);
    return drained;
}
