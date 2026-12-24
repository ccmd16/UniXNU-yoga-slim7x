#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the board-specific source from sqlsec c0d3d987. Never edit the checkout."""
from hashlib import sha256
from pathlib import Path
import sys

def source(path, digest):
    data=path.read_text(encoding="utf-8")
    if sha256(data.encode()).hexdigest()!=digest:
        raise ValueError(f"unexpected source: {path}")
    return data

def replace(s,old,new):
    if s.count(old)!=1:
        raise ValueError(f"expected one {old!r}")
    return s.replace(old,new)

def span(s,a,b,x=""):
    start=s.index(a)
    return s[:start]+x+s[s.index(b,start):]

def prepare_rate_cache(src):
    """Backport the worker's TX MCS and spatial stream handoff to pinned Ath12kWifi + sqlsec overlay."""
    # Reuse padding at bytes 47 and 59 without moving any existing fields.
    # Keep the original two-argument entry for the Ath12k host fixtures.
    changes = {
        "include/nw_abi.h": [
            ("uint8_t ssid[32]; uint32_t freq_mhz; int8_t signal_dbm; uint8_t mac[6];",
             "uint8_t ssid[32]; uint8_t nss; uint32_t freq_mhz; int8_t signal_dbm; uint8_t mac[6];"),
            ("uint8_t mac[6]; uint32_t channels, tx_rate_100kbps;",
             "uint8_t mac[6]; uint8_t mcs; uint32_t channels, tx_rate_100kbps;")],
        "src/nw_mainline.h": [
            ("void nw_mainline_rate_update(const unsigned char *bssid, unsigned rate);",
             "void nw_mainline_rate_update_mcs(const unsigned char *bssid, unsigned rate, unsigned char mcs, unsigned char nss);\n"
             "static inline void nw_mainline_rate_update(const unsigned char *bssid, unsigned rate) {\n"
             "  nw_mainline_rate_update_mcs(bssid, rate, 0, 0);\n}")],
        "src/nw_mainline.c": [
            ("  status.tx_rate_100kbps = 0;", "  status.tx_rate_100kbps = 0; status.mcs = status.nss = 0;"),
            ("void nw_mainline_rate_update(const u8 *bssid, unsigned rate) {",
             "void nw_mainline_rate_update_mcs(const u8 *bssid, unsigned rate, u8 mcs, u8 nss) {"),
            ("if (status.state == NW_STA_UP && ether_addr_equal(status.bssid, bssid)) status.tx_rate_100kbps = rate;",
             "if (status.state == NW_STA_UP && ether_addr_equal(status.bssid, bssid)) {\n"
             "    status.tx_rate_100kbps = rate; status.mcs = mcs; status.nss = nss;\n  }")],
        "src/nw_wifi.c": [
            ("  nw_mainline_rate_update(state.bssid, rate);",
             "  const unsigned indexed = RATE_INFO_FLAGS_MCS | RATE_INFO_FLAGS_VHT_MCS |\n"
             "                           RATE_INFO_FLAGS_HE_MCS | RATE_INFO_FLAGS_EHT_MCS;\n"
             "  nw_mainline_rate_update_mcs(state.bssid, rate,\n"
             "      rate && (info.txrate.flags & indexed) ? info.txrate.mcs : 0,\n"
             "      rate ? info.txrate.nss : 0);")],
    }
    for rel, edits in changes.items():
        path = src/rel
        original = text = path.read_text(encoding="utf-8")
        for old, new in edits:
            if new not in text:
                text = replace(text, old, new)
        if text != original:
            path.write_text(text, encoding="utf-8", newline="\n")


