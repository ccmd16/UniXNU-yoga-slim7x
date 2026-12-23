// SPDX-License-Identifier: MIT
// Host-only test. The wrapper substitutes a clock and masks the ARM-only IRQ hook.
#include "yoga-worker-mock.h"
static uint64_t mockNowUs = 1;
#include "transport.cpp"
extern "C" unsigned yoga_paced_opens(void) { return 23; }
extern "C" uint32_t yoga_mdss_status(void) { return 17u|(14u<<8)|(8u<<16); }
#include "YogaBootLog.cpp"
#include "display-sample.cpp"
#ifdef VERIFY_STRONG_YOGA_KBD_HOOKS
extern "C" unsigned test_yoga_bootstrap_count();
extern "C" unsigned test_bt_attempts();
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
static void interactionTest() {
    using namespace yoga::ui;
    Response r{};
    assert(!r.event(Cpu,1) && !r.event(Gpu,1));
    r.event(Make,1000);
    assert(!r.event(Cpu,900) && r.event(Gpu,70999)==3 && r.event(Cpu,71000)==1);
    assert(!r.event(Gpu,156000));
    r.event(Scroll,170000);
    assert(r.event(Gpu,172000)==2 && r.event(Cpu,230000)==1 && !r.event(Gpu,280000));
    // Ignore a stale timestamp and an out-of-order display callback.
    r.event(Latch,1200); r.event(Submit,900);
    r.event(Submit,40000);r.event(Submit,41000);r.event(Latch,45000);
    r.event(Make,310000);r.event(Make,320000);r.event(Submit,322000);
    r.event(Make,323000);r.event(Submit,340000);r.event(Latch,400000);
    r.event(Make,410000);r.event(Submit,910001);
    r.event(Make,940000);r.event(Submit,942000);r.event(Latch,1442001);
    uint32_t v[12]{};
    r.read(v);
    const uint32_t expected[]={6,1,4,39000,1,1,2,60000,1,1,2,1};
    for(unsigned i=0;i<12;++i) assert(v[i]==expected[i]);
}
static unsigned ticks, syncs, sampled;
static bool fail;
// Each boot case runs in a fresh process. Record the scheduled entries,
// then drive the real service loop against only the synthetic media.
static constexpr uint32_t logBase=8;
static bool bootCase, logArgs;
static unsigned inputFlag=1, mediaReads, mediaWrites, launches, releases;
static uint32_t failedBlock=UINT32_MAX;
using ThreadMain=void (*)(void *,int);
static ThreadMain entries[2];
void unlockDMA() { releaseBus(); }
bool PE_parse_boot_argn(const char *name, void *value, unsigned size) {
    if (!strcmp(name,"ykb")) {
        assert(size==sizeof(inputFlag));
        *static_cast<unsigned *>(value)=inputFlag;
        return inputFlag!=0;
    }
    if (bootCase && logArgs && !strcmp(name,"yoga-usb-log-lba")) {
        assert(size==sizeof(uint64_t));
        *static_cast<uint64_t *>(value)=logBase;
        return true;
    }
    const bool enabled = (!strcmp(name, "yoga-hid-probe") && probeMode != ProbeMode::Off && probeMode != ProbeMode::LabOnly) ||
                         (!strcmp(name, "yoga-hid-lab-prereqs") && probeMode >= ProbeMode::LabReady) ||
                         (!strcmp(name, "yoga-usb-census") && censusEnabled);
    if (!enabled) return false;
    assert(size == sizeof(unsigned));
    *static_cast<unsigned *>(value) = 1;
    return true;
}
bool PE_parse_boot_arg_str(const char *name, char *value, unsigned size) {
    if (!bootCase || !logArgs || strcmp(name,"yoga-usb-log-id")) return false;
    assert(size==33);
    memset(value,'0',32); value[32]=0;
    return true;
}
int kernel_thread_start(ThreadMain fn, void *arg, void **thread) {
    assert(bootCase && !arg && launches<2);
    entries[launches]=fn;
    *thread=&entries[launches++];
    return KERN_SUCCESS;
}
void thread_deallocate(void *thread) {
    assert(releases<launches && thread==&entries[releases]);
    ++releases;
}
int yoga_usb_msc_start(yoga_usb_msc *, uintptr_t, uint8_t *, uint64_t, uint64_t) { return 1; }
int yoga_usb_msc_read(yoga_usb_msc *disk, uint32_t lba, uint32_t sectors) {
    assert(bootCase && disk==&storage && storage.buffer==dma && lba>=logBase);
    assert(!(lba%8) && sectors && !(sectors%8) && sectors<=128 &&
           lba-logBase+sectors<=sizeof(media)/512);
    ++mediaReads;
    if ((lba-logBase)/8==failedBlock) return -1;
    memcpy(dma,media+(lba-logBase)*512,sectors*512);
    return 0;
}
int yoga_usb_msc_write(yoga_usb_msc *, uint32_t lba, uint32_t sectors) {
    if (bootCase) {
        assert(lba>=logBase);
        lba-=logBase;
        ++mediaWrites;
    }
    assert(busy && lba >= 8 && sectors <= 128 && lba + sectors <= sizeof(media) / 512);
    if (fail) return 1;
    memcpy(media + lba * 512, dma, sectors * 512);
    return 0;
}
int yoga_usb_msc_sync(yoga_usb_msc *) { ++syncs; return 0; }

