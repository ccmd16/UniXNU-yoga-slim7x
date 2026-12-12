// SPDX-License-Identifier: MIT
#include "YogaUsbTransport.h"
#include "usb_msc.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/task.h>
#include <pexpert/pexpert.h>

extern "C" void yoga_bootlog_start(void);

namespace {
constexpr IOPhysicalAddress kRightXhciBase = 0x0a000000;
constexpr IOByteCount kRightXhciBytes = 0x8000;
constexpr IOByteCount kArenaBytes = 1024 * 1024;
constexpr uint32_t kSectorsPerBlock = 4096 / YOGA_USB_SECTOR_BYTES;

yoga_usb_msc storage;
IOBufferMemoryDescriptor *arena;
IOMemoryMap *registers;
IOLock *ioLock;
uint64_t firstSector;
uint64_t endSector;
bool storageReady;
bool busy;
uint64_t logSector;
uint32_t logBlocks;
uint64_t readCount, readBytes, readTime, readWait, readErrors;

bool claimBus()
{
    return !__atomic_exchange_n(&busy, true, __ATOMIC_ACQUIRE);
}

void releaseBus()
{
    __atomic_store_n(&busy, false, __ATOMIC_RELEASE);
}
}

extern "C" uint32_t xhci_rd32(uintptr_t address)
{
    return *reinterpret_cast<volatile uint32_t *>(address);
}

extern "C" void xhci_wr32(uintptr_t address, uint32_t value)
{
    *reinterpret_cast<volatile uint32_t *>(address) = value;
}

extern "C" uint64_t xhci_rd64(uintptr_t address)
{
    return *reinterpret_cast<volatile uint64_t *>(address);
}

extern "C" void xhci_wr64(uintptr_t address, uint64_t value)
{
    *reinterpret_cast<volatile uint64_t *>(address) = value;
}

extern "C" void xhci_delay_us(uint64_t us)
{
    if (us >= 1000) {
        IOSleep(static_cast<unsigned>(us / 1000));
        us %= 1000;
    }
    if (us) IODelay(static_cast<unsigned>(us));
}

extern "C" uint64_t xhci_now_us(void)
{
    uint64_t ticks;
    asm volatile("mrs %0, cntvct_el0" : "=r"(ticks));
    // Hamoa's 19.2 MHz architectural counter, independent of the CPU clock.
    return (ticks / 96) * 5 + (ticks % 96) * 5 / 96;
}

bool yogaUsbStart(const char **reason)
{
    if (storageReady) return true;
    uint64_t sectors = 0;
    if (!PE_parse_boot_argn("yoga-usb-root-lba", &firstSector, sizeof(firstSector)) ||
        !PE_parse_boot_argn("yoga-usb-root-sectors", &sectors, sizeof(sectors)) ||
        !firstSector || !sectors || (firstSector | sectors) % kSectorsPerBlock ||
        firstSector > UINT32_MAX || sectors > UINT32_MAX - firstSector) {
        *reason = "Yoga USB root extent missing or unaligned";
        return false;
    }
    endSector = firstSector + sectors;
    IODeviceMemory *mmio = IODeviceMemory::withRange(kRightXhciBase, kRightXhciBytes);
    if (mmio) {
        registers = mmio->map(kIOMapAnywhere | kIOMapInhibitCache);
        mmio->release();
    }
    if (!registers) {
        *reason = "Yoga right xHCI MMIO map failed";
        return false;
    }

    // The firmware leaves this controller's DMA domain available across EBS.
    // Keep one coherent physical arena pinned for the lifetime of the driver.
    arena = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
        static_cast<IOOptionBits>(kIOMapInhibitCache) | static_cast<IOOptionBits>(kIOMemoryMapperNone),
        kArenaBytes, YOGA_USB_READ_BYTES);
    if (!arena || arena->prepare() != kIOReturnSuccess) {
        *reason = "Yoga right xHCI DMA allocation failed";
        return false;
    }
    IOByteCount contiguous = 0;
    const uint64_t bus = arena->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
    ioLock = IOLockAlloc();
    if (!bus || bus % YOGA_USB_READ_BYTES || contiguous < kArenaBytes || !ioLock) {
        *reason = "Yoga right xHCI DMA arena is not contiguous and aligned";
        return false;
    }
    auto *memory = static_cast<uint8_t *>(arena->getBytesNoCopy());
    if (yoga_usb_msc_start(&storage, registers->getVirtualAddress(), memory, bus, kArenaBytes)) {
        printf("Yoga USB: xHCI init step %u, storage step %u\n", storage.controller.stats.init_step, storage.step);
        *reason = "Yoga right xHCI or USB mass storage initialization failed";
        return false;
    }
    if (endSector > storage.sectors) {
        *reason = "Yoga USB root extent exceeds the attached disk";
        return false;
    }
    storageReady = true;
    printf("Yoga USB: right xHCI ready, %u sectors, root [%llu, %llu)\n",
           storage.sectors, (unsigned long long)firstSector, (unsigned long long)endSector);
    yoga_bootlog_start();
    return true;
}

