// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host-only model of three read-only MMU-500 pages. The entire DmaWindow
// including the real stream matcher, lifetime and mapping checks is compiled.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

static unsigned PAGE_SIZE=4096;
constexpr unsigned kIOMapAnywhere=1,kIOMapReadOnly=2,kIOMapInhibitCache=4,kIOMapCacheMask=12;
constexpr unsigned kIOMemoryMapperNone=8;
constexpr uintptr_t kernel_task=1;
using IOByteCount=uint64_t;
static constexpr uint64_t areas[]={0x15000000,4096,0x15001000,4096,0x15084000,4096};
static constexpr uint32_t streams[]={0x1c00,2};
struct OSData {
    const void *data;
    unsigned bytes;
    auto getLength() const {return bytes;}
    auto getBytesNoCopy() const {return data;}
};
struct IOService {
    IOService *opened=nullptr;
    bool dead=false;
    unsigned incomplete=0;
    bool isOpen(IOService *who) const {return who==opened;}
    bool isInactive() const {return dead;}
    OSData *getProperty(const char *name) {
        static OSData window{areas,sizeof(areas)},domain{streams,sizeof(streams)};
        if (!strcmp(name,"mdss-smmu-ro") && incomplete!=1) return &window;
        if (!strcmp(name,"mdss-stream") && incomplete!=2) return &domain;
        return nullptr;
    }
};
#define OSDynamicCast(type,value) static_cast<type *>(value)
alignas(4096) static uint32_t registers[3][1024];
static unsigned count,mapped,attempts,failAt,badPage,kind;
struct IOMemoryMap {
    unsigned n;
    unsigned defect() const {return (n+1)==badPage ? kind : 0;}
    uintptr_t getAddressTask() const {return defect()==1 ? 0 : kernel_task;}
    unsigned getMapOptions() const {
        return defect()==2 ? kIOMapInhibitCache : defect()==3 ? kIOMapReadOnly : (kIOMapInhibitCache|kIOMapReadOnly);
    }
    uintptr_t getVirtualAddress() const {
        return defect()==4 ? 0 : uintptr_t(&registers[n][0])+(defect()==5?1:0);
    }
    IOByteCount getLength() const {return defect()==6 ? 8192 : 4096;}
    uint64_t getPhysicalSegment(unsigned o,IOByteCount *span,unsigned flags) const {
        assert(!o && flags==kIOMemoryMapperNone);
        *span=defect()==7 ? 4095 : 4096;
        return areas[n*2]+(defect()==8?4096:0);
    }
    void release() {assert(mapped==n+1);--mapped;delete this;}
};
struct IODeviceMemory {
    unsigned n;
    static IODeviceMemory *withRange(uint64_t pa,unsigned length) {
        unsigned i=attempts++;
        assert(i<3 && length==4096 && pa==areas[i*2]);
        if (badPage==i+1 && kind==9) return nullptr;
        return new IODeviceMemory{i};
    }
    IOMemoryMap *map(unsigned opts) {
        assert(opts==(kIOMapReadOnly|kIOMapInhibitCache|kIOMapAnywhere));
        if (badPage==n+1 && kind==10) return nullptr;
        ++mapped;
        return new IOMemoryMap{n};
    }
    void release(){delete this;}
};
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *p,uint32_t *v,uint64_t *esr) {
    uintptr_t distance=uintptr_t(p)-uintptr_t(registers);
    auto index=distance/4096, o=distance%4096;
    assert(index<mapped && !(o%4));
    if(index==0) assert(o==0 || o==0x20 || o==0x24 || (o>=0x800 && o<0x800+117*4) ||
                         o==0xc04 || o==0xc08 || o==0xc14);
    if(index==1) assert(o==0x10 || o==0x810);
    if(index==2) assert(!o || o==0x58);
    assert(!failAt || count<failAt);
    if(++count==failAt) {*esr=1;return false;}
    *v=*p;return true;
}

