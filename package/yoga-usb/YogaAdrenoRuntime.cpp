// SPDX-License-Identifier: MIT
// Live EL1 Adreno X1-85 (X1E-78-100, chip_id 0x43050c01, gen70500 / ADRENO_7XX_GEN2)
// runtime glue: keeps the verified Yoga X1E GPUCC/SMMU-CB1/GMU/HFI/OOB GX power-on
// live and hands the active GPU directly to upstream UniXNU/Adreno740 (SMMU CB0 +
// per-process TTBR0 switching + NativeAdrenoRing + NativeAdrenoSubmit +
// native_adreno_publish + AGXAccelerator/IOAccelerator).
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "AdrenoPM4.h"
#include "NativeAdrenoA740HwInit.h"
#include "NativeAdrenoABI.h"
#include "NativeAdrenoCpInit.h"
#include "NativeAdrenoGpuContext.h"
#include "NativeAdrenoIrq.h"
#include "NativeAdrenoKernelTime.h"
#include "NativeAdrenoMemory.h"
#include "NativeAdrenoPwrup.h"
#include "NativeAdrenoRing.h"
#include "NativeAdrenoSubmit.h"
#include "NativeAdrenoTimer.h"
#include "NativeAdrenoUserClient.h"

#include "YogaAdreno.h"
#include "YogaGpuBringup.h"
#include "YogaInteraction.h"
#include "YogaGpuSample.h"

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t val, uint64_t *fault_esr);
extern const uint8_t *yoga_gen70500_gmu_fw(uint32_t *len);
extern const uint8_t *yoga_gen70500_sqe_fw(uint32_t *len);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern void ml_io_unmap(vm_offset_t addr, vm_size_t size);
extern bool yoga_halting(void);
extern bool yoga_usb_read_zap(uint8_t *buf, uint32_t maxBytes, uint32_t *outBytes);

// Defined here so NativeAdrenoService.cpp (SM8550-specific) is not needed.
volatile uint64_t native_adreno_fence_phys = 0;

// Hidden weak stubs for optional sheng/XNU-level hooks referenced by upstream Adreno740.
// Hidden visibility keeps ld64 -fixup_chains from emitting DYLD_CHAINED_IMPORT entries
// (which XnuPrelink/kc_image.py rejects as "Chained fixup imports are not supported").
__attribute__((weak, visibility("hidden"))) volatile uint32_t native_gpu_dcvs[15] = {};
__attribute__((weak, visibility("hidden"))) unsigned int native_pmap_user_mappings(ppnum_t, void **, uint64_t *, char *) { return 0; }
__attribute__((weak, visibility("hidden"))) void sheng_sched_note_gpu_client_thread(void) {}
__attribute__((weak, visibility("hidden"))) int boot_log_export_put(uint32_t, uint32_t, uint32_t, const void *, uint32_t) { return -1; }

// Symbols from NativeAdrenoPublish.cpp, NativeAdrenoUserClient.cpp, NativeAdrenoVm.cpp, NativeAdrenoSubmit.cpp
extern volatile uint32_t native_adreno_wc_enabled;
extern volatile uint32_t native_adreno_owned_coherent;
extern volatile uint32_t native_adreno_io_coherent;
extern volatile uint32_t native_adreno_walk_coherent[3];
extern volatile uint32_t native_adreno_diag;
extern uint64_t (*native_adreno_vm_now_us)(void);
extern volatile uint32_t native_adreno_table_switches[8];
extern volatile uint32_t native_adreno_cp_aperture[4];
extern volatile uint32_t native_adreno_method_stats[20][4];
extern volatile uint64_t native_adreno_import_diag[10];
extern volatile uint32_t native_adreno_map_fail[7][2];
extern volatile uint32_t native_adreno_window_overflow[4][3];
extern volatile uint64_t native_adreno_import_fail_pa;
extern volatile uint64_t native_adreno_import_fail_offset;
extern void native_adreno_gpu_interrupt(uint32_t status);
extern IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context,
                                  uint32_t *readback, uint64_t *router);
extern int get_preemption_level(void);

struct YogaAdrenoMetalDiagView {
    uint32_t opens, busy, bad, closes, reports, property_reads, foreign_opens, foreign_type;
    uint32_t name_reads, calls, last_selector, last_status, ext_entries, ext_selector;
    uint32_t ext_status, ext_in, ext_out, tunnel_calls, probes, sel_bits[8], mb_maps;
    uint32_t mb_calls, marks_total, marks[16], chk_macf, chk_res, chk_type;
    uint32_t type_pass_lo, type_pass_hi, attach_status, inflight, inflight_since_calls, forced_unmaps;
    char opener[3][17];
    char reader[3][17];
    char name_reader[17];
    char starter[3][17];
    char report[64];
    char report2[64];
    uint32_t grants;
};
extern YogaAdrenoMetalDiagView native_adreno_metal_diag;

extern IOReturn native_adreno_publish(NativeAdrenoVm *vm, NativeAdrenoSubmit *submit, NativeAdrenoRing *ring,
    const NativeAdrenoRingClock *clock, const NativeAdrenoTimer *timer, const NativeAdrenoAbiDeviceInfo *info,
    uint32_t input_bits, uint32_t output_bits);
extern void native_adreno_set_restart(NativeAdrenoRestart restart, void *cookie);
extern uint32_t native_adreno_publish_stats(uint32_t *closed);
extern IOService *native_adreno_published_service(void);
extern bool native_adreno_fences(uint32_t *submitted, uint32_t *retired);

// Staged AGXAccelerator (build-adreno740-accelerator.py -> libAdreno740.a)
void native_adreno_accelerator_static_init(void) __asm__("__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp");
IOService *native_adreno_accelerator_allocate(void);
unsigned native_adreno_accelerator_instance_size(void);
}

namespace {

constexpr uint32_t kGpuBase = 0x03d00000u;
constexpr uint32_t kGpuSize = 0x00090000u;
constexpr uint32_t kGpuccBase = 0x03d90000u;
constexpr uint32_t kGpuccSize = 0x00010000u;
constexpr uint32_t kSmmuBase = 0x03da0000u;
constexpr uint32_t kSmmuSize = 0x00040000u;
constexpr uint32_t kCmdDbBase = 0x81c60000u;
constexpr uint32_t kCmdDbSize = 0x00020000u;
constexpr uint32_t kGmuSptpracPwr = 0x1f8d0u;

struct LiveDmaBuf {
    IOBufferMemoryDescriptor *desc = nullptr;
    uint8_t *va = nullptr;
    uint64_t pa = 0;
    uint32_t bytes = 0;

    bool alloc(uint32_t size, bool contiguous) {
        IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryMapperNone);
        if (contiguous) opts |= static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
        desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, opts, size, UINT64_C(0xfffffffff000));
        if (!desc) return false;
        if (desc->prepare() != kIOReturnSuccess) {
            desc->release();
            desc = nullptr;
            return false;
        }
        va = static_cast<uint8_t *>(desc->getBytesNoCopy());
        if (!va || (reinterpret_cast<uintptr_t>(va) & 4095u) || desc->getLength() != size) {
            free();
            return false;
        }
        bytes = size;
        if (contiguous) {
            IOByteCount segLen = 0;
            pa = desc->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
            if (!pa || (pa & 4095u) || segLen < size || pa + size > (1ULL << 40)) {
                free();
                return false;
            }
        }
        return true;
    }

    uint64_t pagePa(uint32_t off) const {
        if (!desc || off >= bytes) return 0;
        IOByteCount segLen = 0;
        const uint64_t p = desc->getPhysicalSegment(off, &segLen, kIOMemoryMapperNone);
        return (p && !(p & 4095u) && segLen >= 4096u && p < (1ULL << 40)) ? p : 0;
    }

    void free() {
        if (desc) {
            desc->complete();
            desc->release();
            desc = nullptr;
        }
        va = nullptr;
        pa = 0;
        bytes = 0;
    }
};

IOMemoryMap *mapRange(uint32_t base, uint32_t size, IOOptionBits cacheMode, IOOptionBits opts) {
    auto *page = IODeviceMemory::withRange(base, size);
    auto *map = page ? page->map(kIOMapAnywhere | cacheMode | opts) : nullptr;
    if (page) page->release();
    if (!map || !map->getVirtualAddress() || map->getLength() != size ||
        map->getPhysicalAddress() != base) {
        if (map) map->release();
        return nullptr;
    }
    return map;
}

void cleanVa(const void *va, size_t len) {
    uintptr_t p = reinterpret_cast<uintptr_t>(va) & ~uintptr_t(63);
    const uintptr_t end = (reinterpret_cast<uintptr_t>(va) + len + 63u) & ~uintptr_t(63);
    while (p < end) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
        p += 64u;
    }
    __asm__ volatile("dsb sy; isb" ::: "memory");
}

uint64_t readParEl1(const volatile void *va) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(va);
    uint64_t daif = 0;
    uint64_t par = 1ull;
    __asm__ volatile(
        "mrs %0, daif\n"
        "msr daifset, #2\n"
        "at s1e1r, %2\n"
        "isb\n"
        "mrs %1, par_el1\n"
        "msr daif, %0\n"
        : "=&r"(daif), "=&r"(par)
        : "r"(addr)
        : "memory");
    return par;
}

// Persistent live GPU state (must outlive bringup for the lifetime of the kernel).
bool gAttempted = false;
bool gLiveActive = false;
bool gPublished = false;
uint64_t gBringupProgress;
uint64_t gAckPower;
YogaAdreno::CpCycles gCpCycles{};
uint32_t gMetalStage = 0;
uint32_t gMetalRegistered = 0;
int gMetalKext = -99;
IOReturn gMetalStatus = kIOReturnNotReady;
IOService *gMetalAccelerator;
constexpr uint64_t kSelfTestPending = uint64_t(uint32_t(kIOReturnNotReady)) << 32;
uint64_t gSelfTestProgress = kSelfTestPending;
uint32_t gSelfTestFence;
uint32_t gRestartCount = 0;
uint32_t gResetPulses;
bool gZapLoaded = false;
NativeAdrenoMemory gZapMetadata;

IOMemoryMap *gCcMap = nullptr;
IOMemoryMap *gSmmuMap = nullptr;
IOMemoryMap *gGpuMap = nullptr;
volatile uint32_t *gCc = nullptr;
volatile uint32_t *gSmmu = nullptr;
volatile uint32_t *gGpu = nullptr;

LiveDmaBuf gCb1Pt;
LiveDmaBuf gGmuMisc;
LiveDmaBuf gIcache;

NativeAdrenoGmuContextReport gCtxReport{};
NativeAdrenoGpuBuffer gGpuBuffers[GpuBufferCount]{};
IOMemoryMap *gGpuMaps[GpuBufferCount]{};
volatile uint8_t *gGpuCpu[GpuBufferCount]{};

NativeAdrenoRing gRing;
NativeAdrenoCpInit gCpInit;
NativeAdrenoIrq gIrq;
NativeAdrenoTimer gTimer;
NativeAdrenoSubmit gSubmit;

// Adreno X1-85 (0x43050c01, ADRENO_7XX_GEN2): Linux a7xx_catalog.c + ubwc_config.c (x1e80100).
// 3 MiB GMEM, UBWC 4.0, swizzle levels 2+3 (0x6), highest bank bit 16, 8-channel macrotile.
NativeAdrenoAbiDeviceInfo gYogaDeviceInfo = {
    0x43050c01u,
    3u << 20,
    0x1000000ull,
    0x1fffffffff000ull,
    GpuClientVaStart,
    0,
    16u,
    6u,
    1u,
    4u,
    NativeAdrenoDeviceClientIova,
    0u,
};