static int testPendingDMA() {
    storageReady = true;
    storage.buffer = dma;
    firstSector = 8;
    endSector = 16;
    logSector = 16;
    logBlocks = 3;
    journalSector = 40;
    readCache.data = media;
    const unsigned slot = readCache.insert(1);
    readCache.tags[slot] = 2;
    memset(media + slot * 4096, 0x52, 4096);
    uint8_t page[4096] = {}, saved[4096] = {};
    memset(dma, 0xa5, sizeof(dma));
    memcpy(saved, dma, sizeof(saved));
    const uint32_t endpoints[] = {storage.in_endpoint, storage.out_endpoint};
    for (auto ep : endpoints) {
        storage.device.pending[ep] = 0x100;
        // A cache hit owns a separate buffer and never posts a TRB.
        assert(yogaUsbRead4k(0, 1, 1, page) == kIOReturnSuccess && page[0] == 0x52);
        assert(yogaUsbLogLock(true));
        assert(!yogaUsbLogWrite(1, page, 1));
        yogaUsbLogUnlock(true);
        assert(!yogaJournalIO(true, 1, page, 1));
        assert(!busy && !ioLocked && !syncs && !pauses && !memcmp(dma, saved, sizeof(saved)));
        assert(storage.device.pending[ep] == 0x100);
        storage.device.pending[ep] = 0; // model a completed transfer
    }
    assert(yogaJournalIO(true, 1, page, 1) && syncs == 1 && !busy && !ioLocked);
    assert(!memcmp(media + (journalSector + 8) * 512, page, sizeof(page)));
    return 0;
}

