// SPDX-License-Identifier: MIT
// Link both generated units with the real Ath12kWifi wire codec. Simulate
// only the OS and delayed worker responses, including the run #151 failure.
#include <utility>
#include <initializer_list>
#include "X1EWifi.cpp"
#include "WifiScanResult.h"
extern "C" void yoga_wifi_ui(uint32_t *);
extern "C" void yoga_wifi_path(uint32_t *);
extern "C" void yoga_wifi_link(uint32_t *);
extern "C" void yoga_wifi_requests(uint32_t *);
extern "C" void yoga_wifi_menu(uint32_t *);
extern "C" void yoga_wifi_notify(uint32_t *);
extern "C" void yoga_wifi_power_reject(bool, uint32_t, int, bool);

struct nw_wifi_stats nw_wifi_stats;
static nw_wifi_status state;
static bool locked, pending;
static unsigned enables, disables, probes, available, powerEvents;
static int scanError, sendError, attachError, receiveError;
static uint64_t owner;
static unsigned events, associations, air, joins, links;
static unsigned cachePosts, lastEvent, beforeLast;
static int callerPid=2, cacheError;
static const char *caller="configd";
extern "C" int proc_selfpid(void) { return callerPid; }
extern "C" void proc_selfname(char *s, int n) { snprintf(s,n,"%s",caller); }
static int availableError, copyError, eventError;
static bool deferred;
static void (*callback)(void *,void *);
static nw_bss_info held[20];
static int heldCount;
static uint64_t nowMs;
static bool fixedReply;
static void (*onPost)();
static void (*onCopy)();

void IOLockLock(IOLock *p) { assert(p && !locked); locked = true; }
void IOLockUnlock(IOLock *p) { assert(p && locked); locked = false; }
void nw_wifi_status_get(nw_wifi_status *out) { assert(!fixedReply); *out = state; }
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
int nw_wifi_control_attach(uint64_t *id) { if(attachError) return attachError; *id = ++owner; return 0; }
void nw_wifi_control_detach(uint64_t id) { assert(id == owner); }
int nw_wifi_control_receive(uint64_t id, size_t, int (*)(void *,void *,size_t), void *) {
    assert(id==owner);
    return receiveError;
}
size_t mbuf_pkthdr_len(mbuf_t) { return 0; }
errno_t mbuf_copydata(mbuf_t, size_t, size_t, void *) { return EINVAL; }
void mbuf_freem(mbuf_t) {}
errno_t ctl_enqueuedata(kern_ctl_ref, uint32_t, void *, size_t, uint32_t) {
    assert(!locked);
    return sendError;
}
extern "C" int post(kev_msg *) __asm__("_kev_post_msg");
extern "C" int post(kev_msg *m) {
    assert(!locked);
    assert(m->vendor_code==KEV_VENDOR_APPLE && m->kev_class==6 && m->kev_subclass==1);
    assert(m->dv[0].data_length==16 && !strcmp((char *)m->dv[0].data_ptr,"en0"));
    beforeLast=lastEvent;
    lastEvent=m->event_code;
    if (m->event_code == 15) {
        assert(!m->dv[1].data_length);
        ++cachePosts;
        return cacheError;
    }
    if (m->event_code == 55) {
        if (onPost) onPost();
        assert(m->dv[1].data_length==248 && ((uint32_t *)m->dv[1].data_ptr)[2]==1);
        ++available;
        return availableError;
    }
    if (m->event_code == 10) {
        assert(!m->dv[1].data_length);
        ++events;
        return eventError;
    }
    if (m->event_code == 9) {
        if (m->dv[1].data_length == 540) return EMSGSIZE;
        assert(!m->dv[1].data_length);
        ++associations;
    }
    if (m->event_code == 1) {
        const uint32_t expected[6]={1,1,powerApplied ? 1u : 0u,0,0,0};
        assert(m->dv[1].data_length==sizeof expected && !memcmp(m->dv[1].data_ptr,expected,sizeof expected));
        ++powerEvents;
    }
    return 0;
}
void *IOMallocData(size_t n) { assert(!fixedReply); return calloc(1,n); }
void IOFreeData(void *p, size_t) { free(p); }
uint64_t mach_continuous_time() { return nowMs*1000000; }
uint64_t mach_absolute_time() { return mach_continuous_time(); }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns=t; }
int copyin(user_addr_t addr, void *p, size_t n) {
    if (!addr) return EFAULT;
    memcpy(p,(const void *)addr,n);
    return 0;
}
int copyout(const void *p, user_addr_t addr, size_t n) {
    if (onCopy) onCopy();
    if (!copyError) memcpy((void *)addr,p,n);
    return copyError;
}
int nw_wifi_bss_get(int i, nw_bss_info *b) {
    if (i<0 || i>=heldCount) return -1;
    *b=held[i];
    return 0;
}
int nw_wifi_bss_count() { return heldCount; }
static const char *domain;
int nw_wifi_channels_get(nw_wifi_channel *, int, char *country) {
    if (domain && country) memcpy(country,domain,3);
    return 0;
}
int nw_wifi_scan_frequencies(const uint8_t *, size_t, const uint32_t *f, size_t n) {
    assert(n==1 && f[0]==2412 && state.state==NW_STA_IDLE);
    ++air;
    return 0;
}
int nw_wifi_connect(const uint8_t *name, size_t len, const uint8_t *, const char *key, size_t n) {
    assert(len==1 && name[0]==42 && state.state==NW_STA_IDLE);
    if (joins==0) assert(!key && !n);
    else assert(n==64 && key[0]=='a' && key[1]=='b');
    ++joins;
    state.state=NW_STA_AUTH;
    return 0;
}
void nw_wifi_disconnect() { state.state=NW_STA_IDLE; }
bool PE_parse_boot_argn(const char *,void *,int) { return false; }
thread_call_t thread_call_allocate(void (*f)(void *,void *),void *) { callback=f; return &deferred; }
bool thread_call_enter_delayed(thread_call_t call, uint64_t delay) {
    assert(call==&deferred && delay && !deferred);
    deferred=true;
    return false;
}
void clock_interval_to_deadline(uint32_t n, uint32_t, uint64_t *t) { *t=n; }
static void deliver() { assert(deferred); deferred=false; callback(nullptr,nullptr); }