uint32_t gpuRd(uint32_t dw) {
    if (!gGpu || (dw * 4u) >= kGpuSize) return 0xffffffffu;
    uint32_t v = 0xffffffffu;
    uint64_t esr = 0;
    (void)yoga_safe_mmio_rd32(gGpu + dw, &v, &esr);
    return v;
}

void gpuWr(uint32_t dw, uint32_t v) {
    if (!gGpu || (dw * 4u) >= kGpuSize) return;
    uint64_t esr = 0;
    (void)yoga_safe_mmio_wr32(gGpu + dw, v, &esr);
}

void gpuWr64(uint32_t dw, uint64_t v) {
    gpuWr(dw, static_cast<uint32_t>(v & 0xffffffffu));
    gpuWr(dw + 1u, static_cast<uint32_t>(v >> 32));
}

int ringWrite(void *, uint32_t reg, uint32_t val) {
    if (!gGpu || (reg * 4u) >= kGpuSize) return 1;
    uint64_t esr = 0;
    return yoga_safe_mmio_wr32(gGpu + reg, val, &esr) ? 0 : 1;
}

int ringRead(void *, uint32_t reg, uint32_t *val) {
    if (!gGpu || !val || (reg * 4u) >= kGpuSize) return 1;
    uint64_t esr = 0;
    return yoga_safe_mmio_rd32(gGpu + reg, val, &esr) ? 0 : 1;
}

