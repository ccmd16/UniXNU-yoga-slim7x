// SPDX-License-Identifier: BSD-2-Clause-Patent
// Yoga 83ED board adapter for the FIFO UART and QCA loader. See NOTICE.bluetooth.
#include "X1EGeniUart.h"
#include "X1EQcaBt.h"
#include "X1EBtTty.h"
#include "YogaBtH4.h"
#include "YogaBtHost.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/random.h>
#include <libkern/crypto/sha2.h>
#include <string.h>

extern "C" {
bool yoga_safe_mmio_rd32(const volatile uint32_t *, uint32_t *, uint64_t *);
bool yoga_safe_mmio_wr32(volatile uint32_t *, uint32_t, uint64_t *);
bool yoga_halting(void);
uint32_t yoga_wireless_mask(void);
const uint8_t *yoga_wireless_blob(const char *, size_t *);
IOReturn armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
void yoga_bluetooth_start(void);
void yoga_bluetooth_sample(uint32_t *);
void yoga_bt_detail(uint32_t *);
}

namespace {
enum Stage : uint32_t { Off, Firmware, Resources, Clocks, Uart, Loopback, Power, Loader, Tty, Ready };
uint32_t telemetry[11];
bool started, faulted;
uint32_t wakePending;
struct x1e_geni_uart uart;
struct x1e_qca_bt_info info;
struct yoga_h4 fromHost, fromRadio;
uint8_t address[6];
const uint8_t *patch, *nvm;
IOService *radio;
bool ownsPins, irqAttached;
constexpr uint32_t speed = 3200000, btEnable = 116, rail = 214;
constexpr uint32_t pinStride = 4096;
constexpr uint32_t pins[5] = {56, 57, 58, 59, btEnable};
uint32_t pinConfig[5], oldEnable;
uint32_t voteBefore;
bool voted, clocksReady;

void record(unsigned index, uint32_t value)
{
    __atomic_store_n(&telemetry[index], value, __ATOMIC_RELEASE);
}
bool failed()
{
    return __atomic_load_n(&faulted, __ATOMIC_ACQUIRE) || yoga_halting();
}
struct Region {
    IOMemoryMap *mapping;
    uint32_t length;
    bool open(uint64_t base, uint32_t bytes)
    {
        auto *descriptor = IODeviceMemory::withRange(base, bytes);
        if (!descriptor) return false;
        mapping = descriptor->map(kIOMapAnywhere | kIOMapInhibitCache);
        descriptor->release();
        length = bytes;
        return mapping && mapping->getVirtualAddress() && mapping->getLength() == bytes &&
               mapping->getPhysicalAddress() == base;
    }
    uint32_t read(uint32_t offset) const
    {
        uint64_t esr = 0;
        uint32_t value = UINT32_MAX;
        if (failed()) return UINT32_MAX;
        if ((offset & 3) || offset >= length || !mapping ||
            !yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(
                mapping->getVirtualAddress()+offset), &value, &esr) || esr)
            __atomic_store_n(&faulted, true, __ATOMIC_RELEASE);
        __asm__ volatile("dsb sy" ::: "memory");
        return value;
    }
    void write(uint32_t offset, uint32_t value) const
    {
        uint64_t esr = 0;
        if (failed()) return;
        if ((offset & 3) || offset >= length || !mapping ||
            !yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(
                mapping->getVirtualAddress()+offset), value, &esr) || esr)
            __atomic_store_n(&faulted, true, __ATOMIC_RELEASE);
        __asm__ volatile("dsb sy" ::: "memory");
    }
    void close() { if (mapping) mapping->release(); mapping = nullptr; }
} gcc, qup, se, tlmm;

