/* SPDX-License-Identifier: MIT */
#define YOGA_QUP0_HOST_TEST 1

#include <cstdint>
#include <cstring>
#include <cassert>
#include <cstdio>
#include <vector>
#include <map>
#include <string>
#include <utility>
using IOOptionBits=unsigned;
static constexpr IOOptionBits kIOMapAnywhere=1,kIOMapInhibitCache=2,kIOMapReadOnly=4;
struct OSObject {
  virtual ~OSObject()=default;
  unsigned refs=1;
  void retain(){++refs;}
  void release(){assert(refs>1);--refs;}
};
struct OSData: OSObject {
  std::vector<unsigned char> bytes;
  OSData(const void *v, size_t n):bytes((const unsigned char*)v,(const unsigned char*)v+n){}
  auto getLength() const {return bytes.size();}
  const void *getBytesNoCopy() const{return bytes.data();}
};
#define OSDynamicCast(T,p) dynamic_cast<T*>(p)
class IOWorkLoop;
class IOService: public OSObject {
public:
  bool inactive=false, allowOpen=true, ordinary=false;
  IOService *forClient=nullptr,*parent=nullptr;
  std::map<std::string,OSData> props;
  bool isInactive()const{return inactive;}
  IOService *getProvider()const{return parent;}
  bool open(IOService *c,unsigned,void*){if(!allowOpen || forClient)return false;forClient=c;return true;}
  bool isOpen(IOService *c)const{return c ? forClient==c : forClient!=nullptr;}
  void close(IOService *c){assert(forClient==c);forClient=nullptr;}
  unsigned getDeviceMemoryCount()const{return ordinary?1:0;}
  std::map<std::string,OSObject*> objects;
  OSObject *getProperty(const char *k){
    auto o=objects.find(k); if(o!=objects.end()) return o->second;
    auto i=props.find(k);return i==props.end()?nullptr:&i->second;
  }
  OSObject *copyProperty(const char *k){auto *o=getProperty(k);if(o)o->retain();return o;}
  int trigger=1;
  int getInterruptType(int index,int *type) {assert(index==0);*type=trigger;return 0;}
  virtual bool start(IOService*){return true;}
  virtual void stop(IOService*){}
  virtual void free(){}
  virtual IOWorkLoop *getWorkLoop() const {return nullptr;}
  static IOService *getPMRootDomain();
  void setProperty(const char*,unsigned,unsigned){}
  void setProperty(const char*,const OSObject*){}
  template<class T>void put(const char *k,const T &t){props.insert_or_assign(k,OSData(&t,sizeof(t)));}
};
struct IOPlatformDevice: IOService {};
static bool allow=true, pointerOpt=false, allowIrq=true, currentlyOwned=false;
static unsigned mmioReads=0;
static int maps=0, mapsRO=0, mapsRW=0, liveMaps=0, reserves=0,releases=0;
static uint64_t failMap=0, slowGcc=0;
static uint32_t pointerCfg=0,pointerInput=1;
#if defined(YOGA_NATIVE_TRANSPORT_TEST) && defined(YOGA_RELATIVE_EVENT_TRIAL)
struct Gpio67Registers {
    bool board=false, busy=false, revoked=false, masked=true, armFailure=false;
    bool quiet=false, quietFailure=false, releaseFailure=false, clean=false;
    uint32_t revision=0x30000, count=47u|(115u<<8), pdcBank=0x80000103, pdcConfig=8;
    uint32_t cfg=0x60, status=0;
    unsigned claims=0, releases=0, rearms=0, changes=0, acks=0, failWrite=0;
    unsigned bankReads=0, alterBankAt=0;
    // Count checks up to (and including) the first real launch of one
    // make/break. The host does not model the time of GIC transactions.
    unsigned jointChecks=0, denyJointAt=0;
    unsigned jointAtCmd=0, maskedAtCmd=0, readsAtCmd=0;
    bool stickyStatus=false, dropBank=false, raceAck=false, wrongMap=false, failRead=false;
    enum TypeTest { Normal, KeyOnChange, Phantom, IgnoreType, BadTypeReadback, BadRestore,
                    PendingOnRestore, PendingBeforeType, KeyBeforeType, KeyBeforeRestore,
                    WriteFailed, ArmFailed } typeTest=Normal;
    unsigned typeWrites=0, configReads=0, relatchAfterAck=0;
    bool noMorePdc=false, heldLow=false;
    bool separate() const {return (revision>>8)!=0x302;}
    uint32_t pending() const {return separate()?16:32;}
    bool enabled() const {return separate() ? bool(pdcBank&(1u<<24)) : bool(pdcConfig&8u);}
    IOService *client=nullptr;
    void *context=nullptr;
    void (*notify)(void*)=nullptr;
    void signal(bool own=true) {
        assert(client && notify && context && !masked && !revoked);
        if(cfg&16u) status=1;
        if(own) pdcConfig|=pending();
        masked=true;
        notify(context);
    }
};
static Gpio67Registers tlmm;
using IOByteCount=uint64_t;
static constexpr unsigned kIOMapCacheMask=2,kIOMemoryMapperNone=0x100;
static constexpr uintptr_t kernel_task=1;
#endif
struct IOMemoryMap {
  uint64_t address,length;
  unsigned flags;
  IOMemoryMap(uint64_t a,uint64_t b,unsigned f):address(a),length(b),flags(f){++liveMaps;}
  uint64_t getVirtualAddress()const{return address;}
  uint64_t getLength()const{return length;}
#if defined(YOGA_NATIVE_TRANSPORT_TEST) && defined(YOGA_RELATIVE_EVENT_TRIAL)
  unsigned getMapOptions()const{return flags;}
  uintptr_t getAddressTask()const{return kernel_task;}
  uint64_t getPhysicalSegment(unsigned offset,IOByteCount *span,unsigned mapper)const {
      assert(!offset && mapper==kIOMemoryMapperNone);
      *span=length;
      return (tlmm.wrongMap && address==0xb220000 && !(flags&kIOMapReadOnly))?address+4096:address;
  }
#endif
  void release(){--liveMaps;delete this;}
};
struct IODeviceMemory {
  static IODeviceMemory* withRange(uint64_t a,uint64_t s){assert(currentlyOwned);return new IODeviceMemory{a,s};}
  uint64_t a,s;
  IOMemoryMap *map(IOOptionBits f){
    assert(currentlyOwned);
    bool pdcWrite=false, pdcView=false;
#if defined(YOGA_NATIVE_TRANSPORT_TEST) && defined(YOGA_RELATIVE_EVENT_TRIAL)
    pdcWrite=tlmm.board && tlmm.client && a==0xb220000 && s==4096 && !(f&kIOMapReadOnly);
    pdcView=tlmm.board && (a==0xb220000 || a==0xb221000) && s==4096 && (f&kIOMapReadOnly);
#endif
    assert(a==0xb80000 || a==0xf143000 || a==0x142000 || a==0xf103000 || pdcView || pdcWrite);
    ++maps;
    if(f&kIOMapReadOnly) ++mapsRO;
    else {assert(a==0xb80000 || pdcWrite);++mapsRW;}
    return a==failMap?nullptr:new IOMemoryMap(a,s,f);
  }
  void release(){delete this;}
};
static bool PE_parse_boot_argn(const char*k,void *v,unsigned s) {
  assert(s==4 && (!strcmp(k,"ykb") || !strcmp(k,"ytp")));
  const bool selected=(!strcmp(k,"ykb")?allow:pointerOpt);
  *(unsigned*)v=selected?1:0;
  return selected;
}
#ifdef YOGA_NATIVE_TRANSPORT_TEST
extern "C" {
void fixture_reset();
void fixture_compact_keyboard();
void fixture_ptp(const char *);
void fixture_ptp_verify(unsigned,unsigned,unsigned);
void fixture_contacts(unsigned,unsigned,unsigned,unsigned,unsigned);
void fixture_controls();
void fixture_led(unsigned,unsigned);
void fixture_reset_marker(int);
void fixture_enqueue_empty(int);
void fixture_snapshot(unsigned);
void fixture_queue(int,int);
void fixture_mouse_move(uint8_t);
uint32_t fixture_line(int);
uint32_t fixture_read(uint32_t);
void fixture_write(uint32_t,uint32_t);
uint64_t fixture_now();
void fixture_delay(unsigned);
}
static bool transientKey=false;
static bool withdrawAfterSend=false;
// Limit the GPIO assertion to a number of modeled MMIO reads following
// the first level sample. This bounds work, not time on real hardware.
static unsigned pulseLimit=0,pulseStart=0,pulseToCommand=0,queueAtSample=0;
static unsigned nextPulseAt=0,nextPulseDelay=0;
static unsigned pulsePeriod=0;
static unsigned pulseAge() {
  const auto age=mmioReads-pulseStart;
  return pulsePeriod?age%pulsePeriod:age;
}
static bool sim=false,refusedProbe=false,hideAck=false;
static unsigned waitedUs=0;
static unsigned failCommand=0,probeCommands=0;
enum class Fault { None, Drop, PostArm, Read, Clock, Lease, Command, WaitLease, WaitOverrun };
static unsigned waitFaultReads=0,waitFaultWrites=0,waitFaultUs=0;
static Fault fault=Fault::None;
static bool armed=false;
static IOService *testNub=nullptr;
static unsigned writes=0, keys=0, pointers=0, stops=0, maskedChecks=0;
// Measure just the release poll. Each modeled access needs a fresh lease,
// and the first refusal must be the last access, even during teardown.
static struct ReleaseSweep {
  bool active=false, blocked=false;
  unsigned failCheck=0, failRead=0, previousCheck=0, publishedAtFailure=0;
  void beforeAccess() {
    if(!active) return;
    assert(!blocked && maskedChecks>previousCheck);
    previousCheck=maskedChecks;
  }
  bool refuse() {
    assert(active && !blocked);
    publishedAtFailure=keys;
    blocked=true;
    return false;
  }
} sweep;
#endif
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *v,uint32_t *out,uint64_t*){
  assert(currentlyOwned);
  ++mmioReads;assert(mmioReads<2000000);
#ifdef YOGA_NATIVE_TRANSPORT_TEST
  if(sim) {
    sweep.beforeAccess();
    if(sweep.active && mmioReads==sweep.failRead) return sweep.refuse();
    assert(!refusedProbe);
    const auto addr=reinterpret_cast<uint64_t>(v);
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
    if(tlmm.board) {
        if((addr>=0xb220000 && addr<0xb222000) || addr==0xf143008 || addr==0xf14300c)
            assert(!tlmm.noMorePdc);
        switch(addr) {
        case 0xb221000:*out=tlmm.revision;return true;
        case 0xb22100c:*out=tlmm.count;return true;
        case 0xb220270:
            if(tlmm.acks && tlmm.relatchAfterAck && !--tlmm.relatchAfterAck) {
                assert(tlmm.masked && !(tlmm.pdcConfig&tlmm.pending()) && fixture_line(0));
                tlmm.pdcConfig|=tlmm.pending();
            }
            if(++tlmm.configReads==3) {
                if(tlmm.typeTest==Gpio67Registers::PendingBeforeType)
                    tlmm.pdcConfig|=tlmm.pending();
                if(tlmm.typeTest==Gpio67Registers::KeyBeforeType) fixture_queue(1,0);
            }
            *out=tlmm.pdcConfig;
            if(tlmm.typeWrites && tlmm.typeTest==Gpio67Registers::BadTypeReadback) {
                tlmm.noMorePdc=true;return false;
            }
            return !tlmm.failRead;
        case 0xb220018:
            assert(tlmm.separate());
            if(++tlmm.bankReads==tlmm.alterBankAt) tlmm.pdcBank^=1u<<10;
            *out=tlmm.pdcBank;return true;
        case 0xf143008:*out=tlmm.cfg;return true;
        case 0xf14300c:*out=tlmm.status;return true;
        }
        if(addr==0xf143004 && tlmm.heldLow) {*out=0;return true;}
    }
#endif
    if(addr==0xf103004 || addr==0xf143004) {
      if(armed && fault==Fault::Drop) {*out=1;return true;}
      if(armed && fault==Fault::PostArm) return false; // unreadable, not deasserted
      if(transientKey && addr==0xf143004) {transientKey=false;*out=0;return true;}
      if(addr==0xf143004 && queueAtSample && !--queueAtSample) fixture_queue(0,0);
      if(addr==0xf143004 && pulseLimit && !fixture_line(0)) {
        if(!pulseStart) pulseStart=mmioReads;
        if(mmioReads-pulseStart>=pulseLimit && nextPulseAt && !--nextPulseAt) {
          if(nextPulseDelay) fixture_delay(nextPulseDelay);
          pulseStart=mmioReads;
        }
        *out=pulseAge()>=pulseLimit;
        return true;
      }
      if(hideAck && addr==0xf143004) {*out=1;return true;}
      *out=fixture_line(addr==0xf103004);return true;
    }
    if(addr>=0xb80000 && addr<0xb84000 && addr!=0xb8007c) {
      if(armed && fault==Fault::Read) return false;
      *out=fixture_read(addr-0xb80000);return true;
    }
  }
#endif
  switch(reinterpret_cast<uint64_t>(v)){
   case 0xf103000: *out=pointerCfg;return true;
   case 0xf103004: *out=pointerInput;return true;
   case 0x142004: *out=slowGcc;return true;
   case 0x142024: *out=1;return true;
   case 0xb80048: *out=0x21;return true;
   case 0xb80278: *out=0x00702818;return true;
   case 0x142010: case 0x14202c: case 0xb8007c: case 0xf143000: case 0xf143004: *out=0;return true;
   default: return false;
  }
}
/* SPDX-License-Identifier: MIT */