int ringBarrier(void *) {
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

int ringPublish(void *, const volatile uint32_t *, size_t) {
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

int ringAcquire(void *, volatile uint32_t *, size_t) {
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

uint64_t ringNow(void *) {
    uint64_t us = 0;
    NativeAdrenoKernelTime::now_us(nullptr, &us);
    return us;
}

uint64_t vmNowUs(void) {
    return ringNow(nullptr);
}

volatile bool gGpuIrqAttached = false;
volatile uint32_t gGpuIrqCount = 0;
volatile uint32_t gGpuIrqSeen = 0;
volatile uint32_t gGpuIrqEmpty = 0;
uint32_t gCpErrorIrqs;
uint64_t gCpErrorStatus;
uint32_t gGpuIrqAttachSt = 0xdead;
uint32_t gGpuIrqReadback = 0;
uint64_t gGpuIrqRouter = ~0ull;

#include "YogaAdrenoDcvs.inc"

void yogaGpuIrq(void *) {
    const uint32_t status = gpuRd(A740_RBBM_INT_0_STATUS);
    if (status) gpuWr(A740_RBBM_INT_CLEAR_CMD, status);
    gGpuIrqSeen = gGpuIrqSeen | status;
    __atomic_fetch_add(&gGpuIrqCount, 1u, __ATOMIC_RELAXED);
    // The pinned A7XX decoder identifies bit 9 as CP_HW_ERROR. Preserve
    // the hardware words before hangcheck can issue a reset.
    if (status != UINT32_MAX && (status & (1u << 9))) {
        const uint32_t cp = gpuRd(A740_CP_INTERRUPT_STATUS);
        const uint32_t hw = gpuRd(A740_CP_HW_FAULT);
        __atomic_store_n(&gCpErrorStatus, uint64_t(hw) << 32 | cp, __ATOMIC_RELAXED);
        __atomic_fetch_add(&gCpErrorIrqs, 1u, __ATOMIC_RELEASE);
    }
    gGpuIrqEmpty = status ? 0u : (gGpuIrqEmpty + 1u);
    if (gGpuIrqEmpty > 100000u) gpuWr(A740_RBBM_INT_0_MASK, 0u);
    native_adreno_gpu_interrupt(status);
    thread_wakeup(event_t(&gGpuIrqCount));
    // Sample after notifying waiters. Stop observing after any restart:
    // the old counter epoch and selector ownership no longer apply.
    if (status == (1u << 20) && __atomic_load_n(&gLiveActive, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&gRestartCount, __ATOMIC_ACQUIRE)) {
        gCpCycles.capture(uint32_t(ringNow(nullptr)), [](uint32_t reg, uint32_t &val) {
            return ringRead(nullptr, reg, &val) == 0;
        });
    }
}

int ringIdle(void *) {
    if (gGpuIrqAttached && ml_get_interrupts_enabled() && !ml_at_interrupt_context() && get_preemption_level() == 0) {
        assert_wait_timeout(event_t(&gGpuIrqCount), THREAD_UNINT, 1000u, NSEC_PER_USEC);
        (void)thread_block(THREAD_CONTINUE_NULL);
    } else {
        IODelay(25);
    }
    return 0;
}

int timerRead(void *, uint32_t reg, uint32_t *val) {
    return ringRead(nullptr, reg, val);
}

int gmuTimerRead(void *, uint32_t reg, uint32_t *val) {
    // NativeAdrenoTimer GMU offsets (0x14220/0x14224) are byte offsets from GMU base (gpu + 0x6a000).
    if (!gGpu || !val || (reg & 3u) || (0x6a000u + reg + 4u) > kGpuSize) return 1;
    uint64_t esr = 0;
    return yoga_safe_mmio_rd32(gGpu + (0x6a000u + reg) / 4u, val, &esr) ? 0 : 1;
}

bool readDramPage(uint64_t pa, uint32_t *out, uint64_t *parOut = nullptr) {
    const vm_offset_t page = ml_io_map_unmappable(
        static_cast<vm_offset_t>(pa), 0x1000u, 0x7u /* VM_WIMG_IO */);
    if (!page) return false;
    auto *p = reinterpret_cast<const volatile uint32_t *>(page);
    out[0] = p[0];
    if (parOut) *parOut = readParEl1(p);
    for (unsigned i = 1u; i < 1024u; ++i) out[i] = p[i];
    ml_io_unmap(page, 0x1000u);
    return true;
}

bool cpFence(const uint32_t *words, size_t count) {
    static const NativeAdrenoRingClock clk{nullptr, ringNow, ringIdle};
    uint32_t fence = 0, obs = 0;
    if (gRing.submit(words, count, &fence)) return false;
    return gRing.wait(fence, &clk, 200000u, &obs) == NativeAdrenoRingFenceComplete;
}

bool gpuCopyPage(uint64_t src, uint64_t dst) {
    uint32_t words[8] = {};
    if (AdrenoPM4Type7(0x75u, 5u, &words[0]) != AdrenoPM4Success ||
        AdrenoPM4Type7(0x12u, 0u, &words[6]) != AdrenoPM4Success) return false;
    words[1] = 1024u;
    words[2] = static_cast<uint32_t>(src);
    words[3] = static_cast<uint32_t>(src >> 32);
    words[4] = static_cast<uint32_t>(dst);
    words[5] = static_cast<uint32_t>(dst >> 32);
    return cpFence(words, 7u);
}

struct YogaScmRes {
    int64_t a0;
    uint64_t a1;
    uint32_t ms;
    unsigned resumes;
};

YogaScmRes yogaScmCall(uint64_t fn, uint64_t arginfo, uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3 = 0) {
    uint64_t first = fn, a6 = 0;
    const uint64_t start = ringNow(nullptr);
    auto done = [&](int64_t a0, uint64_t a1, unsigned resumes) {
        return YogaScmRes{a0, a1, static_cast<uint32_t>((ringNow(nullptr) - start) / 1000u), resumes};
    };
    for (unsigned resume = 0, busy = 0; resume < 10000u;) {
        register uint64_t x0 asm("x0") = first;
        register uint64_t x1 asm("x1") = arginfo;
        register uint64_t x2 asm("x2") = p0;
        register uint64_t x3 asm("x3") = p1;
        register uint64_t x4 asm("x4") = p2;
        register uint64_t x5 asm("x5") = p3;
        register uint64_t x6 asm("x6") = a6;
        register uint64_t x7 asm("x7") = 0;
        __asm__ volatile("smc #0"
                         : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                         :
                         : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
        if (x0 == 1) {
            first = 1;
            a6 = x6;
            ++resume;
            continue;
        }
        if (static_cast<int64_t>(x0) == -12 && busy++ < 20u) {
            first = fn;
            a6 = 0;
            IOSleep(30);
            continue;
        }
        return done(static_cast<int64_t>(x0), x1, resume);
    }
    return done(-1000, 0, 10000u);
}

uint32_t rd32le(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
uint16_t rd16le(const uint8_t *p) { return uint16_t(p[0] | (uint16_t(p[1]) << 8)); }

void yogaOpenCpAperture() {
    unsigned wanted = 1u;
    PE_parse_boot_argn("gpu-aperture", &wanted, sizeof(wanted));
    if (!wanted) return;
    // QCOM_SCM_INFO_IS_CALL_AVAIL for SVC_MP(0x0c) / CP_SMMU_APERTURE_ID(0x1b).
    const YogaScmRes avail = yogaScmCall(0x42000601u, 1u, 0x02000000u | (0x0cu << 8) | 0x1bu, 0u, 0u);
    native_adreno_cp_aperture[0] = avail.a0 ? (0x80000000u | static_cast<uint32_t>(avail.a0))
                                            : static_cast<uint32_t>(avail.a1);
    if (avail.a0 || !avail.a1) {
        native_adreno_cp_aperture[1] = 0xffffffffu;
    } else {
        const YogaScmRes r = yogaScmCall(0x42000c1bu, 4u, 0xffff0000u | (0u << 8) | 0u,
                                         0xffffffffu, 0xffffffffu, 0xffffffffu);
        native_adreno_cp_aperture[1] = static_cast<uint32_t>(r.a0);
    }
    IOLog("Yoga GPU aperture: avail=%x res=%x\n",
          native_adreno_cp_aperture[0], native_adreno_cp_aperture[1]);
}

void yogaZapAndSecure() {
    // Lenovo Yoga Slim 7x (83ED / x1e80100): hamoa.dtsi gpu_microcode_mem = 0x8d9fe000, size = 0x2000, PAS 13.
    constexpr uint64_t kZapPhys = 0x8d9fe000ull;
    constexpr uint32_t kZapBytes = 0x2000u;
    constexpr uint32_t kGpuPasId = 13u;
    constexpr uint64_t kScmPilInit = 0x42000201u;
    constexpr uint64_t kScmPilMem  = 0x42000202u;
    constexpr uint64_t kScmPilAuth = 0x42000205u;

    unsigned wanted = 1u;
    PE_parse_boot_argn("gpu-zap", &wanted, sizeof(wanted));
    const uint32_t trustBefore = gpuRd(A740_RBBM_SECVID_TRUST_CNTL);
    static uint8_t zapBuf[16384];
    uint32_t zapLen = 0u;
    if (!wanted || !yoga_usb_read_zap(zapBuf, sizeof(zapBuf), &zapLen) || zapLen < 52u) {
        gpuWr(A740_RBBM_SECVID_TRUST_CNTL, 0u);
        const uint32_t trustAfter = gpuRd(A740_RBBM_SECVID_TRUST_CNTL);
        IOLog("Yoga GPU zap: fallback wanted=%u len=%u trust=%x->%x\n",
              wanted, zapLen, trustBefore, trustAfter);
        return;
    }

    int stg = 1;
    int64_t initA0 = -99, memA0 = -99, authA0 = -99;
    uint64_t initA1 = 0, memA1 = 0, authA1 = 0;
    uint32_t secRes = 99u;
    const uint8_t *fw = zapBuf;
    const uint64_t size = zapLen;
    do {
        if (fw[0] != 0x7f || fw[1] != 'E' || fw[2] != 'L' || fw[3] != 'F' || fw[4] != 1) { stg = -1; break; }
        const uint32_t phoff = rd32le(fw + 28u);
        const unsigned phent = rd16le(fw + 42u), phnum = rd16le(fw + 44u);
        if (phent != 32u || phnum < 2u || phnum > 16u || phoff + uint64_t(phnum) * 32u > size) { stg = -2; break; }
        auto ph = [&](unsigned i, unsigned field) { return rd32le(fw + phoff + i * 32u + field * 4u); };
        if (ph(0u, 0u) == 1u) { stg = -3; break; }
        unsigned hash = 0u;
        for (unsigned i = 1u; i < phnum && !hash; ++i) {
            if (((ph(i, 6u) >> 24) & 7u) == 2u) hash = i;
        }
        if (!hash) { stg = -4; break; }
        uint64_t lo = ~0ull, hi = 0ull;
        bool relocate = false;
        for (unsigned i = 0u; i < phnum; ++i) {
            if (ph(i, 0u) != 1u || ((ph(i, 6u) >> 24) & 7u) == 2u || !ph(i, 5u)) continue;
            if (ph(i, 6u) & (1u << 27)) relocate = true;
            if (ph(i, 3u) < lo) lo = ph(i, 3u);
            const uint64_t end = (uint64_t(ph(i, 3u)) + ph(i, 5u) + 0xfffu) & ~0xfffull;
            if (end > hi) hi = end;
        }
        if (lo >= hi || hi - lo > kZapBytes) { stg = -5; break; }
        const uint64_t ehdr = ph(0u, 4u), hashBytes = ph(hash, 4u), hashOff = ph(hash, 1u);
        if (ehdr > size || hashOff + hashBytes > size || ehdr + hashBytes > 0x4000u) { stg = -6; break; }

        stg = 2;
        const size_t metaBytes = static_cast<size_t>((ehdr + hashBytes + 0xfffu) & ~0xfffull);
        if (gZapMetadata.allocate(metaBytes, 40u, true, metaBytes) || gZapMetadata.spanCount() != 1u) { stg = -7; break; }
        auto *meta = static_cast<uint8_t *>(gZapMetadata.mapping());
        for (uint64_t i = 0; i < ehdr; ++i) meta[i] = fw[i];
        for (uint64_t i = 0; i < hashBytes; ++i) meta[ehdr + i] = fw[hashOff + i];
        if (gZapMetadata.publishForDevice(0u, metaBytes, true)) { stg = -8; break; }

        stg = 3;
        YogaScmRes r = yogaScmCall(kScmPilInit, 2u | (2u << 6), kGpuPasId, gZapMetadata.spans()[0].physical, 0u);
        initA0 = r.a0; initA1 = r.a1;
        if (r.a0 || r.a1) break;

        if (relocate) {
            stg = 4;
            r = yogaScmCall(kScmPilMem, 3u, kGpuPasId, kZapPhys, hi - lo);
            memA0 = r.a0; memA1 = r.a1;
            if (r.a0 || r.a1) break;
        }

        stg = 5;
        {
            IODeviceMemory *m = IODeviceMemory::withRange(kZapPhys, kZapBytes);
            IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
            if (m) m->release();
            if (!map) { stg = -9; break; }
            auto *region = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
            const uint64_t base = relocate ? lo : kZapPhys;
            bool copyOk = true;
            for (unsigned i = 0u; i < phnum && copyOk; ++i) {
                if (ph(i, 0u) != 1u || ((ph(i, 6u) >> 24) & 7u) == 2u || !ph(i, 5u)) continue;
                const uint64_t at = uint64_t(ph(i, 3u)) - base;
                const uint64_t file = ph(i, 4u), mem = ph(i, 5u), off = ph(i, 1u);
                if (ph(i, 3u) < base || at + mem > kZapBytes || file > mem || off + file > size) {
                    copyOk = false;
                    break;
                }
                for (uint64_t b = 0; b < file; ++b) region[at + b] = fw[off + b];
                for (uint64_t b = file; b < mem; ++b) region[at + b] = 0u;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            map->release();
            if (!copyOk) { stg = -10; break; }
        }

        stg = 6;
        r = yogaScmCall(kScmPilAuth, 1u, kGpuPasId, 0u, 0u);
        authA0 = r.a0; authA1 = r.a1;
        if (r.a0 || r.a1) break;

        stg = 7;
        uint32_t words[2] = {};
        uint32_t fence = 0u, obs = 0u;
        if (AdrenoPM4Type7(0x66u, 1u, &words[0]) != AdrenoPM4Success || gRing.submit(words, 2u, &fence)) {
            stg = -11;
            break;
        }
        static const NativeAdrenoRingClock clk{nullptr, ringNow, ringIdle};
        secRes = static_cast<uint32_t>(gRing.wait(fence, &clk, 200000u, &obs));
        if (secRes == 0u) {
            stg = 9;
            gZapLoaded = true;
        } else {
            stg = 8;
        }
    } while (false);

    if (!gZapLoaded) {
        gpuWr(A740_RBBM_SECVID_TRUST_CNTL, 0u);
    }
    const uint32_t trustAfter = gpuRd(A740_RBBM_SECVID_TRUST_CNTL);
    IOLog("Yoga GPU zap: len=%u stg=%d init=%lld/%llu mem=%lld/%llu auth=%lld/%llu sec=%u trust=%x->%x\n",
          zapLen, stg,
          static_cast<long long>(initA0), static_cast<unsigned long long>(initA1),
          static_cast<long long>(memA0), static_cast<unsigned long long>(memA1),
          static_cast<long long>(authA0), static_cast<unsigned long long>(authA1),
          secRes, trustBefore, trustAfter);
}

// Prove bidirectional CPU<->GPU hardware IO-coherence on X1-85 (0x43050c01, ADRENO_QUIRK_HAS_CACHED_COHERENT)
// before advertising NativeAdrenoParamsOwnedCoherent (required by Turnip/metal2vulkan SHARED_MEMORY floor).
bool yogaWalkProbe(NativeAdrenoVm *vm) {
    constexpr uint64_t kBase = 0x18100000ull;
    constexpr uint32_t kBytes = 2u * 4096u;
    auto *buf = static_cast<uint8_t *>(IOMallocAligned(kBytes, 4096u));
    if (!buf) return false;
    auto *A = reinterpret_cast<volatile uint32_t *>(buf);
    auto *B = A + 1024u;
    for (unsigned i = 0; i < 1024u; ++i) { A[i] = 0x66660000u | i; B[i] = 0u; }
    (void)NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
    NativeAdrenoMemory mem;
    IOReturn st = mem.importTask(kernel_task, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buf)), kBytes, 40u, kBytes);
    uint64_t phys[2] = {};
    for (size_t j = 0; !st && j < mem.spanCount(); ++j) {
        for (size_t at = 0; at < mem.spans()[j].bytes; at += 4096u) {
            const size_t idx = (mem.spans()[j].offset + at) / 4096u;
            if (idx < 2u) phys[idx] = mem.spans()[j].physical + at;
        }
    }
    static uint32_t words[1024];
    unsigned dirtyAt = 0, copied = 0;
    uint32_t fault[4] = {};
    for (unsigned attempt = 0; attempt < 8u && !st && phys[0] && phys[1] && !dirtyAt; ++attempt) {
        uint64_t handle = 0, pte = 0;
        native_adreno_walk_coherent[0] = 1u;
        st = vm->map(&mem, 0u, kBase + attempt * 0x200000ull, 3u, 1u, 3u, &handle);
        native_adreno_walk_coherent[0] = 0u;
        if (st) break;
        if (vm->leafPhysical(phys[0], &pte) && readDramPage(pte & ~0xfffull, words)) {
            const uint64_t inDram = uint64_t(words[(pte & 0xfffu) / 4u]) |
                                    (uint64_t(words[(pte & 0xfffu) / 4u + 1u]) << 32);
            if ((inDram & 0x0000fffffffff000ull) != phys[0]) {
                dirtyAt = attempt + 1u;
                const uint64_t iova = kBase + attempt * 0x200000ull;
                if (gpuCopyPage(iova, iova + 4096u) && readDramPage(phys[1], words)) {
                    for (unsigned i = 0; i < 1024u; ++i) copied += (words[i] == (0x66660000u | i));
                }
                (void)vm->faultState(fault);
            }
        }
        (void)vm->unmap(handle);
    }
    if (fault[0]) {
        uint32_t far[3] = {};
        if (NativeAdrenoGpuContext *context = NativeAdrenoGpuContextObject()) {
            (void)context->clearFault(fault[0], far);
        }
    }
    const bool pass = !st && dirtyAt && copied == 1024u && !fault[0];
    (void)NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
    (void)mem.release();
    IOFreeAligned(buf, kBytes);
    IOLog("Yoga GPU walk-probe: d=%u copied=%u/1024 fault=%x st=0x%x -> %s\n",
          dirtyAt, copied, fault[0], unsigned(st), pass ? "on" : "off");
    return pass;
}

void yogaCoherenceProbe(NativeAdrenoVm *vm) {
    unsigned wanted = 1u;
    PE_parse_boot_argn("gpu-coherent", &wanted, sizeof(wanted));
    if (!wanted || !vm) {
        IOLog("Yoga GPU coherence: skip wanted=%u vm=%u\n", wanted, unsigned(vm != nullptr));
        return;
    }
    constexpr uint64_t kIovaCoh = 0x18000000ull;
    constexpr uint64_t kIovaNc  = 0x18010000ull;
    constexpr uint32_t kBytes   = 5u * 4096u;
    auto *buf = static_cast<uint8_t *>(IOMallocAligned(kBytes, 4096u));
    NativeAdrenoMemory mem;
    uint64_t hCoh = 0, hNc = 0;
    IOReturn st = buf ? mem.importTask(kernel_task, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buf)), kBytes, 40u, kBytes)
                      : kIOReturnNoMemory;
    unsigned step = 1u, dirtyLines = 0u, dirtyGpu = 0u, rdNew = 0u, rdOld = 0u, rdCpu = 0u, wrCpu = 0u, wrDram = 0u;
    uint64_t bufPar = 0, dramPar = 0;
    uint32_t w0 = 0, dnc0 = 0, d0 = 0, t0 = 0;
    // Map only one cache/shareability class at a time; NativeAdrenoVm::preflight refuses
    // simultaneous cross-class aliases of the same physical pages (kIOReturnBadArgument).
    if (!st) { step = 2u; st = vm->map(&mem, 0u, kIovaNc, 3u, 0u, 2u, &hNc); }
    uint64_t phys[5] = {};
    for (size_t j = 0; !st && j < mem.spanCount(); ++j) {
        for (size_t at = 0; at < mem.spans()[j].bytes; at += 4096u) {
            const size_t idx = (mem.spans()[j].offset + at) / 4096u;
            if (idx < 5u) phys[idx] = mem.spans()[j].physical + at;
        }
    }
    static uint32_t words[1024];
    bool pass = false;
    if (!st && phys[0] && phys[1] && phys[2] && phys[3] && phys[4]) {
        step = 3u;
        auto *S   = reinterpret_cast<volatile uint32_t *>(buf);
        auto *D   = S + 1024u;
        auto *R   = S + 2048u;
        auto *T   = S + 3072u;
        auto *Dnc = S + 4096u;
        // Phase 1 (diagnostic): check whether Oryon Device-GRE (readDramPage) and GPU Normal-NC
        // Outer-Shareable (hNc, wb=0, sh=2) snoop CPU L1/L2 on X1E80100. Run gpuCopyPage(hNc)
        // before readDramPage so Device-GRE cannot disturb S lines first.
        for (unsigned i = 0; i < 1024u; ++i) { S[i] = 0x11110000u | i; Dnc[i] = 0u; }
        st = NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
        for (unsigned i = 0; i < 1024u; ++i) S[i] = 0x22220000u | i;
        __asm__ volatile("dsb sy" ::: "memory");
        bufPar = readParEl1(S);
        if (!st && gpuCopyPage(kIovaNc, kIovaNc + 4u * 4096u)) {
            (void)NativeAdrenoMaintainOwnedPages(buf + 4u * 4096u, 4096u, NativeAdrenoInvalidate);
            dnc0 = Dnc[0];
            for (unsigned i = 0; i < 1024u; i += 16u) dirtyGpu += (Dnc[i] == (0x11110000u | i));
        }
        if (!st && readDramPage(phys[0], words, &dramPar)) {
            w0 = words[0];
            for (unsigned i = 0; i < 1024u; i += 16u) dirtyLines += (words[i] == (0x11110000u | i));
        }
        if (hNc) { IOReturn ust = vm->unmap(hNc); hNc = 0; if (!st) st = ust; }

        // Phase 2: switch exclusively to coherent WB-IS mapping (hCoh, wb=1, sh=3) and always
        // run both directions of the hardware IO-coherence proof:
        //   - Step 4 (CPU -> GPU): CPU writes S=0x2222xxxx without cleaning; GPU copies S -> D.
        //   - Step 5/6 (GPU -> CPU): CPU loads all 64 cache lines of T=0x4444xxxx into hot L1D,
        //     GPU overwrites T with R=0x3333xxxx, and CPU reads T without dc ivac. Only genuine
        //     hardware cache snooping can invalidate CPU L1D so wrCpu == 1024.
        if (!st) st = vm->map(&mem, 0u, kIovaCoh, 3u, 1u, 3u, &hCoh);
        if (!st) {
            for (unsigned i = 0; i < 1024u; ++i) {
                S[i] = 0x11110000u | i;
                D[i] = 0u;
                R[i] = 0x33330000u | i;
                T[i] = 0x44440000u | i;
            }
            st = NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
            for (unsigned i = 0; i < 1024u; ++i) S[i] = 0x22220000u | i;
            __asm__ volatile("dsb sy" ::: "memory");
        }
        if (!st) {
            step = 4u;
            if (gpuCopyPage(kIovaCoh, kIovaCoh + 4096u)) {
                step = 5u;
                d0 = D[0];
                for (unsigned i = 0; i < 1024u; ++i) rdCpu += (D[i] == (0x22220000u | i));
                if (readDramPage(phys[1], words)) {
                    for (unsigned i = 0; i < 1024u; ++i) {
                        rdNew += (words[i] == (0x22220000u | i));
                        rdOld += (words[i] == (0x11110000u | i));
                    }
                }
            }
        }
        if (!st && step == 5u) st = NativeAdrenoMaintainOwnedPages(const_cast<uint32_t *>(T), 4096u, NativeAdrenoClean);
        uint32_t touch = 0u;
        for (unsigned i = 0; i < 1024u; ++i) touch += T[i];
        __asm__ volatile("dsb sy" ::: "memory");
        if (!st && step == 5u && gpuCopyPage(kIovaCoh + 8192u, kIovaCoh + 12288u)) {
            step = 6u;
            t0 = T[0];
            for (unsigned i = 0; i < 1024u; ++i) wrCpu += (T[i] == (0x33330000u | i));
            if (readDramPage(phys[3], words)) {
                for (unsigned i = 0; i < 1024u; ++i) wrDram += (words[i] == (0x33330000u | i));
            }
        }
        (void)touch;
        pass = (step == 6u) && (rdNew == 1024u) && (rdCpu == 1024u) && (wrCpu == 1024u) && (wrDram == 1024u);
    }
    if (hNc) (void)vm->unmap(hNc);
    if (hCoh) (void)vm->unmap(hCoh);
    if (buf) (void)NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
    (void)mem.release();
    if (buf) IOFreeAligned(buf, kBytes);
    native_adreno_io_coherent = pass ? 1u : 0u;
    unsigned walk = 1u;
    PE_parse_boot_argn("gpu-walk", &walk, sizeof(walk));
    native_adreno_walk_coherent[0] = (pass && walk && yogaWalkProbe(vm)) ? 1u : 0u;
    IOLog("Yoga GPU coherence: d=%u/64 dg=%u/64 r=%u/%u rc=%u w=%u/%u st=0x%x k=%u dnc0=%x d0=%x t0=%x w0=%x bpar=%llx dpar=%llx -> io=%u owned=%u walk=%u\n",
          dirtyLines, dirtyGpu, rdNew, rdOld, rdCpu, wrCpu, wrDram, unsigned(st), step,
          dnc0, d0, t0, w0,
          static_cast<unsigned long long>(bufPar), static_cast<unsigned long long>(dramPar),
          native_adreno_io_coherent, native_adreno_owned_coherent, native_adreno_walk_coherent[0]);
}

uint32_t cb0Fsr() {
    if (!gSmmu || !gCtxReport.id1) return 0xffffffffu;
    const uint32_t id1 = gCtxReport.id1;
    const size_t page = (id1 >> 31) ? 0x10000u : 0x1000u;
    const size_t bank0 = page << (((id1 >> 28) & 7u) + 1u);
    if (bank0 + 0x5cu > kSmmuSize) return 0xffffffffu;
    uint32_t v = 0xffffffffu;
    uint64_t esr = 0;
    (void)yoga_safe_mmio_rd32(gSmmu + (bank0 + 0x58u) / 4u, &v, &esr);
    return v;
}

void gpuSetActlr() {
    const uint32_t id1 = gCtxReport.id1;
    if (!gSmmu || !id1) return;
    const size_t page = (id1 >> 31) ? 0x10000u : 0x1000u;
    const size_t bank0 = page << (((id1 >> 28) & 7u) + 1u);
    if (bank0 + 0x800u > kSmmuSize) return;
    uint64_t esr = 0;
    uint32_t v = 0;
    (void)yoga_safe_mmio_wr32(gSmmu + (bank0 + 0x004u) / 4u, 0x301u, &esr);
    (void)yoga_safe_mmio_wr32(gSmmu + (bank0 + 0x618u) / 4u, 0u, &esr);
    (void)yoga_safe_mmio_wr32(gSmmu + (bank0 + 0x7f0u) / 4u, 0u, &esr);
    for (unsigned i = 0; i < 1000u; ++i) {
        if (!yoga_safe_mmio_rd32(gSmmu + (bank0 + 0x7f4u) / 4u, &v, &esr) || !(v & 1u)) break;
        IODelay(1);
    }
}

void yogaGpuHwInit() {
    gpuWr(A740_GBIF_HALT, 0u);
    (void)gpuRd(A740_GBIF_HALT);
    gpuWr(A740_RBBM_GBIF_HALT, 0u);
    (void)gpuRd(A740_RBBM_GBIF_HALT);
    gpuWr(A740_RBBM_SECVID_TSB_CNTL, 0u);
    gpuWr64(A740_RBBM_SECVID_TSB_TRUSTED_BASE, 0ull);
    gpuWr(A740_RBBM_SECVID_TSB_TRUSTED_SIZE, 0u);

    // a6xx_set_hwcg(true): Linux a7xx_catalog.c uses a740_hwcg + 0x00020202 for 0x43050c01.
    gpuWr(A740_GPU_GMU_AO_GMU_CGC_MODE_CNTL, 0x00020202u);
    gpuWr(A740_GPU_GMU_AO_GMU_CGC_DELAY_CNTL, 0x10111u);
    gpuWr(A740_GPU_GMU_AO_GMU_CGC_HYST_CNTL, 0x5555u);
    if (gpuRd(A740_RBBM_CLOCK_CNTL) != 0x8aa8aa82u) {
        for (unsigned i = 0; i < NATIVE_ADRENO_A740_HWCG_COUNT; ++i) {
            gpuWr(NativeAdrenoA740Hwcg[i][0], NativeAdrenoA740Hwcg[i][1]);
        }
        gpuWr(A740_RBBM_CLOCK_CNTL, 0x8aa8aa82u);
    }

    gpuWr(A740_RBBM_GBIF_CLIENT_QOS_CNTL, 0x02120212u);
    gpuWr(A740_UCHE_GBIF_GX_CONFIG, 0x010240e0u);
    gpuWr(A740_RBBM_PERFCTR_GPU_BUSY_MASKED, 0xffffffffu);
    gpuWr64(A740_UCHE_TRAP_BASE, 0x1fffffffff000ull);
    gpuWr64(A740_UCHE_WRITE_THRU_BASE, 0x1fffffffff000ull);
    gpuWr64(A740_UCHE_GMEM_RANGE_MIN, 0x01000000ull);
    gpuWr64(A740_UCHE_GMEM_RANGE_MAX, 0x01000000ull + 3ull * 0x100000ull - 1ull);
    gpuWr(A740_UCHE_CACHE_WAYS, 1u << 23);
    gpuWr(A740_CP_AHB_CNTL, 1u);
    gpuWr(A740_RBBM_PERFCTR_CNTL, 1u);
    gpuWr(YogaAdreno::CpCycles::kSelect, 0u /* PERF_CP_ALWAYS_COUNT */);
    gpuWr(A740_RBBM_INTERFACE_HANG_INT_CNTL, (1u << 30) | 0x00cfffffu);
    gpuWr(A740_UCHE_CLIENT_PF, (1u << 7) | 1u);
    // Linux a6xx_gpu.c:1364 adreno_is_x185() bicubic weights table (TPL1_BICUBIC_WEIGHTS_TABLE 0..4).
    gpuWr(0xb608u, 0u);
    gpuWr(0xb609u, 0x3fe05ff4u);
    gpuWr(0xb60au, 0x3fa0ebeeu);
    gpuWr(0xb60bu, 0x3f5193edu);
    gpuWr(0xb60cu, 0x3f0243f0u);

    // a6xx_set_cp_protect: Linux a7xx_catalog.c uses a730_protect for 0x43050c01.
    gpuWr(A740_CP_PROTECT_CNTL, (1u << 0) | (1u << 1) | (1u << 3));
    for (unsigned i = 0; i < NATIVE_ADRENO_A740_PROTECT_COUNT; ++i) {
        gpuWr(A740_CP_PROTECT + NativeAdrenoA740Protect[i][0], NativeAdrenoA740Protect[i][1]);
    }
    gpuWr(A740_UCHE_CMDQ_CONFIG, (6u << 16) | (6u << 12) | (9u << 8) | (1u << 3) | (1u << 2) | 2u);
    gpuWr(A740_CP_APRIV_CNTL, 0x6fu);
    gpuWr(A740_CP_BV_APRIV_CNTL, 0x0fu);
    gpuWr(A740_CP_LPAC_APRIV_CNTL, 0x0fu);
    gpuWr(A740_RB_CMP_DBG_ECO_CNTL, gpuRd(A740_RB_CMP_DBG_ECO_CNTL) | (1u << 11));

    // UBWC 4.0, HBB 16, swizzle levels 2+3, macrotile 8-channel (ubwc_config.c x1e80100).
    gpuWr(A740_RB_NC_MODE_CNTL, (1u << 11) | (1u << 4) | (3u << 1));
    gpuWr(A740_TPL1_NC_MODE_CNTL, 3u << 1);
    gpuWr(A740_SP_NC_MODE_CNTL, (2u << 4) | (3u << 1));
    for (uint32_t pipe = 1u; pipe <= 2u; ++pipe) {
        gpuWr(A740_CP_APERTURE_CNTL_HOST, pipe << 12);
        gpuWr(A740_GRAS_NC_MODE_CNTL, 3u << 5);
    }
    gpuWr(A740_CP_APERTURE_CNTL_HOST, 0u);
    gpuWr(A740_UCHE_MODE_CNTL, 3u << 21);
    gpuWr(A740_RBBM_NC_MODE_CNTL, 1u);
    // a6xx_preempt_hw_init baseline (RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE + CP_CONTEXT_SWITCH_SMMU_INFO).
    gpuWr(0x8e50u, 1u);
    gpuWr64(0x08a1u, 0ull);

    gpuWr(A740_RBBM_INT_CLEAR_CMD, 0xffffffffu);
    gpuWr(A740_RBBM_INT_0_MASK, 0x33d283c2u);
    gpuWr64(A740_CP_SQE_INSTR_BASE, gGpuBuffers[0].iova);
}

IOReturn yogaGpuRestart(void *, NativeAdrenoRing *ring, uint32_t completed) {
    __atomic_fetch_add(&gRestartCount, 1u, __ATOMIC_RELEASE);
    gCpCycles.clear();
    if (!ring) return kIOReturnBadArgument;
    if ((gpuRd(kGmuSptpracPwr) & 3u) == 0u) gpuWr(A740_CP_SQE_CNTL, 3u);
    IOReturn status = ring->busHalt(true, 1000000u);
    if (status) return status;
    gpuWr(A740_RBBM_SW_RESET_CMD, 1u);
    (void)gpuRd(A740_RBBM_SW_RESET_CMD);
    IODelay(100);
    gpuWr(A740_RBBM_SW_RESET_CMD, 0u);
    (void)gpuRd(A740_RBBM_SW_RESET_CMD);
    __atomic_fetch_add(&gResetPulses, 1u, __ATOMIC_RELAXED);
    IODelay(1);

    yogaGpuHwInit();
    status = ring->restart(completed);
    if (status) return status;
    gpuWr64(A740_CP_BV_RB_RPTR_ADDR, gGpuBuffers[2].iova + 8u);
    gpuWr(A740_CP_SQE_CNTL, 1u);
    const NativeAdrenoRingIo rio{nullptr, ringWrite, ringRead, ringBarrier, nullptr, nullptr};
    const NativeAdrenoCpInitConfig cfg{gGpuBuffers[0].iova, gGpuBuffers[3].iova, 1u};
    const NativeAdrenoRingClock clk{nullptr, ringNow, ringIdle};
    NativeAdrenoCpInit init;
    uint32_t fence = 0;
    status = init.run(&rio, ring, &cfg, &fence, false);
    if (status) return status;
    status = ring->idle(&clk, 1000000u);
    if (!status) {
        if (gZapLoaded) {
            uint32_t secWords[2] = {};
            if (AdrenoPM4Type7(0x66u, 1u, &secWords[0]) != AdrenoPM4Success) return kIOReturnInternalError;
            status = ring->submitUnfenced(secWords, 2u);
            if (!status) status = ring->idle(&clk, 1000000u);
        } else {
            gpuWr(A740_RBBM_SECVID_TRUST_CNTL, 0u);
        }
    }
    return status;
}

IOReturn wcall(IOUserClient *uc, uint32_t method, const void *in, void *out) {
    IOExternalMethodArguments a{};
    a.version = kIOExternalMethodArgumentsCurrentVersion;
    a.selector = method;
    const size_t is = NativeAdrenoUserClient::inputSize(method);
    const size_t os = NativeAdrenoUserClient::outputSize(method);
    a.structureInput = is ? in : nullptr;
    a.structureInputSize = static_cast<uint32_t>(is);
    a.structureOutput = os ? out : nullptr;
    a.structureOutputSize = static_cast<uint32_t>(os);
    return uc->externalMethod(method, &a, nullptr, nullptr, nullptr);
}

// End-to-end kernel verification through the published NativeAdrenoGpu user client:
// exercises per-process SMMU TTBR0 creation/switching, BO alloc/map/CPU-map, IB submit,
// CP_MEM_WRITE execution, fence wait, readback, and clean client teardown.
void runPublishedSelfTest(IOService *svc) {
    if (!svc) return;
    IOUserClient *uc = nullptr;
    // Open with NativeAdrenoPluginOpenType ('AG' = 0x4147), matching NativeAdrenoPublish.cpp.
    IOReturn st = svc->newUserClient(kernel_task, nullptr, 0x4147u, nullptr, &uc);
    if (st || !uc) {
        __atomic_store_n(&gSelfTestProgress,
            uint64_t(uint32_t(st ? st : kIOReturnNotOpen)) << 32 | 12u, __ATOMIC_RELEASE);
        IOLog("Yoga GPU selftest: newUserClient failed=0x%x\n", unsigned(st));
        return;
    }
    NativeAdrenoAbiParams params{};
    NativeAdrenoAbiDeviceInfo info{};
    NativeAdrenoAbiBoAlloc alloc{4096u, 12u, 0u};
    NativeAdrenoAbiBoAllocReply ib{}, tgt{};
    NativeAdrenoAbiBoMapReply mr{};
    NativeAdrenoAbiBoCpuMapReply crIb{}, crTgt{};
    IOMemoryDescriptor *desc[2] = {};
    IOMemoryMap *maps[2] = {};
    uint32_t got[3] = {};
    uint32_t fence = 0;
    uint64_t boPar = 1ull;
    int stage = 0;

    st = wcall(uc, NativeAdrenoMethodQuery, nullptr, &params);
    if (!st) { stage = 1; st = wcall(uc, NativeAdrenoMethodGetDeviceInfo, nullptr, &info); }
    if (!st) { stage = 2; st = wcall(uc, NativeAdrenoMethodBoAlloc, &alloc, &ib); }
    if (!st) { stage = 3; st = wcall(uc, NativeAdrenoMethodBoAlloc, &alloc, &tgt); }

    const uint64_t ibIova = GpuClientVaStart + 0x4000ull;
    const uint64_t tgtIova = GpuClientVaStart + 0x5000ull;
    if (!st) {
        stage = 4;
        const NativeAdrenoAbiBoMap m{ib.handle, ibIova, 1u, 0u, 2u, 0u};
        st = wcall(uc, NativeAdrenoMethodBoMap, &m, &mr);
    }
    if (!st) {
        stage = 5;
        const NativeAdrenoAbiBoMap m{tgt.handle, tgtIova, 3u, 0u, 2u, 0u};
        st = wcall(uc, NativeAdrenoMethodBoMap, &m, &mr);
    }
    if (!st) {
        stage = 6;
        const NativeAdrenoAbiBoCpuMap cm{ib.handle};
        st = wcall(uc, NativeAdrenoMethodBoCpuMap, &cm, &crIb);
    }
    if (!st) {
        stage = 7;
        const NativeAdrenoAbiBoCpuMap cm{tgt.handle};
        st = wcall(uc, NativeAdrenoMethodBoCpuMap, &cm, &crTgt);
    }
    if (!st) {
        stage = 8;
        const uint32_t tokens[2] = {crIb.token, crTgt.token};
        for (int i = 0; i < 2 && !st; ++i) {
            IOOptionBits opt = 0;
            st = uc->clientMemoryForType(tokens[i], &opt, &desc[i]);
            if (!st && desc[i]) {
                maps[i] = desc[i]->createMappingInTask(kernel_task, 0, opt);
                if (!maps[i]) st = kIOReturnNoMemory;
            }
        }
    }
    if (!st) {
        stage = 9;
        auto *iw = reinterpret_cast<volatile uint32_t *>(maps[0]->getVirtualAddress());
        auto *tw = reinterpret_cast<volatile uint32_t *>(maps[1]->getVirtualAddress());
        tw[0] = 0xdeadbeefu;
        tw[1] = 0xdeadbeefu;
        tw[2] = 0xdeadbeefu;
        uint32_t hdr = 0;
        if (AdrenoPM4Type7(0x3du, 3u, &hdr) != AdrenoPM4Success) {
            st = kIOReturnInternalError;
        } else {
            const uint32_t vals[3] = {0x0badc0deu, 0xfeed0001u, 0x600d0003u};
            for (unsigned i = 0; i < 3u; ++i) {
                iw[i * 4u + 0u] = hdr;
                iw[i * 4u + 1u] = static_cast<uint32_t>((tgtIova + i * 4u) & 0xffffffffu);
                iw[i * 4u + 2u] = static_cast<uint32_t>((tgtIova + i * 4u) >> 32);
                iw[i * 4u + 3u] = vals[i];
            }
            __asm__ volatile("dsb sy" ::: "memory");
            boPar = readParEl1(iw);

            NativeAdrenoAbiSubmit sub{};
            sub.buffer_count = 1u;
            sub.queue = 0u;
            sub.buffers[0] = {ib.handle, ibIova, 12u * 4u};
            NativeAdrenoAbiSubmitReply srep{};
            st = wcall(uc, NativeAdrenoMethodSubmit, &sub, &srep);
            if (!st) {
                stage = 10;
                fence = static_cast<uint32_t>(srep.fence);
                const NativeAdrenoAbiWaitFence wf{srep.fence, 500000000ull};
                st = wcall(uc, NativeAdrenoMethodWaitFence, &wf, nullptr);
            }
            __asm__ volatile("dsb sy" ::: "memory");
            got[0] = tw[0];
            got[1] = tw[1];
            got[2] = tw[2];
            if (st) {
                gpuWr(A740_CP_SQE_STAT_ADDR, 0u);
                const uint32_t sqePc = gpuRd(A740_CP_SQE_STAT_DATA);
                gpuWr(A740_CP_SQE_STAT_ADDR, 1u);
                const uint32_t sqeOp = gpuRd(A740_CP_SQE_STAT_DATA);
                gpuWr(0x0a87u /* CP_BV_SQE_STAT_ADDR */, 0u);
                const uint32_t bvPc = gpuRd(0x0a88u /* CP_BV_SQE_STAT_DATA */);
                gpuWr(0x0a87u, 1u);
                const uint32_t bvOp = gpuRd(0x0a88u);
                auto *mp = reinterpret_cast<const volatile uint32_t *>(gGpuCpu[2]);
                uint64_t ttbr0 = 0;
                if (NativeAdrenoGpuContext *ctx = NativeAdrenoGpuContextObject()) (void)ctx->readTtbr0(&ttbr0);
                IOLog("Yoga GPU selftest stall: rbbm=%x hwf=%x int0=%x r=%x w=%x bvr=%x mp=%x/%x/%x/%x sqe=%x/%x bv=%x/%x ttbr=%llx sw=%u/%u/%u\n",
                      gpuRd(A740_RBBM_STATUS), gpuRd(A740_CP_HW_FAULT), gpuRd(A740_RBBM_INT_0_STATUS),
                      gpuRd(A740_CP_RB_RPTR), gpuRd(A740_CP_RB_WPTR), gpuRd(0x0a66u),
                      mp[0], mp[1], mp[2], mp[3], sqePc, sqeOp, bvPc, bvOp,
                      static_cast<unsigned long long>(ttbr0),
                      native_adreno_table_switches[0], native_adreno_table_switches[1], native_adreno_table_switches[2]);
                IOLog("Yoga GPU selftest extra: cpint=%x cpst1=%x prot=%x bvprot=%x bvhwf=%x trust=%x ap=%x/%x/%x/%x\n",
                      gpuRd(A740_CP_INTERRUPT_STATUS), gpuRd(0x0825u), gpuRd(0x0824u),
                      gpuRd(0x0a61u), gpuRd(0x0a64u), gpuRd(A740_RBBM_SECVID_TRUST_CNTL),
                      native_adreno_cp_aperture[0], native_adreno_cp_aperture[1],
                      native_adreno_cp_aperture[2], native_adreno_cp_aperture[3]);
            } else {
                stage = 11;
                if (got[0] != vals[0] || got[1] != vals[1] || got[2] != vals[2]) {
                    st = kIOReturnError;
                }
            }
        }
    }

    for (int i = 0; i < 2; ++i) {
        if (maps[i]) maps[i]->release();
        if (desc[i]) desc[i]->release();
    }
    uc->clientClose();
    uc->release();
    __atomic_store_n(&gSelfTestFence, fence, __ATOMIC_RELAXED);
    __atomic_store_n(&gSelfTestProgress, uint64_t(uint32_t(st)) << 32 | uint32_t(stage), __ATOMIC_RELEASE);

    IOLog("Yoga GPU selftest: st=0x%x stage=%d chip=%x ias=%u oas=%u fence=%u got=%x/%x/%x tbl=%u fsr=%x bo_par=%llx\n",
          unsigned(st), stage, info.chip_id, params.input_bits, params.output_bits,
          fence, got[0], got[1], got[2], gSubmit.tableMode(), cb0Fsr(),
          static_cast<unsigned long long>(boPar));
}

void publishMetalAccelerator() {
    __atomic_store_n(&gMetalStage, 1u, __ATOMIC_RELAXED);
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    __atomic_store_n(&gMetalKext, OSKextLoadKextWithIdentifier("com.apple.iokit.IOGraphicsFamily"), __ATOMIC_RELAXED);
    if (gMetalKext) {
        __atomic_store_n(&gMetalStatus, gMetalKext, __ATOMIC_RELAXED);
        return;
    }
    const OSSymbol *name = OSSymbol::withCString("IOAccelerator");
#else
    __atomic_store_n(&gMetalKext, OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily"), __ATOMIC_RELAXED);
    if (gMetalKext) {
        __atomic_store_n(&gMetalStatus, gMetalKext, __ATOMIC_RELAXED);
        return;
    }
    const OSSymbol *name = OSSymbol::withCString("IOAcceleratorES");
#endif
    const OSMetaClass *parent = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    if (!parent || parent->getClassSize() != 136u) {
        __atomic_store_n(&gMetalStatus, kIOReturnNotFound, __ATOMIC_RELAXED);
        return;
    }
    __atomic_store_n(&gMetalStage, 2u, __ATOMIC_RELAXED);
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        __atomic_store_n(&gMetalStatus, kIOReturnNoResources, __ATOMIC_RELAXED);
        return;
    }
    native_adreno_accelerator_static_init();
    __atomic_store_n(&gMetalStatus, OSMetaClass::postModLoad(handle), __ATOMIC_RELAXED);
    if (gMetalStatus) return;
    if (native_adreno_accelerator_instance_size() != 136u) {
        __atomic_store_n(&gMetalStatus, kIOReturnInvalid, __ATOMIC_RELAXED);
        return;
    }
    __atomic_store_n(&gMetalStage, 3u, __ATOMIC_RELAXED);
    IOService *accelerator = native_adreno_accelerator_allocate();
    if (!accelerator) {
        __atomic_store_n(&gMetalStatus, kIOReturnNoMemory, __ATOMIC_RELAXED);
        return;
    }
    if (!accelerator->init()) {
        accelerator->release();
        __atomic_store_n(&gMetalStatus, kIOReturnError, __ATOMIC_RELAXED);
        return;
    }
    accelerator->setProperty("MetalPluginName", "NativeAdrenoMetal");
    accelerator->setProperty("NativeSandboxGrantProcess", "*");
    accelerator->setProperty("MetalPluginClassName", "NativeAdrenoMetalDevice");
    accelerator->setProperty("IOGLBundleName", "AppleMetalOpenGLRenderer");
    __atomic_store_n(&gMetalStage, 4u, __ATOMIC_RELAXED);
    IOService *attachParent = native_adreno_published_service();
    if (!attachParent) attachParent = IOService::getPlatform();
    if (!accelerator->attach(attachParent)) {
        accelerator->release();
        __atomic_store_n(&gMetalStatus, kIOReturnNotAttached, __ATOMIC_RELAXED);
        return;
    }
    accelerator->registerService();
    // The board retains this IOService throughout the life of the GPU.
    __atomic_store_n(&gMetalAccelerator, accelerator, __ATOMIC_RELEASE);
    gMetalRegistered = 1u;
    __atomic_store_n(&gMetalStage, 5u, __ATOMIC_RELAXED);
    __atomic_store_n(&gMetalStatus, kIOReturnSuccess, __ATOMIC_RELAXED);
}

}  // namespace

extern "C" bool yoga_gpu_sample(yoga::GpuSample *out) {
    const uint64_t progress = __atomic_load_n(&gBringupProgress, __ATOMIC_ACQUIRE);
    if (!progress) return false;
    const bool active = __atomic_load_n(&gLiveActive, __ATOMIC_ACQUIRE);
    IOService *gpu = active ? native_adreno_published_service() : nullptr;
    IOService *accelerator = __atomic_load_n(&gMetalAccelerator, __ATOMIC_ACQUIRE);
    out->registration[0] = uint32_t(progress);
    out->registration[1] = uint32_t(progress >> 32);
    out->registration[2] = gpu ? gpu->getState() : 0;
    out->registration[3] = __atomic_load_n(&gMetalStage, __ATOMIC_RELAXED);
    out->registration[4] = uint32_t(__atomic_load_n(&gMetalStatus, __ATOMIC_RELAXED));
    out->registration[5] = uint32_t(__atomic_load_n(&gMetalKext, __ATOMIC_RELAXED));
    out->registration[6] = accelerator ? accelerator->getState() : 0;
    const uint64_t selftest = __atomic_load_n(&gSelfTestProgress, __ATOMIC_ACQUIRE);
    out->selftest[0] = uint32_t(selftest);
    out->selftest[1] = uint32_t(selftest >> 32);
    out->selftest[2] = selftest == kSelfTestPending ? 0 : __atomic_load_n(&gSelfTestFence, __ATOMIC_RELAXED);
    out->hardware[0] = __atomic_load_n(&gGpuIrqAttachSt, __ATOMIC_RELAXED);
    out->hardware[1] = __atomic_load_n(&gGpuIrqCount, __ATOMIC_RELAXED);
    out->hardware[2] = __atomic_load_n(&gCpErrorIrqs, __ATOMIC_ACQUIRE);
    const uint64_t cp = __atomic_load_n(&gCpErrorStatus, __ATOMIC_RELAXED);
    out->hardware[3] = uint32_t(cp);
    out->hardware[4] = uint32_t(cp >> 32);
    out->hardware[5] = __atomic_load_n(&gRestartCount, __ATOMIC_ACQUIRE);
    out->hardware[6] = __atomic_load_n(&gResetPulses, __ATOMIC_RELAXED);
    for (unsigned i = 0; i < 7; ++i)
        out->dcvs[i] = __atomic_load_n(&gpuPower::telemetry[i], __ATOMIC_ACQUIRE);
    for (unsigned i = 0; i < 6; ++i)
        out->tm[i] = __atomic_load_n(&gpuPower::thermal[i], __ATOMIC_ACQUIRE);
    for (unsigned i = 0; i < 11; ++i)
        out->oppMs[i] = __atomic_load_n(&gpuPower::residency[i], __ATOMIC_ACQUIRE);
    const uint64_t ack = __atomic_load_n(&gAckPower, __ATOMIC_ACQUIRE);
    out->power[0] = uint32_t(ack);
    out->power[1] = uint32_t(ack >> 32);
    if (out->hardware[5]) out->power[2] = out->power[3] = 0;
    else gCpCycles.sample(out->power[2], out->power[3]);
    if (active) yoga_adreno_sample(out);
    return true;
}

extern "C" bool yoga_gpu_live_is_active(void) {
    return __atomic_load_n(&gLiveActive, __ATOMIC_ACQUIRE);
}

extern "C" void yoga_gpu_live_status_report(void) {
    uint32_t submitted = 0, retired = 0, closed = 0;
    const bool haveFences = native_adreno_fences(&submitted, &retired);
    const uint32_t opened = native_adreno_publish_stats(&closed);
    const auto &d = native_adreno_metal_diag;
    IOLog("Yoga GPU live: pub=%u metal=%u/%x reg=%u kext=%x fences=%u:%u/%u open=%u/%u/%u name=%u(%.16s) marks=%u start=%.16s rbbm=%x fsr=%x rst=%u\n",
          unsigned(gPublished), __atomic_load_n(&gMetalStage, __ATOMIC_RELAXED),
          unsigned(__atomic_load_n(&gMetalStatus, __ATOMIC_RELAXED)), gMetalRegistered,
          unsigned(__atomic_load_n(&gMetalKext, __ATOMIC_RELAXED)),
          unsigned(haveFences), submitted, retired,
          d.opens, opened, closed, d.name_reads, d.name_reader[0] ? d.name_reader : "-",
          d.marks_total, d.starter[0][0] ? d.starter[0] : "-",
          gpuRd(A740_RBBM_STATUS), cb0Fsr(), __atomic_load_n(&gRestartCount, __ATOMIC_RELAXED));
    if (d.report[0] || d.report2[0]) {
        IOLog("Yoga Metal diag: r1='%.63s' r2='%.63s'\n", d.report, d.report2);
    }
    IOLog("Yoga GPU irq: st=%x rb=%x cnt=%u seen=%x rbbm_int=%x\n",
          __atomic_load_n(&gGpuIrqAttachSt, __ATOMIC_RELAXED), gGpuIrqReadback,
          __atomic_load_n(&gGpuIrqCount, __ATOMIC_RELAXED), gGpuIrqSeen, gpuRd(A740_RBBM_INT_0_STATUS));
    char mbuf[220];
    mbuf[0] = '\0';
    int mpos = 0;
    for (unsigned m = 1u; m < 20u && mpos < static_cast<int>(sizeof(mbuf)) - 28; ++m) {
        const uint32_t calls = native_adreno_method_stats[m][0];
        const uint32_t errs = native_adreno_method_stats[m][1];
        const uint32_t last = native_adreno_method_stats[m][2];
        if (!calls) continue;
        const size_t avail = sizeof(mbuf) - static_cast<size_t>(mpos);
        int w = errs
            ? snprintf(mbuf + mpos, avail, " m%u=%u/%u:%x", m, calls, errs, last)
            : snprintf(mbuf + mpos, avail, " m%u=%u", m, calls);
        if (w > 0) {
            const int rem = static_cast<int>(sizeof(mbuf)) - 1 - mpos;
            mpos += (w < rem) ? w : rem;
        }
    }
    if (mpos > 0) IOLog("Yoga GPU methods:%s\n", mbuf);
    if (native_adreno_import_diag[0] || native_adreno_import_diag[1]) {
        IOLog("Yoga GPU import: calls=%llu ref=%llu last=%x@%llu(%lluB@%llx) first=%x@%llu(%lluB) fail_pa=%llx+%llx\n",
              static_cast<unsigned long long>(native_adreno_import_diag[0]),
              static_cast<unsigned long long>(native_adreno_import_diag[1]),
              static_cast<unsigned>(native_adreno_import_diag[2]),
              static_cast<unsigned long long>(native_adreno_import_diag[3]),
              static_cast<unsigned long long>(native_adreno_import_diag[4]),
              static_cast<unsigned long long>(native_adreno_import_diag[5]),
              static_cast<unsigned>(native_adreno_import_diag[6]),
              static_cast<unsigned long long>(native_adreno_import_diag[7]),
              static_cast<unsigned long long>(native_adreno_import_diag[8]),
              static_cast<unsigned long long>(native_adreno_import_fail_pa),
              static_cast<unsigned long long>(native_adreno_import_fail_offset));
    }
    if (native_adreno_map_fail[0][1] || native_adreno_window_overflow[0][0]) {
        IOLog("Yoga GPU mapfail: rc0=%x(%u) rc1=%x(%u) spans=%u objs=%u pfn=%x h=%u ovf=%u(%uK/%uM)\n",
              native_adreno_map_fail[0][0], native_adreno_map_fail[0][1],
              native_adreno_map_fail[1][0], native_adreno_map_fail[1][1],
              native_adreno_map_fail[5][0], native_adreno_map_fail[5][1],
              native_adreno_map_fail[6][0], native_adreno_map_fail[6][1],
              native_adreno_window_overflow[0][0], native_adreno_window_overflow[0][1],
              native_adreno_window_overflow[0][2]);
    }
}

static bool bringupProgress(uint32_t stage, IOReturn status = kIOReturnNotReady) {
    __atomic_store_n(&gBringupProgress, uint64_t(uint32_t(status)) << 32 | stage, __ATOMIC_RELEASE);
    return status == kIOReturnSuccess;
}

extern "C" bool yoga_gpu_live_bringup(void) {
    if (__atomic_exchange_n(&gAttempted, true, __ATOMIC_ACQ_REL))
        return __atomic_load_n(&gLiveActive, __ATOMIC_ACQUIRE);
    bringupProgress(1);

    native_adreno_vm_now_us = vmNowUs;

    gCcMap = mapRange(kGpuccBase, kGpuccSize, kIOMapInhibitCache, 0);
    gSmmuMap = mapRange(kSmmuBase, kSmmuSize, kIOMapInhibitCache, 0);
    gGpuMap = mapRange(kGpuBase, kGpuSize, kIOMapInhibitCache, 0);
    auto *cmdDbMap = mapRange(kCmdDbBase, kCmdDbSize, kIOMapWriteCombineCache, kIOMapReadOnly);

    bool dmaOk = gCcMap && gSmmuMap && gGpuMap && cmdDbMap &&
                 gCb1Pt.alloc(128u * 1024u, true) &&
                 gGmuMisc.alloc(64u * 1024u, true) &&
                 gIcache.alloc(YogaGpuBringup::kGmuIcacheSize, false);

    if (!dmaOk) {
        IOLog("Yoga GPU live: alloc/map failed cc=%u smmu=%u gpu=%u cmddb=%u\n",
              unsigned(gCcMap != nullptr), unsigned(gSmmuMap != nullptr),
              unsigned(gGpuMap != nullptr), unsigned(cmdDbMap != nullptr));
        if (cmdDbMap) cmdDbMap->release();
        return bringupProgress(1, kIOReturnNoResources);
    }

    gCc = reinterpret_cast<volatile uint32_t *>(gCcMap->getVirtualAddress());
    gSmmu = reinterpret_cast<volatile uint32_t *>(gSmmuMap->getVirtualAddress());
    gGpu = reinterpret_cast<volatile uint32_t *>(gGpuMap->getVirtualAddress());
    auto *cmdDb = reinterpret_cast<volatile const uint32_t *>(cmdDbMap->getVirtualAddress());

    IOLog("Yoga GPU live: begin (cc=%llx smmu=%llx gpu=%llx cmddb=%llx)\n",
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(gCc)),
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(gSmmu)),
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(gGpu)),
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(cmdDb)));

    bringupProgress(2);
    // Step 1: Turn on CX GDSCR and keep it ON while GMU/GX stay live.
    const uint32_t cxBefore = gCc[0x9108u / 4u];
    const uint32_t hwBefore = gCc[0x953cu / 4u];
    if (cxBefore & 1u) {
        gCc[0x9108u / 4u] = cxBefore & ~1u;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    uint32_t hwDuring = gCc[0x953cu / 4u];
    unsigned polls = 0;
    for (; polls < 200u && !(hwDuring & (1u << 31)); ++polls) {
        IODelay(50);
        hwDuring = gCc[0x953cu / 4u];
    }
    if (!(hwDuring & (1u << 31))) {
        IOLog("Yoga GPU live: CX timeout before=%x/%x hw=%x polls=%u\n", cxBefore, hwBefore, hwDuring, polls);
        gCc[0x9108u / 4u] = cxBefore;
        __asm__ volatile("dsb sy" ::: "memory");
        cmdDbMap->release();
        return bringupProgress(2, kIOReturnTimeout);
    }

    bringupProgress(3);
    // Step 2: Proven X1E GPUCC 8 clocks + SMMU CB1 + GMU CM3 + cmd-db + HFI + OOB GPU_SET -> GX ON (live).
    YogaGpuDmaArena arena = {};
    arena.cb1TablesVa = gCb1Pt.va;
    arena.cb1TablesPa = gCb1Pt.pa;
    arena.cb1TablesBytes = gCb1Pt.bytes;
    arena.gmuMiscVa = gGmuMisc.va;
    arena.gmuMiscPa = gGmuMisc.pa;
    arena.icacheVa = gIcache.va;
    arena.icacheBytes = gIcache.bytes;

    uint32_t gmuFwLen = 0u, sqeFwLen = 0u;
    const uint8_t *gmuFw = yoga_gen70500_gmu_fw(&gmuFwLen);
    const uint8_t *sqeFw = yoga_gen70500_sqe_fw(&sqeFwLen);

    gpuPower::limits = gpuPower::readLimits();
    YogaGpuBringupReport rep4 = {};
    YogaGpuBringup::run(
        arena,
        gmuFw, gmuFwLen,
        sqeFw, sqeFwLen,
        [](uint32_t off, uint32_t &v, uint64_t &esr) {
            if (off >= kGpuccSize) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(gCc + off / 4u, &v, &esr);
        },
        [](uint32_t off, uint32_t v, uint64_t &esr) {
            if (off >= kGpuccSize) { esr = 0; return false; }
            return yoga_safe_mmio_wr32(gCc + off / 4u, v, &esr);
        },
        [](uint32_t dw, uint32_t &v, uint64_t &esr) {
            if ((dw * 4u) >= kGpuSize) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(gGpu + dw, &v, &esr);
        },
        [](uint32_t dw, uint32_t v, uint64_t &esr) {
            if ((dw * 4u) >= kGpuSize) { esr = 0; return false; }
            return yoga_safe_mmio_wr32(gGpu + dw, v, &esr);
        },
        [](uint32_t off, uint32_t &v, uint64_t &esr) {
            if (off >= kSmmuSize) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(gSmmu + off / 4u, &v, &esr);
        },
        [](uint32_t off, uint32_t v, uint64_t &esr) {
            if (off >= kSmmuSize) { esr = 0; return false; }
            return yoga_safe_mmio_wr32(gSmmu + off / 4u, v, &esr);
        },
        [cmdDb](uint32_t off, uint32_t &v, uint64_t &esr) {
            if (off >= kCmdDbSize) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(cmdDb + off / 4u, &v, &esr);
        },
        [](uint32_t off) { return gIcache.pagePa(off); },
        [](const void *va, size_t len) { cleanVa(va, len); },
        [](unsigned us) { IODelay(us); },
        rep4,
        /*keepGmuLive=*/true, gpuPower::limits);

    cmdDbMap->release();
    cmdDbMap = nullptr;
    __atomic_store_n(&gAckPower, uint64_t(rep4.ackBwKBps) << 32 | rep4.ackGxKHz, __ATOMIC_RELEASE);
    IOLog("Yoga GPU HFI vote: gx_khz=%u bw_kBps=%u a7xx_bw=%u bin_cap=%u table_cap=%u\n",
          rep4.ackGxKHz, rep4.ackBwKBps, unsigned(rep4.a7xxBw), gpuPower::limits.maxOpp, rep4.maxOpp);

    IOLog("Yoga GPU live GMU: phase=%s faults=%u ver=%x hfi=%x err=%d oob=%x pwr=%x gx_on=%u rbbm=%x\n",
          rep4.phase, rep4.faultCount, rep4.coreFwVer, rep4.hfiStepMask, rep4.hfiLastErr,
          rep4.oobG2h, rep4.gxPwrStatus, unsigned(rep4.gxOn), rep4.rbbmStatus);

    if (!rep4.gxOn || rep4.faultCount != 0u) {
        gCc[0x9108u / 4u] = cxBefore;
        __asm__ volatile("dsb sy" ::: "memory");
        return bringupProgress(3, kIOReturnIOError);
    }

    bringupProgress(4);
    // Step 3: Upstream Adreno740 SMMU CB0 context (bank 0, ASID 2, SIDs 0 & 1) + 11 kernel BOs.
    // Default gpu-owned-coherent=1 on X1-85 (only effective after yogaCoherenceProbe proves IO coherence).
    unsigned wantOwnedCoherent = 1u;
    PE_parse_boot_argn("gpu-owned-coherent", &wantOwnedCoherent, sizeof(wantOwnedCoherent));
    native_adreno_owned_coherent = wantOwnedCoherent ? 1u : 0u;
    native_adreno_io_coherent = 0u;
    unsigned wantWc = 1u;
    PE_parse_boot_argn("gpu-wc", &wantWc, sizeof(wantWc));
    native_adreno_wc_enabled = wantWc ? 1u : 0u;
    native_adreno_diag = 0u;

    const IOReturn ctxSt = NativeAdrenoGpuContextBringup(
        reinterpret_cast<volatile uint8_t *>(gSmmuMap->getVirtualAddress()),
        kSmmuSize, 0u, 2u, 0u, 0u, 1u, 1u, nullptr, &gCtxReport);
    IOLog("Yoga GPU live CB0: st=0x%x step=%u prog=%u/%u route=%u/%u spans=%u id1=%x id2=%x\n",
          unsigned(ctxSt), gCtxReport.step, gCtxReport.program_status, gCtxReport.program_enabled,
          gCtxReport.route_status, gCtxReport.routes_verified, gCtxReport.spans,
          gCtxReport.id1, gCtxReport.id2);
    if (ctxSt) return bringupProgress(4, ctxSt);

    gpuSetActlr();
    const IOReturn bufSt = NativeAdrenoGpuContextBuffers(gGpuBuffers);
    if (bufSt) {
        IOLog("Yoga GPU live: context buffers failed=0x%x\n", unsigned(bufSt));
        return bringupProgress(4, bufSt);
    }
    for (unsigned i = 0; i < GpuBufferCount; ++i) {
        IOMemoryDescriptor *m = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(gGpuBuffers[i].physical),
            gGpuBuffers[i].bytes, kIODirectionInOut);
        if (m) {
            gGpuMaps[i] = m->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
            m->release();
        }
        if (!gGpuMaps[i]) {
            IOLog("Yoga GPU live: map kernel BO %u failed\n", i);
            return bringupProgress(4, kIOReturnNoMemory);
        }
        gGpuCpu[i] = reinterpret_cast<volatile uint8_t *>(gGpuMaps[i]->getVirtualAddress());
    }
    IOLog("Yoga GPU live BOs: pwrup_pa=%llx par=%llx\n",
          static_cast<unsigned long long>(gGpuBuffers[3].physical),
          static_cast<unsigned long long>(readParEl1(gGpuCpu[3])));

    bringupProgress(5);
    // Step 4: Load gen70500_sqe.fw (skip 4-byte header dword) into GpuSqeIova (0x100000).
    if (sqeFwLen < 8u || sqeFwLen - 4u > gGpuBuffers[0].bytes) {
        IOLog("Yoga GPU live: SQE firmware size mismatch (%u > %llu)\n",
              sqeFwLen, static_cast<unsigned long long>(gGpuBuffers[0].bytes));
        return bringupProgress(5, kIOReturnBadArgument);
    }
    for (uint32_t i = 4u; i < sqeFwLen; ++i) {
        gGpuCpu[0][i - 4u] = sqeFw[i];
    }
    __asm__ volatile("dsb sy" ::: "memory");

    bringupProgress(6);
    // Step 5: A7xx / X1-85 hw_init + NativeAdrenoRing + pwrup_reglist + CP_ME_INIT + scratch proof.
    yogaGpuHwInit();

    static const NativeAdrenoRingIo rio{nullptr, ringWrite, ringRead, ringBarrier, nullptr, nullptr};
    static const NativeAdrenoRingCache rcache{nullptr, ringPublish, ringAcquire};
    native_adreno_fence_phys = gGpuBuffers[2].physical;

    const IOReturn ringSt = gRing.attach(
        &rio, &rcache,
        const_cast<uint8_t *>(gGpuCpu[1]), gGpuBuffers[1].bytes, gGpuBuffers[1].iova,
        const_cast<uint8_t *>(gGpuCpu[2]), gGpuBuffers[2].bytes, gGpuBuffers[2].iova);
    if (ringSt) {
        IOLog("Yoga GPU live: ring attach failed=0x%x\n", unsigned(ringSt));
        return bringupProgress(6, ringSt);
    }
    gRing.setTimeline(false);
    gpuWr64(A740_CP_BV_RB_RPTR_ADDR, gGpuBuffers[2].iova + 8u);
    gpuWr(A740_CP_SQE_CNTL, 1u);

    // Build into normal RAM and copy via volatile 32-bit stores so NativeAdrenoPwrupList::pack's
    // memset/bzero (DC ZVA) never executes on a WC/device mapping.
    uint32_t pwrupStage[GpuPageBytes / sizeof(uint32_t)] = {};
    size_t pwrupWritten = 0;
    const IOReturn pwSt = NativeAdrenoPwrupList::buildA740(
        ringRead, nullptr, reinterpret_cast<uint8_t *>(pwrupStage), sizeof(pwrupStage), &pwrupWritten);
    if (pwSt || pwrupWritten > gGpuBuffers[3].bytes) {
        IOLog("Yoga GPU live: pwrup list failed=0x%x written=%lu\n",
              unsigned(pwSt), static_cast<unsigned long>(pwrupWritten));
        return bringupProgress(6, pwSt ? pwSt : kIOReturnBadArgument);
    }
    auto *pwrupDst = reinterpret_cast<volatile uint32_t *>(gGpuCpu[3]);
    const size_t pwrupWords = (pwrupWritten + 3u) / 4u;
    for (size_t i = 0; i < pwrupWords; ++i) {
        pwrupDst[i] = pwrupStage[i];
    }
    __asm__ volatile("dsb sy" ::: "memory");

    const NativeAdrenoCpInitConfig cpCfg{gGpuBuffers[0].iova, gGpuBuffers[3].iova, 1u};
    static const NativeAdrenoRingClock clock{nullptr, ringNow, ringIdle};
    uint32_t fence = 0, obs = 0;
    const IOReturn cpSt = gCpInit.run(&rio, &gRing, &cpCfg, &fence);
    const NativeAdrenoRingFence cpWait = cpSt ? NativeAdrenoRingFenceArgument
                                              : gRing.wait(fence, &clock, 200000u, &obs);
    if (cpSt || cpWait != NativeAdrenoRingFenceComplete) {
        IOLog("Yoga GPU live: CP init failed st=0x%x wait=%u obs=%u rbbm=%x hwf=%x fsr=%x\n",
              unsigned(cpSt), unsigned(cpWait), obs, gpuRd(A740_RBBM_STATUS),
              gpuRd(A740_CP_HW_FAULT), cb0Fsr());
        return bringupProgress(6, cpSt ? cpSt : kIOReturnTimeout);
    }

    // Proof 1: CP_MEM_WRITE 0x5e9a740 into GpuScratchIova.
    auto *scratch = reinterpret_cast<volatile uint32_t *>(gGpuCpu[4]);
    scratch[0] = 0u;
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t words[4] = {};
    if (AdrenoPM4Type7(0x3du, 3u, &words[0]) != AdrenoPM4Success) return bringupProgress(6, kIOReturnInternalError);
    words[1] = static_cast<uint32_t>(gGpuBuffers[4].iova & 0xffffffffu);
    words[2] = static_cast<uint32_t>(gGpuBuffers[4].iova >> 32);
    words[3] = 0x5e9a740u;
    const IOReturn wrSt = gRing.submit(words, 4u, &fence);
    const NativeAdrenoRingFence wrWait = wrSt ? NativeAdrenoRingFenceArgument
                                              : gRing.wait(fence, &clock, 200000u, &obs);
    __asm__ volatile("dsb sy" ::: "memory");
    const uint32_t gotScratch = scratch[0];
    IOLog("Yoga GPU live CP: pwrup=%luB cp_ok=1 scratch=%x wr=%x/%u rbbm=%x fsr=%x\n",
          static_cast<unsigned long>(pwrupWritten), gotScratch, unsigned(wrSt),
          unsigned(wrWait), gpuRd(A740_RBBM_STATUS), cb0Fsr());
    if (wrSt || wrWait != NativeAdrenoRingFenceComplete || gotScratch != 0x5e9a740u) {
        return bringupProgress(6, wrSt ? wrSt : kIOReturnIOError);
    }

    bringupProgress(7);
    // Step 6: Load Lenovo 83ED ZAP shader (PAS 13 + CP_SET_SECURE_MODE 0), attach IRQ,
    // prove IO-coherence, open CP SMMU aperture, verify 19.2 MHz counter, attach Submit & publish!
    yogaZapAndSecure();
    (void)gIrq.attach(&rio);
    (void)gIrq.programMask(nullptr);
    // Attach X1E GPU SPI 300 (INTID 332, IRQ_TYPE_LEVEL_HIGH) for IRQ-driven fence retirement.
    const uint32_t irqStatus = uint32_t(
        armcpu_spi_attach(332u, false, yogaGpuIrq, nullptr, &gGpuIrqReadback, &gGpuIrqRouter));
    __atomic_store_n(&gGpuIrqAttachSt, irqStatus, __ATOMIC_RELAXED);
    gGpuIrqAttached = (gGpuIrqAttachSt == 0u);
    {
        const uint32_t irqBefore = __atomic_load_n(&gGpuIrqCount, __ATOMIC_RELAXED);
        uint32_t nop = 0u;
        const bool nopOk = (AdrenoPM4Type7(0x10u, 0u, &nop) == AdrenoPM4Success) && cpFence(&nop, 1u);
        IODelay(1000);
        IOLog("Yoga GPU irq init: st=%x rb=%x rtr=%llx cnt=%u->%u nop=%u seen=%x\n",
              irqStatus, gGpuIrqReadback, static_cast<unsigned long long>(gGpuIrqRouter),
              irqBefore, __atomic_load_n(&gGpuIrqCount, __ATOMIC_RELAXED), unsigned(nopOk), gGpuIrqSeen);
    }

    NativeAdrenoVm *vm = NativeAdrenoGpuContextVm();
    yogaCoherenceProbe(vm);
    yogaOpenCpAperture();

    static const NativeAdrenoTimeIo gCpTimerIo{nullptr, timerRead};
    static const NativeAdrenoTimeIo gGmuTimerIo{nullptr, gmuTimerRead};
    IOReturn timerSt = gTimer.attach(&gCpTimerIo, NativeAdrenoTimeCp);
    uint64_t t1 = 0, t2 = 0;
    const char *timerSrc = "cp";
    if (!timerSt) {
        (void)gTimer.read(&t1);
        IODelay(100);
        (void)gTimer.read(&t2);
        if (t1 == 0 || t2 < t1) {
            (void)gTimer.detach();
            timerSt = gTimer.attach(&gGmuTimerIo, NativeAdrenoTimeGmu);
            timerSrc = "gmu";
            t1 = t2 = 0;
            if (!timerSt) {
                (void)gTimer.read(&t1);
                IODelay(100);
                (void)gTimer.read(&t2);
            }
        }
    }

    const IOReturn subSt = vm ? gSubmit.attach(vm, &gRing) : kIOReturnNotReady;
    if (subSt) {
        IOLog("Yoga GPU live: submit attach failed=0x%x\n", unsigned(subSt));
        return bringupProgress(7, subSt);
    }

    native_adreno_set_restart(yogaGpuRestart, nullptr);

    const unsigned ias = NativeAdrenoGpuContextInputBits();
    gYogaDeviceInfo.va_size = ias > 32u ? (1ull << ias) - GpuClientVaStart : 0ull;
    bringupProgress(8);
    const IOReturn pubSt = native_adreno_publish(
        vm, &gSubmit, &gRing, &clock, timerSt ? nullptr : &gTimer,
        &gYogaDeviceInfo, ias, 40u);
    gPublished = (pubSt == kIOReturnSuccess);
    IOLog("Yoga GPU live publish: st=0x%x ias=%u tbl=%u timer=%s:%x ticks=%llu->%llu flags_coh=%u\n",
          unsigned(pubSt), ias, gSubmit.tableMode(), timerSrc, unsigned(timerSt),
          static_cast<unsigned long long>(t1), static_cast<unsigned long long>(t2),
          unsigned(NativeAdrenoUserClient::ownedCoherent()));
    if (!gPublished) return bringupProgress(8, pubSt);
    bringupProgress(9, kIOReturnSuccess);

    __atomic_store_n(&gLiveActive, true, __ATOMIC_RELEASE);

    // Step 7: Exercise published NativeAdrenoGpu user client (per-process SMMU TTBR0 + IB submit).
    runPublishedSelfTest(native_adreno_published_service());

    // Step 8: Publish AGXAccelerator (IOAccelerator) for macOS 27.3 Metal discovery.
    unsigned wantMetal = 0;
    PE_parse_boot_argn("gpu-metal", &wantMetal, sizeof(wantMetal));
    if (wantMetal == 1u) {
        publishMetalAccelerator();
        IOLog("Yoga Metal: stage=%u kext=0x%x status=0x%x reg=%u\n",
              gMetalStage, unsigned(gMetalKext), unsigned(gMetalStatus), gMetalRegistered);
    }
    gpuPower::start(rep4);
    return true;
}