uint32_t readSe(void *, uint32_t off) { return se.read(off); }
// This profile assigns only this worker to UART14. Revalidate the board
// handoff during admission and before taking GPIO116 after loopback.
bool ownsSe(void *)
{
    for (unsigned i = 0; i < 5; ++i)
        if (tlmm.read(pins[i] * pinStride) != pinConfig[i]) return false;
    const uint32_t supply = tlmm.read(rail * pinStride + 4);
    const uint32_t enable = tlmm.read(btEnable * pinStride + 4);
    return !failed() && supply != UINT32_MAX && (supply & 3u) &&
           x1e_bt_disabled(pinConfig[4], enable) && !((enable ^ oldEnable) & 2u);
}
void writeSe(void *, uint32_t off, uint32_t val) { se.write(off, val); }
uint32_t readGcc(void *, uint32_t off) { return gcc.read(off); }
void writeGcc(void *, uint32_t off, uint32_t val)
{
    // VOTE2 also controls PCIe4. Only OR in the SE6 and QUP1 bits.
    if (off == X1E_GCC_VOTE2) {
        uint32_t now = gcc.read(off);
        if (now == UINT32_MAX) return;
        val = now | X1E_GCC_QUP1_SE6_VOTES;
        voteBefore = now;
        voted = true;
    }
    gcc.write(off, val);
}
void delayUs(void *, uint32_t us) { IODelay(us); }
uint64_t nowUs(void *)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    return ns / 1000;
}
void delayMs(void *, uint32_t ms) { IOSleep(ms); }
uint64_t nowMs(void *) { return nowUs(nullptr) / 1000; }
int sendBytes(void *, const uint8_t *bytes, size_t n, uint32_t ms)
{
    if (failed() || uart.rx_overflows) return -EIO;
    return x1e_geni_uart_write(&uart, bytes, n, ms);
}
size_t receiveBytes(void *, uint8_t *bytes, size_t n, uint32_t ms)
{
    return x1e_geni_uart_read(&uart, bytes, n, ms);
}
int rate(void *, uint32_t baud) { return x1e_geni_uart_set_baud(&uart, baud); }
void flow(void *, bool enabled) { x1e_geni_uart_set_flow(&uart, enabled); }
void flush(void *) { x1e_geni_uart_flush_rx(&uart); }
void *allocate(void *, size_t n) { return IOMallocData(n); }
void release(void *, void *p, size_t n) { IOFreeData(p, n); }
int firmware(void *, const char *name, const uint8_t **bytes, size_t *length)
{
    if (!strcmp(name, "hmtbtfw20.tlv")) { *bytes = patch; *length = 270120; }
    else if (!strcmp(name, "hmtnv20.b112")) { *bytes = nvm; *length = 9556; }
    else return -ENOENT;
    return *bytes ? 0 : -ENOENT;
}

void chooseAddress()
{
    auto *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (chosen) {
        auto *prop = chosen->copyProperty("mac-address-bluetooth0");
        auto *data = OSDynamicCast(OSData, prop);
        if (data && data->getLength() == sizeof(address))
            memcpy(address, data->getBytesNoCopy(), sizeof(address));
        if (prop) prop->release();
        // Derive a distinct, stable local address on the same board that
        // supplies the boot en0 identity. Never log the identifier.
        uint8_t seen = 0;
        for (auto v : address) seen |= v;
        if (!seen || (address[0]&1u)) {
            prop = chosen->copyProperty("unique-chip-id");
            data = OSDynamicCast(OSData, prop);
            uint64_t seed = 0;
            if (data && data->getLength() >= sizeof(seed))
                memcpy(&seed, data->getBytesNoCopy(), sizeof(seed));
            if (prop) prop->release();
            if (seed) {
                static const char domain[] = "Yoga83ED WCN7850 Bluetooth";
                SHA256_CTX hash;
                uint8_t digest[32];
                SHA256_Init(&hash);
                SHA256_Update(&hash,domain,sizeof(domain));
                SHA256_Update(&hash,&seed,sizeof(seed));
                SHA256_Final(digest,&hash);
                memcpy(address,digest,sizeof(address));
                address[0] = (address[0]&0xfcu) | 2u;
            }
        }
        chosen->release();
    }
    uint8_t any = 0;
    for (auto b : address) any |= b;
    if (!any || (address[0] & 1u)) {
        // No address or board identity available. Last resort is per-boot.
        read_random(address, sizeof(address));
        address[0] = (address[0] & 0xfcu) | 2u;
    }
}

