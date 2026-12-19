// SPDX-License-Identifier: MIT
// Host-only test. The wrapper substitutes a clock and masks the ARM-only IRQ hook.
#include "yoga-worker-mock.h"
static uint64_t mockNowUs = 1;
#include "transport.cpp"
extern "C" unsigned yoga_paced_opens(void) { return 23; }
#include "YogaBootLog.cpp"
#include "display-sample.cpp"
#ifdef VERIFY_STRONG_YOGA_KBD_HOOKS
extern "C" unsigned test_yoga_bootstrap_count();
#endif

static unsigned displayReports, powerReports, pulses;
extern "C" {
void yoga_display_report() { ++displayReports; }
void yoga_gpu_power_report() { ++powerReports; }
bool yoga_cdc_active() { return false; }
void yoga_gpu_cx_probe() { assert(progress == ((2ULL << 8) | 21)); ++pulses; }
bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *value, uint64_t *esr) {
    if (gateReads < 4) {
        ++gateReads;
        *value = *addr;
        return true;
    }
    ++probeReads;
    if (probeMode == ProbeMode::ReadFailure || (probeMode == ProbeMode::GuardFault && probeReads == 5) ||
        (probeMode == ProbeMode::LabFault && probeReads == 16)) {
        *esr = 101;
        return false;
    }
    assert(probeMode >= ProbeMode::FifoDisabled);
    *value = *addr;
    return true;
}
volatile uint64_t native_data_io_reads, native_data_io_writes, native_ram_block_failures;
volatile uint64_t ml_cpu_up_processors = 4095;
volatile uint32_t armcpu_core_timer[12], armcpu_core_sgi[12], armcpu_cpu_init_completed;
}
static uint8_t media[kFileBlocks * 4096], dma[kChunkBytes];
static unsigned ticks, syncs, sampled;
static bool fail;
void unlockDMA() { releaseBus(); }
bool PE_parse_boot_argn(const char *name, void *value, unsigned size) {
    const bool enabled = (!strcmp(name, "yoga-hid-probe") && probeMode != ProbeMode::Off && probeMode != ProbeMode::LabOnly) ||
                         (!strcmp(name, "yoga-hid-lab-prereqs") && probeMode >= ProbeMode::LabReady) ||
                         (!strcmp(name, "yoga-usb-census") && censusEnabled);
    if (!enabled) return false;
    assert(size == sizeof(unsigned));
    *static_cast<unsigned *>(value) = 1;
    return true;
}
bool PE_parse_boot_arg_str(const char *, char *, unsigned) { return false; }
int kernel_thread_start(void (*)(void *, int), void *, void **) { return 1; }
void thread_deallocate(void *) { abort(); }
int yoga_usb_msc_start(yoga_usb_msc *, uintptr_t, uint8_t *, uint64_t, uint64_t) { return 1; }
int yoga_usb_msc_read(yoga_usb_msc *, uint32_t, uint32_t) { abort(); }
int yoga_usb_msc_write(yoga_usb_msc *, uint32_t lba, uint32_t sectors) {
    assert(busy && lba >= 8 && sectors <= 128 && lba + sectors <= sizeof(media) / 512);
    if (fail) return 1;
    memcpy(media + lba * 512, dma, sectors * 512);
    return 0;
}
int yoga_usb_msc_sync(yoga_usb_msc *) { ++syncs; return 0; }

struct Finished {};
void IOSleep(unsigned ms) {
    if (ms != 2000) {
        ++sampled;
        assert(ms == (sampled < 46 ? 4000u : 20000u));
        assert(progress == (uint64_t(sampled) << 8));
        if (sampled == 46) assert(collecting && maps == 4 && reads == 46 * 33);
        if (sampled == 61) throw Finished{};
        return;
    }
    assert(ms == 2000 && !busy);
    if (ticks == 90) {
        // Simulate a sampler stuck inside the first slow CPU0 print.
        yogaSampleProgress(46, 11);
        yoga_critical_stage(173, 1);
        assert(queued == (previousBoot?87u:91u) && syncs == 2*queued);
    }
    if (ticks == 94) {
        assert(queued == (previousBoot?91u:95u) && syncs == 2*queued);
        yoga_critical_stage(173, 2);
    }
    if (ticks == 112) yoga_critical_stage(173, 3);
    if (ticks==4 && previousBoot) assert(nextSequence==2);
    if (ticks==5) assert(nextSequence==(previousBoot?3u:7u));
    if (++ticks == 241) throw Finished{};
    yoga_bootlog_putc('x');
}