static uint32_t detail[5];
static void step(uint64_t ms) {
    nw_wifi_status snapshot;
    nowMs=ms;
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

struct Request { char name[16]; int32_t type,val; uint32_t len,kernel; uint64_t data; };
static int request(bool set, int type, void *p, uint32_t n, bool ioctl=false) {
    Request r{};
    r.type=type; r.len=n; r.data=(uintptr_t)p; r.kernel=1;
    if (ioctl) return x1e_a80211_ioctl(set ? X1E_SIOCSA80211 : X1E_SIOCGA80211,&r);
    return x1e_a80211_kernel(set ? X1E_SIOCSA80211 : X1E_SIOCGA80211,&r,p,n);
}

// Run 153 had ctl 7 -> 2 -> 10 before any UI scan. The station was
// enabled once, SET 19 disabled it, then the control owner sent INFO.
// Exercise both entry paths without assuming who changed the power.
static void startup() {
    x1e_a80211_init();
    gEth.link=[](int up){ assert(!up); };
    state.state=NW_STA_IDLE; state.channels=4; nw_wifi_stats.stage=4;
    step(1); pending=false;
    step(23376);
    assert(detail[0]==7 && available==1 && !probes && power()==1);
    uint32_t cache[0x214/4]{};
    cache[0x34/4]=cache[0x200/4]=3;
    sheng_wifi_scan_result result{};
    assert(!request(true,10,cache,sizeof cache) && !request(true,86,cache,sizeof cache));
    assert(!air && !events && !deferred && request(false,11,&result,sizeof result)==EIO);
    // Boot probes with a capacity but no radio must not queue an OFF.
    uint32_t zero[6]{};
    assert(request(true,19,zero,sizeof zero,true)==EINVAL);
    zero[0]=1;
    assert(request(true,19,zero,sizeof zero)==EINVAL);
    zero[1]=4;
    assert(request(true,19,zero,12)==EINVAL);
    assert(power() && !disables);
    power(0); pending=false; step(33396);
    assert(detail[0]==2 && !power() && disables==1);
    uint8_t caps[23]{};
    assert(!request(false,12,caps,sizeof caps,true) && available==1);
    step(33397);
    assert(!request(false,12,caps,sizeof caps) && available==2 && (caps[5]&64));
    sockaddr_ctl address{1};
    void *client;
    assert(!controlConnect(nullptr,&address,&client) && !wire(NW_CONTROL_INFO));
    step(63449); step(93491); step(129553); step(220000);
    assert(detail[0]==10 && detail[1]==1 && detail[3]==1 && !probes && available==3);
    uint32_t path[4]; yoga_wifi_path(path);
    assert(path[0]==1 && path[1]==0 && path[2]==2 && path[3]==1);
    // GET 19 includes scalar and pair callers as well as the macOS reply.
    uint32_t scalar=99, pair[2]={};
    assert(!request(false,19,&scalar,4,true) && !scalar);
    assert(!request(false,19,pair,8) && pair[0]==1 && pair[1]==0);
    uint32_t l[8]; yoga_wifi_link(l);
    assert(l[0]==1 && l[1]==3 && !l[2] && l[3]==3 && l[4]==5);
    assert(l[5]==(8u<<8|1) && l[6]==((1u<<24)|(24u<<8)|1));
    assert((l[7]&255)==1 && (l[7]>>8)==powerEvents && powerEvents==3);
    yoga_wifi_power_reject(true,8,EINVAL,false);
    yoga_wifi_power_reject(false,24,EPERM,true);
    yoga_wifi_link(l);
    assert(l[0]==2 && l[1]==4 && l[2]==1 && l[3]==4 && l[6]==((24u<<8)|(EPERM+1)));
    uint32_t on[6]={1,1,1};
    assert(!request(true,19,on,sizeof on,true));
    assert(pending && enables==2); // API posted ON without waiting for a worker tick
    step(220010);
    assert(enables==2 && pending && !power());
    power(1); // duplicate command while an actual enable is in flight
    pending=false; step(220020);
    assert(enables==2 && detail[0]==15 && probes==1 && power()==1);
    assert(!wire(NW_CONTROL_SCAN_STARTED));
    uint32_t scan[0x214/4]{};
    scan[0x44/4]=1; scan[0x4c/4]=1; scan[0x50/4]=8;
    assert(!request(true,10,scan,sizeof scan,true));
    evScanDone(); step(232100); // 12 s timeout, no BSS lease
    assert(events==1 && request(false,11,&result,sizeof result)==EIO);
    evScanDone(); step(232110);
    assert(events==1 && probes==1);
    assert(!request(true,10,scan,sizeof scan));
    ++nw_wifi_stats.scans; evScanDone();
    step(232200); // ack waits for matching, delivered SCAN_DONE
    assert(events==1);
    heldCount=1; held[0].freq_mhz=2412; held[0].ssid_len=1;
    assert(!wire(NW_CONTROL_SCAN_DONE));
    step(232220);
    assert(events==2 && detail[0]==47 && !request(false,11,&result,sizeof result));
    assert(result.ch.channel==1 && request(false,11,&result,sizeof result)==EIO);
    yoga_wifi_path(path);
    assert(path[0]==1 && path[1]==2 && path[2]==2 && path[3]==1);
    assert(!request(false,19,&scalar,4,true) && scalar==1);
    yoga_wifi_link(l);
    assert(l[5]==((1u<<24)|(4u<<8)|1));
    // A lost completion cannot block all subsequent refreshes.
    step(267220);assert(probes==2);
    assert(!wire(NW_CONTROL_SCAN_STARTED,0,9));
    step(267221); step(307220);
    assert(probes==2);
    step(307221);assert(probes==3 && !yoga_wifi_ready(true));
    assert(!wire(NW_CONTROL_SCAN_DONE,0,9));
    step(307222);assert(!yoga_wifi_ready(true));
    assert(!controlDisconnect(nullptr,1,client));
}

static void menu() {
    x1e_a80211_init();
    gEth.link=[](int up){ if (up) ++links; };
    state.state=NW_STA_IDLE; state.channels=4; nw_wifi_stats.stage=4;
    step(1); pending=false;
    sockaddr_ctl address{1};
    void *client;
    assert(!controlConnect(nullptr,&address,&client) && !wire(NW_CONTROL_INFO));
    step(2);
    assert(probes==1 && available==1);
    uint8_t caps[23]{};
    availableError=EMSGSIZE;
    assert(!request(false,12,caps,sizeof caps) && (caps[5]&64));
    assert(!request(false,12,caps,sizeof caps) && available==1 && powerEvents==1);
    step(3);
    assert(available==2 && powerEvents==2);
    heldCount=0;
    nw_wifi_stats.bss_seen=20;
    for (int i=0;i<20;++i) {
        auto &b=held[i];
        b.ssid_len=1; b.ssid[0]=i+1;
        b.signal_dbm=-60; b.freq_mhz=2412;
        b.age_ms=i==0 ? 60001 : 100;
        b.ie_len=3; b.ie[1]=1; b.ie[2]=b.ssid[0];
    }
    sheng_wifi_scan_result record{};
    assert(!wire(NW_CONTROL_SCAN_STARTED) && !wire(NW_CONTROL_SCAN_DONE,0,1));
    step(22000); // timeout alone must not post a result or start a competing sweep
    assert(!events && probes==1 && request(false,11,&record,sizeof record)==EIO);
    heldCount=20;
    assert(!wire(NW_CONTROL_SCAN_DONE)); step(23000);
    assert(!events && cachePosts==1 && detail[0]==47 && detail[4]==20);
    assert(request(false,11,&record,0)==EINVAL);
    copyError=EFAULT;
    assert(request(false,11,&record,sizeof record,true)==EFAULT);
    copyError=0;
    for (int i=1;i<20;++i) {
        assert(!request(false,11,&record,sizeof record,i==1));
        assert(record.version==1 && record.ssid_length==1 && record.ssid[0]==i+1);
        assert(record.ch.channel==1 && record.timestamp==22900000000ULL && record.age_ms==100);
        assert(record.elements_length==3 && record.elements[2]==i+1);
    }
    assert(request(false,11,&record,sizeof record)==EIO);
    uint32_t ui[8]; yoga_wifi_ui(ui);
    // Zero capacity, failed copyout and successful retry each skip the stale row.
    assert(ui[0]==2 && ui[1]==23 && !ui[2] && ui[3]==23 && ui[4]==19 && ui[5]==3);
    assert(ui[6]==EMSGSIZE+1 && (ui[7]>>24)==EIO+1);
    uint32_t req[0x214/4]{};
    req[0x34/4]=req[0x200/4]=3;
    assert(!request(true,10,req,sizeof req) && !request(true,86,req,sizeof req));
    assert(!air && !events && cachePosts==1 && !deferred);
    assert(!request(false,11,&record,sizeof record) && record.ssid[0]==2);
    step(57999); assert(probes==1);
    step(58000); assert(probes==2 && detail[0]==47);
    assert(!wire(NW_CONTROL_SCAN_STARTED) && !wire(NW_CONTROL_SCAN_DONE,NW_CONTROL_DRIVER_FAILED));
    step(59000); assert(!events && cachePosts==1 && detail[0]==47);
    for (auto &b : held) b.age_ms=60001;
    step(83000); assert(detail[0]==15 && request(false,11,&record,sizeof record)==EIO);
    for (int i=1; i<20; ++i) held[i].age_ms=100;
    req[0x34/4]=0; req[0x44/4]=1; req[0x4c/4]=1; req[0x50/4]=8;
    assert(request(true,10,req,16)==EINVAL && request(true,86,req,16)==EINVAL);
    assert(!request(true,10,req,sizeof req) && air==1);
    assert(!wire(NW_CONTROL_SCAN_STARTED) && !wire(NW_CONTROL_SCAN_DONE));
    eventError=ENOBUFS;
    step(84000); yoga_wifi_ui(ui);
    assert(events==1 && cachePosts==2 && ((ui[6]>>8)&255)==ENOBUFS+1 && !(ui[6]>>24));
    assert(beforeLast==15 && lastEvent==10);
    eventError=0;
    uint32_t join[656/4]{1};
    assert(request(true,20,join,64)==EINVAL && !joins);
    join[3]=1; join[4]=42;
    assert(!request(true,20,join,592) && joins==1);
    evConnectDone(NW_RES_OK); assert(!links && !associations);
    assert(!request(true,10,req,sizeof req) && air==1); deliver();
    state.state=NW_STA_IDLE; evConnectDone(NW_RES_BAD_KEY);
    yoga_wifi_ui(ui);
    assert(associations==1 && !links && ((ui[7]>>16)&255)==21);
    memset(join,0,sizeof join);
    join[0]=1; join[4]=1; join[5]=42;
    join[4+12]=32; join[4+13]=6; join[4+15]=0xab;
    assert(!request(true,20,join,sizeof join) && joins==2);
    state.state=NW_STA_UP; evConnectDone(NW_RES_OK);
    step(85000);
    yoga_wifi_ui(ui);
    assert(links==1 && associations==2 && (ui[7]&0xffffff)==0x010103 && counts[0]==7);
    assert(!request(true,10,req,sizeof req) && air==1);
    step(130000); assert(probes==3); // an established link suppresses background sweeps
    unsigned prior=events;
    power(0); deliver(); evConnectDone(NW_RES_OK);
    pending=false; step(330000);
    assert(request(false,11,&record,sizeof record)==ENETDOWN);
    assert(request(true,10,req,sizeof req)==ENETDOWN && request(true,20,join,sizeof join)==ENETDOWN);
    assert(events==prior && links==1 && probes==3 && joins==2 && !power());
    power(1); step(340000); pending=false; step(340001);
    assert(probes==4 && !request(false,11,&record,sizeof record) && record.ssid[0]==2);
    held[0].age_ms=0;
    unsigned priorCache=cachePosts;
    for (unsigned i=0; i<6; ++i) {
        unsigned t=350000+45000*i;
        assert(!wire(NW_CONTROL_SCAN_STARTED) && !wire(NW_CONTROL_SCAN_DONE));
        step(t); assert(events==prior && cachePosts==priorCache+i+1);
        for (unsigned j=0;j<20;++j)
            assert(!request(false,11,&record,sizeof record) && record.ssid[0]==j+1);
        assert(request(false,11,&record,sizeof record)==EIO);
        step(t+35000); assert(probes==5+i);
    }
    req[0x200/4]=0;
    state.state=NW_STA_AUTH;
    assert(!request(true,86,req,sizeof req) && deferred);
    assert(!controlDisconnect(nullptr,1,client));
    deliver(); assert(events==prior && request(true,86,req,sizeof req)==ENXIO);
    assert(!controlConnect(nullptr,&address,&client) && !wire(NW_CONTROL_INFO));
    assert(!request(false,11,&record,sizeof record));
    assert(!controlDisconnect(nullptr,1,client));
}

static void diagnostics() {
    x1e_a80211_init();
    state.state=NW_STA_IDLE; state.channels=4; nw_wifi_stats.stage=4;
    step(1); pending=false; step(2);
    uint32_t v[8]{};
    yoga_wifi_errors(v);
    for (auto word:v) assert(!word);
    for (int ioctl=0; ioctl<2; ++ioctl) {
        // The IOUC returns req_val, not the data area, for zero-length GETs.
        // Verify both paths with the real generated 40-byte request handler.
        Request r{};
        r.type=51;
        r.val=-1;
        uint8_t bytes[5]={1,2,3,4,5};
        int e=ioctl ? x1e_a80211_ioctl(X1E_SIOCGA80211,&r) :
                      x1e_a80211_kernel(X1E_SIOCGA80211,&r,bytes,0);
        assert(!e && !r.len && !memcmp(&r.val,"XX\0",4) && bytes[0]==1);
        for (unsigned n=1;n<=4;++n) {
            memset(bytes,0xff,sizeof bytes);
            r.len=n; r.data=uintptr_t(bytes);
            assert(!(ioctl ? x1e_a80211_ioctl(X1E_SIOCGA80211,&r) :
                             x1e_a80211_kernel(X1E_SIOCGA80211,&r,bytes,n)));
            const unsigned copied=n<3?n:3;
            assert(r.len==3 && !memcmp(bytes,"XX",copied) && bytes[copied]==0xff);
        }
        uint32_t result[6]{};
        assert(!request(false,19,result,24,ioctl) && result[0]==1 && result[1]==1 && result[2]==1);
        assert(!request(false,13,result,8,ioctl) && result[1]==0);
        assert(!request(false,14,result,12,ioctl) && result[1]==0x19f && !result[2]);
        assert(!request(false,15,result,8,ioctl) && result[1]==1);
        assert(!request(false,27,result,8,ioctl) && result[0]==1 && result[1]>0);
        assert(!request(false,254,result,8,ioctl) && result[0]==1 && result[1]>0);
        assert(request(false,1,result,8,ioctl)==ENOENT);
        assert(request(false,4,result,8,ioctl)==ENOENT);
        assert(request(false,103,result,8,ioctl)==ENOENT);
    }
    yoga_wifi_errors(v);
    for (auto word:v) assert(!word);
    state.state=NW_STA_UP;
    assert(request(false,103,nullptr,0)==ENOENT);
    yoga_wifi_errors(v);
    assert(v[0]==((103u<<16)|(ENOENT<<8)|1));
    state.state=NW_STA_IDLE;
    assert(request(false,207,nullptr,0)==EOPNOTSUPP);
    assert(request(false,51,nullptr,3,true)==EINVAL);
    uint8_t caps[23]{};
    constexpr uint8_t expected[23]={0x4e,0xf6,0x4a,0,0,0x40,3,0,0,0x18};
    for (int ioctl=0; ioctl<2; ++ioctl) {
        memset(caps,0xff,sizeof caps);
        assert(!request(false,12,caps,sizeof caps,ioctl));
        assert(!memcmp(caps,expected,sizeof caps));
    }
    // Zero data yields no record, then the held cache survives a socket
    // close. A short caller receives exactly its prefix. Independent age
    // filtering must discard 60001 ms and accept 60000 ms.
    sockaddr_ctl address{1};
    void *client=nullptr;
    assert(!controlConnect(nullptr,&address,&client));
    assert(!wire(NW_CONTROL_INFO));
    step(3);
    receiveError=NW_CONTROL_STALE;
    assert(controlReceive(nullptr,1,client,nullptr,0)==ESTALE);
    yoga_wifi_errors(v);
    assert((v[7]>>24)==ReceiveError && (v[7]&255)==ESTALE);
    sendError=ENOBUFS;
    assert(wire(NW_CONTROL_INFO)==NW_CONTROL_SEND_AGAIN);
    assert(!controlDisconnect(nullptr,1,client));
    yoga_wifi_errors(v);
    assert(v[6]==1 && v[7]==((SocketClosed<<24)|(detail[0]<<16)|(SendError<<8)|ENOBUFS));
    step(4);
    heldCount=2;
    held[0].age_ms=60001; held[1].age_ms=60000; held[1].freq_mhz=2412;
    uint32_t prefix[3]={0,0,0xabcdef};
    assert(!request(false,11,prefix,8) && prefix[0]==1 && prefix[1]==1 && prefix[2]==0xabcdef);
    assert(request(false,11,prefix,8)==EIO);
    auto code=[](bool set,unsigned type,unsigned e,unsigned hits) {
        return (uint32_t(set)<<31)|(type<<16)|(e<<8)|hits;
    };
    for (int i=0;i<300;i++) assert(request(false,777,prefix,8)==EOPNOTSUPP);
    for (int i=0;i<6;i++) assert(request(false,778,prefix,8,true)==EOPNOTSUPP);
    for (int i=0;i<3;i++) assert(request(true,19,prefix,8)==EINVAL);
    assert(request(false,779,prefix,8)==EOPNOTSUPP);
    assert(request(false,780,prefix,8)==EOPNOTSUPP);
    // Even more frequent, newer ENOENTs cannot displace real failures.
    for (unsigned i=0;i<400;i++) yoga_wifi_failure(false,9,ENOENT);
    for (unsigned i=1000;i<1080;i++) yoga_wifi_failure(false,i,ENOENT);
    yoga_wifi_errors(v);
    assert(v[0]==code(false,780,EOPNOTSUPP,1) && v[1]==code(false,779,EOPNOTSUPP,1));
    assert(v[2]==code(true,19,EINVAL,3) && v[5]==v[2]);
    assert(v[3]==code(false,777,EOPNOTSUPP,255) && v[4]==code(false,778,EOPNOTSUPP,6));
    assert(!locked && v[6]==1);
    attachError=NW_CONTROL_BUSY;
    assert(controlConnect(nullptr,&address,&client)==EWOULDBLOCK);
    assert(!controlDisconnect(nullptr,1,nullptr));
    yoga_wifi_errors(v);
    assert(v[6]==1 && (v[7]>>24)==FailedConnectClose && (v[7]&65535)==((AttachError<<8)|EWOULDBLOCK));
    attachError=0;
    assert(!controlConnect(nullptr,&address,&client));
    assert(!controlDisconnect(nullptr,1,client));
    yoga_wifi_errors(v);
    assert(v[6]==2 && (v[7]>>24)==SocketClosed && (v[7]&65535)==0);
}

static void preScan() {
    static_assert(sizeof(Request)==40);
    static_assert(sizeof(nw_wifi_status)==68 && offsetof(nw_wifi_status,state)==0 &&
                  offsetof(nw_wifi_status,result)==4 && offsetof(nw_wifi_status,bssid)==8 &&
                  offsetof(nw_wifi_status,ssid_len)==14 && offsetof(nw_wifi_status,ssid)==15 &&
                  offsetof(nw_wifi_status,nss)==47 && offsetof(nw_wifi_status,freq_mhz)==48 && offsetof(nw_wifi_status,signal_dbm)==52 &&
                  offsetof(nw_wifi_status,mac)==53 && offsetof(nw_wifi_status,mcs)==59 &&
                  offsetof(nw_wifi_status,channels)==60 && offsetof(nw_wifi_status,tx_rate_100kbps)==64);
    uint32_t trace[12]{};
    yoga_wifi_requests(trace);
    for (auto v:trace) assert(!v);
    state.state=NW_STA_IDLE;
    const int gets[]={96,97,115,28,57,353};
    for (int ioctl=0; ioctl<2; ++ioctl) {
        for (int type:gets) {
            Request r{};
            r.type=type;
            r.val=-1;
            assert(!(ioctl ? x1e_a80211_ioctl(X1E_SIOCGA80211,&r) :
                            x1e_a80211_kernel(X1E_SIOCGA80211,&r,nullptr,0)));
            assert(!r.len && r.val==0);
        }
        yoga_wifi_requests(trace);
        for (unsigned i=6;i<11;++i) assert((trace[i]&0xffffff)==0x100001);
        const unsigned widths[]={1,3,4,8,16,1288,2600,5121};
        for (int type:gets) {
            for (unsigned n:widths) {
                uint8_t bytes[5122];
                memset(bytes,0xfe,sizeof bytes);
                Request r{};
                r.type=type; r.len=n; r.data=uintptr_t(bytes);
                assert(!(ioctl ? x1e_a80211_ioctl(X1E_SIOCGA80211,&r) :
                                x1e_a80211_kernel(X1E_SIOCGA80211,&r,bytes,n)));
                const unsigned cap=type==115 ? 5120 : type==97 ? 16 : 8;
                const unsigned wrote=n<cap ? n : cap;
                assert(r.len==wrote && bytes[wrote]==0xfe);
                for (unsigned i=0;i<wrote;i++)
                    assert(bytes[i]==(i==0 && n>4 && cap==8 ? 1 : 0));
            }
        }
        // Actual country only, disconnected MCS is zero, no virtual parent.
        for (const auto &pair : {std::pair<const char *,unsigned>{"US",1},{"JP",3},{"KR",4},{"ID",7},{"XX",0}}) {
            domain=pair.first;
            uint32_t answer[2]={9,9};
            assert(!request(false,28,answer,8,ioctl) && answer[0]==1 && answer[1]==pair.second);
            assert(!request(false,28,answer,4,ioctl) && answer[0]==pair.second);
        }
        domain=nullptr;
        state.state=NW_STA_UP;
        state.mcs=11;
        state.nss=2;
        uint32_t data[2]{};
        powerApplied=false;
        assert(!request(false,353,data,8,ioctl) && !data[1]);
        assert(!request(false,57,data,8,ioctl) && !data[1]);
        powerApplied=true;
        assert(!request(false,57,data,8,ioctl) && data[0]==1 && data[1]==11);
        assert(!request(false,57,data,4,ioctl) && data[0]==11);
        assert(!request(false,353,data,8,ioctl) && data[0]==1 && data[1]==2);
        assert(!request(false,353,data,4,ioctl) && data[0]==2);
        Request nss{};
        nss.type=353;
        assert(!(ioctl ? x1e_a80211_ioctl(X1E_SIOCGA80211,&nss) :
                        x1e_a80211_kernel(X1E_SIOCGA80211,&nss,nullptr,0)));
        assert(!nss.len && nss.val==2);
        state.state=NW_STA_IDLE;
        assert(!request(false,57,data,8,ioctl) && !data[1]);
        assert(!request(false,353,data,8,ioctl) && !data[1]);
        state.mcs=state.nss=0;
    }
    uint8_t stats[2601]{};
    assert(!request(false,115,stats,2600));
    assert(!request(false,97,stats,16));
    assert(!request(false,96,stats,4));
    yoga_wifi_requests(trace);
    assert((trace[6]&0xffffff)==((2u<<20)|(4u<<8)|1));
    assert((trace[7]&0xffffff)==((4u<<20)|(16u<<8)|1));
    assert((trace[8]&0xffffff)==((5u<<20)|(2600u<<8)|1));
    assert((trace[9]&0xffffff)==((2u<<20)|(4u<<8)|1));
    assert((trace[10]&0xffffff)==((3u<<20)|(8u<<8)|1));
    copyError=EFAULT;
    assert(request(false,115,stats,2600,true)==EFAULT);
    copyError=0;
    yoga_wifi_requests(trace);
    assert((trace[8]&0xffffff)==((2600u<<8)|unsigned(EFAULT+1)));
    assert(!trace[11]);
    // Keep the donor's return 0 for unknown SETs, with a separate trail.
    for (int type:{47,90,93,176,193,211,267,360,382}) assert(!request(true,type,nullptr,0));
    for (int n=0;n<3;++n) assert(!request(true,575,nullptr,0));
    assert(request(true,19,nullptr,0)==EINVAL);
    yoga_wifi_failure(true,601,EPERM);
    for (int n=0;n<400;++n) assert(!request(false,96,nullptr,0));
    for (int n=1000;n<1100;++n) assert(request(false,n,nullptr,0)==EOPNOTSUPP);
    yoga_wifi_requests(trace);
    assert(trace[0]==(0x80000001u|(601<<16)|(EPERM<<8)));
    assert(trace[1]==(0x80130001u|(EINVAL<<8)) && !trace[2]);
    assert(trace[3]==(0x80000003u|(575<<16)));
    assert(trace[4]==(0x80000001u|(360<<16)));
    assert(trace[5]==(0x80000001u|(267<<16)));
    assert(trace[11]==((0x1ffu<<23)|13u));
    assert(!air && !probes && !events);
}

static void adoption() {
    x1e_a80211_init();
    state.state=NW_STA_IDLE; state.channels=4; nw_wifi_stats.stage=4;
    step(1); pending=false;
    sockaddr_ctl address{1};
    void *client;
    assert(!controlConnect(nullptr,&address,&client) && !wire(NW_CONTROL_INFO));
    step(2);
    uint8_t caps[23]{};
    assert(!request(false,12,caps,sizeof caps) && power() && available==1);
    step(3); assert(available==2);
    heldCount=20;
    assert(!wire(NW_CONTROL_SCAN_STARTED) && !wire(NW_CONTROL_SCAN_DONE));
    step(23000);
    uint32_t m[3]{};
    yoga_wifi_menu(m);
    assert(!m[0] && m[1]==257 && !m[2] && cachePosts==1 && !events);
    caller="airportd"; callerPid=87;
    uint32_t out[6]{};
    assert(request(false,19,out,2)==EINVAL && available==2);
    assert(!request(false,19,out,sizeof out,true) && out[2]==1);
    assert(available==2 && cachePosts==1);
    step(23001);
    assert(beforeLast==55 && lastEvent==15 && available==3 && cachePosts==2);
    for(int i=1;i<39;++i) assert(power()==1);
    yoga_wifi_menu(m);
    assert(m[0]==(1u<<16|39u) && m[1]==513 && available==3 && cachePosts==2);
    assert(!request(false,353,nullptr,0));
    assert(!request(false,57,nullptr,0));
    caller="WiFiAgent"; callerPid=90;
    assert(power() && available==3);
    caller="airportd"; callerPid=92;
    cacheError=ENOBUFS;
    assert(power() && available==3 && cachePosts==2);
    step(23002);
    assert(available==4 && cachePosts==3 && !events);
    yoga_wifi_menu(m);
    assert(m[0]==(2u<<16|40u) && m[1]==(2u<<8|unsigned(ENOBUFS+1)) && m[2]==65537);
    cacheError=0;
    step(83001);
    callerPid=93;
    assert(power() && available==4);
    step(83002); assert(available==5 && cachePosts==3); // stale cache is not replayed
    assert(!wire(NW_CONTROL_SCAN_STARTED) && !wire(NW_CONTROL_SCAN_DONE));
    step(84001);
    assert(cachePosts==4 && !events);
    // A background publication and an independently deferred scan can
    // overlap. Publication cannot consume the delayed SCAN_DONE.
    step(119001);
    assert(!wire(NW_CONTROL_SCAN_STARTED));
    state.state=NW_STA_AUTH;
    uint32_t scan[0x214/4]{};
    assert(!request(true,86,scan,sizeof scan) && deferred);
    assert(!wire(NW_CONTROL_SCAN_DONE));
    step(119010);
    assert(cachePosts==5 && !events && deferred);
    deliver();
    assert(events==1 && beforeLast==15 && lastEvent==10);
    assert(!controlDisconnect(nullptr,1,client));
}

static void notifications() {
    x1e_a80211_init();
    state.state=NW_STA_IDLE; state.channels=4; nw_wifi_stats.stage=4;
    step(1); pending=false;
    sockaddr_ctl address{1};
    void *client;
    assert(!controlConnect(nullptr,&address,&client) && !wire(NW_CONTROL_INFO));
    step(2); assert(available==1);
    heldCount=15;
    assert(!wire(NW_CONTROL_SCAN_STARTED) && !wire(NW_CONTROL_SCAN_DONE));
    step(5000); assert(cachePosts==1);
    caller="airportd"; callerPid=130;
    uint8_t caps[23]{};
    uint32_t v[4]{};
    // Synchronous paths cannot allocate or take either the control lock
    // or the status lock. A failed reply must leave the first retry armed.
    locked=fixedReply=true;
    copyError=EFAULT;
    assert(request(false,12,caps,sizeof caps,true)==EFAULT);
    uint32_t out[6]{};
    assert(request(false,19,out,sizeof out,true)==EFAULT);
    yoga_wifi_notify(v);
    assert(!v[0] && !v[1] && !v[2] && !v[3]);
    copyError=0;
    assert(!request(false,12,caps,sizeof caps,true));
    for(unsigned i=0;i<76;++i) assert(power()==1);
    locked=fixedReply=false;
    yoga_wifi_notify(v);
    assert(v[0]==2 && !v[1] && !v[2] && !v[3]);
    assert(available==1 && cachePosts==1 && !air && !events);
    // Simulate a listener querying power again on receiving event 55.
    onPost=[](){
        uint32_t observed[4];
        yoga_wifi_notify(observed);
        assert(!observed[2]);
        assert(power()==1 && !locked);
    };
    step(5001); step(5002);
    onPost=nullptr;
    yoga_wifi_notify(v);
    assert(v[0]==2 && v[1]==1 && !v[2] && !v[3]);
    assert(available==2 && cachePosts==2 && !air && !events);
    // Nested BSD reads must not hide or prematurely retire the oldest.
    onCopy=[](){
        uint32_t trace[4];
        yoga_wifi_notify(trace); assert(trace[2]==(19u<<16|1));
        onCopy=[](){
            uint32_t nested[4];
            yoga_wifi_notify(nested); assert(nested[2]==(19u<<16|2));
            nowMs+=3;
        };
        uint8_t buffer[23]{};
        assert(!request(false,12,buffer,sizeof buffer,true));
        yoga_wifi_notify(trace); assert(trace[2]==(19u<<16|1));
        nowMs+=4;
    };
    assert(!request(false,19,out,sizeof out,true));
    onCopy=nullptr;
    yoga_wifi_notify(v);
    assert(!v[2] && v[3]==7000);
    // wm1 recorded 88/16/8 bytes for diagnostic TX_CHAIN_POWER,
    // DESENSE and DESENSE_LEVEL. No matching radio records on WCN7850.
    for(auto item : {std::pair<int,unsigned>{108,88},{175,16},{194,8}}) {
        uint8_t data[88]; memset(data,0xa5,sizeof data);
        for(int ioctl=0;ioctl<2;++ioctl)
            assert(request(false,item.first,data,item.second,ioctl)==EOPNOTSUPP);
        for(auto byte:data) assert(byte==0xa5);
    }
    // Re-adoption in the same turn as a publication must not duplicate 15.
    ++callerPid;
    assert(power()==1);
    step(40000);
    assert(available==3 && cachePosts==3);
    assert(!wire(NW_CONTROL_SCAN_STARTED) && !wire(NW_CONTROL_SCAN_DONE));
    ++callerPid;
    assert(power()==1);
    step(40100);
    assert(available==4 && cachePosts==4 && !events);
    assert(!controlDisconnect(nullptr,1,client));
}

int main(int argc, char **) {
    if (argc==5) {
        // Exercise the early en0 refusal reporter before PCIe, the
        // station or the control socket have initialized any locks.
        assert(!gControlLock);
        yoga_wifi_failure(true,10,EPERM);
        yoga_wifi_failure(true,19,EINVAL);
        yoga_wifi_failure(true,10,EPERM);
        uint32_t trace[8]{};
        yoga_wifi_errors(trace);
        assert(trace[0]==(0x800a0002u|(EPERM<<8)) && trace[3]==trace[0]);
        assert(trace[1]==(0x80130001u|(EINVAL<<8)) && trace[4]==trace[1]);
        assert(!trace[2] && !trace[5] && !trace[6] && !trace[7] && !locked);
        uint32_t early[12]{};
        yoga_wifi_requests(early);
        assert(early[0]==trace[0] && early[1]==trace[1] && !early[3] && !early[11]);
        return 0;
    }
    IOLock lock;
    gControlLock=&lock;
    gEthAttached=true;
    if (argc==8) { notifications(); return 0; }
    if (argc==7) { adoption(); return 0; }
    if (argc==6) { preScan(); return 0; }
    if (argc==4) { diagnostics(); return 0; }
    if (argc==3) { startup(); return 0; }
    if (argc>1) { menu(); return 0; }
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
    assert(power() && powerEvents==1 && !probes && available==1);
    sockaddr_ctl address{1};
    void *client;
    assert(!controlConnect(nullptr,&address,&client));
    assert(!wire(NW_CONTROL_INFO,NW_CONTROL_NOT_READY));
    step(1100); assert(!probes && available==1 && detail[3]==4);
    sendError=ENOBUFS; assert(wire(NW_CONTROL_INFO)==NW_CONTROL_SEND_AGAIN);
    step(1200); assert(!probes && available==1);
    sendError=0; assert(!wire(NW_CONTROL_INFO));
    step(1300); assert(probes==1 && available==2 && counts[0]==5 && detail[2]==0);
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