struct Finished {};
void IOSleep(unsigned ms) {
    if (bootCase) {
        assert(ms==4000 && !busy);
        ++sampled;
#ifdef VERIFY_STRONG_YOGA_KBD_HOOKS
        if (sampled<=2) assert(test_yoga_bootstrap_count()==0);
#endif
        if (sampled==4) throw Finished{};
        return;
    }
    if (ms != 2000) {
        ++sampled;
        assert(ms == (sampled < 46 ? 4000u : 20000u));
        assert(progress == (uint64_t(sampled) << 8));
        if (sampled == 46) assert(collecting && maps == 3 && reads == 46 * 30);
        if (sampled == 61) throw Finished{};
        return;
    }
    assert(ms == 2000 && !busy);
    mockNowUs += ms * 1000u; // Let the reader pair distinct writer heartbeats.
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

#ifdef VERIFY_STRONG_YOGA_KBD_HOOKS
static void prepareSnapshot(uint32_t slot,uint64_t seq) {
    const uint32_t n=kChunkBytes+11;
    auto *payload=media+(slot+1)*kBlockBytes;
    memset(payload,static_cast<uint8_t>(seq),n);
    Snapshot h={{'Y','O','G','A','S','N','P','1'},seq,n,n,~crcUpdate(UINT32_MAX,payload,n),0,0};
    memcpy(media+slot*kBlockBytes,&h,sizeof(h));
}

static int testBoot(const char *which) {
    bootCase=true;
    auto is=[&](const char *s){return !strcmp(which,s);};
    logArgs=!is("off") && !is("not-one") && !is("input") && !is("critical");
    inputFlag=(is("off") || is("io-off")) ? 0 : is("not-one") ? 2 : 1;
    storageReady=true;
    storage.buffer=dma;
    storage.sectors=logBase+kFileBlocks*8+16;
    firstSector=storage.sectors-16;
    endSector=storage.sectors;
    const uint32_t blocks=kFileBlocks, a=1, b=1+kSlotBlocks;
    memcpy(media,"YOGALOG1",8);
    memcpy(media+24,&blocks,sizeof(blocks));
    prepareSnapshot(a,101);
    prepareSnapshot(b,is("io-second")?102:100);
    if(is("bad-id")) media[8]=1;
    if(is("header")) failedBlock=b;
    if(is("io-first") || is("io-off")) failedBlock=a+1+kChunkBytes/kBlockBytes;
    if(is("io-second")) failedBlock=b+1+kChunkBytes/kBlockBytes;
    if(is("crc")) media[(a+1)*kBlockBytes+kChunkBytes]^=1;
    if(is("critical")) yoga_critical_stage(173,1);
    const bool logging=is("ok") || is("crc");
    const unsigned expectedThreads=logging ? 2u : inputFlag==1 ? 1u : 0u;
    startBoardServices();
    assert(launches==expectedThreads && releases==launches);
    assert(yoga_bootlog_ready()==logging && !mediaWrites && !syncs);
    if(!logArgs) assert(!mediaReads);
    if(is("io-first") || is("io-off")) assert(mediaReads==4);
    if(is("io-second")) assert(mediaReads==7);
    if(is("header")) assert(mediaReads==5);
    if(logging) {
        assert(entries[0]==worker && previousBoot);
        assert(nextSequence==(is("crc")?101u:102u));
        // Only the other slot may change when committing after recovery.
        const uint32_t retained=is("crc") ? b : a;
        const uint32_t oldCrc=crcUpdate(UINT32_MAX,media+retained*kBlockBytes,kSlotBlocks*kBlockBytes);
        yoga_bootlog_putc('x');
        assert(save(false) && syncs==2 && mediaWrites==2);
        assert(oldCrc==crcUpdate(UINT32_MAX,media+retained*kBlockBytes,kSlotBlocks*kBlockBytes));
    } else {
        const unsigned prior=mediaReads;
        assert(!previousBoot && nextSequence==1 && !yoga_bootlog_panic());
        yoga_bootlog_critical();
        assert(mediaReads==prior && !mediaWrites && !syncs);
    }
    if(launches) {
        assert(entries[launches-1]==sampler);
        try { entries[launches-1](nullptr,0); } catch(Finished &) {}
        assert(sampled==4);
    }
    assert(test_bt_attempts()==((logging && inputFlag==1 && !is("critical"))?4u:0u));
    assert(test_yoga_bootstrap_count()==((inputFlag==1 && !is("critical"))?2u:0u));
    if(!logging) {
        assert(!maps && !reads && !probeMaps && !gateReads && !probeReads && !censusQueries);
        assert(!displayReports && !powerReports && !pulses && !collecting && !progress);
    } else assert(collecting && maps==3 && pulses==1);
    if(transfer) IOFree(transfer,kChunkBytes);
    if(captureTail) IOFree(captureTail,kLogBytes-kEarlyBytes);
    return 0;
}
#endif

#ifdef VERIFY_STRONG_YOGA_KBD_HOOKS
static int testLineBudget() {
    // Exercise the production formatter with long counters and both USB
    // preflights, without reading, writing or allocating a storage device.
    using namespace display_test;
    mockNowUs=UINT64_MAX;
    progress=criticalState=UINT64_MAX;
    xr10Copies=xr10Ticks=xr10StoredBytes=xr10TotalTicks=xr10Changed=UINT64_MAX;
    xr10Slow=xr10MapTicks=xr10FlushTicks=xr10PathSlow=xr10SparedBytes=xr10RawCopies=UINT64_MAX;
    largeCopies=largeTicks=largeBytes=fenceUs=submitUs=UINT64_MAX;
    for(auto &n:washInput) n=UINT64_MAX;
    for(auto &n:fenceStats) n=UINT32_MAX;
    for(auto &n:wakeStats) n=UINT32_MAX;
    for(auto &n:intervals) n=UINT32_MAX;
    for(auto &n:yoga::scanout::counters) n=UINT32_MAX;
    for(auto &n:yoga::scanout::timing.value) n=UINT64_MAX;
    hidProbe.status=YogaHidProbe::Ready;
    hidProbe.readiness={"fifo_disabled",100,UINT32_MAX};
    hidProbe.trial={"profile_changed",UINT32_MAX,UINT32_MAX,3,0,true};
    hidPublished=usbCensusPublished=true;
    usbCensus=UINT64_MAX;
    mediaCensus=UINT64_MAX-1;
    for(unsigned i=0;i<2;i++) {
        peripheralUsb[i]={yoga::UsbPortState::Running,16,16,16,0,16};
        peripheralUsbPublished[i]=true;
    }
    for(auto &v:uiResponse.counts) v=UINT32_MAX;
    checkpointBusy=1;
    checkpoint(55,0,0);
    assert(!total && checkpointBusy);
    checkpointBusy=0;
    checkpoint(UINT64_MAX,UINT32_MAX,UINT64_MAX);
    assert(total>2048 && total<7168 && !checkpointBusy);
    uint64_t cursor=0;
    uint8_t snapshot[7168];
    pendingWriters=1;
    assert(!yoga_bootlog_read(&cursor,snapshot,sizeof(snapshot)) && !cursor);
    assert(!yoga_bootlog_caught_up(total));
    pendingWriters=0;
    assert(yoga_bootlog_read(&cursor,snapshot,sizeof(snapshot))==total);
    assert(!memcmp(snapshot,earlyCapture,total) && yoga_bootlog_caught_up(cursor));
    yoga::LiveStatus live{};
    yoga::yoga_live_status(&live);
    assert(live.arm==yoga_key_arm_snapshot() && live.copies==UINT64_MAX);
    assert(live.globalAlias==UINT32_MAX && live.gate==0x0c082053u && live.confirmed==UINT32_MAX);
    assert(cursor==total); // telemetry never echoes the request into the boot log
    static char overflow[7000];
    memset(overflow,'x',sizeof(overflow)-1);
    hidProbe.readiness.check=overflow;
    checkpoint(61,0,0);
    hidProbe.readiness.check="idle";
    checkpoint(62,0,0);
    assert(!checkpointBusy && total<sizeof(earlyCapture));
    assert(fwrite(earlyCapture,1,total,stdout)==total);
    return 0;
}
#endif

int main(int argc, char **argv) {
    interactionTest();
    storage.in_endpoint = 3;
    storage.out_endpoint = 2;
    if (argc == 2 && !strcmp(argv[1], "--pending")) return testPendingDMA();
    if (argc == 2 && !strcmp(argv[1], "--halt")) {
        assert(!yoga_halting());
        mockNowUs=50;
        auto start=yoga_halt_event("driver","FakePanel",11,0);
        assert(yoga_halting() && start==50);
        mockNowUs=65;
        yoga_halt_event("driver","FakePanel",11,start);
        yoga_halt_event("ack","FakePanel",11,0);
        yoga_halt_event("driver","USB",12,0);
        mockNowUs=30000000;
        yoga_halt_event("timeout","PE",0,0);
        assert(fwrite(earlyCapture,1,total,stdout)==total);
        return 0;
    }
#ifdef VERIFY_STRONG_YOGA_KBD_HOOKS
    if (argc == 2 && !strcmp(argv[1], "--budget")) return testLineBudget();
#endif
    assert(argc == 3);
#ifdef VERIFY_STRONG_YOGA_KBD_HOOKS
    if(!strcmp(argv[1],"--boot")) return testBoot(argv[2]);
#endif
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
    display_test::yoga_source_observed(0x62336138,2);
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
    // This fixture skips yoga_bootlog_start(). Give the long-running writer
    // the same zeroed tail before publishing ready, even for synthetic media.
    captureTail = static_cast<uint8_t *>(IOMallocZero(kLogBytes - kEarlyBytes));
    assert(captureTail);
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
    assert(ticks == 241 && collecting && maps == 3 && reads == 61 * 30);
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
    assert(!earlyDropped);
    IOFree(captureTail, kLogBytes - kEarlyBytes);
}
