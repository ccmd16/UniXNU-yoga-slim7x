// SPDX-License-Identifier: MIT
// Link both generated units with the real Ath12kWifi wire codec. Simulate
// only the OS and delayed worker responses, including the run #151 failure.
#include "X1EWifi.cpp"

struct nw_wifi_stats nw_wifi_stats;
static nw_wifi_status state;
static bool locked, pending;
static unsigned enables, disables, probes, available, powerEvents;
static int scanError, sendError;
static uint64_t owner;

void IOLockLock(IOLock *p) { assert(p && !locked); locked = true; }
void IOLockUnlock(IOLock *p) { assert(p && locked); locked = false; }
void nw_wifi_status_get(nw_wifi_status *out) { *out = state; }
int nw_wifi_teardown_pending() { return pending; }
void nw_wifi_power(int on) {
    assert(locked);
    if (on) ++enables; else ++disables;
    state.state = on ? NW_STA_IDLE : NW_STA_OFF;
    pending = true;
}
int nw_wifi_scan(const uint8_t *ssid, size_t n) {
    assert(locked && !ssid && !n && state.state == NW_STA_IDLE && !pending);
    ++probes;
    return scanError;
}
int nw_wifi_control_attach(uint64_t *id) { *id = ++owner; return 0; }
void nw_wifi_control_detach(uint64_t id) { assert(id == owner); }
errno_t ctl_enqueuedata(kern_ctl_ref, uint32_t, void *, size_t, uint32_t) {
    assert(!locked);
    return sendError;
}
extern "C" int post(kev_msg *) __asm__("_kev_post_msg");
extern "C" int post(kev_msg *m) {
    assert(!locked);
    if (m->event_code == 55) ++available;
    if (m->event_code == 1) ++powerEvents;
    return 0;
}
void *IOMallocData(size_t n) { return calloc(1,n); }
void IOFreeData(void *p, size_t) { free(p); }
uint64_t mach_continuous_time() { return 0; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns=t; }
int copyin(user_addr_t, void *, size_t) { abort(); }
int copyout(const void *, user_addr_t, size_t) { abort(); }
int nw_wifi_bss_get(int, nw_bss_info *) { return -1; }
int nw_wifi_bss_count() { return 0; }
int nw_wifi_channels_get(nw_wifi_channel *, int, char *) { return 0; }
int nw_wifi_scan_frequencies(const uint8_t *, size_t, const uint32_t *, size_t) { abort(); }
int nw_wifi_connect(const uint8_t *, size_t, const uint8_t *, const char *, size_t) { abort(); }
void nw_wifi_disconnect() { abort(); }
thread_call_t thread_call_allocate(void (*)(void *,void *),void *) { abort(); }
bool thread_call_enter_delayed(thread_call_t, uint64_t) { abort(); }
void clock_interval_to_deadline(uint32_t, uint32_t, uint64_t *) { abort(); }

static uint32_t detail[5];
static void step(uint64_t ms) {
    nw_wifi_status snapshot;
    stationStep(ms,snapshot);
    yoga_wifi_detail(detail);
}
static int wire(unsigned op, int status=0, uint64_t gen=2, uint64_t id=0) {
    uint8_t buf[64];
    nw_control_builder b;
    const unsigned kind = op >= NW_CONTROL_READY ? NW_CONTROL_EVENT : NW_CONTROL_REPLY;
    if (!id) id=owner;
    assert(!nw_control_begin(&b,buf,sizeof buf,kind,op,1,id,gen,status));
    return ctlSend(nullptr,id,buf,b.length);
}
static unsigned power(int set=-1, unsigned len=24) {
    struct { char ifname[16]; int32_t type, value; uint32_t size, kernel; uint64_t data; } rq{};
    rq.type=19; rq.size=len;
    uint32_t in[6]={1,1,uint32_t(set)};
    int e=x1e_a80211_kernel(set<0 ? X1E_SIOCGA80211 : X1E_SIOCSA80211,&rq,in,sizeof in);
    assert(e==(len<12 ? EINVAL : 0));
    return in[2];
}