#include "YogaQup0ResourceClaim.h"
#ifdef YOGA_NATIVE_TRANSPORT_TEST
#include "YogaQup0KeyboardNative.h"
#include "YogaKeyboardReport.h"
#endif
using yoga::keylease::ResourceClaim;
using yoga::keylease::Acquire;
static bool reserve(void*, IOService*c,uint32_t n) { 
  assert(n==405 && c->getProvider()->isOpen(c));
  ++reserves;
  return currentlyOwned=allowIrq;
}
static bool owns(void*,IOService*,uint32_t n) {assert(n==405);return currentlyOwned;}
static void release(void*,IOService*c,uint32_t n) {
  assert(n==405 && currentlyOwned && !liveMaps && c->getProvider()->isOpen(c));
  currentlyOwned=false;++releases;
}
#ifdef YOGA_NATIVE_TRANSPORT_TEST
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *p,uint32_t v,uint64_t*) {
  const auto addr=reinterpret_cast<uint64_t>(p);
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
  if(tlmm.board && (addr==0xb220010 || addr==0xb220270)) {
    assert(currentlyOwned && tlmm.client && !tlmm.revoked && !tlmm.busy && tlmm.masked &&
           !tlmm.noMorePdc);
    if(++tlmm.changes==tlmm.failWrite) {tlmm.noMorePdc=true;return false;}
    if(addr==0xb220010) {
       assert(tlmm.separate() && (v^tlmm.pdcBank)==(1u<<24) && !(tlmm.pdcConfig&7));
       if(!tlmm.dropBank) tlmm.pdcBank=v;
    } else {
       const auto sts=tlmm.pending();
       if((tlmm.pdcConfig^v)&7) {
           assert(!tlmm.enabled() && !(tlmm.pdcConfig&sts) && fixture_line(0));
           assert(!((tlmm.pdcConfig^v)&~7u)); // Type only, child and parent disabled.
           ++tlmm.typeWrites;
           if(tlmm.quiet) {
               assert(tlmm.typeWrites==2 && (v&7));
               if(tlmm.typeTest==Gpio67Registers::BadRestore) {
                   tlmm.noMorePdc=true;return false;
               }
               if(tlmm.typeTest==Gpio67Registers::PendingOnRestore) v|=sts;
           } else {
               assert(tlmm.typeWrites==1 && !(v&7));
               if(tlmm.typeTest==Gpio67Registers::IgnoreType) return true;
               if(tlmm.typeTest==Gpio67Registers::KeyOnChange) fixture_queue(1,0);
               if(tlmm.typeTest==Gpio67Registers::KeyOnChange ||
                  tlmm.typeTest==Gpio67Registers::Phantom) v|=sts;
           }
       } else assert(!(v&~(tlmm.separate()?0x18u:0x38u)));
       if((tlmm.pdcConfig&sts) && !(v&sts)) {
           assert(fixture_line(0));
           if(tlmm.stickyStatus) v|=sts;
           if(tlmm.raceAck) {tlmm.raceAck=false;fixture_queue(0,0);v|=sts;}
           ++tlmm.acks;
       }
       tlmm.pdcConfig=v;
    }
    return true;
  }
#endif
  assert(sim && currentlyOwned && addr>=0xb80000 && addr<0xb84000);
  assert(!refusedProbe);
  sweep.beforeAccess();
  ++writes;
  const auto off=addr-0xb80000;
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
  if(tlmm.board && off==GENI_M_CMD0 && !tlmm.readsAtCmd) {
    tlmm.jointAtCmd=tlmm.jointChecks;
    tlmm.maskedAtCmd=maskedChecks;
    tlmm.readsAtCmd=mmioReads;
  }
#endif
  if(off==GENI_M_CMD0 && pulseLimit) {
    assert(pulseStart && pulseAge()<pulseLimit);
    pulseToCommand=pulseAge();
    pulseLimit=0;
  }
  if(off==GENI_M_CMD0 && failCommand && ++probeCommands==failCommand) {
    refusedProbe=true;
    return false;
  }
  if(off==GENI_M_CMD0 && armed) {
    if(fault==Fault::Command) return false;
    assert(fault==Fault::WaitLease || fault==Fault::WaitOverrun);
  }
  fixture_write(off,v);
  if(off==GENI_I2C_RX_TRANS_LEN && fault!=Fault::None) {
    armed=true;
    if(fault==Fault::Clock) slowGcc=0x80000000;
    if(fault==Fault::Lease) testNub->inactive=true;
  }
  return true;
}
void IODelay(unsigned us) {
  assert(us && us<=100 && currentlyOwned && !sweep.blocked);
  waitedUs+=us;
  fixture_delay(us);
  if(armed && (fault==Fault::WaitLease || fault==Fault::WaitOverrun)) {
    assert(!waitFaultUs && us==100);
    waitFaultReads=mmioReads;waitFaultWrites=writes;waitFaultUs=waitedUs;
    if(fault==Fault::WaitLease) testNub->inactive=true;
    else fixture_delay(350000);
  }
}
uint64_t mach_absolute_time() {return fixture_now();}
void absolutetime_to_nanoseconds(uint64_t t,uint64_t *ns) {*ns=t;}
static int domain;
void *armcpu_yoga_kbd_irq_domain() {return &domain;}
bool armcpu_yoga_kbd_irq_reserve(void*d,IOService*c,uint32_t n){return reserve(d,c,n);}
bool armcpu_yoga_kbd_irq_owned(void*d,IOService*c,uint32_t n){
  ++maskedChecks;
  if(sweep.blocked) return false;
  if(sweep.active && maskedChecks==sweep.failCheck) return sweep.refuse();
  return owns(d,c,n);
}
void armcpu_yoga_kbd_irq_release(void*d,IOService*c,uint32_t n){release(d,c,n);}
IOService *yoga_native_keyboard_start(IOService *p,const yoga_input_session *s) {
  assert(s->prepared && s->route.keyboard_ready);return p;
}
static bool rejectKeyReport;
bool yoga_native_keyboard_deliver(IOService*,const yoga_input_session *s) {
  if(rejectKeyReport) return false;
  uint8_t snapshot[8];
  assert(yoga_native_keyboard_report(s,snapshot));
  for(unsigned i=0;i<8;++i) assert(snapshot[i]==(i==2 && keys%2==0?0x2b:0));
#ifdef YOGA_NATIVE_TRANSPORT_TEST
  if(withdrawAfterSend && !keys) transientKey=true;
#endif
  ++keys;return true;
}
void yoga_native_keyboard_stop(IOService*) {++stops;}
#ifdef YOGA_RELATIVE_EVENT_TRIAL
constexpr bool paired=true;
static int queueAfterPointer=-1;
static uint32_t fixedMoves=0, fixedButtons=0, fixedScroll=0, fixedEnd=0, unbuttonedMoves=0;
static uint32_t fixedBegin=0, fixedUpdate=0;
static int32_t lastVertical=0, lastHorizontal=0;
bool yoga_event_gesture(void *p,const yoga_precision_event *v) {
  assert(p && v);
  if(v->phase) {
    if(v->phase==HID_PTP_SCROLL_PHASE_BEGAN) ++fixedBegin;
    if(v->phase==HID_PTP_SCROLL_PHASE_CHANGED) ++fixedUpdate;
    if(v->phase==HID_PTP_SCROLL_PHASE_ENDED) ++fixedEnd;
    if(v->x || v->y) {
        ++fixedScroll;
        lastVertical=v->x;lastHorizontal=v->y;
    }
  } else {
    fixedButtons=v->buttons;
    if(v->x || v->y) ++fixedMoves;
  }
  return true;
}
void *yoga_event_pointer_start(void *p,const yoga_input_session *s) {
  assert(s->prepared && s->route.pointer_ready);return p;
}
bool yoga_event_pointer_deliver(void*,const yoga_legacy_pointer_report *r) {
  if(queueAfterPointer>=0) {
    fixture_queue(queueAfterPointer,0);
    queueAfterPointer=-1;
  }
  if(unbuttonedMoves) {
    assert(!r->bytes[0] && r->bytes[1]==4 && !r->bytes[2] && !r->bytes[3]);
    --unbuttonedMoves;++pointers;return true;
  }
  const bool down=(pointers%2)==0;
  assert(r->bytes[0]==down && r->bytes[1]==(down?5:0) &&
         r->bytes[2]==(down?0xf9:0) && !r->bytes[3]);
  ++pointers;return true;
}
void yoga_event_pointer_stop(void*) {++stops;}

