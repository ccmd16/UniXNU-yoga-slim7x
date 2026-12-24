#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile both generated Wi-Fi units with real overlaid Ath12kWifi headers.

Only the OS boundary is simulated. The executable exercises the generated
anonymous namespace directly, with RAM in place of all device mappings.
"""
import argparse
import os
from pathlib import Path
import platform
import runpy
import shutil
import subprocess
import sys
import tempfile

BOARD = Path(__file__).resolve().parents[1] / "package/yoga-wifi"
STUBS = r'''
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <errno.h>
extern "C" int proc_selfpid(void);
extern "C" void proc_selfname(char *, int);
using user_addr_t=uint64_t;
using IOOptionBits=unsigned;
using IOByteCount=uint64_t;
using IOReturn=int;
using errno_t=int;
using task_t=void *;
using thread_t=void *;
using wait_result_t=int;
using event_t=void *;
using thread_call_t=void *;
using thread_call_param_t=void *;
using mbuf_t=struct mbuf *;
using ifnet_t=struct ifnet *;
using kern_ctl_ref=struct kctl *;
enum {kIOMapAnywhere=1,kIOMapInhibitCache=2,kIOMapCopybackCache=4,kIODirectionInOut=3,
      kIOMemoryMapperNone=8,kIOReturnSuccess=0,KERN_SUCCESS=0,THREAD_UNINT=1,
      THREAD_AWAKENED=2,THREAD_CONTINUE_NULL=0,NSEC_PER_MSEC=1000000,kMillisecondScale=1000000,
      CTL_FLAG_PRIVILEGED=1,CTL_FLAG_REG_EXTENDED=8,CTL_DATA_EOR=2,KEV_VENDOR_APPLE=1};
struct sockaddr_ctl {uint32_t sc_unit;};
struct kern_ctl_reg {
    char ctl_name[96];
    uint32_t ctl_flags,ctl_sendsize,ctl_recvsize;
    errno_t (*ctl_connect)(kern_ctl_ref,sockaddr_ctl *,void **);
    errno_t (*ctl_disconnect)(kern_ctl_ref,uint32_t,void *);
    errno_t (*ctl_send)(kern_ctl_ref,uint32_t,void *,mbuf_t,int);
    errno_t (*ctl_getopt)(kern_ctl_ref,uint32_t,void *,int,void *,size_t *);
    void (*ctl_rcvd)(kern_ctl_ref,uint32_t,void *,int);
};
struct kev_msg {
    uint32_t vendor_code,kev_class,kev_subclass,event_code;
    struct {uint32_t data_length;void *data_ptr;} dv[5];
};
errno_t ctl_register(kern_ctl_reg *,kern_ctl_ref *);
errno_t ctl_enqueuedata(kern_ctl_ref,uint32_t,void *,size_t,uint32_t);
errno_t mbuf_copydata(mbuf_t,size_t,size_t,void *);
size_t mbuf_pkthdr_len(mbuf_t);
size_t mbuf_len(mbuf_t);
void *mbuf_data(mbuf_t);
void mbuf_freem(mbuf_t);
bool PE_parse_boot_argn(const char *,void *,int);
int copyin(user_addr_t,void *,size_t);
int copyout(const void *,user_addr_t,size_t);
#if !defined(__APPLE__) || defined(BOARD_FREESTANDING)
extern "C" size_t strlcpy(char *,const char *,size_t);
#endif
thread_call_t thread_call_allocate(void (*)(void *,void *),void *);
bool thread_call_enter_delayed(thread_call_t,uint64_t);
void clock_interval_to_deadline(uint32_t,uint32_t,uint64_t *);
void absolutetime_to_nanoseconds(uint64_t,uint64_t *);
uint64_t mach_absolute_time();
uint64_t mach_continuous_time();
inline void thread_wakeup(event_t){}
void assert_wait_timeout(event_t,int,uint32_t,uint32_t);
void clear_wait(thread_t,wait_result_t);
void thread_block(int);
thread_t current_thread();
int kernel_thread_start(void (*)(void *,wait_result_t),void *,thread_t *);
void thread_deallocate(thread_t);
void thread_terminate(thread_t);
struct IOSimpleLock {bool locked=false;};
inline IOSimpleLock *IOSimpleLockAlloc(){static IOSimpleLock lock;return &lock;}
inline void IOSimpleLockLock(IOSimpleLock *l){assert(l && !l->locked);l->locked=true;}
inline void IOSimpleLockUnlock(IOSimpleLock *l){assert(l && l->locked);l->locked=false;}
struct IOLock {};
IOLock *IOLockAlloc();
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
#ifdef BOARD_FREESTANDING
void IOSleep(unsigned);
#else
struct Parked {};
inline void IOSleep(unsigned ms){if(ms>=3600000) throw Parked{};}
#endif
inline void IODelay(unsigned){}
inline void *IOMallocZero(size_t n){return calloc(1,n);}
inline void *IOMalloc(size_t n){return malloc(n);}
inline void IOFree(void *p,size_t){free(p);}
void *IOMallocData(size_t);
void IOFreeData(void *,size_t);
struct OSObject {void retain() const;void release() const;OSObject *metaCast(const char *);};
struct OSIterator:OSObject {OSObject *getNextObject();};
struct OSDictionary:OSObject {};
struct OSString:OSObject {bool isEqualTo(const char *);};
struct OSSymbol:OSString {static const OSSymbol *withCString(const char *);};
struct IOService:OSObject {
    static OSDictionary *serviceMatching(const char *);
    static OSIterator *getMatchingServices(OSDictionary *);
    OSObject *getProperty(const char *);
    IOService *getProvider();
    IOReturn callPlatformFunction(const OSSymbol *,bool,void *,void *,void *,void *);
};
#define OSDynamicCast(T,o) static_cast<T *>(o)
#define OSSafeReleaseNULL(p) do{if(p)(p)->release();(p)=nullptr;}while(false)
constexpr task_t kernel_task=nullptr;
struct IOMemoryMap {
    uint64_t pa,size;void *base;
    uint64_t getLength() const{return size;}
    uintptr_t getVirtualAddress() const{return uintptr_t(base);}
    uint64_t getPhysicalSegment(IOByteCount offset,IOByteCount *span,IOOptionBits options=0) const {
        assert(!offset && options==kIOMemoryMapperNone);*span=size;return pa;
    }
};
struct IOMemoryDescriptor {
    IOMemoryMap *map;
    static IOMemoryDescriptor *withPhysicalAddress(uint64_t,uint64_t,unsigned);
    IOMemoryMap *createMappingInTask(task_t,uint64_t,IOOptionBits);
    void release(){}
};
#ifndef __aarch64__
#define __builtin_arm_dsb(x) ((void)(x))
#endif
'''

CASES = r'''
#include "X1EWifi.cpp"
alignas(4096) uint32_t clocks[1024], dbi[1024], atu[1024], cfg[1024], parf[2048];
alignas(4096) uint8_t bar[kBarLen], pool[32u<<20];
constexpr uint64_t poolPA=0x90000000,barPA=0x7c400000;
IOMemoryMap ram[]={{poolPA,sizeof pool,pool},{0x16b000,sizeof clocks,clocks},
    {kCfgPhys,sizeof cfg,cfg},{kDbiPhys,sizeof dbi,dbi},{kAtuPhys,sizeof atu,atu},
    {0x1c08000,sizeof parf,parf},{barPA,sizeof bar,bar}};
uint32_t writes=0,reads=0;
const volatile uint32_t *fault=nullptr;
bool halting=false;
uint64_t reservePA=poolPA,reserveLen=sizeof pool;
IOMemoryDescriptor *IOMemoryDescriptor::withPhysicalAddress(uint64_t a,uint64_t n,unsigned d) {
    assert(d==kIODirectionInOut);
    static IOMemoryDescriptor md;
    for(auto &r:ram) if(r.pa==a && n==r.size){md.map=&r;return &md;}
    return nullptr;
}
IOMemoryMap *IOMemoryDescriptor::createMappingInTask(task_t t,uint64_t off,IOOptionBits flags) {
    assert(t==kernel_task && !off);
    assert(flags==(kIOMapAnywhere|(map->pa==poolPA?kIOMapCopybackCache:kIOMapInhibitCache)));
    return map;
}
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *p,uint32_t *v,uint64_t *e){
    ++reads;if(p==fault){*e=1;return false;} *v=*p;return true;
}
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *p,uint32_t v,uint64_t *e){
    ++writes;if(p==fault){*e=1;return false;}
    if(p==dbi+0x830/4) *p=*p&~v;
    else if(p==cfg+1 || p==cfg+0x78/4 || p==cfg+0x80/4){
        assert(!(v>>16));*p=(*p&0xffff0000)|v;
    } else *p=v;
    return true;
}
extern "C" bool yoga_halting(){return halting;}
extern "C" bool yoga_wifi_reserved(uint64_t *pa,uint64_t *len){*pa=reservePA;*len=reserveLen;return true;}
extern "C" uint32_t yoga_wireless_mask(){return 7;}
extern "C" const uint8_t *yoga_wireless_blob(const char *,size_t *n){*n=1;return pool;}
void endpoint() {
    clocks[1]=1u<<31;dbi[0x80/4]=1u<<29;
    auto *r=atu+0x400/4;
    r[0]=4;r[1]=1u<<31;r[2]=kCfgPhys;r[4]=kCfgPhys+4095;r[5]=0x1000000;
    cfg[0]=0x110717cb;cfg[1]=0x100000;cfg[2]=0x02800001;cfg[4]=barPA|4;
    cfg[0x2c/4]=0xe0e917aa;cfg[0x34/4]=0x40;cfg[0x40/4]=0x5001;
    cfg[0x50/4]=0x000a7005;cfg[0x70/4]=0x20010;cfg[0x78/4]=0xa5a53042;
}
void denied(){
    const auto r=reads,w=writes;
    uint32_t v=0,lo=0,hi=0,data=0;
    assert(bCfgRead(0,4,&v) && bCfgWrite(0x78,2,0x2042));
    assert(!bMapPhys(barPA,1) && bMsiTarget(&lo,&hi,&data));
    if(!owned || failedAccess())msiIrq(nullptr);
    assert(r==reads && w==writes);
}
int main(int argc,char **argv){
    assert(argc==2);
    const int c=atoi(argv[1]);
    endpoint();
    denied();
    if(c==17)reservePA=0x100000000ULL;
    if(c==18)reservePA=poolPA+4096;
    if(c==19)reserveLen=48u<<20;
    if(c>=17 && c<=19){assert(!poolInit() && !writes && !reads);return 0;}
    assert(poolInit());
    if(c==1)clocks[1]=0;
    if(c==2)dbi[0x80/4]=0;
    if(c==3)cfg[0]^=1;
    if(c==4)cfg[0x50/4]|=0x10000;
    if(c==5)cfg[4]=0x78000000;
    if(c==6)atu[1]=1u<<31;
    if(c==7)fault=cfg+2;
    if(c==8)halting=true;
    if(c==9)atu[0x400/4+5]=0x2000000;
    if(c==10){atu[1]=1u<<31;atu[2]=atu[5]=kMemWinBase;atu[4]=kMemWinLimit;}
    if(c==20)cfg[1]|=4;                  // firmware still bus-mastering
    if(c==21)dbi[0x828/4]=2;             // active unmasked MSI
    if(c==22)cfg[0x50/4]=0x00067005;      // eight vectors only
    if(c==23)cfg[4]=0x7c500004;           // misaligned 2 MiB BAR
    if(c==24)cfg[0x2c/4]^=1;              // different subsystem
    if(c==25)cfg[0x50/4]|=0x800000;       // 64-bit MSI
    if(c==26){dbi[0x820/4]=0x345000;dbi[0x828/4]=2;dbi[0x82c/4]=2;}
    if((c>=1 && c<=9) || (c>=20 && c<=24)){
        const unsigned error[]={0,3,4,6,7,8,15,6,10,4,0,0,0,0,0,0,0,0,0,0,7,7,7,8,6};
        assert(!hwSetup() && !writes && !owned && counts[1]==error[c]);
        disarm();denied();assert(!writes);
        return 0;
    }
    if(c==27){
        fault=dbi+0x820/4;
        assert(!hwSetup() && counts[1]==7 && failedAccess() && !writes);
        denied();return 0;
    }
    assert(hwSetup() && owned && (cfg[1]&6)==6 && (cfg[1]>>16)==16);
    assert(gMsiAddr && dbi[0x820/4]==gMsiAddr && openedMem==(c!=10));
    uint32_t lo=0,hi=1,data=1,value=0;
    assert(!bMsiTarget(&lo,&hi,&data) && lo==gMsiAddr && !hi && !data);
    assert(!bCfgRead(int(0x80000008u),2,&value) && value==0x3042);
    assert(!bCfgWrite(int(0x80000008u),2,0x2042) && cfg[0x78/4]==0xa5a52042);
    assert(!bCfgWrite(0x54,4,lo) && !bCfgWrite(0x58,4,0));
    if(c==25)assert(!bCfgWrite(0x5c,4,0));
    assert(!bCfgWrite(0x50,4,cfg[0x50/4]|0x410000));
    const auto before=writes;
    assert(bCfgWrite(4,2,6) && bCfgWrite(0x10,4,0) && bCfgWrite(0x54,4,lo+4096));
    assert(bCfgWrite(0x58,4,1) && bCfgWrite(0x5c,4,1) && bCfgWrite(0x108,4,0));
    if(c!=25)assert(bCfgWrite(0x5c,4,0));
    assert(bCfgWrite(0x50,4,0x006b7005)); // 64 requested, 32 available
    assert(writes==before && bCfgRead(-1,4,&value));
    assert(bMapPhys(barPA,kBarLen)==bar && bMapPhys(barPA+kBarLen-1,1)==bar+kBarLen-1);
    assert(!bMapPhys(barPA-1,1) && !bMapPhys(barPA+1,kBarLen) && !bMapPhys(barPA,0));
    const uint8_t *blob=nullptr;size_t n=0;
    assert(!pFwGet("ath12k/hw2.0/amss.bin",&blob,&n) && blob==pool);
    assert(pFwGet("unrelated.bin",&blob,&n)!=0);
    halting=true;denied();halting=false;
    dbi[0x830/4]=0x104;
    msiIrq(nullptr);
    uint32_t snapshot[10]{};yoga_wifi_sample(snapshot);
    assert(!dbi[0x830/4] && gMsiPending==0x104 && snapshot[9]==1 && snapshot[2]==7);
    if(c==0){
        gMsiIrqEmpty=100000;gMsiAttached=true;
        msiIrq(nullptr);
        assert(!gMsiAttached && gMsiStormFallback && !dbi[0x828/4]);
    }
    if(c==28 || c==29){
        fault=cfg+0x78/4;
        if(c==28)assert(bCfgRead(0x78,2,&value));
        else assert(bCfgWrite(0x78,2,0x2042));
        assert(failedAccess());denied();
        const unsigned w=writes;disarm();assert(!owned && writes==w);
        return 0;
    }
    uint64_t bus=0;
    auto *vec=static_cast<uint64_t *>(pDmaAlloc(64,&bus));
    assert(vec && bus && pDmaMap(vec,64,0)==bus);
    assert(!pDmaMap(pool+sizeof(pool)-1,2,0) && !pDmaMap(vec,SIZE_MAX,0) && !pDmaAlloc(SIZE_MAX,nullptr));
    vec[0]=poolPA+8192;vec[1]=4096;
    nw_board_bhie(vec,bus,16);
    if((c>=11 && c<=14) || c==30 || c==31){
        if(c==11)vec[0]=poolPA-1;
        if(c==12)vec[1]=UINT64_MAX;
        if(c==30)vec[1]=0;
        try {nw_board_bhie(vec,bus+(c==13),c==14?15:c==31?0:16);assert(false);}
        catch(Parked){assert(counts[1]==17 && !owned && !(cfg[1]&4));denied();}
        return 0;
    }
    if(c==15 || c==16){
        if(c==15)dbi[0x80/4]=0;
        else fault=dbi+0x80/4;
        try {linkWatch("fixture");assert(false);}
        catch(Parked){assert(counts[1]==18 && counts[0]==9 && !owned);denied();}
        return 0;
    }
    pDmaFree(64,vec,bus);
    disarm();assert(!owned && !(cfg[1]&6) && !(cfg[0x50/4]&0x10000));
    assert(bool(atu[1]>>31)==(c==10));
    for(unsigned i=0;i<4;i++) assert(dbi[0x820/4+i]==oldMsi[i]);
    const auto last=writes;disarm();assert(writes==last);denied();
}
'''


def arm64e(work, flags, ath):
    # Keep all donor and ABI headers. No host libc or Mach SDK is used for
    # this object check. Link-time XNU imports are checked by the full build.
    shim = work/"shim"
    (shim/"sys").mkdir(parents=True)
    for name in ("stdlib.h", "stdio.h", "strings.h", "string.h", "errno.h", "sys/errno.h", "assert.h"):
        (shim/name).touch()
    (shim/"minimal.h").write_text(r'''
#include <stddef.h>
extern "C" {
void *malloc(size_t);
void *calloc(size_t,size_t);
void free(void *);
void bzero(void *,size_t);
void *memset(void *,int,size_t);
void *memcpy(void *,const void *,size_t);
int memcmp(const void *,const void *,size_t);
size_t strlen(const char *);
int strcmp(const char *,const char *);
int strncmp(const char *,const char *,size_t);
int snprintf(char *,size_t,const char *,...);
}
#define assert(x) do{if(!(x)) __builtin_trap();}while(0)
enum {EACCES=13,EFAULT=14,EINVAL=22,EMSGSIZE=40,ENETDOWN=50,ENOBUFS=55,ENOENT=2,ENOMEM=12,
      ENOPROTOOPT=42,ENXIO=6,EOPNOTSUPP=102,ESTALE=70,ETIMEDOUT=60,EWOULDBLOCK=35,EBUSY=16,EIO=5};
''')
    objects = []
    for name in ("X1EWifi", "X1EApple80211"):
        obj = work/(name+".o")
        subprocess.run([os.environ.get("CLANG", flags[0]), "-target", "arm64e-apple-ios27.0",
                        "-fapple-kext", "-ffreestanding",
                        "-fno-rtti", "-fno-exceptions", "-mgeneral-regs-only", "-DBOARD_FREESTANDING",
                        "-nostdlibinc", "-I", shim, "-include", shim/"minimal.h", *flags[1:],
                        "-O2", "-c", work/(name+".cpp"), "-o", obj], check=True)
        objects.append(obj)
    nm = os.environ.get("NM") or shutil.which("llvm-nm") or shutil.which("llvm-nm-18")
    if not nm and sys.platform=="darwin":
        nm = "nm"
    if not nm:
        raise SystemExit("Apple nm or llvm-nm is required to verify board imports")
    def symbols(option, files):
        result = subprocess.check_output([nm, option, *files], text=True)
        return {line.split()[-1] for line in result.splitlines() if line and not line.endswith(":")}
    have = symbols("-gU", objects)
    need = symbols("-u", objects) - have
    assert {"_yoga_wifi_start","_yoga_wifi_sample","_yoga_wifi_detail","_yoga_wifi_ui","_yoga_wifi_path","_yoga_wifi_link","_yoga_wifi_power_reject","_nw_board_bhie","_nw_board_bhie_quiet",
            "_yoga_wifi_failure","_yoga_wifi_errors","_yoga_wifi_requests","_yoga_wifi_menu","_yoga_wifi_notify",
            "_nw_board_debug_mask_sink","_x1e_a80211_kernel","_x1e_a80211_ioctl"} <= have
    assert not any(s.startswith("_x1e_") for s in need), need
    assert not any(s.startswith(("_yoga_wifi_power", "_yoga_wifi_set_power")) for s in need), need
    ath_objects = sorted((ath.parent/"obj").glob("*.o"))
    if ath_objects:
        missing = {s for s in need if s.startswith(("_nw_", "_ath12k_"))} - symbols("-gU", ath_objects)
        if missing:
            raise SystemExit(f"Ath12kWifi does not export {sorted(missing)}")
        print(f"PASS board Wi-Fi imports resolved against {len(ath_objects)} Ath12k objects")
    print("PASS generated arm64e board and Apple80211 objects with simulated XNU declarations")


def rate_cache(work,ath):
    # Exercise the real adaptation on either a pristine offline fixture or
    # CI's prepared sources. Never edit a caller's checkout.
    tree=work/"radio"
    for rel in ("include/nw_abi.h","src/nw_mainline.h","src/nw_mainline.c","src/nw_wifi.c"):
        dest=tree/rel
        dest.parent.mkdir(exist_ok=True,parents=True)
        shutil.copyfile(ath/rel,dest)
    runpy.run_path(str(BOARD/"board.py"))["prepare_rate_cache"](tree)
    shutil.copyfile(tree/"include/nw_abi.h",work/"nw_abi.h")
    source=(tree/"src/nw_mainline.c").read_text()
    worker=(tree/"src/nw_wifi.c").read_text()
    def body(text, start, end):
        pos=text.index(start)
        return text[pos:text.index(end,pos)+len(end)]
    setter=body(source,'void nw_mainline_rate_update_mcs(', '\n}')
    clear=body(source,'status.tx_rate_100kbps = 0;', 'status.mcs = status.nss = 0;')
    sample=body(worker,'const unsigned indexed =', 'rate ? info.txrate.nss : 0);')
    assert 'char link[128]; nw_wifi_link_state(link, sizeof(link));' in worker
    fixture=r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "nw_abi.h"
#include "radio/src/nw_mainline.h"
typedef uint8_t u8;
static int boundary_lock;
static struct nw_wifi_status status;
static void lx_shared_spin_lock(int *p) {assert(!*p); *p=1;}
static void lx_shared_spin_unlock(int *p) {assert(*p); *p=0;}
#define ether_addr_equal(a,b) (!memcmp(a,b,6))
enum { RATE_INFO_FLAGS_MCS=1, RATE_INFO_FLAGS_VHT_MCS=2, RATE_INFO_FLAGS_HE_MCS=16, RATE_INFO_FLAGS_EHT_MCS=128 };
''' + setter + r'''
static void sample(unsigned flags, unsigned rate, unsigned mcs, uint8_t peer) {
    struct nw_wifi_status state={0};
    state.bssid[0]=peer;
    struct { struct {unsigned flags,mcs,nss;} txrate; } info={{flags,mcs,peer==23 ? 2u : 1u}};
''' + sample + r'''
}
int main(void) {
    status.bssid[0]=23;
    status.state=NW_STA_UP;
    for (unsigned f=1;f<=128;f*=2) {
        sample(f,100,9,23);
        assert(!boundary_lock && status.tx_rate_100kbps==100 && status.nss==2);
        assert(status.mcs==((f==1 || f==2 || f==16 || f==128) ? 9 : 0));
    }
    sample(1,200,4,18);
    assert(status.mcs==9 && status.nss==2 && status.tx_rate_100kbps==100);
    sample(1,0,9,23);
    assert(!status.mcs && !status.nss);
    sample(1,100,4,23);
    assert(status.mcs==4);
''' + clear + r'''
    status.state=NW_STA_IDLE;
    sample(1,200,8,23);
    assert(!status.mcs && !status.nss && !status.tx_rate_100kbps && !boundary_lock);
}
'''
    subprocess.run(["clang","-std=c11","-I",work,"-I",ath/"include","-x","c","-",
                    "-o",work/"rates"],input=fixture,text=True,check=True)
    subprocess.run([work/"rates"],check=True)
    print("PASS Ath12k worker cache: indexed rates, non-indexed fallback, stale peer and teardown")


def main():
    cli = argparse.ArgumentParser()
    cli.add_argument("--sql", type=Path, required=True)
    cli.add_argument("--ath", type=Path, required=True)
    args = cli.parse_args()
    with tempfile.TemporaryDirectory(prefix="yoga-wifi-board-") as tmp:
        work = Path(tmp)
        subprocess.run([sys.executable, "-B", BOARD/"board.py", args.sql, work], check=True)
        headers = ("IOKit/IOBufferMemoryDescriptor.h IOKit/IOLib.h IOKit/IOLocks.h IOKit/IOMemoryDescriptor.h "
                   "IOKit/IOService.h kern/clock.h kern/thread.h kern/debug.h machine/machine_routines.h "
                   "libkern/libkern.h mach/kmod.h pexpert/pexpert.h sys/kern_control.h sys/kpi_mbuf.h "
                   "sys/sysctl.h libkern/c++/OSString.h IOKit/IODeviceTreeSupport.h libkern/c++/OSData.h "
                   "kern/task.h libkern/c++/OSSymbol.h libkern/c++/OSIterator.h net/kpi_interface.h "
                   "kern/thread_call.h mach/mach_time.h sys/kern_event.h sys/proc.h")
        for name in headers.split():
            path = work/name
            path.parent.mkdir(exist_ok=True, parents=True)
            path.touch()
        rate_cache(work,args.ath)
        (work/"host.h").write_text(STUBS)
        (work/"test.cpp").write_text(CASES)
        flags = ["clang++", "-std=gnu++17", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function",
                 "-I", work, "-I", BOARD, "-I", args.sql/"tools/stage1-kc/native-wifi",
                 "-I", args.ath/"include", "-include", work/"host.h"]
        for name in ("X1EWifi.cpp", "X1EApple80211.cpp"):
            subprocess.run([*flags, "-fsyntax-only", work/name], check=True)
        arm64e(work, flags, args.ath)
        if platform.machine().lower() not in ("arm64", "aarch64"):
            # Cache maintenance is off for the coherent board. A non-Arm
            # host assembler cannot encode the unused donor instruction.
            path = work/"X1EWifi.cpp"
            path.write_text(path.read_text().replace('__asm__ volatile("dc civac, %0"', '__asm__ volatile(""'))
        subprocess.run(["clang", "-std=c11", "-c", BOARD/"YogaWifiPci.c", "-o", work/"pci.o"], check=True)
        strip = "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"
        subprocess.run([*flags, "-O2", "-fvisibility=hidden", "-ffunction-sections", "-fdata-sections", strip,
                        work/"test.cpp", work/"pci.o", "-o", work/"test"], check=True)
        for case in range(32):
            subprocess.run([work/"test", str(case)], timeout=10, check=True)
        print("PASS generated Wi-Fi and Apple80211 syntax, 32 simulated PCIe4, MSI, DMA and BHIe cases")
        subprocess.run(["clang", "-std=c11", "-I", args.ath/"include", "-c",
                        args.ath/"src/nw_control_wire.c", "-o", work/"wire.o"], check=True)
        subprocess.run([*flags, "-O2", "-fvisibility=hidden", "-ffunction-sections", "-fdata-sections", strip,
                        Path(__file__).with_name("yoga-wifi-station.cpp"), work/"X1EApple80211.cpp",
                        work/"wire.o", work/"pci.o", "-o", work/"station"], check=True)
        subprocess.run([work/"station"], timeout=10, check=True)
        print("PASS generated Apple80211 power, asynchronous station retries and native SCAN protocol")
        subprocess.run([work/"station", "menu"], timeout=10, check=True)
        print("PASS generated KEV, GET11, cached and targeted scans, expiry, association, authorization and OFF")
        subprocess.run([work/"station", "startup", "153"], timeout=10, check=True)
        print("PASS #153 OFF-before-INFO, DRIVER_AVAILABLE, explicit ON, timeouts and matching late results")
        subprocess.run([work/"station", "errors", "snapshot", "156"], timeout=10, check=True)
        subprocess.run([work/"station", "early", "no", "control", "lock"], timeout=10, check=True)
        print("PASS held results, pre-scan GETs, scalar and byte GET 51, prioritized errors, control close status")
        subprocess.run([work/"station", "pre", "scan", "gets", "and", "sets"], timeout=10, check=True)
        print("PASS GET 96/97/115/28/57/353 replies, isolation of ignored and failed SETs, scan hints")
        subprocess.run([work/"station", "160", "airportd", "adoption", "and", "cache", "events"], timeout=10, check=True)
        print("PASS #160 late airportd adoption, KEV 55 and 15 replay, scan publication before solicited KEV 10")
        subprocess.run([work/"station", "161", "GET12", "GET19", "queued", "merge", "reentry", "trace"], timeout=10, check=True)
        print("PASS #161 GET12/19 lock isolation, worker KEV coalescing, re-entry and nested request timing")


if __name__ == "__main__":
    main()