bool matchesData(IORegistryEntry *node, const char *key, const void *bytes, unsigned length)
{
    auto *object = node->copyProperty(key);
    auto *data = OSDynamicCast(OSData, object);
    const bool same = data && data->getLength() == length &&
                      !memcmp(data->getBytesNoCopy(), bytes, length);
    if (object) object->release();
    return same;
}

// Check the properties against the same identity that QCA already
// acknowledged via Read BD_ADDR. Missing DT nodes must not hide H4.
void recordTransport(IOService *service, uint32_t encoding, uint32_t baud)
{
    uint32_t flags = BtRegistryChecked;
    auto *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (chosen) {
        flags |= BtChosenFound;
        if (chosen->setProperty("mac-address-bluetooth0", address, sizeof(address)) &&
            matchesData(chosen, "mac-address-bluetooth0", address, sizeof(address)))
            flags |= BtChosenAddress;
        chosen->release();
    }
    auto *dt = IORegistryEntry::fromPath("/arm-io/bluetooth", gIODTPlane);
    if (dt) {
        flags |= BtDtFound;
        if (dt->setProperty("local-mac-address", address, sizeof(address)) &&
            matchesData(dt, "local-mac-address", address, sizeof(address)))
            flags |= BtDtAddress;
        if (dt->setProperty("transport-encoding", &encoding, sizeof(encoding)) &&
            matchesData(dt, "transport-encoding", &encoding, sizeof(encoding)))
            flags |= BtDtEncoding;
        if (dt->setProperty("transport-speed", &baud, sizeof(baud)) &&
            matchesData(dt, "transport-speed", &baud, sizeof(baud)))
            flags |= BtDtSpeed;
        dt->release();
    }
    if (matchesData(service, "local-mac-address", address, sizeof(address)) &&
        matchesData(service, "transport-encoding", &encoding, sizeof(encoding)) &&
        matchesData(service, "transport-speed", &baud, sizeof(baud)))
        flags |= BtServiceTransport;
    yoga_bt_observe(flags);
}

bool publish()
{
    auto *service = new IOService;
    if (!service) return false;
    if (!service->init()) { service->release(); return false; }
    service->setName("bluetooth");
    uint32_t encoding = 1, baud = speed;
    IOService *platform = IOService::getPlatform();
    if (!platform || !service->setProperty("device_type", "bluetooth") ||
        !service->setProperty("compatible", "qcom,wcn7850-bt") ||
        !service->setProperty("transport-encoding", &encoding, sizeof(encoding)) ||
        !service->setProperty("transport-speed", &baud, sizeof(baud)) ||
        !service->setProperty("local-mac-address", address, sizeof(address)) ||
        !service->setProperty("Built-In", kOSBooleanTrue) ||
        !service->setProperty("YogaH4Ready", kOSBooleanTrue) ||
        !service->setProperty("YogaFirmware", info.build_info[0] ? info.build_info : "hmtbtfw20.tlv") ||
        !service->setProperty("YogaManufacturer", info.manufacturer, 32) ||
        !service->attach(platform)) {
        service->release();
        return false;
    }
    recordTransport(service, encoding, baud);
    radio = service;
    // No subsequent setup can fail. Release waiting opens before a registry
    // match can trigger the first client request.
    x1e_bt_tty_set_ready(0, speed);
    service->registerService();
    return true;
}