#include "yoga-keyboard-irq-model.h"

static void sweepRelease(const IOPlatformDevice &board) {
  // Recreate the paired controller, client and reservation for every trial.
  // A quarantined board cannot legally be reused by another owner.
  auto run=[&](unsigned failCheck,unsigned failRead,bool shortPulse) {
    assert(!liveMaps);
    IOPlatformDevice nub=board;
    IOService client;client.parent=&nub;
    currentlyOwned=false;
    sweep={};
    pulseStart=pulseLimit=nextPulseAt=0;
    keys=pointers=stops=mmioReads=0;
    fixture_reset();
    yoga::keylease::NativeKeyboardTransport live;
    unsigned wait=0;
    assert(live.startSerialized(&nub,&client)==YOGA_SNAP_OK && live.usePointer);
    assert(live.initializeKeys(wait,true)==YOGA_SNAP_OK && !wait);
    fixture_queue(1,0);
    fixture_delay(1000);
    assert(live.pollSerialized()==YOGA_INPUT_FRAME && keys==1 &&
           yoga_key_held(&live.worker.input.route.keys));
    fixture_queue(0,0);
    fixture_delay(1000);
    maskedChecks=mmioReads=0;
    if(shortPulse) {pulseLimit=8;nextPulseAt=4;}
    sweep.active=true;
    sweep.failCheck=failCheck;
    sweep.failRead=failRead;
    const auto result=live.pollSerialized();
    const auto checks=maskedChecks,reads=mmioReads;
    assert(!live.queries && !pointers);
    if(!failCheck && !failRead) {
      assert(result==YOGA_INPUT_FRAME && keys==2 && !sweep.blocked);
      assert(live.resampled==shortPulse && live.reacquired==shortPulse && !nextPulseAt);
      assert(!yoga_key_held(&live.worker.input.route.keys) && checks && reads);
      sweep.active=false;
      live.stopSerialized();
      assert(!currentlyOwned && !nub.isOpen(&client));
    } else {
      assert(sweep.blocked && result==YOGA_INPUT_RETIRED && live.retired);
      assert(live.resource.quarantined && currentlyOwned && nub.isOpen(&client));
      assert(live.pollSerialized()==YOGA_INPUT_RETIRED);
      live.stopSerialized();
      // A late refusal can be after a valid break was already published.
      assert(keys==sweep.publishedAtFailure && !pointers);
      assert(maskedChecks==checks && mmioReads==reads);
    }
    assert(!liveMaps && stops==2);
    return std::make_pair(checks,reads);
  };
  for(bool shortPulse : {false,true}) {
    const auto [checks,reads]=run(0,0,shortPulse);
    for(unsigned i=1;i<=checks;++i) run(i,0,shortPulse);
    for(unsigned i=1;i<=reads;++i) run(0,i,shortPulse);
    printf("PASS %srelease sweep: %u owner checks + %u MMIO reads = %u refusals, no subsequent access\n",
           shortPulse?"reasserted ":"physical ",checks,reads,checks+reads);
  }
}
#else
constexpr bool paired=false;
#endif
#endif
#ifdef YOGA_NATIVE_TRANSPORT_TEST
int main(int argc,char **argv) {
#else
int main() {
#endif
 IOPlatformDevice nub;
 IOService client;client.parent=&nub;
 auto bind=[&]{
  nub.put("compatible","lenovo,yoga-slim7x-qup0-se0");
  uint32_t irq[3]={0,373,4};nub.put("interrupts",irq);
  uint64_t mmio[4]={0xb80000,0x4000,0xf143000,0x1000};nub.put("yoga-kbd-mmio",mmio);
  nub.put("qup-protocol",3u);nub.put("hid-keyboard-address",0x3au);nub.put("hid-descriptor-register",1u);
  nub.put("hid-attention-gpio",67u);nub.put("ownership-policy-version",2u);
 };
 bind();
 yoga::keylease::IrqDomain d{&nub,reserve,owns,release};
 ResourceClaim claim;
 allow=false;assert(claim.acquireReadOnly(&nub,&client,d)==Acquire::Disabled&&!maps&&!reserves);
 allow=true;nub.put("ownership-policy-version",1u);
 assert(claim.acquireReadOnly(&nub,&client,d)==Acquire::WrongNub&&!maps&&!reserves);bind();
 nub.put("reg",1u);assert(claim.acquireReadOnly(&nub,&client,d)==Acquire::WrongNub&&!maps&&!reserves);
 nub.props.erase("reg");nub.ordinary=true;
 assert(claim.acquireReadOnly(&nub,&client,d)==Acquire::WrongNub&&!maps&&!reserves);
 nub.ordinary=false;uint64_t bad[4]={0xb84000,0x4000,0xf143000,0x1000};nub.put("yoga-kbd-mmio",bad);
 assert(claim.acquireReadOnly(&nub,&client,d)==Acquire::WrongNub&&!maps&&!reserves);bind();
 assert(!claim.mapEngineForWrite()&&!maps&&!reserves);
 nub.allowOpen=false;assert(claim.acquireReadOnly(&nub,&client,d)==Acquire::OpenBusy&&!maps&&!reserves);
 nub.allowOpen=true;allowIrq=false;assert(claim.acquireReadOnly(&nub,&client,d)==Acquire::IrqUnavailable&&!maps&&reserves==1&&!nub.isOpen(&client));
 allowIrq=true;failMap=0xf143000;assert(claim.acquireReadOnly(&nub,&client,d)==Acquire::MapUnavailable&&!liveMaps&&releases==1&&!nub.isOpen(&client));
 failMap=0;slowGcc=0x80000000;assert(claim.acquireReadOnly(&nub,&client,d)==Acquire::ClockUnverified&&!liveMaps&&releases==2&&!nub.isOpen(&client));
 const int readOnlyBefore=mapsRO;
 slowGcc=0;
 assert(claim.acquireReadOnly(&nub,&client,d)==Acquire::ReadyReadOnly &&
        liveMaps==3 && mapsRO==readOnlyBefore+3 && mapsRW==0);
 assert(claim.attentionLevel()==1);
 const int pointerRo=mapsRO, pointerReservations=reserves;
 const uint64_t pointerMmio[]={0xf103000,0x1000};
 const uint32_t pointerIdent[]={0x2c,0x20,3};
 nub.put("yoga-legacy-pointer-gpio-ro",pointerMmio);
 assert(!claim.mapLegacyPointerAttention() && mapsRO==pointerRo);
 pointerOpt=true;
 assert(!claim.mapLegacyPointerAttention() && mapsRO==pointerRo);
 const uint32_t swapped[]={0x3a,0x20,3};
 nub.put("yoga-legacy-pointer-hid",swapped);
 assert(!claim.mapLegacyPointerAttention() && mapsRO==pointerRo);
 nub.put("yoga-legacy-pointer-hid",pointerIdent);
 const uint64_t overbroad[]={0xf103000,0x2000};
 nub.put("yoga-legacy-pointer-gpio-ro",overbroad);
 assert(!claim.mapLegacyPointerAttention() && mapsRO==pointerRo);
 nub.put("yoga-legacy-pointer-gpio-ro",pointerMmio);
 pointerCfg=1u<<9;
 assert(!claim.mapLegacyPointerAttention() && mapsRO==pointerRo+1 && liveMaps==3 && mapsRW==0);
 pointerCfg=0;
 assert(claim.mapLegacyPointerAttention() && mapsRO==pointerRo+2 && liveMaps==4 && mapsRW==0);
 assert(reserves==pointerReservations && !claim.mapLegacyPointerAttention());
 assert(claim.pointerAttentionLevel()==0 && claim.attentionLevel()==1);
 pointerInput=0;
 assert(claim.pointerAttentionLevel()==1);
 uint32_t irrelevant=0;
 assert(!claim.cpuRead(0xf103004,irrelevant) && !claim.cpuRead(0xf103008,irrelevant));
 nub.put("yoga-legacy-pointer-hid",swapped);
 assert(claim.pointerAttentionLevel()==-1 && claim.attentionLevel()==1);
 nub.put("yoga-legacy-pointer-hid",pointerIdent);
 auto *view=claim.mapEngineForWrite();assert(view&&view->getLength()==0x4000&&mapsRW==1);
 view->release();claim.releaseReadOnly();assert(!liveMaps&&releases==3&&!nub.isOpen(&client)&&!currentlyOwned);
 assert(!claim.mapEngineForWrite()&&mapsRW==1);
 assert(claim.pointerAttentionLevel()==-1);
#ifdef YOGA_NATIVE_TRANSPORT_TEST
 sim=true;
 fixture_reset();
#ifdef YOGA_RELATIVE_EVENT_TRIAL
 const bool modeCase=argc==2 && !strncmp(argv[1],"mode-",5);
 if(modeCase) fixture_ptp(argv[1]+5);
 if(argc==2 && !strcmp(argv[1],"sync-burst")) fixture_compact_keyboard();
#endif
 pointerOpt=paired;
#ifdef YOGA_RELATIVE_EVENT_TRIAL
 if(argc==2 && !strcmp(argv[1],"sweep-release")) {
    exerciseKeyboardIrq(nub);
    exerciseGpio67(nub);
    sweepRelease(nub);
    return 0;
 }
#endif
 yoga::keylease::NativeKeyboardTransport live;
 const auto prior=reserves;
 if(argc==3 && !strcmp(argv[1],"probe")) {
    failCommand=unsigned(argv[2][0]-'0');
    assert(failCommand && failCommand<=(paired?8u:4u));
 }
 const auto status=live.startSerialized(&nub,&client);
 if(failCommand) {
    assert(status==YOGA_SNAP_REFUSED_IO && refusedProbe && probeCommands==failCommand);
    const auto &input=live.currentInput();
    const bool touch=failCommand>4;
    assert(input.attempted && !input.online && input.first_denial==SCOPED_GENI_DENY_WRITE_CALLBACK);
    assert(input.target==(touch?YOGA_SNAP_TOUCHPAD:YOGA_SNAP_KEYBOARD));
    assert(!keys && !pointers && stops==(touch?1u:0u));
    assert(live.retired && live.resource.quarantined && currentlyOwned && !liveMaps);
    assert(live.pollSerialized()==YOGA_INPUT_RETIRED);
    live.stopSerialized();
    for(auto byte:live.descriptor) assert(!byte);
    printf("PASS descriptor command %u endpoint=%u no access after refusal\n",
           failCommand,unsigned(input.target));
    return 0;
 }
 if(status!=YOGA_SNAP_OK)
   fprintf(stderr,"FAIL attach status=%u claim=%u writes=%u denial=%u reason=%u\n",
           unsigned(status),unsigned(live.lastClaim),writes,live.currentInput().first_denial,
           live.currentInput().retire_reason);
 assert(status==YOGA_SNAP_OK && reserves==prior+1 && currentlyOwned);
 // Both 30-byte descriptors and report descriptors require real wire
 // delays. A single 30-byte read includes an address byte at 400 kHz.
 assert(waitedUs>=698u*(paired?2u:1u));
 unsigned startupWait=0;
#ifdef YOGA_RELATIVE_EVENT_TRIAL
 if(argc==2 && !strncmp(argv[1],"sync-",5)) {
    auto test=argv[1]+5;
    assert(live.initializeKeys(startupWait,true)==YOGA_SNAP_OK && !startupWait);
    auto cycle=[&](unsigned us) {fixture_delay(us);return live.pollSerialized();};
    auto &k=live.worker.input;
    if(!strcmp(test,"tail") || !strcmp(test,"tail-fault")) {
        // An earlier low disappeared. The next real input arrives during
        // pointer dispatch. The stale low must not become GET_REPORT credit.
        transientKey=true;
        queueAfterPointer=1;
        fixture_queue(1,2);
        assert(cycle(0)==YOGA_INPUT_FRAME && queueAfterPointer==-1 && keys==1 && pointers==1);
        assert(k.withdrawn==1 && live.beforeLost==1 && live.pair.key_tail_frames==1);
        assert(cycle(500000)==YOGA_INPUT_IDLE && keys==1 && !live.queries);
        queueAfterPointer=0;
        fixture_queue(0,2);
        if(!strcmp(test,"tail-fault")) {
            failCommand=2; // complete touch, then refuse keyboard CMD0
            assert(cycle(0)==YOGA_INPUT_RETIRED && refusedProbe && live.resource.quarantined);
            assert(live.pair.selected==YOGA_SNAP_KEYBOARD && k.first_denial==SCOPED_GENI_DENY_WRITE_CALLBACK);
            const auto reads=mmioReads,stored=writes;
            assert(cycle(0)==YOGA_INPUT_RETIRED && reads==mmioReads && stored==writes);
            assert(keys==1 && pointers==2 && live.pair.key_tail_frames==1);
            puts("PASS pointer completion followed by keyboard refusal, no subsequent access");
            return 0;
        }
        assert(cycle(0)==YOGA_INPUT_FRAME && keys==2 && pointers==2 && live.pair.key_tail_frames==2);
        assert(!yoga_key_held(&k.route.keys) && !live.queryReleased && !live.queries);
        live.stopSerialized();
        puts("PASS make and break arriving during touch, same callback, no stale query");
        return 0;
    }
    if(!strcmp(test,"continuous")) {
        fixture_queue(1,0);
        assert(cycle(0)==YOGA_INPUT_FRAME && keys==1);
        const auto before=writes;
        for(unsigned i=0;i<4300;++i)
            assert(cycle(10000)==YOGA_INPUT_IDLE && keys==1 && !k.withdrawn);
        assert(!live.pair.ready_polls && !live.queries && before==writes &&
               yoga_key_held(&k.route.keys));
        // One real break after a long hold, with no future reassertion.
        // The #130 cold path and its 26-read warm window both miss it.
        pulseLimit=16; pulseStart=0;
        fixture_queue(0,0);
        assert(cycle(1000)==YOGA_INPUT_FRAME && pulseToCommand && !pulseLimit);
        assert(keys==2 && !yoga_key_held(&k.route.keys) && !live.queries);
        const auto cold=mmioReads;
        assert(cycle(1000)==YOGA_INPUT_IDLE && mmioReads-cold==6);
        live.stopSerialized();
        printf("PASS sustained hold 43s, no idle writes, first physical release to CMD0 %u reads\n",pulseToCommand);
        return 0;
    }
    if(!strcmp(test,"sametick")) {
        withdrawAfterSend=true;
        fixture_queue(1,0);
        assert(cycle(0)==YOGA_INPUT_FRAME && keys==1 && k.withdrawn==1 && !live.queries);
        fixture_snapshot(0);
        assert(cycle(200000)==YOGA_INPUT_IDLE && !live.queries && keys==1);
        assert(cycle(60000)==YOGA_INPUT_IDLE && live.queries==1 && live.quietProof && keys==1);
        assert(cycle(50000)==YOGA_INPUT_IDLE && live.queryReleased==1 && keys==2);
        live.stopSerialized();return 0;
    }
    if(!strcmp(test,"budget")) {
        // The 64-byte model takes more than 1.5 ms for two reads. Do not
        // spend an extra two wire times simply because the line stays low.
        for(unsigned i=0;i<4;++i) fixture_queue(!(i&1),0);
        assert(cycle(0)==YOGA_INPUT_FRAME && keys==2 && !fixture_line(0));
        assert(cycle(0)==YOGA_INPUT_FRAME && keys==4 && fixture_line(0));
        live.stopSerialized();
        return 0;
    }
    if(!strcmp(test,"burst")) {
        using namespace yoga::keylease;
        assert(live.lease.irq_quiesced==live.lease.exclusive);
        InputCadence pace;
        assert(pace.delayMs(10000,10020,false,false)==2);
        assert(pace.delayMs(12000,12025,false,true)==1);
        assert(pace.delayMs(19000,19025,false,false)==1);
        assert(pace.delayMs(20000,20025,false,false)==2);
        assert(pace.delayMs(21000,22000,false,false)==1);
        assert(pace.delayMs(23000,23100,true,false)==1);
        assert(pace.delayMs(29000,29100,false,true)==1);
        assert(pace.delayMs(420000,420040,false,false)==1);
        assert(pace.delayMs(423100,423200,false,false)==2);
        // An entirely idle pointer grants two additional keyboard slots.
        for(unsigned i=0;i<6;++i) fixture_queue(!(i&1),0);
        assert(cycle(0)==YOGA_INPUT_FRAME && keys==4 && live.pair.key_published==4);
        assert(cycle(0)==YOGA_INPUT_FRAME && keys==6 && live.pair.key_published==2);
        // If both have a backlog, no more than two key reads before touch.
        for(unsigned i=0;i<4;++i) fixture_queue(!(i&1),i<2?1:0);
        assert(cycle(0)==YOGA_INPUT_FRAME && keys==8 && pointers==1);
        assert(cycle(0)==YOGA_INPUT_FRAME && keys==10 && pointers==2);
        // Split callbacks emulate the previous double-lock path. The new
        // combined callback must reduce GIC leases without losing any
        // controller or GPIO samples, or changing command traffic.
        const auto combined=live.lease.irq_quiesced;
        // Isolate the lease change from native keyboard launch, which
        // requires identical predicates and has a different GPIO count.
        const auto launch=live.lease.launch_keyboard_read;
        live.lease.launch_keyboard_read=nullptr;
        // Compare the same prepared path for both lease callbacks.
        live.pair.ready_polls=256;
        live.lease.irq_quiesced=[](void *p) {return NativeKeyboardTransport::exclusive(p);};
        const auto r0=mmioReads,w0=writes,c0=maskedChecks;
        fixture_queue(1,0);
        assert(cycle(0)==YOGA_INPUT_FRAME && keys==11);
        const auto r1=mmioReads,w1=writes,c1=maskedChecks;
        live.lease.irq_quiesced=combined;
        fixture_queue(0,0);
        assert(cycle(0)==YOGA_INPUT_FRAME && keys==12);
        assert(mmioReads-r1==r1-r0 && writes-w1==w1-w0);
        assert(maskedChecks-c1>0 && maskedChecks-c1<c1-c0);
        live.lease.launch_keyboard_read=launch;
        printf("PASS combined lock checks %u -> %u, same %u reads and %u writes\n",
               c1-c0,maskedChecks-c1,r1-r0,w1-w0);
        const auto w=writes;
        assert(cycle(0)==YOGA_INPUT_IDLE && w==writes && !live.retired);
        assert(!live.pair.ready_polls);
        // Cold admission misses a short pulse before the validated bus
        // is ready. No read command, no writes and no wire delays.
        const auto lost=k.withdrawn, waits=waitedUs;
        pulseLimit=32; pulseStart=0;
        fixture_queue(1,0);
        assert(cycle(0)==YOGA_INPUT_IDLE && keys==12 && k.withdrawn==lost+1);
        assert(pulseStart && mmioReads-pulseStart>=pulseLimit && !fixture_line(0));
        const unsigned coldGap=mmioReads-pulseStart;
        assert(live.pair.ready_polls==8 && writes==w && waitedUs==waits);
        // Independent, equally short reassertion. Check the full make /
        // hold / break lifecycle with no GET_REPORT or timeout release.
        pulseStart=0;
        assert(cycle(1000)==YOGA_INPUT_FRAME && keys==13 && pulseToCommand && !pulseLimit);
        const auto makeGap=pulseToCommand;
        const auto armedWrites=writes, armedWaits=waitedUs,armedReads=mmioReads;
        for(unsigned quiet=0;quiet<16;++quiet)
            assert(cycle(1000)==YOGA_INPUT_IDLE && keys==13 && !live.queries);
        const unsigned quietReads=(mmioReads-armedReads)/16;
        assert(quietReads && quietReads<96 && writes==armedWrites && waitedUs==armedWaits);
        assert(k.withdrawn==lost+1 && k.route.keys.keys[0] && !k.first_denial && !live.retired);
        // A different edge disappears while the board is verifying the
        // live GCC state. The final sample must stop the read, restoring
        // the RX length. Never turn this deassertion into a release.
        const auto restored=k.withdrawn_restored_length;
        pulseStart=pulseToCommand=0; pulseLimit=8;
        fixture_queue(0,0);
        assert(cycle(1000)==YOGA_INPUT_IDLE && keys==13 && !pulseToCommand && !fixture_line(0));
        assert(k.withdrawn_restored_length==restored+1 && waitedUs==armedWaits);
        assert(fixture_read(GENI_I2C_RX_TRANS_LEN)==live.origRx && !k.first_denial);
        const auto withdrawn=live.resampled;
        assert(withdrawn && !live.reacquired);
        // A genuine second edge after the transfer budget is stale. It
        // must not trigger a command, fake an up or prevent rollback.
        pulseStart=0; nextPulseAt=2; nextPulseDelay=420;
        assert(cycle(1000)==YOGA_INPUT_IDLE && !nextPulseAt && !pulseToCommand && keys==13);
        assert(!live.reacquired && live.resampled==withdrawn+1 && waitedUs==armedWaits);
        assert(fixture_read(GENI_I2C_RX_TRANS_LEN)==live.origRx && !k.first_denial);
        nextPulseDelay=0;
        pulseStart=0; pulseLimit=16;
        assert(cycle(1000)==YOGA_INPUT_FRAME && keys==14 && pulseToCommand && !pulseLimit);
        assert(!k.route.keys.keys[0] && !live.queryReleased && !live.pair.ready_polls);
        printf("PASS bounded GPIO pulse cold gap %u, make/break to CMD0 %u/%u, warm quiet %u reads no waits or writes\n",
               coldGap,makeGap,pulseToCommand,quietReads);
        KeyHold held;
        hid_kbd_state state{};
        assert(held.observe(state,5000,YOGA_QUERY_NONE)==0);
        state.keys[0]=state.keys[1]=0x2b;
        state.modifiers=0x21;
        assert(held.observe(state,10000,YOGA_QUERY_NONE)==3);
        assert(held.observe(state,12000,YOGA_QUERY_EMPTY)==(3ull|(2ull<<16)|(2ull<<32)|(1ull<<48)));
        state={};
        assert(held.observe(state,26000,YOGA_QUERY_NONE)==(16ull<<32));
        state.modifiers=255;
        for(unsigned i=0;i<6;++i) state.keys[i]=uint8_t(i+4);
        assert(held.observe(state,45000,YOGA_QUERY_NONE)==(14ull|(16ull<<32)));
        assert(held.observe(state,72045000,YOGA_QUERY_NONE)==(14ull|(65535ull<<16)|(65535ull<<32)));
        live.stopSerialized();
        puts("PASS adaptive cadence, bounded four-frame drain, touch fairness, anonymous hold counters");
        return 0;
    }
    fixture_queue(1,0);
    assert(cycle(0)==YOGA_INPUT_FRAME && keys==1);
    assert(cycle(900000)==YOGA_INPUT_IDLE && !live.queries && keys==1);
    // Model a transient IRQ, inactive by the time the guard checks it.
    transientKey=true;
    assert(cycle(0)!=YOGA_INPUT_RETIRED && k.withdrawn && !live.queries);
    fixture_snapshot((!strcmp(test,"held") || !strcmp(test,"last"))?1:!strcmp(test,"empty")?2:
                     !strcmp(test,"wrong")?3:!strcmp(test,"length")?4:!strcmp(test,"reserved")?5:0);
    if(!strcmp(test,"denied")) {
        failCommand=2;
        assert(cycle(0)==YOGA_INPUT_RETIRED && refusedProbe && live.resource.quarantined);
        assert(cycle(0)==YOGA_INPUT_RETIRED && keys==1);
        return 0;
    }
    assert(cycle(0)==YOGA_INPUT_IDLE && live.queries==1 && keys==1 && !live.keyIO.id);
    assert(cycle(30000)==YOGA_INPUT_IDLE && live.queries==1 && keys==1);
    if(!strcmp(test,"held")) {
        for(unsigned i=0;i<9;++i) assert(cycle(820000)==YOGA_INPUT_IDLE && keys==1);
        assert(live.queryHeld==6 && !live.queryReleased && live.queries==6);
        transientKey=true;
        assert(cycle(0)!=YOGA_INPUT_RETIRED);
        fixture_snapshot(0);
        assert(cycle(100000)==YOGA_INPUT_IDLE && live.queries==6 && keys==1);
        assert(cycle(5000000)==YOGA_INPUT_IDLE && live.queries==7 && keys==1);
        assert(cycle(50000)==YOGA_INPUT_IDLE && live.queries==8 && keys==2);
    } else if(!strcmp(test,"last")) {
        for(unsigned i=0;i<4;++i) assert(cycle(820000)==YOGA_INPUT_IDLE && keys==1);
        fixture_snapshot(0);
        assert(cycle(820000)==YOGA_INPUT_IDLE && live.queries==6 && keys==1);
        assert(cycle(50000)==YOGA_INPUT_IDLE && live.queries==7 && keys==2);
    } else if(!strcmp(test,"empty") || !strcmp(test,"wrong") ||
              !strcmp(test,"length") || !strcmp(test,"reserved")) {
        const auto expected=!strcmp(test,"empty")?YOGA_QUERY_EMPTY:
            !strcmp(test,"length")?YOGA_QUERY_LENGTH:
            !strcmp(test,"wrong")?YOGA_QUERY_ID:YOGA_QUERY_RESERVED;
        assert(live.lastBadReply==expected && !live.quietProof && !live.queryDisabled);
        assert(cycle(1200000)==YOGA_INPUT_IDLE && live.queryInvalid==1 &&
               !live.queryDisabled && live.queries==1 && keys==1);
        transientKey=true;
        assert(cycle(0)==YOGA_INPUT_IDLE && live.queries==1 && !live.queryReleased);
        if(expected==YOGA_QUERY_EMPTY) {
            fixture_snapshot(0);
            assert(cycle(0)==YOGA_INPUT_IDLE && live.queries==2 && live.quietProof && keys==1);
            assert(cycle(50000)==YOGA_INPUT_IDLE && live.queries==3 && live.queryReleased==1 && keys==2);
            // #129: three empty snapshots cannot prove a break. Disabling
            // that optional command must not stop the physical input path.
            fixture_snapshot(2);
            fixture_queue(1,0);
            assert(cycle(1000)==YOGA_INPUT_FRAME && keys==3);
            for(unsigned i=0;i<3;++i) {
                transientKey=true;
                assert(cycle(1100000)==YOGA_INPUT_IDLE && live.queries==3+i);
                assert(cycle(1000)==YOGA_INPUT_IDLE && live.queries==4+i);
                assert(keys==3 && k.route.keys.keys[0] && !live.quietProof);
            }
            assert(live.queryDisabled && !live.retired);
            fixture_queue(0,0);
            assert(cycle(1000)==YOGA_INPUT_FRAME && keys==4 && !k.route.keys.keys[0]);
            assert(live.queryReleased==1 && live.queries==6 && !k.first_denial);
            puts("PASS three empty GET_REPORTs preserve hold and next physical FIFO release");
        } else {
            assert(cycle(0)==YOGA_INPUT_IDLE && live.queryInvalid==2 && !live.quietProof);
            transientKey=true;
            assert(cycle(0)==YOGA_INPUT_IDLE && live.queries==2);
            assert(cycle(900000)==YOGA_INPUT_IDLE && live.queries==2);
            assert(cycle(200000)==YOGA_INPUT_IDLE && live.queries==3 && live.queryDisabled);
            transientKey=true;
            assert(cycle(0)==YOGA_INPUT_IDLE && cycle(2000000)==YOGA_INPUT_IDLE);
            assert(keys==1 && live.queries==3 && !live.queryReleased);
        }
    } else if(!strcmp(test,"interrupted")) {
        assert(live.quietProof && keys==1);
        fixture_snapshot(2);
        assert(cycle(60000)==YOGA_INPUT_IDLE && !live.quietProof && keys==1);
        transientKey=true;
        assert(cycle(0)==YOGA_INPUT_IDLE && live.queries==2);
        fixture_snapshot(0);
        assert(cycle(1200000)==YOGA_INPUT_IDLE && live.quietProof && keys==1);
        assert(cycle(50000)==YOGA_INPUT_IDLE && live.queryReleased==1 && keys==2);
    } else if(!strcmp(test,"queue")) {
        // GPIO is idle during FIFO admission and the initial query
        // precheck. An actual break asserts while the GET is preparing.
        // No TX length or command may escape. Drain it on the next tick.
        const auto w=writes, wait=waitedUs;
        assert(live.pair.ready_polls && live.quietProof);
        queueAtSample=3;
        assert(cycle(60000)==YOGA_INPUT_IDLE && !queueAtSample && !fixture_line(0));
        assert(writes==w && waitedUs==wait && !live.quietProof && !k.first_denial && live.queries==1 && keys==1);
        assert(cycle(1000)==YOGA_INPUT_FRAME && live.queries==1 && !live.queryReleased && keys==2);
        puts("PASS incoming FIFO release defers optional GET at CMD0 with zero TX writes");
    } else {
        assert(!strcmp(test,"ok") && live.quietProof);
        assert(cycle(40000)==YOGA_INPUT_IDLE && live.queries==2 && live.queryReleased==1 && keys==2);
        assert(cycle(900000)==YOGA_INPUT_IDLE && keys==2 && !live.retired);
        assert(fixture_read(GENI_I2C_TX_TRANS_LEN)==live.origTx &&
               fixture_read(GENI_I2C_RX_TRANS_LEN)==live.origRx);
    }
    if(keys==1) {fixture_queue(0,0);assert(cycle(100)==YOGA_INPUT_FRAME && keys==2);}
    live.stopSerialized();return 0;
 }
 if(modeCase) {
    using Bus=yoga::keylease::NativeKeyboardTransport;
    assert(live.initializeKeys(startupWait,true)==YOGA_SNAP_OK && !startupWait);
    assert(live.modeStage==Bus::AwaitMouse);
    auto cycle=[&] {return live.pollSerialized();};
    fixture_delay(250000);
    assert(cycle()==YOGA_INPUT_IDLE && live.modeStage==Bus::AwaitMouse);
    if(!strcmp(argv[1],"mode-active")) {
        fixture_contacts(1,700,600,0,100);
        assert(cycle()==YOGA_INPUT_IDLE && live.modeStage==Bus::Streaming);
        fixture_contacts(0,0,0,0,200);
        assert(cycle()==YOGA_INPUT_IDLE);
        fixture_ptp_verify(0,0,3);
    } else {
        // No speculative request at attach, after one mouse report, during
        // a drag, or while the other endpoint has a held key.
        unbuttonedMoves=2;
        fixture_mouse_move(4);
        assert(cycle()==YOGA_INPUT_IDLE && live.modeStage==Bus::AwaitMouse);
        fixture_delay(200000);
        assert(cycle()==YOGA_INPUT_IDLE && live.modeStage==Bus::AwaitMouse);
        fixture_mouse_move(4);
        assert(cycle()==YOGA_INPUT_IDLE && live.modeStage==Bus::Select);
        assert(cycle()==YOGA_INPUT_IDLE);
        fixture_delay(119000);
        assert(cycle()==YOGA_INPUT_IDLE && live.modeStage==Bus::Select);
        fixture_delay(10000);
        fixture_mouse_move(0); // no delivered movement, but definitely not idle
        assert(cycle()==YOGA_INPUT_IDLE && live.modeStage==Bus::Select && pointers==2);
        assert(cycle()==YOGA_INPUT_IDLE && !live.modeIO.id);
        fixture_queue(1,2);assert(cycle()==YOGA_INPUT_IDLE);
        assert(cycle()==YOGA_INPUT_IDLE);
        fixture_delay(200000);
        assert(cycle()==YOGA_INPUT_IDLE && live.modeStage==Bus::Select);
        fixture_queue(0,2);assert(cycle()==YOGA_INPUT_IDLE);
        fixture_queue(1,0);assert(cycle()==YOGA_INPUT_FRAME);
        assert(cycle()==YOGA_INPUT_IDLE);
        fixture_delay(200000);
        assert(cycle()==YOGA_INPUT_IDLE && live.modeStage==Bus::Select);
        fixture_queue(0,0);assert(cycle()==YOGA_INPUT_FRAME);
        assert(cycle()==YOGA_INPUT_IDLE);
        fixture_delay(125000);
        fixture_ptp_verify(0,0,0);
        if(!strcmp(argv[1],"mode-alias")) {
            auto &s=live.pointer.input;
            auto &d=s.report.descriptor;
            const auto initial=writes;
            uint8_t mode=0xff;uint32_t why=0;
            auto copy=s.report;
            for(uint32_t i=0;i<copy.layout.nreports;++i)
                if(copy.layout.reports[i].type==HID_REPORT_FEATURE && copy.layout.reports[i].id==4)
                    copy.layout.reports[i].bits=9;
            assert(yoga_snap_input_mode(&live.lease,&copy,&s.precision,true,&mode,&why)
                   ==SCOPED_GENI_MODE_SHAPE);
            copy=s.report;copy.layout.napps=0;
            assert(yoga_snap_input_mode(&live.lease,&copy,&s.precision,true,&mode,&why)
                   ==SCOPED_GENI_MODE_COLLECTION);
            copy=s.report;copy.descriptor.command_register=0;
            assert(yoga_snap_input_mode(&live.lease,&copy,&s.precision,true,&mode,&why)
                   ==SCOPED_GENI_MODE_COMMAND_RESERVED);
            copy=s.report;copy.descriptor.data_register=UINT16_MAX;
            assert(yoga_snap_input_mode(&live.lease,&copy,&s.precision,true,&mode,&why)
                   ==SCOPED_GENI_MODE_DATA_RESERVED);
            copy=s.report;copy.descriptor.command_register=d.rdesc_register;
            assert(yoga_snap_input_mode(&live.lease,&copy,&s.precision,true,&mode,&why)
                   ==SCOPED_GENI_MODE_COMMAND_ALIAS);
            copy=s.report;copy.descriptor.data_register=0x20;
            assert(yoga_snap_input_mode(&live.lease,&copy,&s.precision,true,&mode,&why)
                   ==SCOPED_GENI_MODE_DATA_ALIAS);
            d.command_register=d.data_register;
            assert(cycle()==YOGA_INPUT_IDLE && live.modeStage==Bus::BadRegisters && writes==initial);
            fixture_ptp_verify(0,0,0);
        } else {
            if(!strcmp(argv[1],"mode-nack") || !strcmp(argv[1],"mode-loss")) {
                if(!strcmp(argv[1],"mode-loss")) failCommand=1;
                assert(cycle()==YOGA_INPUT_RETIRED && live.modeStage==Bus::Fault);
                assert(live.retired && live.pair.retired && live.resource.quarantined);
                const auto before=writes,reads=mmioReads;
                assert(cycle()==YOGA_INPUT_RETIRED && before==writes && reads==mmioReads);
                puts("PASS refused feature: quiet after fault");return 0;
            }
            assert(cycle()==YOGA_INPUT_IDLE && live.modeStage==Bus::Check);
            fixture_ptp_verify(0,1,!strcmp(argv[1],"mode-ignored")?0:3);
            assert(cycle()==YOGA_INPUT_IDLE);
            if(!strcmp(argv[1],"mode-empty")) {
                assert(live.modeStage==Bus::BadReply);
                fixture_ptp_verify(1,1,3);
                fixture_contacts(1,700,600,0,100);
                assert(cycle()==YOGA_INPUT_IDLE && live.modeStage==Bus::Streaming);
                fixture_contacts(0,0,0,0,200);
                assert(cycle()==YOGA_INPUT_IDLE);
                fixture_ptp_verify(1,1,3);
            } else if(!strcmp(argv[1],"mode-ignored")) {
                assert(live.modeStage==Bus::Refused);
                fixture_ptp_verify(1,1,0);
            } else {
                assert(!strcmp(argv[1],"mode-ok") && live.modeStage==Bus::Verified);
                fixture_ptp_verify(1,1,3);
                fixture_delay(HID_PTP_TYPING_US); // the held-key test must not inhibit later taps
                const auto legacy=pointers;
                unsigned scan=0;
                auto point=[&](unsigned n,unsigned x,unsigned y,unsigned click=0) {
                    fixture_delay(10000);scan+=100;
                    fixture_contacts(n,x,y,click,scan);
                    assert(cycle()==YOGA_INPUT_IDLE && pointers==legacy && !live.retired);
                    for(auto byte:live.wire) assert(!byte);
                };
                point(1,700,600);
                for(unsigned i=1;i<=9;++i) point(1,700+30*i,600);
                assert(fixedMoves>0);
                point(1,970,600,1);assert(fixedButtons==1);
                point(0,0,0);assert(!fixedButtons);
                point(2,700,600);
                point(0,0,0);assert(fixedButtons==2);
                fixture_delay(16000);
                assert(cycle()==YOGA_INPUT_IDLE && !fixedButtons);
                point(2,750,500);
                for(unsigned i=1;i<=15;++i) point(2,750,500+18*i);
                assert(fixedScroll>0 && live.pointer.max_contacts==2);
                assert(fixedBegin==1 && fixedUpdate>0 && lastVertical<0 && !lastHorizontal);
                point(0,0,0);assert(fixedEnd==1 && !fixedButtons);
                const auto changed=fixedUpdate;
                point(2,900,500);
                for(unsigned i=1;i<=15;++i) point(2,900-18*i,500);
                assert(fixedBegin==2 && fixedUpdate>changed && !lastVertical && lastHorizontal>0);
                point(0,0,0);assert(fixedEnd==2 && !fixedButtons);
                assert(live.pointer.wheel_events>=fixedBegin+fixedUpdate+fixedEnd);
                point(1,770,650,1);assert(fixedButtons==1);
                fixture_ptp_verify(1,1,3);
                puts("PASS mode 0->3 readback, physical movement, click/up, two-finger tap/up and scrolling on both axes");
            }
        }
    }
    // If a controller stays in or returns to mouse mode, do not lose
    // either endpoint or send a second mode change.
    const auto np=pointers,nk=keys;
    fixture_queue(1,1);assert(cycle()==YOGA_INPUT_FRAME && pointers==np+1 && keys==nk+1);
    assert(!fixedButtons && live.pointer.buttons==1);
    fixture_queue(0,1);assert(cycle()==YOGA_INPUT_FRAME && pointers==np+2 && keys==nk+2);
    assert(!fixedButtons && !live.pointer.buttons);
    assert(cycle()==YOGA_INPUT_IDLE);
    fixture_delay(250000);
    assert(cycle()==YOGA_INPUT_IDLE && live.modeStage!=Bus::Check);
    if(!strcmp(argv[1],"mode-active")) fixture_ptp_verify(0,0,3);
    else if(!strcmp(argv[1],"mode-alias")) fixture_ptp_verify(0,0,0);
    else fixture_ptp_verify(1,1,!strcmp(argv[1],"mode-ignored")?0:3);
    live.stopSerialized();assert(stops==2 && !liveMaps);
    if(!strcmp(argv[1],"mode-ok")) assert(live.pointer.secondary_taps==1);
    printf("PASS %s, legacy fallback and keyboard\n",argv[1]);return 0;
 }
#endif
 if(paired && argc==2 && !strncmp(argv[1],"init-",5)) {
    const auto before=writes;
    auto &desc=live.worker.input.report.descriptor;
    if(!strcmp(argv[1],"init-preserve")) {
        assert(live.initializeKeys(startupWait,true)==YOGA_SNAP_OK);
        assert(!startupWait && live.initStep==6 && !live.resetAck && before==writes);
        uint32_t denial=0;
        const auto reg=desc.output_register;
        desc.output_register=0x4321;
        assert(live.writeLeds(2,&denial)==YOGA_SNAP_INVALID_DESC && writes==before);
        desc.output_register=reg;
        assert(live.writeLeds(0x80,&denial)==YOGA_SNAP_INVALID_DESC && writes==before);
        assert(live.writeLeds(2,&denial)==YOGA_SNAP_OK && !denial);
        fixture_led(1,2);
        fixture_queue(1,1);
        fixture_queue(0,1);
        const auto queued=writes;
        assert(live.writeLeds(0,&denial)==YOGA_SNAP_LED_DEFERRED && !denial && writes==queued);
        assert(live.pollSerialized()==YOGA_INPUT_FRAME);
        assert(keys==2 && pointers==1);
        assert(live.pollSerialized()==YOGA_INPUT_IDLE);
        assert(keys==2 && pointers==2);
        assert(live.writeLeds(0,&denial)==YOGA_SNAP_OK && !denial);
        fixture_led(2,0);
        const auto after=writes;
        live.stopSerialized();
        assert(live.writeLeds(2,&denial)==YOGA_SNAP_UNOWNED && after==writes);
        puts("PASS physical LED packet, input priority, paired down/up, LED off and no access after stop");
        puts("PASS firmware handoff, no control writes; down/up plus pointer");
    } else if(!strcmp(argv[1],"init-foreign")) {
        desc.vendor_id=0x6243;
        assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK);
        assert(!startupWait && live.initStep==5 && before==writes);
    } else if(!strcmp(argv[1],"init-alias")) {
        desc.command_register=desc.input_register;
        assert(live.initializeKeys(startupWait)==YOGA_SNAP_INVALID_DESC);
        assert(!startupWait && before==writes && !live.controlWord);
    } else if(!strcmp(argv[1],"init-denied")) {
        failCommand=1;
        assert(live.initializeKeys(startupWait)==YOGA_SNAP_REFUSED_IO);
        assert(refusedProbe && !live.controlWord && !startupWait);
        auto after=mmioReads;
        live.stopSerialized(false);
        assert(live.resource.quarantined && !liveMaps && after==mmioReads);
        return 0;
    } else if(!strcmp(argv[1],"init-early") || !strcmp(argv[1],"init-empty")) {
        const bool early=!strcmp(argv[1],"init-early");
        assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK && startupWait==60);
        fixture_delay(60000);
        assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK && startupWait==100);
        fixture_delay(100000);
        fixture_reset_marker(0);
        for(int i=0;i<2;++i) {
            if(early) fixture_queue(i==0,0); // real down and up before RESET ack
            else fixture_enqueue_empty(i); // length 2, then bogus 0xffff
            assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK && startupWait==10);
            assert(!live.resetAck && live.initStep==2);
            assert(keys==(early?unsigned(i+1):0u) && !pointers);
            for(auto b:live.wire) assert(!b);
            fixture_delay(10000);
        }
        fixture_reset_marker(1);
        assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK && startupWait==60 && live.resetAck==1);
        fixture_delay(60000);
        assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK && !startupWait);
        assert(keys==(early?2u:0u) && !pointers);
        const auto &c=live.worker.input.counters;
        assert(c.accepted==keys && c.decoded==keys && c.emitted==keys && !c.dropped);
        fixture_controls();
        puts(early?"PASS early press and release, exactly once before true RESET ack":
                   "PASS length 2 and 0xffff are not RESET acknowledgements");
    } else {
        assert(!strcmp(argv[1],"init-timeout"));
        assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK && startupWait==60);
        fixture_delay(60000);
        assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK && startupWait==100);
        fixture_delay(1000000);
        hideAck=true;
        assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK && startupWait==60);
        assert(live.resetAck==3 && !keys && !pointers);
    }
    live.stopSerialized();
    assert(!liveMaps && !currentlyOwned);
    return 0;
 }
 assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK);
 if(paired) {
    assert(startupWait==60 && live.initStep==1);
    fixture_delay(startupWait*1000);
    assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK && startupWait==100);
    fixture_delay(startupWait*1000);
    for(unsigned i=0;i<100;++i) {
        assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK);
        if(!startupWait) break;
        fixture_delay(startupWait*1000);
    }
    assert(live.initStep==4 && live.resetAck==1 && !startupWait && !keys && !pointers);
    fixture_controls();
    auto before=writes;
    assert(live.initializeKeys(startupWait)==YOGA_SNAP_OK && !startupWait && writes==before);
    assert(!live.write(&live,GENI_TX_FIFO,0x08000005));
    puts("PASS keyboard SET_POWER / RESET / zero ACK / SET_POWER, no touch controls");
 } else assert(!startupWait);
 if(argc==2 && !strcmp(argv[1],"publisher-count")) {
    // Valid decoded Tab reaches the owner, but the native publisher rejects it.
    // A drop must not be reported as a successful UI delivery or retry the bus.
    rejectKeyReport=true;
    fixture_queue(1,0);
    assert(live.pollSerialized()==YOGA_INPUT_RETIRED);
    const auto &in=live.worker.input;
    assert(in.counters.accepted==1 && in.counters.decoded==1 &&
           in.counters.dropped==1 && !in.counters.emitted && !keys && !pointers);
    assert(in.retire_reason==YOGA_IR_PUBLISH && !in.online);
    const auto packed=yoga_input_counts_snapshot(&in);
    const uint64_t expected=1ull|(1ull<<14)|(1ull<<42)|(3ull<<56)|(uint64_t(YOGA_IR_PUBLISH)<<58);
    assert(packed==expected && !liveMaps && live.resource.quarantined);
    uint16_t saturated=YOGA_INPUT_COUNT_MAX-1;
    yoga_input_bump(&saturated);yoga_input_bump(&saturated);
    assert(saturated==YOGA_INPUT_COUNT_MAX);
    const auto observedWrites=writes, observedReads=mmioReads;
    assert(live.pollSerialized()==YOGA_INPUT_RETIRED && observedWrites==writes && observedReads==mmioReads);
    puts("PASS keyboard publisher rejection: accepted=1 decoded=1 emitted=0 dropped=1, no retry");
    return 0;
 }
 const unsigned ticks=argc==1?64:2;
 for(unsigned i=0;i<ticks;++i) {
    const auto idleWrites=writes, idleWait=waitedUs;
    assert(live.pollSerialized()==YOGA_INPUT_IDLE && writes==idleWrites && waitedUs==idleWait);
    fixture_queue(i%2==0,paired);
    assert(live.pollSerialized()==YOGA_INPUT_FRAME);
    assert(keys==i+1 && pointers==(paired?i+1:0));
    assert(waitedUs-idleWait>100u*(paired?2u:1u));
    assert(fixture_line(0) && fixture_line(1));
 }