#define YOGA_DMA_WINDOW_FIXTURE
namespace yoga::dpu::hamoa {
constexpr uint32_t kBytes=2944*1840*4;
struct IdentityDomain {void *ctx;bool (*current)(void *,uint64_t);bool (*contains)(void *,uint64_t,uint64_t);};
}
#include "../package/yoga-dpu/YogaHamoaDma.h"
using namespace yoga::dpu::hamoa;
static IOService nub,client;
static DmaWindow window;
static IdentityDomain identity;
static void reset(){
    assert(!mapped);
    nub={&client};client={};
    attempts=count=failAt=badPage=kind=0;
    PAGE_SIZE=4096;
    memset(registers,0,sizeof(registers));
    registers[0][8]=0x48000000|(14u<<9)|117;
    registers[0][9]=(6u<<28)|74;
    registers[0][0x804/4]=0x80021c00;
    registers[0][0xc04/4]=4;
    registers[0][0x80c/4]=0x80000501; // unrelated stream, no S2CR read
    registers[1][0x10/4]=1u<<16;
    registers[1][0x810/4]=1;
}
static bool open(uint64_t pa=0xc0000000ull){
    return window.acquire(&nub,9,pa,identity,&client);
}
static void denied(unsigned why){
    assert(!open() && !identity.ctx && !mapped && window.reason()==why);
    window.close();
}
int main(){
    reset();
    assert(open() && !window.reason() && mapped==3);
    const unsigned length=count;
    assert(!identity.current(&window,8));
    for(uint64_t pa=0x80000000;pa<0x100000000;pa+=4096)
        assert(identity.contains(identity.ctx,9,pa));
    assert(!identity.contains(identity.ctx,9,0x7ffff000) &&
           !identity.contains(identity.ctx,9,0x80000001) &&
           !identity.contains(identity.ctx,9,0x100000000) &&
           !identity.contains(identity.ctx,8,0xc0000000) && count==length);
    assert(identity.current(identity.ctx,9));
    nub.opened=nullptr;const auto old=count;
    assert(!identity.current(identity.ctx,9) && count==old);
    nub.opened=&client;
    assert(!identity.current(identity.ctx,9) && !identity.contains(identity.ctx,9,0xc0000000));
    window.close();window.close();
    assert(!identity.current(identity.ctx,9));
    for(unsigned i=1;i<=length;++i){
        reset();failAt=i;denied(DmaWindow::Access);assert(count==i);
    }
    for(unsigned i=1;i<=3;++i) for(unsigned j=1;j<=10;++j) {
        reset();badPage=i;kind=j;denied(DmaWindow::Descriptor);
    }
    for(unsigned i=1;i<=2;++i){
        reset();nub.incomplete=i;denied(DmaWindow::Properties);assert(!attempts);
    }
    reset();PAGE_SIZE=16384;denied(DmaWindow::Properties);
    reset();nub.opened=nullptr;denied(DmaWindow::Owner);
    reset();assert(!open(0xff000000) && !attempts);
    reset();registers[0][0]=8;denied(DmaWindow::Extended);
    reset();registers[0][8]|=128;denied(DmaWindow::TooMany);
    reset();registers[0][9]^=1u<<28;denied(DmaWindow::Geometry);
    reset();registers[0][0x804/4]=0x80001c00;denied(DmaWindow::Routes);
    reset();registers[0][0x808/4]=0x80001c02;registers[0][0xc08/4]=4;denied(DmaWindow::Routes);
    reset();registers[0][0xc04/4]=5;denied(DmaWindow::WrongBank);assert(attempts==1);
    reset();registers[0][0xc04/4]=(1u<<16)|4;denied(DmaWindow::Bypass);assert(attempts==1);
    reset();registers[1][4]=2u<<16;denied(DmaWindow::Context);assert(attempts==2);
    reset();registers[2][0]=1;denied(DmaWindow::NotIdentity);
    reset();registers[2][0x58/4]=2;denied(DmaWindow::Fault);
    reset();
    registers[0][0x804/4]=0x80001c00;
    registers[0][0x814/4]=0x80001c02;
    registers[0][0xc14/4]=4;
    assert(open());
    registers[0][0x814/4]=0;
    assert(!identity.current(&window,9) && window.reason()==DmaWindow::Routes);
    window.close();
    reset();assert(open());
    registers[0][0x804/4]=0x80061c00;
    assert(!identity.current(&window,9) && window.reason()==DmaWindow::Changed);
    window.close();
    assert(!mapped);
    printf("PASS display DMA: dual SID, no writes, %u fault stops, 30 bad descriptors, conflict, epoch and revocation\n",length);
}
