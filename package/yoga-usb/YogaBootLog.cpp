// SPDX-License-Identifier: MIT
#include "YogaUsbTransport.h"
#include "YogaGpuSample.h"
#include "YogaInteraction.h"
#include "YogaXr10Scanout.h"
#include "../yoga-cdc/YogaCdcQuery.h"
#include "usb_msc.h"

#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

extern "C" uint64_t xhci_now_us(void);
static yoga::ui::Response uiResponse{};
extern "C" unsigned yoga_ui_event(unsigned kind) {
    return uiResponse.event(kind,xhci_now_us());
}
extern "C" void yoga_bootlog_putc(char);
extern "C" unsigned yoga_paced_opens(void);
extern "C" uint32_t yoga_mdss_status(void);
// An actual definition is required for Darwin's host tests and/or a baseline
// kernel without the optional owner; the owned archive supplies the strong one.
extern "C" __attribute__((weak,noinline)) uint64_t yoga_kbd_snapshot() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_input_pair_snapshot() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_input_ticks() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_keyboard_handshake() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_input_stage_snapshot(unsigned) { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_ptp_stage_snapshot() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_key_edges() { return UINT64_MAX; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_led_snapshot() { return 0; }
extern "C" __attribute__((weak,noinline)) uint32_t yoga_keyboard_capabilities() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_gesture_snapshot() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_poll_timing() { return 0; }
extern "C" uint32_t yoga_cpu_snapshot(unsigned);
extern "C" __attribute__((weak,noinline)) uint64_t yoga_key_latency_snapshot() {return 0;}
extern "C" __attribute__((weak,noinline)) void yoga_wifi_sample(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_key_detail(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_wifi_detail(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_bt_detail(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_bt_host(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_bt_launch(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_bt_xpc(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_wifi_errors(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_wifi_country(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_wifi_requests(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_wifi_notify(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_wifi_menu(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_wifi_iouc(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_wifi_ui(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_wifi_path(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_wifi_link(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_wifi_access(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) uint32_t yoga_gpu_ab(void) {return 0;}
extern "C" __attribute__((weak,noinline)) uint32_t yoga_diag_status(void) {return 0;}
extern "C" __attribute__((weak,noinline)) void yoga_gpu_ws(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_gpu_flow(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_bluetooth_sample(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) uint64_t yoga_key_poll_snapshot() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_key_sync_snapshot() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_key_irq_snapshot() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_key_tlmm_snapshot() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_key_hold_snapshot() { return UINT64_MAX; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_key_attention_snapshot() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_key_recheck_snapshot() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_key_arm_snapshot() { return 0; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_data_health() { return UINT64_MAX; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_data_shape() { return UINT64_MAX; }
extern "C" __attribute__((weak,noinline)) uint64_t yoga_battery_status() { return 0; }
extern "C" __attribute__((weak,noinline)) void yoga_battery_raw(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_ss0_sample(uint32_t *) {}
extern "C" __attribute__((weak,noinline)) void yoga_ss0_detail(uint32_t *, uint32_t *) {}
extern "C" __attribute__((weak,noinline)) uint32_t yoga_isc_errors() { return UINT32_MAX; }
extern "C" __attribute__((weak,noinline)) uint32_t yoga_input_first_denial() { return 0; }
extern "C" void yoga_display_sample(yoga::DisplaySample *) __attribute__((weak));
extern "C" bool yoga_gpu_sample(yoga::GpuSample *) __attribute__((weak));
extern "C" {
extern volatile int native_gpu_addon_stage __attribute__((weak));
extern volatile int native_gpu_addon_status __attribute__((weak));
extern volatile int native_gpu_addon_files __attribute__((weak));
extern volatile int native_gpu_addon_failed __attribute__((weak));
extern volatile int native_gpu_addon_error __attribute__((weak));
extern volatile int native_gpu_bundle_protected __attribute__((weak));
extern volatile int native_gpu_bundle_protect_error __attribute__((weak));
}
// Display work loop, lock-free. The owner samples are numbers only.
extern "C" unsigned yoga_wash_input_state() {
    const uint64_t owner = yoga_kbd_snapshot();
    const uint64_t before = yoga_key_edges();
    const uint64_t hold = yoga_key_hold_snapshot();
    const uint64_t after = yoga_key_edges();
    return yoga::WashInput::classify(owner, before, hold, after);
}

static void storeByte(uint64_t index, char value);

namespace {
constexpr unsigned kBlockBytes = 4096;
constexpr unsigned kEarlyBytes = 256 * 1024;
constexpr unsigned kHalfBytes = 1024 * 1024;
constexpr unsigned kLogBytes = 2 * kHalfBytes;
constexpr unsigned kSlotBlocks = 1 + kLogBytes / kBlockBytes;
constexpr unsigned kFileBlocks = 1 + 2 * kSlotBlocks;
constexpr unsigned kChunkBytes = YOGA_USB_READ_BYTES;

struct Snapshot {
    char magic[8];
    uint64_t sequence;
    uint64_t total;
    uint32_t bytes;
    uint32_t crc;
    uint32_t panic;
    uint32_t reserved;
};
static_assert(sizeof(Snapshot) == 40, "USB log snapshot header size changed");

uint8_t earlyCapture[kEarlyBytes];
uint8_t *captureTail;
uint8_t *transfer;
uint64_t total;
// total is a reservation cursor. Concurrent console producers may still be
// populating an earlier reservation. A CDC reader must retry, never spin
// (the producer can be interrupted by the panic drain on this CPU).
uint32_t pendingWriters;
uint64_t earlyDropped;
uint64_t nextSequence = 1;
bool previousBoot;
uint64_t lastSaved;
bool ready;
bool panicSaved;
bool lineStart = true;
uint64_t firstUs;

int hexDigit(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

uint32_t crcUpdate(uint32_t crc, const uint8_t *data, size_t size)
{
    static constexpr uint32_t table[] = {
        0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac,
        0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
        0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
        0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c,
    };
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        crc = (crc >> 4) ^ table[crc & 15];
        crc = (crc >> 4) ^ table[crc & 15];
    }
    return crc;
}

bool save(bool panic, bool *acquired = nullptr, bool queue = false)
{
    if (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE) || !yogaUsbLogLock(panic, queue)) return false;
    if (acquired) *acquired = true;
    if (__atomic_load_n(&panicSaved, __ATOMIC_ACQUIRE)) {
        yogaUsbLogUnlock(panic);
        return panic;
    }
    const uint64_t end = __atomic_load_n(&total, __ATOMIC_ACQUIRE);
    const uint32_t bytes = end > kLogBytes ? kLogBytes : static_cast<uint32_t>(end);
    const uint64_t skipped = end - bytes;
    const uint32_t slot = 1 + ((nextSequence - 1) & 1) * kSlotBlocks;
    const uint64_t deadline = xhci_now_us() + 2000000;
    uint32_t crc = UINT32_MAX;
    bool complete = bytes && (panic || end != lastSaved);

    for (uint32_t offset = 0; complete && offset < bytes; offset += kChunkBytes) {
        const uint32_t count = bytes - offset < kChunkBytes ? bytes - offset : kChunkBytes;
        const uint32_t blocks = (count + kBlockBytes - 1) / kBlockBytes;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t output = offset + i;
            const uint64_t index = output < kHalfBytes ? output : output + skipped;
            const uint32_t at = index < kHalfBytes ? static_cast<uint32_t>(index) :
                                kHalfBytes + (index - kHalfBytes) % kHalfBytes;
            const uint8_t *source = at < kEarlyBytes ? earlyCapture + at :
                                    captureTail + at - kEarlyBytes;
            transfer[i] = __atomic_load_n(source, __ATOMIC_RELAXED);
        }
        memset(transfer + count, 0, blocks * kBlockBytes - count);
        crc = crcUpdate(crc, transfer, count);
        complete = xhci_now_us() < deadline &&
                   yogaUsbLogWrite(slot + 1 + offset / kBlockBytes, transfer, blocks);
    }
    bool committed = false;
    if (complete) {
        Snapshot snapshot = {{'Y','O','G','A','S','N','P','1'}, nextSequence, end,
                             bytes, ~crc, static_cast<uint32_t>(panic), 0};
        memset(transfer, 0, kBlockBytes);
        memcpy(transfer, &snapshot, sizeof(snapshot));
        if (yogaUsbLogSync() && yogaUsbLogWrite(slot, transfer, 1) && yogaUsbLogSync()) {
            lastSaved = end;
            ++nextSequence;
            if (panic) __atomic_store_n(&panicSaved, true, __ATOMIC_RELEASE);
            committed = true;
        }
    }
    yogaUsbLogUnlock(panic);
    return committed;
}

enum class SnapshotStatus { Valid, Invalid, ReadError };
SnapshotStatus checkSnapshot(uint32_t slot, const Snapshot &old)
{
    if (memcmp(old.magic, "YOGASNP1", 8) || !old.sequence || old.sequence == UINT64_MAX ||
        !old.bytes || old.bytes != (old.total>kLogBytes?kLogBytes:old.total) ||
        old.panic>1 || old.reserved) return SnapshotStatus::Invalid;
    uint32_t crc = UINT32_MAX;
    for (uint32_t offset = 0; offset < old.bytes; offset += kChunkBytes) {
        const uint32_t bytes = old.bytes - offset < kChunkBytes ? old.bytes - offset : kChunkBytes;
        if (!yogaUsbLogRead(slot + 1 + offset / kBlockBytes, transfer, (bytes + kBlockBytes - 1) / kBlockBytes)) {
            return SnapshotStatus::ReadError;
        }
        crc = crcUpdate(crc, transfer, bytes);
    }
    return ~crc == old.crc ? SnapshotStatus::Valid : SnapshotStatus::Invalid;
}

// Only the sampler writes progress. A single word keeps report and phase
// coherent even when a reader preempts a stalled printf or registry query.
uint64_t progress;
uint64_t writerState;
uint64_t criticalState;
void writerStage(uint64_t tick, unsigned stage) {
    __atomic_store_n(&writerState, (tick << 8) | stage, __ATOMIC_RELEASE);
}
// Only the log worker formats a checkpoint. Keep the expanded line off the
// kernel stack. A reentrant writer skips a heartbeat instead of waiting for
// itself or corrupting the shared scratch. Panic/console paths never use it.
uint32_t checkpointBusy;
void checkpoint(uint64_t tick, unsigned failures, uint64_t elapsed)
{
    if (__atomic_exchange_n(&checkpointBusy, 1u, __ATOMIC_ACQUIRE)) return;
    // Single reservation. A console producer can interrupt this writer
    // without splitting a heartbeat or disturbing the console timestamp.
    static char line[7168];
    unsigned used = 0;
    // Leave room for LF. Saturation discards this record's entire body.
    auto literal = [&](const char *s) { while (*s && used + 1 < sizeof(line)) line[used++] = *s++; };
    auto decimal = [&](uint64_t v) {
        char digits[20];
        unsigned n = 0;
        do { digits[n++] = '0' + v % 10; v /= 10; } while (v);
        while (n && used + 1 < sizeof(line)) line[used++] = digits[--n];
    };
    auto words = [&](const char *field, const auto &values) {
        literal(field);
        bool first = true;
        for (uint32_t value : values) {
            if (!first) literal("/");
            decimal(value);
            first = false;
        }
    };
    const uint64_t state = __atomic_load_n(&progress, __ATOMIC_ACQUIRE);
    const uint64_t now = xhci_now_us();
    const uint64_t origin = __atomic_load_n(&firstUs, __ATOMIC_RELAXED);
    literal("\n["); decimal(now >= origin ? now - origin : 0);
    literal("us] Yoga writer: tick="); decimal(tick);
    const unsigned header = used;
    literal(" report="); decimal(state >> 8);
    literal(" phase="); decimal(state & 255);
    literal(" aks_paced="); decimal(yoga_paced_opens());
    literal(" missed="); decimal(failures);
    literal(" prev_save_us="); decimal(elapsed);
    const uint64_t fatal = __atomic_load_n(&criticalState, __ATOMIC_ACQUIRE);
    literal(" critical_pid="); decimal(fatal >> 8);
    literal(" critical_stage="); decimal(fatal & 255);
    literal(" fmt=5");
    const auto data=yoga_data_health();
    if(data!=UINT64_MAX) {
        literal(" data_pages="); decimal(data & 0xffffff);
        literal(" data_reason="); decimal((data>>24)&255);
        literal(" data_short="); decimal(data>>32);
        // Live packed pages / raw pages / occupied 1 KiB slots. Sampled
        // independently of the allocated high water mark in data_pages.
        const auto shape=yoga_data_shape();
        if(shape!=UINT64_MAX) {
            literal(" data_shape="); decimal(shape & 0x1fffff); literal("/");
            decimal((shape>>21)&0x1fffff); literal("/"); decimal(shape>>42);
        }
    }
    if (yoga_display_sample) {
        yoga::DisplaySample display{};
        yoga_display_sample(&display);
        literal(" xr10_copies="); decimal(display.copies);
        literal(" xr10_first_us="); decimal(display.first >= origin ? display.first - origin : 0);
        literal(" xr10_last_copy_ticks="); decimal(display.lastTicks);
        literal(" xr10_last_stored="); decimal(display.lastBytes);
        literal(" xr10_total_ticks="); decimal(display.totalTicks);
        literal(" xr10_changed="); decimal(display.changed);
        literal(" xr10_over_budget="); decimal(display.slow);
        literal(" xr10_map_ticks="); decimal(display.mapTicks);
        literal(" xr10_flush_ticks="); decimal(display.flushTicks);
        literal(" xr10_path_slow="); decimal(display.pathSlow);
        literal(" xr10_spared="); decimal(display.sparedBytes);
        literal(" xr10_raw="); decimal(display.rawCopies);
        literal(" gop_wc_req="); decimal(display.gopWcRequested);
        literal(" xr10_large="); decimal(display.largeCopies);
        literal(" xr10_large_ticks="); decimal(display.largeTicks);
        literal(" xr10_large_bytes="); decimal(display.largeBytes);
        literal(" fb_valid="); decimal(display.validated);
        literal(" fb_retired="); decimal(display.retired);
        literal(" fb_rejected="); decimal(display.rejected);
        literal(" fb_faults="); decimal(display.faults);
        literal(" fb_vsync="); decimal(display.vsyncs);
        literal(" fb_late="); decimal(display.late);
        literal(" xr10_striped="); decimal(display.striped);
        literal(" xr10_unstable="); decimal(display.unstable);
        literal(" p0_base="); decimal(display.planeBase);
        literal(" p0_offset="); decimal(display.planeOffset);
        literal(" p0_pitch="); decimal(display.planePitch);
        literal(" p0_elem="); decimal(display.planeElement);
        literal(" p0_bad="); decimal(display.planeBad);
        literal(" fb_gen="); decimal(display.generations);
        literal(" gpu_wait="); decimal(display.waits);
        literal(" gpu_ready="); decimal(display.ready);
        literal(" gpu_na="); decimal(display.unavailable);
        literal(" gpu_us="); decimal(display.fenceUs); literal("/"); decimal(display.fenceMax);
        literal("/"); decimal(display.fenceLong);
        literal(" fb_us="); decimal(display.submitUs); literal("/"); decimal(display.submitLong);
        literal(" fb_clk="); decimal(display.clockHz); literal("/"); decimal(display.clockFlags);
        literal(" fb_gap="); decimal(display.intervals[0]);
        for(unsigned i=1;i<4;++i) {literal("/"); decimal(display.intervals[i]);}
        literal(" fb_pulse="); decimal(display.brightRises); literal("/"); decimal(display.shortPulses);
        literal(" fb_wash="); decimal(display.washSamples); literal("/"); decimal(display.washTop);
        literal("/"); decimal(display.washBody); literal("/"); decimal(display.washBoth);
        literal("/"); decimal(display.washReturns);
        literal(" fb_flip="); decimal(display.flips[0]);
        for(unsigned i=1;i<5;++i) {literal("/"); decimal(display.flips[i]);}
        // A staged mapping or a legacy backing flip is not a CB4 latch.
        literal(" fb_cb4="); decimal(display.cbMaps); literal("/"); decimal(display.cbFlips);
        literal("/"); decimal(display.cbRestores); literal("/"); decimal(display.cbFsr);
        literal("/"); decimal(display.cbReason); literal("/"); decimal(display.cbFar);
        if (display.cbReadback[3]) words(" fb_cb_readback=", display.cbReadback);
        words(" fb_intf5=", display.intf5);
        words(" fb_timing=", display.timing);
        words(" fb_vig=", display.vig);
        words(" fb_src=", display.source);
        words(" fb_import=", display.imports);
        literal(" fb_repeat="); decimal(display.cbRepeats);
        if(display.cbUsValid) words(" fb_cb_us=",display.cbUs);
        if(display.cbUsValid) words(" fb_pace=",display.pace);
        words(" fb_irq=",display.vblank);
        words(" fb_bl=",display.backlight);
        words(" fb_blin=",display.backlightInput);
        if(display.nativeCostValid) {
            literal(" fb_native="); decimal(display.nativeCost[0]);
            for(unsigned i=1;i<6;++i) {literal("/"); decimal(display.nativeCost[i]);}
        }
        literal(" fb_dp3="); decimal(display.dp3[0]);
        for(unsigned i=1;i<5;++i) {literal("/"); decimal(display.dp3[i]);}
        const uint32_t mdss=yoga_mdss_status();
        literal(" fb_mdss=");decimal(mdss&255u);
        literal("/");decimal((mdss>>8)&255u);
        literal("/");decimal((mdss>>16)&255u);
        literal("/");decimal(mdss>>24);
        literal(" fb_gate=");decimal(display.mdssGate);
        literal(" xr10_retry=");decimal(display.retry[0]);
        literal("/");decimal(display.retry[1]);literal("/");decimal(display.retry[2]);
        literal(" gpu_move=");decimal(display.movement[0]);
        literal("/");decimal(display.movement[1]);literal("/");decimal(display.movement[2]);
        literal(" fb_keys=");
        for (unsigned i=0;i<yoga::WashInput::Count;i++) {
            if (i) literal("/");
            decimal(uint32_t(display.washInput[i]));
            literal("/"); decimal(display.washInput[i]>>32);
        }
        literal(" gpu_sw="); decimal(display.retirement[0]);
        for(unsigned i=1;i<3;++i) {literal("/"); decimal(display.retirement[i]);}
        literal(" gpu_guard="); decimal(display.capture[0]);
        for(unsigned i=1;i<5;++i) {literal("/"); decimal(display.capture[i]);}
        literal(" gpu_wake="); decimal(display.wakes[0]);
        for(unsigned i=1;i<4;++i) {literal("/"); decimal(display.wakes[i]);}
    }
    yoga::GpuSample gpu{};
    if (yoga_gpu_sample && yoga_gpu_sample(&gpu)) {
        words(" gpu_reg=", gpu.registration);
        words(" gpu_selftest=", gpu.selftest);
        if (gpu.publisherReady) {
            words(" gpu_plugin=", gpu.plugin);
            words(" gpu_client=", gpu.client);
        }
        words(" gpu_hw=", gpu.hardware);
        words(" gpu_power=", gpu.power);
        words(" gpu_dcvs=",gpu.dcvs);
        words(" gpu_tm=",gpu.tm);
        words(" gpu_opp=",gpu.oppMs);
        if (gpu.publisherSample) {
            words(" gpu_submit=", gpu.submission);
            words(" gpu_fence=", gpu.fence);
            words(" gpu_recovery=", gpu.recovery);
        }
    }
    if (&native_gpu_addon_stage && &native_gpu_addon_status && &native_gpu_addon_files &&
        &native_gpu_addon_failed && &native_gpu_addon_error && &native_gpu_bundle_protected &&
        &native_gpu_bundle_protect_error) {
        // macOS startup's discovery and protection results for the payload.
        // The Info.plist lookup can succeed before any Metal process opens it.
        const uint32_t addon[] = {
            uint32_t(native_gpu_addon_stage), uint32_t(native_gpu_addon_status),
            uint32_t(native_gpu_addon_files), uint32_t(native_gpu_addon_failed), uint32_t(native_gpu_addon_error),
            uint32_t(native_gpu_bundle_protected), uint32_t(native_gpu_bundle_protect_error),
        };
        words(" gpu_addon=", addon);
    }
    if (const YogaHidProbe *hid = yogaHidResult()) {
        if (hid->status == YogaHidProbe::Ready) {
            literal(" hid=read_ok hid_fw="); decimal(hid->firmware);
            literal(" hid_protocol="); decimal((hid->firmware >> 8) & 255);
            literal(" hid_clock="); decimal(hid->clock);
            literal(" hid_fifo_disable="); decimal(hid->fifoDisabled);
            literal(" hid_check="); literal(hid->readiness.check);
            if (hid->readiness.offset) {
                literal(" hid_reg="); decimal(hid->readiness.offset);
                literal(" hid_raw="); decimal(hid->readiness.value);
                if (hid->esr) { literal(" hid_esr="); decimal(hid->esr); }
            }
        } else if (hid->status == YogaHidProbe::ClocksNotReady) {
            literal(" hid=clock_unsafe hid_gcc_reg="); decimal(hid->clockGate);
        } else if (hid->status == YogaHidProbe::ReadFailed) {
            literal(" hid=read_failed hid_esr="); decimal(hid->esr);
        } else {
            literal(" hid=map_failed");
        }
        if (hid->trial.reason) {
            literal(" hid_lab="); literal(hid->trial.reason);
            if (hid->trial.observed) {
                literal(" hid_irqmask="); decimal(hid->trial.mask);
                literal(" hid_scl="); decimal(hid->trial.scl);
                literal(" hid_ios="); decimal(hid->trial.lines & 3u);
            } else if (hid->trial.failed) {
                literal(" hid_lab_reg="); decimal(hid->trial.failed);
                if (hid->esr) { literal(" hid_esr="); decimal(hid->esr); }
            }
        }
    }
    const uint64_t kbd = yoga_kbd_snapshot();
    if (uint32_t(kbd)) {
        literal(" ykb_state="); decimal(uint32_t(kbd) & 0xffffu);
        literal(" ykb_frames="); decimal(kbd >> 32);
        const uint64_t pair=yoga_input_pair_snapshot();
        if(pair) {
            literal(" ytp_frames="); decimal(uint32_t(pair));
            if(pair>>32) {literal(" yinput_endpoint="); decimal(pair>>32);}
        }
        const uint32_t state=uint32_t(kbd)&0xffffu;
        if (state==33 && (uint32_t(kbd)>>16)) {
            literal(" ykb_why="); decimal(uint32_t(kbd)>>16);
        }
        if (state==33 || (state&0xff00u)==0x100u) {
            const uint32_t first=yoga_input_first_denial();
            if(first) {literal(" yinput_denial="); decimal(first);}
        }
        const auto init=yoga_keyboard_handshake();
        literal(" ykb_init="); decimal(init&255);
        literal(" ykb_ack="); decimal((init>>8)&255);
        literal(" ykb_init_rc="); decimal((init>>16)&65535);
        literal(" ykb_open="); decimal(init>>32);
        literal(" yinput_ticks="); decimal(yoga_input_ticks());
        const uint64_t leds=yoga_led_snapshot();
        literal(" ykb_led="); decimal(leds&65535); literal("/");
        decimal((leds>>16)&65535); literal("/"); decimal((leds>>32)&65535);
        literal("/"); decimal(leds>>48);
        literal(" ykb_caps="); decimal(yoga_keyboard_capabilities());
        const uint64_t timing=yoga_poll_timing();
        literal(" ypoll_us=");decimal(timing&0xffffffu);literal("/");
        decimal((timing>>24)&0xffffffu);literal("/");decimal(timing>>48);
        const uint64_t motion=yoga_gesture_snapshot();
        literal(" ytp_evt=");decimal(motion&255u);literal("/");decimal((motion>>8)&255u);
        for(unsigned shift=16;shift<64;shift+=16) {literal("/");decimal((motion>>shift)&65535u);}
        const auto edges=yoga_key_edges();
        const auto drops=yoga_key_poll_snapshot();
        literal(" ykb_cancel="); decimal(drops&65535);
        literal(" ykb_empty="); decimal((drops>>16)&65535);
        literal(" ykb_invalid="); decimal((drops>>32)&65535);
        literal(" ykb_filtered="); decimal(drops>>48);
        const auto at=yoga_key_attention_snapshot();
        if (at) {
            literal(" ykb_cancel_stage="); decimal(at&65535); literal("/");
            decimal((at>>16)&65535); literal("/"); decimal((at>>32)&65535);
            literal(" ykb_tail="); decimal(at>>48);
        }
        const auto irq=yoga_key_irq_snapshot();
        const auto tlmm=yoga_key_tlmm_snapshot();
        const auto recheck=yoga_key_recheck_snapshot();
        // The child count in ykb_irq saturates at 65535. Keep both full
        // 32-bit counters and identify the TLMM layout even before the first IRQ.
        literal(" ykb_tlmm="); decimal(uint32_t(tlmm)); literal("/"); decimal(tlmm>>32);
        literal("/"); decimal((recheck>>32)&65535); literal("/"); decimal(recheck>>48);
        const auto delay=yoga_key_latency_snapshot();
        literal(" ykb_lat=");decimal(delay&65535);
        for(unsigned i=1;i<4;i++) {literal("/");decimal((delay>>(16*i))&65535);}
        const auto arm=yoga_key_arm_snapshot();
        if (arm) {
            literal(" ykb_arm="); decimal(arm&255); literal("/"); decimal((arm>>8)&255);
            for (unsigned i=1;i<4;++i) {literal("/"); decimal((arm>>(i*16))&65535);}
        }
        literal(" ykb_irq="); decimal(irq&65535);
        for(unsigned i=1;i<4;++i) {literal("/"); decimal((irq>>(16*i))&65535);}
        const auto sync=yoga_key_sync_snapshot();
        if(sync) {
            literal(" ykb_sync="); decimal(sync&65535); literal("/");
            decimal((sync>>16)&65535); literal("/"); decimal((sync>>32)&65535);
            literal("/"); decimal(sync>>48);
        }
        const auto hold=yoga_key_hold_snapshot();
        if(hold!=UINT64_MAX) {
            literal(" ykb_hold="); decimal(hold&65535); literal("/");
            decimal((hold>>16)&65535); literal("/"); decimal((hold>>32)&65535);
            literal("/"); decimal(hold>>48);
        }
        if(edges!=UINT64_MAX) {
            literal(" ykb_down="); decimal(uint32_t(edges));
            literal(" ykb_up="); decimal(edges>>32);
        }
    }
    // Aggregates only, never individual keys, HID bytes, or user text.
    for(unsigned endpoint=0;endpoint<2;++endpoint) {
        const uint64_t state=yoga_input_stage_snapshot(endpoint);
        if(!state) continue;
        literal(endpoint ? " ytp_obs=" : " ykb_obs=");
        decimal(state&16383u);literal("/");
        decimal((state>>14)&16383u);literal("/");
        decimal((state>>28)&16383u);literal("/");
        decimal((state>>42)&16383u);literal("/");
        decimal((state>>56)&3u);literal("/");
        decimal(state>>58);
    }
    const uint64_t ptp=yoga_ptp_stage_snapshot();
    if(ptp) {
        literal(" ytp_ptp=");
        for(unsigned field=0;field<5;++field) {
            decimal((ptp>>(field*12))&4095u);literal("/");
        }
        decimal((ptp>>60)&1u);
        literal(" ytp_sw="); decimal(ptp>>61);
    }
    const auto battery=yoga_battery_status();
    const uint32_t batt[]={uint32_t(battery)&255u,uint32_t(battery>>8)&255u,
        uint32_t(battery>>16)&3u,uint32_t(battery>>24)&255u,uint32_t(battery>>32)};
    words(" batt=",batt);
    uint32_t raw[16]{};
    yoga_battery_raw(raw);
    words(" braw=",raw);
    uint32_t mouse[8]{}, dma[8]{}, hub[8]{};
    yoga_ss0_sample(mouse);
    yoga_ss0_detail(dma,hub);
    words(" ss0_mouse=",mouse);
    words(" ss0_dma=",dma);
    words(" ss0_hub=",hub);
    uint32_t cpu[10]{},wifi[10]{},bt[6]{};
    for(unsigned i=0;i<10;i++) cpu[i]=yoga_cpu_snapshot(i);
    yoga_wifi_sample(wifi);
    yoga_bluetooth_sample(bt);
    words(" cpu_opp=",cpu);
    words(" wlan=",wifi);
    words(" bt=",bt);
    uint32_t radio[5]{},uart[5]{},keyWork[8]{},response[12]{};
    yoga_wifi_detail(radio);
    yoga_bt_detail(uart);
    yoga_key_detail(keyWork);
    uiResponse.read(response);
    words(" wlan_ctl=",radio);
    words(" bt_uart=",uart);
    uint32_t wifiUI[8]{},btHost[16]{},wifiErrors[8]{};
    yoga_wifi_ui(wifiUI);
    yoga_bt_host(btHost);
    yoga_bt_launch(btHost+8);
    yoga_wifi_errors(wifiErrors);
    uint32_t wifiPath[4]{},gpuFlow[7]{};
    yoga_wifi_path(wifiPath);
    yoga_gpu_flow(gpuFlow);
    uint32_t link[8]{}, ws[13]{};
    yoga_wifi_link(link);
    yoga_gpu_ws(ws);
    words(" gpu_ws=",ws);
    literal(" gpu_ab="); decimal(yoga_gpu_ab());
    literal(" diag_bits="); decimal(yoga_diag_status());
    words(" wlan_link=",link);
    uint32_t access[4]{};
    yoga_wifi_access(access);
    words(" wlan_access=",access);
    words(" wlan_errors=",wifiErrors);
    uint32_t country[2]{};
    yoga_wifi_country(country);
    words(" wlan_cc=",country);
    uint32_t requests[12]{},iouc[8]{},xpc[4]{};
    yoga_wifi_requests(requests);
    yoga_wifi_iouc(iouc);
    yoga_bt_xpc(xpc);
    words(" wlan_req=",requests);
    words(" wlan_iouc=",iouc);
    uint32_t menu[3]{};
    yoga_wifi_menu(menu);
    words(" wlan_menu=",menu);
    uint32_t notify[4]{};
    yoga_wifi_notify(notify);
    words(" wlan_notify=",notify);
    words(" gpu_flow=",gpuFlow);
    words(" wlan_path=",wifiPath);
    words(" wlan_ui=",wifiUI);
    words(" bt_host=",btHost);
    words(" bt_xpc=",xpc);
    words(" ykb_work=",keyWork);
    words(" ui_us=",response);
    uint64_t census = 0;
    const uint64_t masks=yogaMediaCensus();
    const uint64_t failuresByMedia=yogaMediaFailures();
    literal(" root_err="); decimal(uint32_t(failuresByMedia));
    literal(" ram_err="); decimal(failuresByMedia>>32);
    const auto isc=yoga_isc_errors();
    if(isc!=UINT32_MAX) {literal(" isc_err="); decimal(isc);}
    if(masks!=UINT64_MAX) {
        literal(" disk_whole="); decimal(masks&65535);
        literal(" disk_sliced="); decimal((masks>>16)&65535);
        literal(" disk_rw="); decimal((masks>>32)&65535);
        literal(" disk_empty_content="); decimal(masks>>48);
    }
    if (yogaUsbCensusResult(census)) {
        literal(" usb_census_report="); decimal(census >> yoga::kUsbReportShift);
        const char *fields[yoga::kUsbCensusFields] = {
            " usb_xhci=", " usb_host_device=", " usb_hub=", " usb_hid=", " hid_total="};
        for (unsigned i = 0; i < yoga::kUsbCensusFields; ++i) {
            literal(fields[i]);
            const auto code = (census >> (i * yoga::kUsbCountBits)) & yoga::kUsbCountMask;
            if (code) decimal(code - 1);
            else literal("na");
        }
    }
    bool usbProbePrinted = false;
    for (unsigned i = 0; i < 2; ++i) if (const auto *port = yogaPeripheralUsbResult(i)) {
        if (!usbProbePrinted) {
            literal(" usb_probe_report="); decimal(yoga::kUsbPreflightReport);
            usbProbePrinted = true;
        }
        literal(i ? " usb_ss1=" : " usb_ss0="); literal(yoga::usbPortStateName(port->state));
        if (port->failedAt) { literal(i ? " usb_ss1_reg=" : " usb_ss0_reg="); decimal(port->failedAt); }
        if (port->ports) {
            literal(i ? " usb_ss1_ports=" : " usb_ss0_ports="); decimal(port->ports);
            literal(i ? " usb_ss1_portpower=" : " usb_ss0_portpower="); decimal(port->powered);
            literal(i ? " usb_ss1_connected=" : " usb_ss0_connected="); decimal(port->attached);
            literal(i ? " usb_ss1_ped=" : " usb_ss0_ped="); decimal(port->enabled);
        }
    }
    if (used + 1 == sizeof(line)) {
        // A truncated decimal can look valid. Keep just the timestamp and
        // tick, so interval readers see a gap instead of joining its peers.
        used = header;
        literal(" record_omitted=1");
    }
    line[used++] = '\n';
    __atomic_fetch_add(&pendingWriters,1u,__ATOMIC_RELAXED);
    const uint64_t pos = __atomic_fetch_add(&total, used, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < used; ++i) storeByte(pos + i, line[i]);
    __atomic_fetch_sub(&pendingWriters,1u,__ATOMIC_RELEASE);
    __atomic_store_n(&checkpointBusy, 0u, __ATOMIC_RELEASE);
}

void worker(void *, wait_result_t)
{
    unsigned failures = 0;
    uint64_t elapsed = 0;
    for (uint64_t tick = 0; ; ++tick) {
        // Keep two-second coverage through the first two slow reports.
        if (tick <= 112 || tick % 4 == 0) {
            writerStage(tick, 1);
            // The quiet console may stop after stage 11. Cover startup even
            // when the machine returns to Windows before the two-minute mark.
            const bool record = tick >= 60 || (tick && tick % 5 == 0);
            if (record) checkpoint(tick, failures, elapsed);
            const uint64_t start = xhci_now_us();
            writerStage(tick, 2);
            // Keep one verified prior slot through a short accidental re-entry.
            // Panic and synchronous critical saves are never throttled.
            if ((!previousBoot || !tick || tick>=5) && !save(false, nullptr, true) && record) ++failures;
            elapsed = xhci_now_us() - start;
            writerStage(tick, 0);
        }
        IOSleep(2000);
    }
}
}

bool yogaCriticalPending()
{
    return __atomic_load_n(&criticalState, __ATOMIC_ACQUIRE) != 0;
}

uint64_t yogaWriterProgress()
{
    return __atomic_load_n(&writerState, __ATOMIC_ACQUIRE);
}

// Independent counter reads, not a coherent scanout timestamp. No dependence
// on disk writer progress or a call to the HID controller from the USB worker.
extern "C" void yoga_live_status(yoga::LiveStatus *out)
{
    const uint64_t now=xhci_now_us(), origin=__atomic_load_n(&firstUs,__ATOMIC_RELAXED);
    out->us=now>=origin ? now-origin : 0;
    out->writer=yogaWriterProgress();
    out->kbd=yoga_kbd_snapshot();
    out->edges=yoga_key_edges();
    out->irq=yoga_key_irq_snapshot();
    out->arm=yoga_key_arm_snapshot();
    out->hold=yoga_key_hold_snapshot();
    out->pointer=uint32_t(yoga_input_pair_snapshot());
    out->mdss=yoga_mdss_status();
    if (yoga_display_sample) {
        yoga::DisplaySample display{};
        yoga_display_sample(&display);
        out->gate=display.mdssGate;
        out->copies=display.copies;
        out->changed=display.changed;
        out->unstable=display.unstable;
        out->confirmed=display.flips[2];
        out->globalAlias=display.movement[1];
        out->fenceUnavailable=display.unavailable;
    }
}

void yogaSampleProgress(uint64_t report, uint8_t phase)
{
    __atomic_store_n(&progress, (report << 8) | phase, __ATOMIC_RELEASE);
}

static unsigned yogaHalt;
extern "C" bool yoga_halting(void) {
    return __atomic_load_n(&yogaHalt,__ATOMIC_ACQUIRE)!=0;
}

// Invoked by the kernel on several PM workers at once. Reserve each whole
// record in RAM. No locks, console formatting, allocation or synchronous I/O.
extern "C" uint64_t yoga_halt_event(const char *op,const char *name,uint64_t id,uint64_t begin) {
    __atomic_store_n(&yogaHalt,1u,__ATOMIC_RELEASE);
    const auto now=xhci_now_us();
    char line[192];
    unsigned n=0;
    auto put=[&](const char *s){while(*s && n<sizeof(line)-1) line[n++]=*s++;};
    auto number=[&](uint64_t v) {
        char a[20];unsigned used=0;
        do {a[used++]=char('0'+v%10);v/=10;} while(v);
        while(used && n<sizeof(line)-1) line[n++]=a[--used];
    };
    put("\nYoga halt: at=");number(now);
    put(" op=");put(op);put(" target=");
    for(unsigned i=0;name && name[i] && i<48 && n<sizeof(line)-1;i++) {
        const char c=name[i];
        line[n++]=((c>='A' && c<='Z') || (c>='a' && c<='z') || (c>='0' && c<='9'))?c:'_';
    }
    put(" id=");number(id);put(" begin=");number(begin);
    put(" us=");number(begin && now>=begin?now-begin:0);
    line[n++]='\n';
    __atomic_fetch_add(&pendingWriters,1u,__ATOMIC_RELAXED);
    const auto pos=__atomic_fetch_add(&total,n,__ATOMIC_RELEASE);
    for(unsigned i=0;i<n;++i) storeByte(pos+i,line[i]);
    __atomic_fetch_sub(&pendingWriters,1u,__ATOMIC_RELEASE);
    return now;
}

static void appendByte(char value)
{
    __atomic_fetch_add(&pendingWriters,1u,__ATOMIC_RELAXED);
    storeByte(__atomic_fetch_add(&total, 1, __ATOMIC_RELEASE), value);
    __atomic_fetch_sub(&pendingWriters,1u,__ATOMIC_RELEASE);
}

static void storeByte(uint64_t index, char value)
{
    const uint32_t at = index < kHalfBytes ? static_cast<uint32_t>(index) :
                        kHalfBytes + (index - kHalfBytes) % kHalfBytes;
    uint8_t *destination = at < kEarlyBytes ? earlyCapture + at : nullptr;
    if (!destination) {
        uint8_t *tail = __atomic_load_n(&captureTail, __ATOMIC_ACQUIRE);
        if (tail) destination = tail + at - kEarlyBytes;
    }
    if (destination) {
        __atomic_store_n(destination, static_cast<uint8_t>(value), __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_add(&earlyDropped, 1, __ATOMIC_RELAXED);
    }
}

// Use the same counter throughout boot, independent of CPU speed. Keep the
// console itself untouched. No formatting calls or allocation on this path.
extern "C" void yoga_bootlog_putc(char value)
{
    if (!value || value == '\r') return;
    if (__atomic_exchange_n(&lineStart, value == '\n', __ATOMIC_RELAXED) && value != '\n') {
        const uint64_t now = xhci_now_us();
        uint64_t origin = 0;
        if (__atomic_compare_exchange_n(&firstUs, &origin, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            origin = now;
        uint64_t delta = now >= origin ? now - origin : 0;
        char reverse[20];
        unsigned count = 0;
        do {
            reverse[count++] = static_cast<char>('0' + delta % 10);
            delta /= 10;
        } while (delta);
        appendByte('[');
        while (count) appendByte(reverse[--count]);
        appendByte('u');
        appendByte('s');
        appendByte(']');
        appendByte(' ');
    }
    appendByte(value);
}

extern "C" void yoga_critical_stage(unsigned pid, unsigned stage);
extern "C" void yoga_critical_stage(unsigned pid, unsigned stage)
{
    __atomic_store_n(&criticalState, (uint64_t(pid) << 8) | stage, __ATOMIC_RELEASE);
}

extern "C" void yoga_bootlog_critical(void)
{
    if (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) return;
    // Still in normal thread context. Retry contention, never loop on a bad disk.
    const uint64_t start = xhci_now_us();
    for (unsigned attempt = 0; attempt < 21; ++attempt) {
        bool acquired = false;
        if (save(false, &acquired) || acquired) return;
        if (xhci_now_us() - start >= 200000) break;
        IOSleep(10);
    }
}

extern "C" bool yoga_bootlog_caught_up(uint64_t cursor)
{
    return cursor==__atomic_load_n(&total,__ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&pendingWriters,__ATOMIC_ACQUIRE);
}

extern "C" size_t yoga_bootlog_read(uint64_t *cursor, uint8_t *out, size_t capacity)
{
    const uint64_t end = __atomic_load_n(&total, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&pendingWriters,__ATOMIC_ACQUIRE)) return 0;
    const uint8_t *tail = __atomic_load_n(&captureTail, __ATOMIC_ACQUIRE);
    uint64_t position = *cursor;
    uint64_t limit = end;
    if (position < kHalfBytes && limit > kHalfBytes) limit = kHalfBytes;
    if (!tail && limit > kEarlyBytes) limit = kEarlyBytes;
    if (position >= kHalfBytes && end > kLogBytes && position < end - kHalfBytes) {
        position = end - kHalfBytes;
    }
    size_t count = 0;
    while (position < limit && count < capacity) {
        const size_t at = position < kHalfBytes ? static_cast<size_t>(position) :
                          kHalfBytes + (position - kHalfBytes) % kHalfBytes;
        const uint8_t *source = at < kEarlyBytes ? earlyCapture + at : tail + at - kEarlyBytes;
        out[count++] = __atomic_load_n(source, __ATOMIC_RELAXED);
        ++position;
    }
    // A producer may have wrapped the moving half during this copy.
    if (count && position-count>=kHalfBytes &&
        __atomic_load_n(&total,__ATOMIC_ACQUIRE)-(position-count)>kHalfBytes) return 0;
    *cursor = position;
    return count;
}

extern "C" void yoga_bootlog_start(void)
{
    uint64_t lba = 0;
    char id[33] = {};
    uint8_t identity[16];
    if (!PE_parse_boot_argn("yoga-usb-log-lba", &lba, sizeof(lba)) ||
        !PE_parse_boot_arg_str("yoga-usb-log-id", id, sizeof(id)) ||
        id[32] != '\0') return;
    for (unsigned i = 0; i < sizeof(identity); ++i) {
        const int high = hexDigit(id[2 * i]);
        const int low = hexDigit(id[2 * i + 1]);
        if (high < 0 || low < 0) return;
        identity[i] = static_cast<uint8_t>((high << 4) | low);
    }
    // The native kernel's prelink segment cannot fit a multi-MiB static console buffer.
    transfer = static_cast<uint8_t *>(IOMalloc(kChunkBytes));
    auto *tail = static_cast<uint8_t *>(IOMallocZero(kLogBytes - kEarlyBytes));
    if (!tail || !transfer) {
        if (tail) IOFree(tail, kLogBytes - kEarlyBytes);
        if (transfer) IOFree(transfer, kChunkBytes);
        printf("Yoga boot log: could not allocate log buffers\n");
        return;
    }
    __atomic_store_n(&captureTail, tail, __ATOMIC_RELEASE);
    const uint64_t skipped = __atomic_load_n(&earlyDropped, __ATOMIC_RELAXED);
    if (skipped) printf("Yoga boot log: %llu early bytes exceeded the static buffer\n", (unsigned long long)skipped);
    // The root transport calls here before publishing its first media.
    if (!yogaUsbLogOpen(lba, kFileBlocks, identity)) {
        printf("Yoga boot log: external save unavailable (invalid log region)\n");
        return;
    }
    // Read the committed headers before writing a new generation.
    constexpr uint32_t slots[] = {1, 1 + kSlotBlocks};
    uint64_t candidate = 1;
    for (uint32_t slot : slots) {
        if (!yogaUsbLogRead(slot, transfer, 1)) {
            printf("Yoga boot log: could not read the snapshot headers\n");
            return;
        }
        Snapshot old;
        memcpy(&old, transfer, sizeof(old));
        if (old.sequence < candidate) continue;
        // A bad CRC permits recovery from the peer. A failed read leaves
        // the newest generation unknown: never overwrite either slot.
        const auto status = checkSnapshot(slot, old);
        if (status == SnapshotStatus::ReadError) {
            printf("Yoga boot log: could not read snapshot payload at block %u, saving disabled\n", slot);
            return;
        }
        if (status == SnapshotStatus::Valid) candidate = old.sequence + 1;
    }
    nextSequence = candidate;
    previousBoot=nextSequence>1;
    __atomic_store_n(&ready, true, __ATOMIC_RELEASE);
    printf("Yoga boot log: verified external log region\n");
    thread_t thread;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        printf("Yoga boot log: could not start the snapshot worker\n");
    }
}

extern "C" bool yoga_bootlog_ready(void)
{
    return __atomic_load_n(&ready, __ATOMIC_ACQUIRE);
}

extern "C" bool yoga_bootlog_panic(void)
{
    return save(true);
}