#ifdef YOGA_RELATIVE_EVENT_TRIAL
 if(argc==1) {
    const auto beforeKeys=keys;
    fixture_queue(1,0);
    fixture_queue(0,0);
    assert(live.pollSerialized()==YOGA_INPUT_FRAME && live.pair.key_published==2);
    assert(keys==beforeKeys+2 && fixture_line(0));
    // Independent GPIOs on one controller. Queue a full click before a tick,
    // then press Tab while the pointer release is still waiting. One bounded
    // read per ready endpoint must not lose the release or starve the key.
    // Keep the complete history within the donor's fixed transfer log.
    for(unsigned i=0;i<24;++i) {
        const auto k=keys,p=pointers;
        fixture_queue(1,2);
        fixture_queue(0,2);
        assert(live.pollSerialized()==YOGA_INPUT_IDLE); // keyboard status only
        assert(keys==k && pointers==p+1 && !fixture_line(1));
        assert(live.pair.pointer_frames==p+1 && !live.pair.key_published);
        fixture_queue(1,0);
        assert(live.pollSerialized()==YOGA_INPUT_FRAME);
        assert(keys==k+1 && pointers==p+2 && fixture_line(1));
        fixture_queue(0,0);
        assert(live.pollSerialized()==YOGA_INPUT_FRAME);
        assert(keys==k+2 && pointers==p+2 && fixture_line(0));
        const auto beforeIdle=writes;
        assert(live.pollSerialized()==YOGA_INPUT_IDLE && writes==beforeIdle);
        assert(live.pair.pointer_frames==p+2 && !live.pair.key_published);
        assert(reserves==prior+1 && currentlyOwned && !stops);
    }
    puts("PASS shared QUP: 24 staggered clicks and Tab cycles, idle writes zero");
 }