int main(int argc, char **argv) {
    assert(argc == 3);
    const int mode = atoi(argv[2]);
    probeMode = static_cast<ProbeMode>(mode);
    assert(yogaHidResult() == nullptr);
    yogaHidPreflight();
    probeMode = ProbeMode::Off; // no second publish during the separate sampler test
    const bool labOnly = mode == int(ProbeMode::LabOnly);
    assert(probeMaps == unsigned(mode != 0 && mode != 8 && !labOnly));
    assert(probeReleases == unsigned(mode >= 2 && mode != 8 && !labOnly));
    assert(gateReads == (mode == 0 || labOnly ? 0u : mode == 8 ? 1u : 4u) && gateReads == gateReleases);
    const unsigned expectedReads[] = {0, 0, 1, 3, 15, 9, 12, 5, 0, 18, 18, 18, 18, 16, 0, 9};
    assert(probeReads == expectedReads[mode]);
    uint64_t c = 0;
    IORegistryEntry testDisk{};
    testDisk.flags=1;
    assert(mediaBits(&testDisk)==((1ull<<9)|(1ull<<41)|(1ull<<57)));
    unitName.s="disk9s2";
    testDisk.flags=0;
    assert(mediaBits(&testDisk)==(1ull<<25));
    unitName.s="disk16";
    assert(!mediaBits(&testDisk));
    unitName.s="disk9";
    assert(!yogaUsbCensusResult(c));
    censusEnabled = mode >= 4;
    yogaInputCensus(1);
    censusEnabled = false;
    assert(censusQueries == (mode >= 4 ? 1u : 0u));
    assert(yogaUsbCensusResult(c) == (mode >= 4));
    const int attached[yoga::kUsbCensusFields] = {1, 3, 1, 1, 2};
    if (mode >= 4) assert(c == yoga::usbInputCensus(1, attached));
    yoga_bootlog_putc('x');
    mockNowUs += 100;
    yoga_xr10_copy_observed(320000, 0, 5, 13, 5419008, true);
    yoga_xr10_copy_observed(320001, 8, 5, 13, 0, false);
    yoga_xr10_copy_observed(192, 4, 5, 13, 5419008, false);
    display_test::yoga_colour_observed(0,0,1,0,false);
    display_test::yoga_colour_observed(32,4096,12288,4,true);
    display_test::validated = 4;
    display_test::retired = 3;
    display_test::rejected = 1;
    display_test::faults = 2;
    display_test::vsyncs = 60;
    display_test::missed = 5;
    const unsigned events[]={0u,1u,2u,1u,3u,4u};
    for(unsigned event : events) display_test::yoga_gop_wake(event);
    using Input = yoga::WashInput;
    constexpr uint64_t pair=(1ull<<32)|1;
    assert(Input::classify(32,0,0,0)==Input::BeforeFirst);
    assert(Input::classify(32,pair,0,pair)==Input::Released);
    assert(Input::classify(32,1,1|(999ull<<16),1)==Input::Down);
    assert(Input::classify(32,1,1|(1000ull<<16),1)==Input::Held);
    assert(Input::classify(32,1,1|(65535ull<<16)|(1ull<<48),1)==Input::Held);
    assert(Input::classify(33,1,1,1)==Input::Unknown);
    assert(Input::classify(32,1,0,pair)==Input::Unknown);
    assert(Input::classify(32,1,0,1)==Input::Unknown);
    assert(Input::classify(32,UINT64_MAX,0,UINT64_MAX)==Input::Unknown);
    const auto savedUs=mockNowUs;
    static uint32_t rawShadow[2944*1840];
    mockNowUs=1000;
    display_test::yoga_xr10_presented(10,9000,0,rawShadow);
    mockNowUs+=17400;
    memset(rawShadow,255,sizeof(rawShadow));
    display_test::yoga_xr10_presented(9700,16100,2,rawShadow);
    mockNowUs+=34100;
    memset(rawShadow,0,sizeof(rawShadow));
    display_test::yoga_xr10_presented(20999,33334,0,rawShadow);
    mockNowUs=savedUs;
    storage.buffer = dma;
    logBlocks = kFileBlocks;
    ready = true;
    static uint8_t stage[kChunkBytes];
    transfer = stage;
    uint32_t blocks = kFileBlocks;
    memcpy(media, "YOGALOG1", 8);
    memcpy(media + 24, &blocks, 4);
    previousBoot = mode==1;
    deny = true; // Simulate constant contention on the opportunistic path.
    try { worker(nullptr, 0); } catch (Finished &) {}
    assert(yogaWriterProgress() == (240ull << 8));
    assert(ticks == 241 && sampled == 0 && reads == 0);
    assert(yogaCriticalPending());
    yoga_critical_stage(0,0);
    assert(!yogaCriticalPending());
    censusEnabled = mode >= 4;
    try { sampler(nullptr, 0); } catch (Finished &) {}
    censusEnabled = false;
    assert(censusQueries == (mode >= 4 ? 10u : 0u));
    if (mode >= 4) assert(yogaUsbCensusResult(c) && c == yoga::usbInputCensus(61, attached));
    censusEnabled = true;
    const int missing[yoga::kUsbCensusFields] = {-1, -1, -1, -1, -1};
    const int empty[yoga::kUsbCensusFields] = {};
    registry = Registry::Empty;
    yogaInputCensus(62);
    assert(yogaUsbCensusResult(c) && c == yoga::usbInputCensus(62, empty));
    registry = Registry::AlwaysInvalid;
    yogaInputCensus(63);
    assert(yogaUsbCensusResult(c) && c == yoga::usbInputCensus(63, missing));
    registry = Registry::Retry;
    yogaInputCensus(64);
    assert(yogaUsbCensusResult(c) && c == yoga::usbInputCensus(64, attached));
    registry = Registry::NoAllocator;
    yogaInputCensus(65);
    assert(yogaUsbCensusResult(c) && c == yoga::usbInputCensus(65, missing));
    registry = Registry::Oversized;
    yogaInputCensus(66);
    assert(yogaUsbCensusResult(c) && c == yoga::usbInputCensus(66, missing));
    assert(censusResets == 5);
    registry = Registry::Normal;
    if (mode >= 4) yogaInputCensus(61);
    else usbCensusPublished = false;
    censusEnabled = false;
    assert(ticks == 241 && collecting && maps == 4 && reads == 61 * 33);
#ifdef VERIFY_STRONG_YOGA_KBD_HOOKS
    assert(test_yoga_bootstrap_count() > 0);
#endif
    assert(displayReports == 34 && powerReports == 11 && pulses == 1);
    assert(queued == (previousBoot?141u:145u) && tries == 0 && syncs == 2*queued);
    assert(!yogaUsbLogLock(false) && tries == 1);
    assert(claimBus() && !yoga_bootlog_panic());
    assert(busy && pauses == 100 && tries == 1);
    unlockAt = pauses + 3;
    fail = true;
    assert(!yoga_bootlog_panic() && !busy && pauses == unlockAt);
    fail = false;
    for (char ch : "\nYoga first panic: host sample\n") yoga_bootlog_putc(ch);
    assert(yoga_bootlog_panic() && yoga_bootlog_panic());
    assert(syncs == 2*queued+2 && !busy && panicSaved);
    FILE *out = fopen(argv[1], "wb");
    assert(out && fwrite(media, 1, sizeof(media), out) == sizeof(media));
    assert(fclose(out) == 0);
}