int main() {
    IOLock lock;
    gControlLock=&lock;
    gEthAttached=true;
    gEth.link=[](int up){assert(!up);};
    step(0);
    nw_wifi_stats.stage=4; state.state=NW_STA_IDLE;
    step(10);
    assert(!enables && !power() && counts[0]==5);
    state.channels=4;
    step(20); step(21);
    assert(enables==1 && !power() && !available);
    pending=false; state.state=NW_STA_OFF; nw_wifi_stats.last_err=-19;
    step(30); step(1019);
    assert(enables==1 && !power());
    step(1020); assert(enables==2 && !power());
    pending=false; step(1021);
    assert(power() && powerEvents==1 && !probes && !available);
    sockaddr_ctl address{1};
    void *client;
    assert(!controlConnect(nullptr,&address,&client));
    assert(!wire(NW_CONTROL_INFO,NW_CONTROL_NOT_READY));
    step(1100); assert(!probes && !available && detail[3]==4);
    sendError=ENOBUFS; assert(wire(NW_CONTROL_INFO)==NW_CONTROL_SEND_AGAIN);
    step(1200); assert(!probes && !available);
    sendError=0; assert(!wire(NW_CONTROL_INFO));
    step(1300); assert(probes==1 && available==1 && counts[0]==5 && detail[2]==0);
    assert(!wire(NW_CONTROL_SCAN_REQUEST) && !wire(NW_CONTROL_SCAN,NW_CONTROL_BUSY));
    step(21299); assert(probes==1 && detail[2]==1 && detail[3]==0x301);
    step(21300); assert(probes==2 && counts[0]==5);
    assert(!wire(NW_CONTROL_SCAN_STARTED) && !wire(NW_CONTROL_SCAN));
    assert(!wire(NW_CONTROL_SCAN_DONE, NW_CONTROL_DRIVER_FAILED));
    step(21400); assert(counts[0]==5 && detail[3]==0xa0101);
    assert(!wire(NW_CONTROL_SCAN_STARTED) && !wire(NW_CONTROL_SCAN_DONE,0,1));
    step(21500); assert(counts[0]==5 && detail[0]==31);
    assert(!wire(NW_CONTROL_SCAN_DONE)); nw_wifi_stats.bss_seen=3;
    step(21600); assert(counts[0]==6 && detail[0]==47 && detail[3]==0x10101 && detail[4]==3);
    state.state=NW_STA_UP; step(22000); assert(counts[0]==7);
    power(0,8); assert(!disables);
    power(0); assert(!power() && disables==1);
    step(30000); pending=false; step(300000);
    assert(detail[0]==10 && counts[0]==5 && enables==2 && probes==2);
    assert(!controlDisconnect(nullptr,1,client));
    assert(!controlConnect(nullptr,&address,&client));
    assert(wire(NW_CONTROL_INFO,0,2,owner-1)==NW_CONTROL_SEND_CLOSED);
    step(300100); assert(detail[0]==2);
    assert(!wire(NW_CONTROL_INFO)); step(300200); assert(!power() && enables==2 && probes==2);
    power(1); step(300300); assert(enables==3 && !power());
    pending=false; scanError=-100; step(300400);
    assert(!power() && counts[0]==5 && (detail[3]>>24)==100);
    scanError=0; step(301400); assert(enables==4 && pending);
    pending=false; step(301500); assert(power() && probes==4 && counts[0]==5);
    power(1); step(301510); assert(enables==4);
    state.state=NW_STA_OFF; step(302000); assert(!power() && counts[0]==5);
    for (int i=1;i<=9;++i) {
        step(302000+i*60000);
        pending=false; state.state=NW_STA_OFF;
    }
    assert(enables==10 && !power());
    power(1); step(900000); assert(enables==11 && pending);
    power(0); power(1); step(900010); assert(enables==11 && !power());
    pending=false; step(900020); assert(enables==12);
    power(0); pending=false; step(999999);
    assert(!power() && counts[0]==5 && detail[1]==12);
    assert(!controlDisconnect(nullptr,1,client));
}