bool yogaUsbRootRange(uint64_t *first, uint64_t *last, const char **reason)
{
    if (!storageReady) {
        *reason = "Yoga USB root extent is unavailable";
        return false;
    }
    *first = firstSector / kSectorsPerBlock;
    *last = endSector / kSectorsPerBlock - 1;
    return true;
}

IOReturn yogaUsbRead4k(uint8_t lun, uint64_t lba, uint32_t blocks, void *buffer)
{
    const uint64_t sector = lba * kSectorsPerBlock;
    const uint64_t count = static_cast<uint64_t>(blocks) * kSectorsPerBlock;
    if (!storageReady || lun || !blocks || !buffer || lba > UINT32_MAX / kSectorsPerBlock ||
        sector < firstSector || sector >= endSector || count > endSector - sector) {
        return kIOReturnBadArgument;
    }
    const uint64_t entered = xhci_now_us();
    IOLockLock(ioLock);
    const uint64_t acquired = xhci_now_us();
    if (!claimBus()) {
        IOLockUnlock(ioLock);
        return kIOReturnBusy;
    }
    IOReturn result = kIOReturnSuccess;
    auto *out = static_cast<uint8_t *>(buffer);
    for (uint64_t offset = 0; offset != count;) {
        constexpr uint32_t limit = YOGA_USB_READ_BYTES / YOGA_USB_SECTOR_BYTES;
        const uint32_t chunk = count - offset < limit ? static_cast<uint32_t>(count - offset) : limit;
        if (yoga_usb_msc_read(&storage, static_cast<uint32_t>(sector + offset), chunk)) {
            result = kIOReturnIOError;
            break;
        }
        const size_t bytes = chunk * YOGA_USB_SECTOR_BYTES;
        memcpy(out, storage.buffer, bytes);
        out += bytes;
        offset += chunk;
    }
    __atomic_fetch_add(&readCount, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&readBytes, static_cast<uint64_t>(out - static_cast<uint8_t *>(buffer)), __ATOMIC_RELAXED);
    __atomic_fetch_add(&readWait, acquired - entered, __ATOMIC_RELAXED);
    __atomic_fetch_add(&readTime, xhci_now_us() - acquired, __ATOMIC_RELAXED);
    if (result) __atomic_fetch_add(&readErrors, 1, __ATOMIC_RELAXED);
    releaseBus();
    IOLockUnlock(ioLock);
    return result;
}

bool yogaUsbLogOpen(uint64_t lba, uint32_t blocks, const uint8_t identity[16])
{
    const uint64_t sectors = static_cast<uint64_t>(blocks) * kSectorsPerBlock;
    if (!storageReady || !lba || (lba % kSectorsPerBlock) || lba >= storage.sectors ||
        sectors > storage.sectors - lba || (lba < endSector && firstSector < lba + sectors)) return false;
    if (yoga_usb_msc_read(&storage, static_cast<uint32_t>(lba), kSectorsPerBlock)) return false;

    uint8_t header[28];
    const volatile uint8_t *dma = storage.buffer;
    for (unsigned i = 0; i < sizeof(header); ++i) header[i] = dma[i];
    if (memcmp(header, "YOGALOG1", 8) || memcmp(header + 8, identity, 16)) return false;
    uint32_t declaredBlocks;
    memcpy(&declaredBlocks, header + 24, sizeof(declaredBlocks));
    if (declaredBlocks != blocks) return false;
    logSector = lba;
    logBlocks = blocks;
    return true;
}

bool yogaUsbLogLock(bool panic)
{
    if (!logBlocks) return false;
    // A periodic snapshot can retry on the next tick. Never queue it behind root I/O.
    if (!panic && !IOLockTryLock(ioLock)) return false;
    if (claimBus()) return true;
    if (!panic) IOLockUnlock(ioLock);
    return false;
}

void yogaUsbLogUnlock(bool panic)
{
    releaseBus();
    if (!panic) IOLockUnlock(ioLock);
}

bool yogaUsbLogRead(uint32_t block, uint8_t *bytes, uint32_t count)
{
    if (!count || block >= logBlocks || count > logBlocks - block || count > YOGA_USB_READ_BYTES / 4096 ||
        yoga_usb_msc_read(&storage, static_cast<uint32_t>(logSector + block * kSectorsPerBlock),
                          count * kSectorsPerBlock)) return false;
    memcpy(bytes, storage.buffer, count * 4096);
    return true;
}