#endif
 if(argc>=2) {
    const struct {const char *name;Fault kind;unsigned expected;} injections[]={
      {"drop",Fault::Drop,SCOPED_GENI_DENY_POST_ARM_GPIO},
      {"gpio",Fault::PostArm,SCOPED_GENI_DENY_POST_ARM_GPIO},
      {"read",Fault::Read,SCOPED_GENI_DENY_READ_CALLBACK},
      {"clock",Fault::Clock,SCOPED_GENI_DENY_CLOCK_SOURCE},
      {"lease",Fault::Lease,SCOPED_GENI_DENY_LEASE},
      {"command",Fault::Command,SCOPED_GENI_DENY_WRITE_CALLBACK},
      {"wait-lease",Fault::WaitLease,SCOPED_GENI_DENY_LEASE},
      {"wait-overrun",Fault::WaitOverrun,SCOPED_GENI_DENY_TIMEOUT_GUARD},
    };
    unsigned expected=0;
    for(auto &entry:injections) if(!strcmp(argv[1],entry.name)) {
      fault=entry.kind;expected=entry.expected;
    }
    assert(expected);
    testNub=&nub;
    const bool pointerFault=argc==3;
    assert(!pointerFault || (paired && !strcmp(argv[2],"pointer")));
    fixture_queue(1,pointerFault?2:(fault==Fault::Drop?0:paired));
    const auto priorWrites=writes;
    if(fault==Fault::Drop) {
        assert(live.pollSerialized()==YOGA_INPUT_IDLE && armed && !stops);
        assert(writes>=priorWrites+1 && writes<=priorWrites+2 && currentlyOwned);
        fault=Fault::None;
        armed=false;
        assert(live.pollSerialized()==(pointerFault?YOGA_INPUT_IDLE:YOGA_INPUT_FRAME));
        assert(keys==ticks+!pointerFault && pointers==(paired?ticks+pointerFault:0u) && !stops);
        live.stopSerialized();
        assert(!liveMaps && !currentlyOwned);
        printf("PASS late drop paired=%d pointer=%d next tick delivered\n",paired,pointerFault);
        return 0;
    }
    assert(live.pollSerialized()==YOGA_INPUT_RETIRED && armed);
    const auto &input=live.currentInput();
    assert(input.target==(pointerFault?YOGA_SNAP_TOUCHPAD:YOGA_SNAP_KEYBOARD));
    assert(input.retire_reason==21 && input.first_denial==expected);
    if(fault==Fault::WaitLease || fault==Fault::WaitOverrun) {
        assert(waitFaultUs && waitedUs==waitFaultUs && writes==priorWrites+2);
        assert(mmioReads==waitFaultReads && writes==waitFaultWrites);
    } else assert(writes==priorWrites+1+(fault==Fault::Command));
    assert(keys==ticks && pointers==(paired?ticks:0u) && stops==(paired?2u:1u));
    const auto lastRead=mmioReads,lastWrite=writes;
    assert(live.pollSerialized()==YOGA_INPUT_RETIRED);
    live.stopSerialized();
    assert(mmioReads==lastRead && writes==lastWrite && !liveMaps && live.resource.quarantined);
    printf("PASS fault=%s paired=%d endpoint=%u reason=21 denial=%u no retry\n",argv[1],paired,unsigned(input.target),expected);
    return 0;
 }
 live.stopSerialized();
 assert(stops==(paired?2u:1u) && releases==4 && !currentlyOwned && !liveMaps);
 assert(live.worker.input.counters.accepted>=keys && live.worker.input.counters.decoded==keys &&
        live.worker.input.counters.emitted==keys && !live.worker.input.counters.dropped);