void wake(void *)
{
    __atomic_store_n(&wakePending, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(&wakePending));
}
void interrupt(void *)
{
    // Do not consume the FIFO or clear TX completion from interrupt context.
    se.write(X1E_GENI_SE_IRQ_EN, 0);
    wake(nullptr);
}
int boot()
{
    size_t patchSize = 0, nvmSize = 0;
    patch = yoga_wireless_blob("hmtbtfw20.tlv", &patchSize);
    nvm = yoga_wireless_blob("hmtnv20.b112", &nvmSize);
    if (!patch || !nvm) return -ENOENT;
    if (patchSize != 270120 || nvmSize != 9556 || patch[0] != 1 || nvm[0] != 2)
        return -EINVAL;
    // Publish the devfs endpoint before the lengthy QCA download. Early
    // clients wait for the real result and never get a provisional open.
    record(0, Tty);
    int e = x1e_bt_tty_init(wake, nullptr, nullptr, nullptr);
    if (e) return -e;
    chooseAddress();
    record(0, Resources);
    if (!gcc.open(X1E_GCC_PHYS, X1E_GCC_SIZE) ||
        !qup.open(X1E_QUP1_WRAP_PHYS, X1E_QUP1_WRAP_SIZE) ||
        !se.open(X1E_UART14_PHYS, X1E_UART14_SIZE) ||
        !tlmm.open(0x0f100000, 0x100000)) return -ENOMEM;
    // The WCN common 3.3 V rail and WLAN_EN belong to platform/Wi-Fi.
    // Do not drive either pin. Decline an already enabled controller.
    const uint32_t supply = tlmm.read(rail * pinStride + 4);
    if (supply == UINT32_MAX || !(supply & 3u)) { record(6, X1E_POWER); return -ENXIO; }
    record(6, X1E_OWNER);
    for (unsigned i = 0; i < 5; i++) {
        pinConfig[i] = tlmm.read(pins[i] * pinStride);
        const unsigned function = (pinConfig[i] >> 2) & 15;
        if (function > (i == 4 ? 0u : 1u)) return -EBUSY;
    }
    oldEnable = tlmm.read(btEnable * pinStride + 4);
    if (failed() || !x1e_bt_disabled(pinConfig[4], oldEnable)) return -EBUSY;
    const x1e_geni_uart_io io = {nullptr, readSe, writeSe, readGcc, writeGcc, delayUs, nowUs, ownsSe};
    uart.io = io;
    record(0, Clocks);
    record(6, X1E_CLOCK);
    e = x1e_geni_uart_enable_clocks(&uart);
    if (e) return e;
    clocksReady = true;
    const uint32_t version = qup.read(4);
    record(7, version);
    record(6, X1E_MMIO);
    record(0, Uart);
    record(2, se.read(X1E_GENI_FW_REVISION_RO));
    if (failed()) return -EIO;
    e = x1e_geni_uart_init(&uart, &io, version, 115200);
    record(8, uart.status);
    record(9, uart.dma);
    record(10, uart.fifo);
    record(6, failed() ? (uint32_t)X1E_MMIO : uart.reject);
    if (e) return e;
    if (failed()) return -EIO;
    record(0, Loopback);
    e = x1e_geni_uart_loopback_test(&uart);
    if (e || failed()) return e ? e : -EIO;
    record(0, Power);
    if (!ownsSe(nullptr)) { record(6, X1E_OWNER); return -EBUSY; }
    record(6, X1E_POWER);
    ownsPins = true;
    tlmm.write(btEnable * pinStride + 4, 0);
    tlmm.write(btEnable * pinStride, (7u << 6) | (1u << 9));
    IOSleep(100);
    if (!(tlmm.read(btEnable * pinStride) & (1u << 9)) ||
        (tlmm.read(btEnable * pinStride + 4) & 3u)) return -EIO;
    static const uint32_t pulls[] = {2, 0, 0, 3};
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t cfg = (1u << 2) | pulls[i];
        tlmm.write(pins[i] * pinStride, cfg);
        if ((tlmm.read(pins[i] * pinStride) & 0x3fu) != cfg) return -EIO;
    }
    tlmm.write(btEnable * pinStride + 4, 2u);
    IOSleep(60);
    if (!(tlmm.read(btEnable * pinStride + 4) & 2u) || failed()) return -EIO;
    record(6, X1E_OK);
    flush(nullptr);
    record(0, Loader);
    const x1e_qca_bt_ops ops = {nullptr, sendBytes, receiveBytes, rate, flow, flush, delayMs,
                                nowMs, firmware, allocate, release, nullptr};
    e = x1e_qca_bt_boot(&ops, speed, address, &info);
    record(3, info.rampatch_segs);
    record(4, info.nvm_segs);
    if (e || failed() || info.hw_errors || uart.rx_overflows) return e ? e : -EIO;
    record(0, Tty);
    uint32_t readback = 0;
    uint64_t router = 0;
    auto result = armcpu_spi_attach(X1E_UART14_INTID, false, interrupt, nullptr, &readback, &router);
    irqAttached = result == kIOReturnSuccess;
    if (!irqAttached) printf("[yoga-bt] IRQ 838 unavailable %#x, polling\n", (unsigned)result);
    if (!publish()) return -EIO;
    record(0, Ready);
    return 0;
}