bool yogaUsbLogWrite(uint32_t block, const uint8_t *bytes, uint32_t count)
{
    if (!block || !count || block >= logBlocks || count > logBlocks - block ||
        count > YOGA_USB_READ_BYTES / 4096) return false;
    memcpy(storage.buffer, bytes, count * 4096);
    return yoga_usb_msc_write(&storage, static_cast<uint32_t>(logSector + block * kSectorsPerBlock),
                              count * kSectorsPerBlock) == 0;
}

bool yogaUsbLogSync()
{
    return yoga_usb_msc_sync(&storage) == 0;
}

#include "YogaTelemetry.h"

extern "C" {
extern volatile uint64_t native_data_io_reads, native_data_io_writes, native_ram_block_failures;
}

namespace {
YogaCoreSample samples[3][4];
bool collecting;
IOMemoryMap *sensors[3];
IOMemoryMap *channel;

IOMemoryMap *mapStatus(IOPhysicalAddress base)
{
    auto *descriptor = IODeviceMemory::withRange(base, 4096);
    if (!descriptor) return nullptr;
    auto *mapping = descriptor->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
    descriptor->release();
    return mapping;
}

uint32_t readStatus(IOMemoryMap *mapping, unsigned offset)
{
    return *reinterpret_cast<const volatile uint32_t *>(mapping->getVirtualAddress() + offset);
}
}

// rtclock_intr runs on the sampled CPU with IRQs masked. Never enable counters
// here. Absent AMU or frozen firmware counters produce no MHz sample.
extern "C" void yoga_clock_sample(void)
{
    if (!__atomic_load_n(&collecting, __ATOMIC_RELAXED)) return;
    uint64_t id, features;
    asm volatile("mrs %0, mpidr_el1" : "=r"(id));
    unsigned cluster = (id >> 16) & 255, core = (id >> 8) & 255;
    if (cluster >= 3 || core >= 4) return;
    auto &sample = samples[cluster][core];
    const uint64_t now = xhci_now_us();
    if (now - sample.previous < 50000) return;
    asm volatile("mrs %0, id_aa64pfr0_el1" : "=r"(features));
    if (((features >> 44) & 15) == 0) {
        sample.previous = now;
        return;
    }
    uint64_t cycles, reference;
    asm volatile("mrs %0, S3_3_C13_C4_0\n\tmrs %1, S3_3_C13_C4_1"
                 : "=r"(cycles), "=r"(reference));
    sample.update(now, cycles, reference);
}

void yogaSampleReport()
{
    static unsigned reports;
    if (!reports) {
        // X1E80100 TM0..2, CPU top/bottom channels 1..8 and CPUSS 9..10.
        // Snapintosh run173 LEVEL_GET is a raw level, not a frequency.
        for (unsigned c = 0; c < 3; ++c) sensors[c] = mapStatus(0x0c271000 + 4096 * c);
        channel = mapStatus(0x17430000);
        __atomic_store_n(&collecting, true, __ATOMIC_RELEASE);
    }
    const uint64_t now = xhci_now_us();
    for (unsigned c = 0; c < 3; ++c) {
        int peak = -9999;
        unsigned valid = 0, active = 0, fastest = 0;
        if (sensors[c]) {
            for (unsigned s = 1; s <= 10; ++s) {
                int dc;
                if (!yogaTemperature(readStatus(sensors[c], 0xa0 + 4 * s), dc)) continue;
                ++valid;
                if (dc > peak) peak = dc;
            }
        }
        for (const auto &sample : samples[c]) {
            const unsigned mhz = sample.recent(now);
            if (mhz) ++active;
            if (mhz > fastest) fastest = mhz;
        }
        printf("Yoga CPU%u: level=%u max_active_MHz=%u samples=%u peak_dC=%d sensors=%u\n",
               c, channel ? readStatus(channel, 0x118 + c * 8) : UINT32_MAX,
               fastest, active, peak, valid);
    }
#define YOGA_COUNT(x) static_cast<unsigned long long>(__atomic_load_n(&(x), __ATOMIC_RELAXED))
    printf("Yoga IO: root_reads=%llu bytes=%llu read_us=%llu wait_us=%llu errors=%llu data_reads=%llu writes=%llu failures=%llu\n",
           YOGA_COUNT(readCount), YOGA_COUNT(readBytes), YOGA_COUNT(readTime), YOGA_COUNT(readWait),
           YOGA_COUNT(readErrors), YOGA_COUNT(native_data_io_reads), YOGA_COUNT(native_data_io_writes),
           YOGA_COUNT(native_ram_block_failures));
#undef YOGA_COUNT
    if (++reports == 45) {
        __atomic_store_n(&collecting, false, __ATOMIC_RELEASE);
        for (auto &sensor : sensors) if (sensor) sensor->release();
        if (channel) channel->release();
    }
}
