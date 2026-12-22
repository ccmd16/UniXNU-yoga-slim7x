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
void x1e_a80211_power_changed(void);
bool yoga_wifi_powered(void);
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
    s=span(s,'void evScanDone()', '// W5: en0 attachment', 'void evScanDone() { x1e_a80211_scan_done(); }\n')
    s=span(s,'volatile bool gScanDoneFlag', '// nw_wifi.c is compiled')
    s=replace(s,'gEvents.scan_done = evScanDoneFlag;', 'gEvents.scan_done = evScanDone;')
    s=span(s,'// The endpoint takes one client', 'struct ControlClient {',
           'uint32_t powerRequests, scanRequests, controlCodes;\n')
    s=replace(s,'struct ControlClient {','''struct ControlClient {
    uint64_t nextProbe, scanGeneration;
    unsigned probes;
    bool info, announced, discovered;''')
    s=replace(s,'IOMalloc(sizeof(ControlClient))', 'IOMallocZero(sizeof(ControlClient))')
    s=span(s,'uint32_t gCtlRxLogged', 'errno_t controlError(')
    s=span(s,'    nw_control_header h = {};', '    const int status = nw_wifi_control_receive(')
    s=span(s,'    if (gCtlRxLogged <', '    wifiWake();')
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
extern "C" bool yoga_wifi_powered(void) {
    return __atomic_load_n(&powerApplied,__ATOMIC_ACQUIRE);
}
extern "C" void yoga_wifi_set_power(bool on) { stationPower(on); }
'''
    return s

def apple(s):
    s=replace(s,'extern "C" void x1e_wifi_wake(void);','''extern "C" void x1e_wifi_wake(void);
extern "C" bool yoga_wifi_powered(void);
extern "C" void yoga_wifi_set_power(bool);
extern "C" void x1e_a80211_power_changed(void);''')
    s=span(s,'bool gPower = true;', '\n')
    s=replace(s,'bool gDriverAvailablePosted;', '')
    s=span(s,'        if (!__atomic_exchange_n(&gDriverAvailablePosted,', '        return answer_bytes(rq, out.raw, kCardCapsBytes);')
    s=replace(s,'    __atomic_store_n(&gDriverAvailablePosted, true, __ATOMIC_RELEASE);',
              '    if (!yoga_wifi_powered()) return;')
    s=replace(s,'extern "C" void x1e_a80211_init(void)\n{','''extern "C" void x1e_a80211_power_changed(void) {
    post_event(kEvPowerChanged, nullptr, 0);
}
extern "C" void x1e_a80211_init(void)
{''')
    s=replace(s,'            const bool on = in[2] != 0;', '''            if (rq.req_len < 3 * sizeof(uint32_t)) return EINVAL;
            const bool on = in[2] != 0;
            yoga_wifi_set_power(on);''')
    s=replace(s,'                nw_wifi_disconnect();\n                post_link_down(false, 0);',
              '                post_link_down(false, 0);')
    s=replace(s,'            gPower = on;\n            nw_wifi_power(on);\n','')
    s=replace(s,'            post_event(kEvPowerChanged, nullptr, 0);',
              '            if (!on || yoga_wifi_powered()) x1e_a80211_power_changed();')
    s=replace(s,'        st.state = NW_STA_IDLE;\n        st.ssid_len = 0;',
              '        if (st.state != NW_STA_OFF) st.state = NW_STA_IDLE;\n        st.ssid_len = 0;')
    s=s.replace('gPower ', 'yoga_wifi_powered() ').replace('!gPower)', '!yoga_wifi_powered())')
    s=span(s,'// The Apple80211 lines','int post_event(','''// Avoid a public ring containing network names and identifiers.
void log(const char *, ...) {}
''')
    s=span(s,'// SYSCTL_OID_MANUAL,','extern "C" void x1e_a80211_driver_available')
    s=span(s,'    gRing = static_cast<char *>','    PE_parse_boot_argn("x1e-wifi-aj"')
    s=replace(s,'(link == ShengWifiLinkNone) ? x1e_wifi_awdl_coex_flags() : 0u','0u')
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