int emit(void *source, bool tx, const uint8_t *bytes, size_t length)
{
    if (tx) {
        int e = sendBytes(nullptr, bytes, length, 150);
        if (e) return e;
    } else {
        if (!x1e_bt_tty_is_open()) return 0;
        if (x1e_bt_tty_rx_push(bytes, length) != length)
            return x1e_bt_tty_is_open() ? -ENOBUFS : 0;
    }
    yoga_bt_frame(bytes, length, !tx && source == &fromHost);
    return 0;
}
int pump()
{
    uint32_t generation = 0;
    uint8_t buf[256];
    while (!failed() && !uart.rx_overflows) {
        uint32_t next = x1e_bt_tty_open_gen();
        if (next != generation) {
            generation = next;
            record(5, next);
            fromHost.used = fromRadio.used = 0;
        }
        bool space = !x1e_bt_tty_is_open() ||
                     x1e_bt_tty_rx_space() >= sizeof(fromRadio.bytes) + sizeof(buf);
        size_t n = space ? x1e_geni_uart_read_nonblock(&uart, buf, sizeof(buf)) : 0;
        int e = yoga_h4_feed(&fromRadio, false, buf, n, emit, nullptr);
        if (e) return e;
        size_t m = x1e_bt_tty_tx_pop(buf, sizeof(buf));
        e = yoga_h4_feed(&fromHost, true, buf, m, emit, &fromHost);
        if (e) return e;
        if (m || n) continue;
        if (!irqAttached || !space) { IOSleep(1); continue; }
        x1e_geni_uart_set_rx_irq(&uart, true);
        assert_wait_timeout(reinterpret_cast<event_t>(&wakePending), THREAD_UNINT, 20u, NSEC_PER_MSEC);
        // No lock-taking calls while the thread is marked waiting.
        if (__atomic_exchange_n(&wakePending, 0u, __ATOMIC_ACQ_REL) ||
            x1e_geni_uart_hw_rx_pending(&uart) || x1e_bt_tty_tx_pending())
            clear_wait(current_thread(), THREAD_AWAKENED);
        else thread_block(THREAD_CONTINUE_NULL);
        x1e_geni_uart_set_rx_irq(&uart, false);
    }
    return -EIO;
}