def board(s):
    # Keep the donor buddy allocator, cfg80211 control protocol, Ethernet
    # callbacks, GIC MSI handler and worker. No second IOService constructor.
    s=s[:s.index("// W4 scope:")]+s[s.index("#include <IOKit/IOBuffer"):]
    s=span(s,"// Firmware:","namespace {",'''#include "YogaWifiPci.h"
#include <kern/task.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSIterator.h>
extern "C" {
bool yoga_safe_mmio_rd32(const volatile uint32_t *,uint32_t *,uint64_t *);
bool yoga_safe_mmio_wr32(volatile uint32_t *,uint32_t,uint64_t *);
bool yoga_halting(void);
bool yoga_wifi_reserved(uint64_t *,uint64_t *);
uint32_t yoga_wireless_mask(void);
const uint8_t *yoga_wireless_blob(const char *,size_t *);
void yoga_wifi_start(void);
void yoga_wifi_sample(uint32_t *);
void yoga_wifi_detail(uint32_t *);
void yoga_wifi_failure(bool, int32_t, int);
void yoga_wifi_errors(uint32_t *);
void yoga_wifi_set_summary(uint32_t *);
void yoga_wifi_ignored_set(int32_t);
void x1e_a80211_power_changed(void);
bool yoga_wifi_powered(void);
bool yoga_wifi_ready(bool);
void yoga_wifi_scan_ack(void);
void yoga_wifi_set_power(bool);
}
''')
    s=span(s,"static constexpr uint32_t kMsiCap","static constexpr int      kIrqBase")
    s=span(s,"struct Map {","Map gCfg",'''#include "YogaWifiMap.inc"
''')
    s=span(s,"// Trace mode","uint64_t nowNs()",'''// Numeric status only. Do not persist SSIDs, MACs or credentials.
void xlog(const char *, ...) {}
''')
    s=replace(s,'void pHalt()\n{','void pHalt()\n{\n    publish(1,17);disarm();')
    s=replace(s,'IOBufferMemoryDescriptor *gPoolMd = nullptr;', '')
    s=span(s,'// W4g: the pool','bool poolTail','IOMemoryMap *gPoolMap = nullptr;\n')
    s=replace(s,'IOFlushProcessorCache(kernel_task, reinterpret_cast<IOVirtualAddress>(gPoolVa), gPoolLen);',
              '__builtin_arm_dsb(0xf); // PCIe4 is coherent')
    s=span(s,'bool poolInitLow','void *pDmaAlloc','''#include "YogaWifiPool.inc"
''')
    s=replace(s,'    if (!n)\n        n = 1;', '    if (n > gPoolLen) return nullptr;\n    if (!n) n=1;')
    s=replace(s,'if (u8 < gPoolVa || u8 + n > gPoolVa + gPoolLen)',
              'if (n > gPoolLen || uintptr_t(u8)-uintptr_t(gPoolVa) > gPoolLen-n)')
    s=span(s,'struct AddonEntry','Map gParf;', '''#include "YogaWifiConfig.inc"
''')
    s=span(s,'bool hwSetup()', '// ---------------------------------------------------------------- events',
           '#include "YogaWifiPcie.inc"\n')
    s=replace(s,'gBoard.msi_cap = kMsiCap;', 'gBoard.msi_cap = wifiPci.msi_cap;')
    s=replace(s,'void msiIrq(void *)\n{','void msiIrq(void *)\n{\n    if (!__atomic_load_n(&owned,__ATOMIC_ACQUIRE) || failedAccess()) return;')
    s=replace(s,'gLinkWatch = 0','gLinkWatch = 1')
    s=replace(s,'if (!(lnk & 0x2000u)) {','if (!(lnk & 0x2000u) || __atomic_load_n(&mapError,__ATOMIC_ACQUIRE)) {\n        publish(1,18);disarm();\n        publish(0,9);')
    s=replace(s,'uint32_t gBhieQuietMs = 0;', '')
    s=span(s,'uint32_t gBhieBme =','namespace {','extern "C" void nw_board_bhie_quiet(void) {}\n')
    s=replace(s,'        bool in = e[i].addr >= gPoolPa && e[i].addr + e[i].size <= gPoolPa + gPoolLen;',
              '''        bool in = e[i].size && e[i].size <= gPoolLen && e[i].addr-gPoolPa <= gPoolLen-e[i].size;
        if (!in) pHalt();''')
    s=replace(s,'unsigned n = unsigned(len / sizeof(Ent));',
              '''if (!len || len % sizeof(Ent) || !vecDma || pDmaMap(const_cast<void *>(vec),len,0)!=vecDma) pHalt();
    unsigned n = unsigned(len / sizeof(Ent));''')
    # Never parse a cleartext join file or advertise debug/credential sysctls.
    # Keep Ath12k's cancellation/timeout acknowledgements separate from
    # matched SCAN_DONE replies that make a snapshot available.
    s=span(s,'void evScanDone()', '// W5: en0 attachment')
    s=span(s,'volatile bool gScanDoneFlag', '// nw_wifi.c is compiled')
    s=replace(s,'gEvents.scan_done = evScanDoneFlag;', 'gEvents.scan_done = evScanDone;')
    s=span(s,'// The endpoint takes one client', 'struct ControlClient {',
           'uint32_t powerRequests, scanRequests, controlCodes;\n')
    s=replace(s,'struct ControlClient {','''struct ControlClient {
    uint64_t nextProbe, scanGeneration, scanDeadline, expires;
    unsigned probes, lastFailure;
    bool info, announced, completed;''')
    s=replace(s,'IOMalloc(sizeof(ControlClient))', 'IOMallocZero(sizeof(ControlClient))')
    s=span(s,'uint32_t gCtlRxLogged', 'errno_t controlError(', '#include "YogaWifiErrors.inc"\n')
    s=replace(s,'    if (!owner)\n        return ENOMEM;', '''    if (!owner) {
        controlEvent(AttachError, ENOMEM);
        return ENOMEM;
    }''')
    s=replace(s,'        IOFree(owner, sizeof(*owner));',
              '        controlEvent(AttachError, controlError(status));\n        IOFree(owner, sizeof(*owner));')
    s=replace(s,'    if (!information)\n        return 0;', '''    if (!information) {
        const unsigned prior = __atomic_load_n(&transportEvent, __ATOMIC_ACQUIRE);
        const bool attach = (prior >> 24) == AttachError;
        controlEvent(FailedConnectClose, attach ? prior & 255u : 0u, attach ? unsigned(AttachError) : 0u);
        return 0;
    }''')
    s=replace(s,'    nw_wifi_control_detach(owner->session);', '''    const unsigned last = __atomic_load_n(&owner->lastFailure, __ATOMIC_RELAXED);
    __atomic_fetch_add(&closeCount, 1u, __ATOMIC_RELAXED);
    controlEvent(SocketClosed, last & 255u, last >> 8);
    nw_wifi_control_detach(owner->session);''')
    s=replace(s,'    if (!active)\n        return NW_CONTROL_SEND_CLOSED;', '''    if (!active) {
        controlEvent(StaleOwner);
        return NW_CONTROL_SEND_CLOSED;
    }''')
    s=replace(s,'    if (result == ENOBUFS || result == EWOULDBLOCK)', '''    IOLockLock(gControlLock);
    if (gControlClient && gControlClient->session == session)
        controlFailure(gControlClient, SendError, result);
    IOLockUnlock(gControlLock);
    if (result == ENOBUFS || result == EWOULDBLOCK)''')
    s=span(s,'    nw_control_header h = {};', '    const int status = nw_wifi_control_receive(')
    s=span(s,'    if (gCtlRxLogged <', '    wifiWake();',
           '    if (status) controlFailure(owner, ReceiveError, controlError(status));\n')
    s=span(s,'// --- transport (board self-client', 'void ctlWake(', '#include "YogaWifiStation.inc"\n')
    s=span(s,'// ---------------------------------------------------------------- W5: unattended join','// ---------------------------------------------------------------- worker\n')
    s=span(s,'    gStatsLock = IOSimpleLockAlloc();','    nw_wifi_set_platform', '''    if (!gControlLock) { publish(1,11);return; }
    publish(0,4);
''')
    s=span(s,'    if (r)\n        return;\n    if (gBufPoolMib)', '    if (gBufPoolMib)', '''    publish(4,nw_wifi_stats.stage);
    publish(5,uint32_t(nw_wifi_stats.last_err));
    if (r || t || yoga_halting()) { publish(1,r?uint32_t(r):12);return; }
''')
    s=span(s,'    xlog("control transport (kern-control', '    if (gDebug)')
    s=span(s,'    msiAttach();','    x1e_a80211_init();','''    msiAttach();
    // No INFO or framework power calls until the station exists. Pump
    // firmware work exactly as in the normal worker, including halt checks.
    uint64_t sliceStarted = nowNs();
    nw_wifi_status st;
    while (!yoga_halting()) {
        linkWatch("worker");
        const bool busy = nw_wifi_step();
        if (busy && nowNs() - sliceStarted < 2000000ULL) continue;
        stationStep(pNowMs(), st);
        publish(4,nw_wifi_stats.stage);
        publish(5,uint32_t(nw_wifi_stats.last_err));
        publish(6,nw_wifi_stats.scans);
        publish(7,st.state);
        if (!gEthAttached && nw_wifi_stats.stage == 4 && st.channels && !nw_wifi_teardown_pending()) {
''')
    s=span(s,'    x1e_a80211_init();','        if (gEthAttached && !gEthAddressSet', '''            x1e_a80211_init();
            ethAttach();
            if (!gEthAttached) { publish(1,14);return; }
            const auto ctl=controlSocketStart();
            if (ctl) { publish(8,uint32_t(ctl));publish(1,13);return; }
        }
''')
    s=span(s,'        if (radioOn && !awdlRadioSynced)','        const unsigned maxWait','''        if (busy) {
            thread_yield_to_preemption();
            sliceStarted = nowNs();
            continue;
        }
''')
    s=span(s,'class X1EWifi : public IOService','    gPlat.now_ms =', '''namespace {
void startRadio() {
    publish(0,2);
    if (!poolInit() || yoga_halting()) { publish(1,2);return; }
    publish(3,uint32_t(gPoolLen>>20));
    publish(0,3);
    if (!hwSetup()) return;
''')
    s=s[:s.index('    thread_t th = nullptr;',s.index('void startRadio()'))]+'''    worker(nullptr,0);
}
void radioTask(void *,wait_result_t) {
    startRadio();
    // Keep all pages wired even on failures. Only disarm our own PCIe4 function.
    disarm();
    publish(0,yoga_halting()?8:9);
    thread_terminate(current_thread());
}
}
extern "C" void yoga_wifi_start(void) {
    static uint32_t started;
    if (yoga_halting() || __atomic_load_n(&started,__ATOMIC_ACQUIRE)) return;
    if ((yoga_wireless_mask()&7)!=7) { publish(0,1);return; }
    if (__atomic_exchange_n(&started,1u,__ATOMIC_ACQ_REL)) return;
    thread_t thread;
    if (kernel_thread_start(radioTask,nullptr,&thread)==KERN_SUCCESS) thread_deallocate(thread);
    else {publish(1,1);publish(0,9);}
}
extern "C" void yoga_wifi_sample(uint32_t *v) {
    for(unsigned i=0;i<10;i++) v[i]=__atomic_load_n(&counts[i],__ATOMIC_ACQUIRE);
    v[2]=yoga_wireless_mask();
    v[9]=uint32_t(__atomic_load_n(&gMsiIrqCount,__ATOMIC_RELAXED));
}
extern "C" void yoga_wifi_detail(uint32_t *v) {
    for(unsigned i=0;i<5;i++) v[i]=__atomic_load_n(&stationDetail[i],__ATOMIC_ACQUIRE);
}
extern "C" void yoga_wifi_failure(bool set, int32_t type, int error) {
    recordFailure(set,type,error);
}
extern "C" void yoga_wifi_errors(uint32_t *out) {
    failureSummary(out);
}
extern "C" void yoga_wifi_set_summary(uint32_t *out) {
    recentSets(setFailures, out);
    recentSets(ignoredSets, out+3);
}
extern "C" void yoga_wifi_ignored_set(int32_t type) {
    recordOutcome(ignoredSets, true, type, 0);
}
extern "C" bool yoga_wifi_powered(void) {
    return __atomic_load_n(&powerApplied,__ATOMIC_ACQUIRE);
}
extern "C" bool yoga_wifi_ready(bool snapshot) {
    IOLockLock(gControlLock);
    auto *c = gControlClient;
    const bool ready = powerApplied && c && c->info &&
        (!snapshot || (c->expires && (__atomic_load_n(&stationDetail[0],__ATOMIC_ACQUIRE) & 32u)));
    IOLockUnlock(gControlLock);
    return ready;
}
extern "C" void yoga_wifi_set_power(bool on) { stationPower(on); }
'''
    return s