#if defined(YOGA_RELATIVE_EVENT_TRIAL)
 if(paired) assert(live.pointer.input.counters.accepted>=pointers &&
                   live.pointer.input.counters.emitted==pointers && !live.pointer.input.counters.dropped);
#endif
 printf("PASS native owner: one reservation, %u keyboard, %u pointer callbacks, clean stop\n",keys,pointers);
 sim=false;
 // A failed transaction with earlier writes must quarantine the reservation
 // without reading the engine again, even on a subsequent shutdown.
 yoga::keylease::NativeKeyboardTransport transport;
 auto &owned=transport.resource;
 assert(owned.acquireReadOnly(&nub,&client,d)==Acquire::ReadyReadOnly);
 transport.writeView=owned.mapEngineForWrite();
 assert(transport.writeView);
 transport.everWrote=true;
 const auto before=mmioReads;
 assert(transport.pollSerialized()==YOGA_INPUT_RETIRED);
 transport.stopSerialized();
 assert(mmioReads==before && !liveMaps && owned.quarantined && currentlyOwned);
 assert(nub.isOpen(&client) && releases==4);
 puts("PASS native teardown: lost lease, zero subsequent reads, maps detached, claim quarantined");
#endif
 puts("PASS: exact pointer GPIO3 needs opt-in metadata, is read-only and shares one existing reservation");
 puts("PASS real ResourceClaim host simulation: flags, exact native private metadata, no maps before open + IRQ, fail-closed clean release, RO only before clock/pin gate and bounded write mapping.");
}

#if defined(YOGA_RELATIVE_EVENT_TRIAL)
void *yoga_event_keyboard_start(void *p,const yoga_input_session *s) {
    return yoga_native_keyboard_start(static_cast<IOService *>(p),s);
}
bool yoga_event_keyboard_deliver(void *p,const yoga_input_session *s) {
    return yoga_native_keyboard_deliver(static_cast<IOService *>(p),s);
}
void yoga_event_keyboard_stop(void *p) {yoga_native_keyboard_stop(static_cast<IOService *>(p));}
#endif