void worker(void *, wait_result_t)
{
    yoga_bt_register();
    int e = boot();
    if (!e) e = pump();
    const int error = e < 0 ? -e : e;
    record(1, (uint32_t)error);
    if (radio) radio->setProperty("YogaH4Ready", kOSBooleanFalse);
    x1e_bt_tty_set_ready(error ? error : EIO, speed);
    int stop = -EBUSY;
    if (uart.initialized && !failed() && (ownsPins || ownsSe(nullptr))) {
        stop = x1e_geni_uart_stop(&uart);
        if (stop) printf("[yoga-bt] stop failed %d\n", stop);
    }
    if (ownsPins && !failed()) {
        tlmm.write(btEnable * pinStride + 4, 0);
        for (unsigned i = 0; i < 5; ++i)
            tlmm.write(pins[i] * pinStride, pinConfig[i]);
        if ((oldEnable & 2u) && tlmm.read(btEnable * pinStride) == pinConfig[4])
            tlmm.write(btEnable * pinStride + 4, 2u);
    }
    // Never gate QUP1 core or AHB for another engine. Only unvote our
    // exclusive SE6 branch when it was off and the engine is idle.
    if (voted && !irqAttached && !(voteBefore & X1E_GCC_WRAP1_S6) && !failed() &&
        (!clocksReady || (!stop && !(se.read(X1E_GENI_STATUS) & 0x1001u)))) {
        const uint32_t now = gcc.read(X1E_GCC_VOTE2);
        if (now != UINT32_MAX) gcc.write(X1E_GCC_VOTE2, now & ~X1E_GCC_WRAP1_S6);
    }
    // Interrupt registration is permanent in ArmCpu. Keep its map alive.
    if (!irqAttached) se.close();
    qup.close();
    gcc.close();
    tlmm.close();
    thread_terminate(current_thread());
}
} // namespace

extern "C" void yoga_bt_read_state(struct yoga_bt_state *state)
{
    // The release store of Ready publishes immutable loader fields.
    bool ready = __atomic_load_n(&telemetry[0], __ATOMIC_ACQUIRE) == Ready;
    state->error = __atomic_load_n(&telemetry[1], __ATOMIC_ACQUIRE);
    if (state->error) return;
    if (!ready) { state->error = EAGAIN; return; }
    if (failed()) { state->error = EIO; return; }
    state->tty_open = x1e_bt_tty_is_open() ? 1u : 0u;
    state->manufacturer = info.manufacturer;
    strlcpy(state->firmware, info.build_info[0] ? info.build_info : "hmtbtfw20.tlv",
            sizeof(state->firmware));
}

extern "C" void yoga_bluetooth_start(void)
{
    int enable = 1;
    PE_parse_boot_argn("yoga-bt", &enable, sizeof(enable));
    if (enable != 1 || yoga_halting() || __atomic_load_n(&started, __ATOMIC_ACQUIRE)) return;
    uint32_t idle = Off;
    __atomic_compare_exchange_n(&telemetry[0], &idle, (uint32_t)Firmware, false,
                                __ATOMIC_RELEASE, __ATOMIC_RELAXED);
    if ((yoga_wireless_mask() & 0x18u) != 0x18u ||
        __atomic_exchange_n(&started, true, __ATOMIC_ACQ_REL)) return;
    record(1, 0);
    thread_t thread = THREAD_NULL;
    kern_return_t status = kernel_thread_start(worker, nullptr, &thread);
    if (status == KERN_SUCCESS) thread_deallocate(thread);
    else {
        record(1, EAGAIN);
        __atomic_store_n(&started, false, __ATOMIC_RELEASE);
    }
}

extern "C" void yoga_bluetooth_sample(uint32_t *out)
{
    for (unsigned i = 0; i < 6; ++i)
        out[i] = __atomic_load_n(&telemetry[i], __ATOMIC_ACQUIRE);
}

// Reject code, QUP version, status, transport flags, depths/counts.
// Only published worker samples are visible here. No diagnostic MMIO.
extern "C" void yoga_bt_detail(uint32_t *v)
{
    for (unsigned i = 0; i < 5; ++i)
        v[i] = __atomic_load_n(&telemetry[6+i], __ATOMIC_ACQUIRE);
}