def apple(s):
    s=replace(s,'extern "C" void x1e_wifi_wake(void);','''#include <sys/proc.h>
extern "C" void x1e_wifi_wake(void);
extern "C" bool yoga_wifi_powered(void);
extern "C" bool yoga_wifi_ready(bool snapshot = false);
extern "C" void yoga_wifi_ui(uint32_t *);
extern "C" void yoga_wifi_path(uint32_t *);
extern "C" void yoga_wifi_link(uint32_t *);
extern "C" void yoga_wifi_set_summary(uint32_t *);
extern "C" void yoga_wifi_ignored_set(int32_t);
extern "C" void yoga_wifi_requests(uint32_t *);
extern "C" void yoga_wifi_menu(uint32_t *);
extern "C" void yoga_wifi_failure(bool, int32_t, int);
extern "C" void yoga_wifi_power_reject(bool, uint32_t, int, bool);
extern "C" void yoga_wifi_scan_ack(void);
extern "C" void x1e_a80211_driver_available(void);
extern "C" void yoga_wifi_set_power(bool);
extern "C" void x1e_a80211_power_changed(void);''')
    s=replace(s, 'kEvDriverAvailable = 55', 'kEvScanCacheUpdated = 15, kEvDriverAvailable = 55')
    s=replace(s, 'kRadioInfo = 54, kScanReqMultiple = 86,', 'kRadioInfo = 54, kMcs = 57, kScanReqMultiple = 86,')
    s=replace(s, 'kCurrentNetwork = 103, kChannelsInfo = 207,',
              'kVirtualRole = 96, kVirtualParent = 97, kCurrentNetwork = 103, kPowerDebug = 115, kChannelsInfo = 207, kNss = 353,')
    s=span(s,'bool gPower = true;', '\n', '''// Use both alignment bytes in the pinned status ABI.
static_assert(sizeof(nw_wifi_status)==68 && __builtin_offsetof(nw_wifi_status,nss)==47 &&
              __builtin_offsetof(nw_wifi_status,mcs)==59,
              "unexpected Ath12k rate snapshot");
''')
    s=span(s,'        if (!__atomic_exchange_n(&gDriverAvailablePosted,', '        return answer_bytes(rq, out.raw, kCardCapsBytes);',
           '''        // The handler exists as soon as en0 has attached. CoreWiFi
        // needs driver presence before it can request radio power.
        if (!__atomic_exchange_n(&gDriverAvailablePosted, true, __ATOMIC_ACQ_REL))
            x1e_a80211_driver_available();
''')
    s=replace(s,'    __atomic_store_n(&gDriverAvailablePosted, true, __ATOMIC_RELEASE);',
              '    // A separate first-GET announcement covers a late listener.')
    s=replace(s,'    post_event(kEvDriverAvailable, &ev, sizeof ev);',
              '''    // Stock XNU rejects oversized KEVs. Preserve the errno and
    // notify readers of the applied power without truncating a 27.x payload.
    if (post_event(kEvDriverAvailable, &ev, sizeof ev) == EMSGSIZE)
        x1e_a80211_power_changed();''')
    s=replace(s,'extern "C" void x1e_a80211_init(void)\n{','''extern "C" void yoga_wifi_power_reject(bool client, uint32_t length, int error, bool denied) {
    powerResult(client,length,error,denied);
}
extern "C" void yoga_wifi_link(uint32_t *v) {
    for (unsigned i=0; i<8; ++i) v[i]=__atomic_load_n(ui+PowerBsd+i,__ATOMIC_RELAXED);
    v[7]=(v[7]&255u) | (__atomic_load_n(ui+PowerEvents,__ATOMIC_RELAXED)<<8);
}
extern "C" void yoga_wifi_menu(uint32_t *v) {
    const auto read = [](unsigned field) { return __atomic_load_n(ui+field, __ATOMIC_RELAXED); };
    v[0] = (read(AirportReads) & 0xffffu) | (read(AirportNodes) << 16);
    v[1] = (read(CacheStatus) & 255u) | (read(CachePosts) << 8);
    v[2] = (read(NssValue) & 0xffffu) | (read(NssReads) << 16);
}
extern "C" void yoga_wifi_requests(uint32_t *v) {
    yoga_wifi_set_summary(v);
    for (unsigned i=0; i<5; ++i)
        v[6+i]=__atomic_load_n(preScanGets+i,__ATOMIC_RELAXED);
    v[11]=(__atomic_load_n(&setCount,__ATOMIC_RELAXED) & 0x7fffffu) |
        (__atomic_load_n(&scanHints,__ATOMIC_RELAXED) << 23);
}
extern "C" void yoga_wifi_path(uint32_t *v) {
    for (unsigned i=0; i<4; ++i) v[i]=__atomic_load_n(ui+SetOff+i,__ATOMIC_RELAXED);
}
extern "C" void yoga_wifi_scan_ack(void) {
    unsigned pending = OnAir;
    if (__atomic_compare_exchange_n(&gScanning, &pending, Idle, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_RELAXED) && yoga_wifi_ready()) {
        resetCursor();
        post_event(kEvScanDone, nullptr, 0);
    }
}
extern "C" void yoga_wifi_ui(uint32_t *v) {
    for (unsigned i=0; i<6; ++i) v[i]=__atomic_load_n(ui+i,__ATOMIC_RELAXED);
    // errno+1 (0 unseen), counts mod 256, Apple result as received.
    for (unsigned i=0; i<2; ++i) {
        uint32_t value = 0;
        for (unsigned j=0; j<4; ++j)
            value |= (__atomic_load_n(ui+Available+i*4+j,__ATOMIC_RELAXED)&255u) << (8*j);
        v[i+6]=value;
    }
}
extern "C" void x1e_a80211_power_changed(void) {
    if (!yoga_wifi_powered()) {
        __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE);
        resetCursor();
    }
    const uint32_t record[6] = {1, 1, yoga_wifi_powered() ? 1u : 0u, 0, 0, 0};
    post_event(kEvPowerChanged, record, sizeof record);
}
extern "C" void x1e_a80211_init(void)
{''')
    s=span(s,'            uint32_t in[6];', '            log("a80211: power set', '''            // A SET must carry an actual radio state. A capacity-only
            // request or a zero-radio probe contains no OFF instruction.
            uint32_t in[6];
            if (rq.req_len < 3 * sizeof(uint32_t)) return EINVAL;
            if (copy_in(rq, in, sizeof in)) return EFAULT;
            if (in[0] != 1 || !in[1] || in[1] > 4 || rq.req_len < (2+in[1])*sizeof(uint32_t) ||
                in[2] > 1u) return EINVAL;
            const bool on = in[2] != 0;
            countUi(on ? SetOn : SetOff);
            yoga_wifi_set_power(on);
''')
    s=replace(s,'                nw_wifi_disconnect();\n                post_link_down(false, 0);',
              '                post_link_down(false, 0);')
    s=replace(s,'            gPower = on;\n            nw_wifi_power(on);\n','')
    s=replace(s,'            post_event(kEvPowerChanged, nullptr, 0);',
              '            if (!on || yoga_wifi_powered()) x1e_a80211_power_changed();')
    s=replace(s,'        st.state = NW_STA_IDLE;\n        st.ssid_len = 0;',
              '        if (st.state != NW_STA_OFF) st.state = NW_STA_IDLE;\n        st.ssid_len = 0;')
    s=replace(s,'    case kCountryCode: { char cc[3]; country(cc); return answer_bytes(rq, cc, 3); }',
              '''    case kCountryCode: {
        char cc[3];
        country(cc);
        // A zero-length GET uses req_val. The IOUC copies this word up
        // to the caller's output size. Keep the byte ABI for data GETs.
        if (!rq.req_len && !rq.req_data) {
            rq.req_val = 0;
            memcpy(&rq.req_val, cc, sizeof cc);
            return 0;
        }
        return answer_bytes(rq, cc, sizeof cc);
    }''')
    s=span(s, '    case kPower: w[0]', '    case kState:', '''    case kPower: {
        // GET can request a scalar, a version/value pair or a power_data.
        // A four-byte copy of the power_data header always reads as ON.
        const bool on = yoga_wifi_powered() && st.state != NW_STA_OFF;
        const uint32_t bytes = rq.req_len;
        int e;
        if (!bytes) {
            rq.req_val = on ? 1 : 0;
            e = 0;
        } else if (bytes == 4 || bytes == 8) {
            w[0] = bytes == 4 ? (on ? 1u : 0u) : 1u;
            w[1] = on ? 1u : 0u;
            e = copy_out(rq, w, bytes);
        } else if (bytes >= 12) {
            w[0] = 1; w[1] = 1; w[2] = on ? 1u : 0u;
            if (rq.req_len > 24) rq.req_len = 24;
            e = copy_out(rq, w, 24);
        } else e = EINVAL;
        countUi(PowerReads);
        setUi(PowerReadStatus, powerStatus(bytes,e) | (on ? (1u<<24) : 0u));
        if (!e) announceToAirportd();
        return e;
    }
''')
    s=s.replace('gPower ', 'yoga_wifi_powered() ').replace('!gPower)', '!yoga_wifi_powered())')
    s=span(s,'// The Apple80211 lines','int post_event(','''void eventUi(unsigned, int);
// Avoid a public ring containing network names and identifiers.
void log(const char *, ...) {}
''')
    s=span(s,'// SYSCTL_OID_MANUAL,','extern "C" void x1e_a80211_driver_available')
    s=span(s,'    gRing = static_cast<char *>','    PE_parse_boot_argn("x1e-wifi-aj"',
           '    gCachedScan = thread_call_allocate(cached_scan_done, nullptr);\n')
    s=replace(s,'    const int error = x1e_kev_post(&msg);',
              '    const int error = x1e_kev_post(&msg);\n    eventUi(code, error);')
    s=span(s,'void cached_scan_done(', '// ---- Apple80211 structures')
    # These accepted compatibility hints were only copied for the donor's
    # debug ring. Avoid reading or formatting any bytes of their payloads.
    # The donor accepts unknown SETs for compatibility around association.
    # Preserve its return value, but make ignored commands visible independently.
    s=span(s,'        case kAfterJoin450: case kAfterLeave560: {', '    switch (type) {\n    case kPower:',
           '''        case kAfterJoin450: case kAfterLeave560: return 0;
        default:
            yoga_wifi_ignored_set(type);
            return 0;
        }
    }
''')
    s=replace(s, '    switch (type) {\n    case kPower: {',
              '''    switch (type) {
    case kVirtualRole: case kVirtualParent: case kPowerDebug: case kLocale: case kMcs: case kNss:
        return preScanReply(rq, st, out.raw, sizeof out.raw);
    case kPower: {''')
    s=span(s,'uint32_t gLogged[', 'uint64_t continuous_ms()')
    # Use the very same visible state to answer the request and classify
    # "not associated". A later poll can race a join or a disconnect.
    s=span(s,'int apple80211(bool set, apple80211req &rq)', '    const int type = rq.req_type;',
           '''int apple80211(bool set, apple80211req &rq, const nw_wifi_status &st)
{
''')
    s=span(s,'    const uint32_t len = rq.req_len;', '    return e;\n}', '''    const bool set = cmd == X1E_SIOCSA80211;
    countUi(viaClient ? Client : Ioctl);
    nw_wifi_status st;
    visible_status(st);
    if (set) observeSet(rq.req_type);
    const int e = apple80211(set, rq, st);
    const bool unassociated = !set && e == ENOENT && st.state < NW_STA_ASSOC &&
        (rq.req_type == kSsid || rq.req_type == kChannel || rq.req_type == kCurrentNetwork);
    if (e && !unassociated) yoga_wifi_failure(set,rq.req_type,e);
    if (set && rq.req_type == kPower) powerResult(viaClient, rq.req_len, e, false);
    if (!set && rq.req_type == kCardCaps) countUi(CapsReads);
    if (set && (rq.req_type == kScanReq || rq.req_type == kScanReqMultiple)) {
        countUi(Scans);
        setUi(ScanError, e+1);
    }
    if (set && rq.req_type == kAssociate) {
        countUi(Joins);
        setUi(JoinError, e+1);
    }
    if (!set && rq.req_type == kScanResult) {
        countUi(Reads);
        setUi(ReadError, e+1);
        if (!e) countUi(Records);
    }
''')
    s=replace(s,'    if (pending)\n        post_association_result();\n    if (result == NW_RES_OK)',
              '''    if (pending) {
        setUi(JoinResult, gAssocResult);
        post_association_result();
    }
    if (result == NW_RES_OK)''')
    s=replace(s,'if (current.state < NW_STA_AUTH)', 'if (current.state < NW_STA_AUTH && !nw_wifi_teardown_pending())')
    s=replace(s,'    gUserActed = true;   // from here the menu owns the radio',
              '    if (!yoga_wifi_ready()) return ENXIO;\n    gUserActed = true;')
    s=replace(s,'unsigned gScanCursor, gScanning, gResultsShown;', 'unsigned gScanCursor, gScanning;')
    s=replace(s,'uint64_t gLastUnassocAirScanMs = 0;', '#include "YogaWifiUI.inc"')
    s=replace(s,'        memcpy(&scanType, raw + 0x34, 4);',
              '''        if (rq.req_len < 0x38 || ssidLength > 32) return EINVAL;
        memcpy(&scanType, raw + 0x34, 4);''')
    s=span(s,'    if (scanType == kScanTypeCached)', '    // A join under way',
           '''    // During boot the powered interface may be queried before
    // INFO. A cache read is valid then, and GET 11 will return end-of-list.
    if (scanType == kScanTypeCached) { resetCursor(); return 0; }
    if (!yoga_wifi_ready()) return ENXIO;
''')
    s=span(s,'    const uint32_t awdlCoex', '    const int result = nw_wifi_scan_frequencies',
           '''    if (link == ShengWifiLinkJoining ||
        (link == ShengWifiLinkUp && now - gLinkUpMs < SHENG_WIFI_LINK_SETTLE_MS) ||
        !sheng_wifi_scan_on_air(&gAir, link, now - gLinkUpMs, yoga_wifi_ready(true), mhz, frequencies, now))
        return cachedScan();
    const unsigned previous = __atomic_exchange_n(&gScanning, OnAir, __ATOMIC_ACQ_REL);
    resetCursor();
''')
    s=span(s,'    if (result) {\n        __atomic_store_n(&gScanning,', '    x1e_wifi_wake();',
           '''    if (result) {
        unsigned submitting = OnAir;
        __atomic_compare_exchange_n(&gScanning, &submitting, previous, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
        return result == -100 ? ENETDOWN : EINVAL;
    }
    if (previous != OnAir) sheng_wifi_air_mark(&gAir, mhz, frequencies, now);
''')
    s=span(s,'    case kScanResult: {', '    case kCurrentNetwork:',
           '    case kScanResult: return scanResult(rq, out.res, out.hw_chans);\n')
    s=span(s, 'extern "C" void x1e_a80211_scan_done(void)', 'extern "C" void x1e_a80211_connect_done',
           '''extern "C" void x1e_a80211_scan_done(void)
{
    // An unsolicited firmware sweep publishes a cache, not an answer to
    // SET10/86. On 26C5035r event 15 precedes a solicited completion (10).
    // A cached request retains its own delayed notification.
    unsigned expected = OnAir;
    const bool solicited = __atomic_compare_exchange_n(&gScanning, &expected, Idle, false,
                                                       __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    if (!yoga_wifi_ready(true)) return;
    resetCursor();
    post_event(kEvScanCacheUpdated, nullptr, 0);
    if (solicited) post_event(kEvScanDone, nullptr, 0);
}

''')
    return replace(s,'            x1e_wifi_awdl_radio_power(on ? 1 : 0);\n','')

def stage(root,out):
    directory=root/'tools/stage1-kc/native-wifi'
    out.mkdir(parents=True,exist_ok=True)
    for name,digest,adapt in (
        ('X1EWifi.cpp','f2ba4f0d82e1c1e910f768c6c29a625aa1df67df198a9c5ff4b16b5b56bf38d5',board),
        ('X1EApple80211.cpp','c723d88f08d2bf9b9d3209ecc33a6716fd373d08e630923731406ef47a54d2c3',apple)):
        (out/name).write_text(adapt(source(directory/name,digest)),encoding='utf-8')

if __name__=='__main__':
    stage(Path(sys.argv[1]),Path(sys.argv[2]))
