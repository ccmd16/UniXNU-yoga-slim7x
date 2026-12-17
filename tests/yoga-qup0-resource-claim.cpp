/* SPDX-License-Identifier: MIT */
#define YOGA_QUP0_HOST_TEST 1

#include <cstdint>
#include <cstring>
#include <cassert>
#include <cstdio>
#include <vector>
#include <map>
#include <string>
using IOOptionBits=unsigned;
static constexpr IOOptionBits kIOMapAnywhere=1,kIOMapInhibitCache=2,kIOMapReadOnly=4;
struct OSObject { virtual ~OSObject()=default; };
struct OSData: OSObject {
  std::vector<unsigned char> bytes;
  OSData(const void *v, size_t n):bytes((const unsigned char*)v,(const unsigned char*)v+n){}
  auto getLength() const {return bytes.size();}
  const void *getBytesNoCopy() const{return bytes.data();}
};
#define OSDynamicCast(T,p) dynamic_cast<T*>(p)
struct IOService: OSObject {
  bool inactive=false, allowOpen=true, ordinary=false;
  IOService *forClient=nullptr,*parent=nullptr;
  std::map<std::string,OSData> props;
  bool isInactive()const{return inactive;}
  void retain(){}
  void release(){}
  IOService *getProvider()const{return parent;}
  bool open(IOService *c,unsigned,void*){if(!allowOpen || forClient)return false;forClient=c;return true;}
  bool isOpen(IOService *c)const{return forClient==c;}
  void close(IOService *c){assert(forClient==c);forClient=nullptr;}
  unsigned getDeviceMemoryCount()const{return ordinary?1:0;}
  OSData *getProperty(const char *k){auto i=props.find(k);return i==props.end()?nullptr:&i->second;}
  template<class T>void put(const char *k,const T &t){props.insert_or_assign(k,OSData(&t,sizeof(t)));}
};
struct IOPlatformDevice: IOService {};
static bool allow=true, pointerOpt=false, allowIrq=true, currentlyOwned=false;
static int maps=0, mapsRO=0, mapsRW=0, liveMaps=0, reserves=0,releases=0;
static uint64_t failMap=0, slowGcc=0;
static uint32_t pointerCfg=0,pointerInput=1;
struct IOMemoryMap {
  uint64_t address,length;
  IOMemoryMap(uint64_t a,uint64_t b):address(a),length(b){++liveMaps;}
  uint64_t getVirtualAddress()const{return address;}
  uint64_t getLength()const{return length;}
  void release(){--liveMaps;delete this;}
};
struct IODeviceMemory {
  static IODeviceMemory* withRange(uint64_t a,uint64_t s){assert(currentlyOwned);return new IODeviceMemory{a,s};}
  uint64_t a,s;
  IOMemoryMap *map(IOOptionBits f){
    assert(currentlyOwned);
    assert(a==0xb80000 || a==0xf143000 || a==0x142000 || a==0xf103000);
    ++maps;
    if(f&kIOMapReadOnly) ++mapsRO;
    else {assert(a==0xb80000);++mapsRW;}
    return a==failMap?nullptr:new IOMemoryMap(a,s);
  }
  void release(){delete this;}
};
static bool PE_parse_boot_argn(const char*k,void *v,unsigned s) {
  assert(s==4 && (!strcmp(k,"ykb") || !strcmp(k,"ytp")));
  const bool selected=(!strcmp(k,"ykb")?allow:pointerOpt);
  *(unsigned*)v=selected?1:0;
  return selected;
}
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *v,uint32_t *out,uint64_t*){
  assert(currentlyOwned);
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
int main() {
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
 puts("PASS: exact pointer GPIO3 needs opt-in metadata, is read-only and shares one existing reservation");
 puts("PASS real ResourceClaim host simulation: flags, exact native private metadata, no maps before open + IRQ, fail-closed clean release, RO only before clock/pin gate and bounded write mapping.");
}
