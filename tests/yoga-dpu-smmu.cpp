// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic registers, discontiguous high RAM, and descriptor lifetimes.
// Runs production DpuSmmu code without mapping any device.
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <initializer_list>

using IOOptionBits=unsigned;
using IOByteCount=uint64_t;
static constexpr unsigned PAGE_SIZE=4096,kIOMapAnywhere=1,kIOMapReadOnly=2,
    kIOMapCacheMask=0x30,kIOMapInhibitCache=0x10,kIOMemoryMapperNone=8,
    kIODirectionOut=1,kIODirectionInOut=3,kIOReturnSuccess=0;
static constexpr uintptr_t kernel_task=1;
static constexpr uint64_t areas[]={0x15000000,4096,0x15001000,4096,0x15084000,4096};
static constexpr uint32_t streams[]={0x1c00,2};
static constexpr uint64_t gop=0xe4800000ull,tablePa=0x880000000ull;
static constexpr unsigned bytes=2944*1840*4;
namespace yoga::dpu::hamoa {
constexpr uint32_t kBytes=bytes;
}
alignas(4096) static uint64_t tables[(66+16)*512];
alignas(4096) static uint32_t regs[3][1024];
static uint32_t *const cb=regs[2];
static unsigned writes,tlbis,maps,cleans,cleaned,held,failWrite,failClean,failedComplete,loseRoute;
static bool grant,hang,failRead;
static void (*duringPrepare)();
static constexpr unsigned offsets[]={0,0x20,0x24,0x10,0x30,0x38};
static constexpr uint32_t initial[]={0x40,0xdeadbeef,0x12,0x14001,0x1234,0xff};
static unsigned messageCount;
static unsigned distortOff, distortAfter;
static uint32_t distortBits;
template<typename...Args>
void IOLog(const char *,Args...){++messageCount;}
static bool yoga_cb4_test_clean(const void *p,unsigned n) {
    assert(p && n && uintptr_t(p)>=uintptr_t(tables) &&
           uintptr_t(p)+n<=uintptr_t(tables)+66*4096);
    if(!cleans) assert(n==66*4096);
    else {assert(n<=65536);cleaned+=n;}
    return ++cleans!=failClean;
}
struct OSData {
    const void *data;
    unsigned bytes;
    auto getLength() const {return bytes;}
    auto getBytesNoCopy() const {return data;}
};
struct IOService {
    IOService *opened=nullptr;
    bool isOpen(IOService *who) const {return who==opened;}
    bool isInactive() const {return false;}
    OSData *getProperty(const char *name) {
        static OSData window{areas,sizeof(areas)},domain{streams,sizeof(streams)},writable{areas+4,16};
        if (!strcmp(name,"mdss-smmu-ro")) return &window;
        if (!strcmp(name,"mdss-stream")) return &domain;
        if (!strcmp(name,"mdss-smmu-cb4") && grant) return &writable;
        return nullptr;
    }
};
#define OSDynamicCast(type,value) static_cast<type *>(value)
struct IOMemoryMap {
    uintptr_t address;
    unsigned options;
    uint64_t physical,length;
    uintptr_t getAddressTask() const {return kernel_task;}
    unsigned getMapOptions() const {return options;}
    uintptr_t getVirtualAddress() const {return address;}
    IOByteCount getLength() const {return length;}
    uint64_t getPhysicalSegment(unsigned o,IOByteCount *span,unsigned flags) const {
        assert(!o && flags==kIOMemoryMapperNone);
        *span=length;
        return physical;
    }
    void release() {assert(maps); --maps;delete this;}
};
struct IODeviceMemory {
    unsigned n;
    static IODeviceMemory *withRange(uint64_t pa,unsigned length) {
        assert(length==4096 && maps<3 && pa==areas[maps*2]);
        return new IODeviceMemory{maps};
    }
    IOMemoryMap *map(unsigned opts) {
        assert(opts==(kIOMapAnywhere|kIOMapInhibitCache|(n==2?0:kIOMapReadOnly)));
        ++maps;
        return new IOMemoryMap{uintptr_t(regs[n]),opts,areas[n*2],4096};
    }
    void release(){delete this;}
};
struct IOMemoryDescriptor {
    uint64_t pa=0x980004000ull;
    unsigned size=bytes;
    bool table=false;
    unsigned refs=1,pins=0;
    int prepare(unsigned direction){
        assert(direction==(table?kIODirectionInOut:kIODirectionOut));
        if(!table && duringPrepare) duringPrepare();
        ++pins;++held;return 0;
    }
    int complete(unsigned direction) {
        assert(direction==(table?kIODirectionInOut:kIODirectionOut));
        assert(pins && held);
        if(failedComplete){--failedComplete;return -1;}
        --pins;--held;return 0;
    }
    void retain(){++refs;}
    void release(){
        assert(refs && refs>pins);
        if(!--refs){assert(table);delete this;}
    }
    uint64_t getLength() const{return size;}
    uint64_t getPhysicalSegment(unsigned off,IOByteCount *span,unsigned opts) {
        assert(off<size && !(off&4095) && pins && opts==kIOMemoryMapperNone);
        *span=4096;
        return pa+2*off;
    }
    void *getBytesNoCopy(){assert(table && pins);return tables;}
    static IOMemoryDescriptor *inTaskWithOptions(uintptr_t task,unsigned opts,unsigned n,unsigned alignment) {
        assert(task==kernel_task && opts==(kIODirectionInOut|kIOMemoryMapperNone));
        assert(n==sizeof(tables) && alignment==4096);
        return new IOMemoryDescriptor{tablePa,n,true};
    }
};
using IOBufferMemoryDescriptor=IOMemoryDescriptor;
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *p,uint32_t *v,uint64_t *esr) {
    const auto distance=uintptr_t(p)-uintptr_t(regs);
    assert(distance<sizeof(regs) && !(distance&3));
    if(failRead){failRead=false;*esr=1;return false;}
    *v=*p;
    if(distortBits && writes>=distortAfter && p==cb+distortOff/4) *v^=distortBits;
    return true;
}
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *p,uint32_t v,uint64_t *esr) {
    const auto off=uintptr_t(p)-uintptr_t(cb);
    assert(off<4096 && !(off&3));
    if(++writes==failWrite){*esr=1;return false;}
    switch(off) {
        case 0x00: assert(v==0x67 || v==initial[0]); *p=v; break;
        case 0x08: assert(v==1); *p=v; break;
        case 0x10: case 0x20: case 0x24: case 0x30: case 0x38:
            assert(!(cb[0]&1)); *p=v; break;
        case 0x58: *p &= ~v;break;
        case 0x618: assert(!v); ++tlbis; break;
        case 0x7f0: assert(!v); cb[0x7f4/4]=hang; break;
        default: assert(false);
    }
    if(loseRoute==writes) regs[0][0xc04/4]=3;
    return true;
}
#define YOGA_DMA_WINDOW_FIXTURE
#define YOGA_CB4_TEST
#include "../package/yoga-dpu/YogaDpuSmmu.h"

using namespace yoga::dpu::hamoa;
static IOService client,nub{&client};
static DpuSmmu display;
static bool open(){return display.open(&nub,&client,gop);}
static void reset() {
    assert(!held && !maps && !display.held());
    grant=true;
    hang=failRead=false;
    duringPrepare=nullptr;
    distortOff=distortAfter=distortBits=0;
    writes=tlbis=cleaned=cleans=failWrite=failClean=failedComplete=loseRoute=messageCount=0;
    memset(regs,0,sizeof(regs));
    memset(tables,0xff,sizeof(tables));
    regs[0][8]=0x48000000|(14u<<9)|117;
    regs[0][9]=(6u<<28)|74;
    regs[0][10]=0x5522;
    regs[0][0x804/4]=0x80021c00;
    regs[0][0xc04/4]=4;
    regs[0][0x814/4]=0x80000855;
    regs[0][0xc14/4]=7;
    regs[1][4]=1u<<16;
    regs[1][0x810/4]=1;
    for(unsigned i=0;i<6;++i) cb[offsets[i]/4]=initial[i];
}
static void restored() {
    assert(!held && !maps && !display.held());
    for(unsigned i=0;i<6;++i) assert(cb[offsets[i]/4]==initial[i]);
}
static void refused() {
    assert(!open() && display.reason() && !display.ready() && !display.held() && !writes && !maps && !held);
}
static void conditions() {
    reset();grant=false;refused();
    reset();nub.opened=nullptr;refused();nub.opened=&client;
    reset();regs[0][0xc04/4]=5;refused();
    reset();regs[0][0xc04/4]=(1u<<16)|4;refused();
    reset();regs[0][0xc14/4]=4;refused(); // other device shares CB4
    reset();regs[0][0x804/4]=0;refused();
    reset();regs[0][9]|=1u<<31;refused();
    reset();regs[1][4]=2u<<16;refused();
    reset();regs[1][0x810/4]=0;refused();
    reset();regs[0][10]&=~(1u<<12);refused(); // no AArch64 4 KiB granule
    reset();regs[0][10]=0x55f2;refused();
    reset();regs[0][10]=0x5502;refused(); // 32-bit PA cannot address TTBR
    reset();cb[0]|=1;refused();
    reset();cb[0x58/4]=2;refused();
    reset();failClean=1;refused();
    reset();failRead=true;refused();
    reset();regs[0][0x804/4]=0x80001c00;assert(open());assert(display.close());restored();
    reset();assert(open());cb[0x58/4]=4;
    assert(!display.poll() && display.fsr()==4 && display.close());restored();
    for(unsigned i=1;i<=8;++i) {
        reset();failWrite=i;
        assert(!open());restored();
    }
}
static void flips() {
    reset();
    assert(open() && display.ready() && display.poll());
    assert(tlbis==1 && held==1 && maps==3);
    assert(cb[0]==0x67 && cb[8]==uint32_t(tablePa) && cb[9]==8 &&
           cb[4]==0x38002 && cb[12]==0x80a00020 && cb[14]==0x44);
    assert(tables[0]==((tablePa+8192)|3) && !tables[1]);
    assert(tables[2]==(0x80000000|cb4::blockFlags));
    assert(tables[3]==(0xc0000000|cb4::blockFlags));
    for(unsigned i=0;i<512;++i) {
        uint64_t expected=0;
        if(i>=128 && i<192) expected=(tablePa+(2+i-128)*8192)|3;
        assert(tables[512+i]==expected);
    }
    for(unsigned i=1024;i<66*512;++i) assert(!tables[i]);
    IOMemoryDescriptor frames[6];
    uint32_t addr=0;
    for(unsigned i=0;i<4;++i) {
        auto &f=frames[i];
        f.pa+=i*0x4000000ull;
        cleaned=0;
        assert(display.stage(&f,0,bytes,addr) && addr==0x10000000+i*cb4::slotBytes);
        assert(cleaned==11*4096 && maps==3);
        assert(!display.stage(&f,0,bytes,addr)); // pending
        assert(f.refs==2 && f.pins==1);
        auto *leaves=tables+1024+i*cb4::pagesPerSlot;
        for(unsigned j=0;j<cb4::pagesPerSlot;++j)
            assert(leaves[j]==(j<bytes/4096 ? (f.pa+8192*j)|cb4::pageFlags : 0));
        display.latched();
        const auto before=cleans;
        assert(display.stage(&f,0,bytes,addr) && addr==0x10000000+i*cb4::slotBytes);
        assert(cleans==before && f.refs==2 && f.pins==1);
        display.latched(); // active resubmit must not evict its predecessor
    }
    assert(display.maps()==4 && tlbis==5);
    const auto stores=cleans;
    assert(display.stage(&frames[0],0,bytes,addr)); // cached
    assert(display.maps()==4 && tlbis==5 && cleans==stores);
    display.discard();
    cleaned=0;
    assert(display.stage(&frames[4],0,4096,addr));
    assert(cleaned<=65536 && cleaned>=11*4096);
    assert(display.maps()==5 && tlbis==7 && !frames[0].pins);
    for(unsigned i=1;i<cb4::pagesPerSlot;++i) assert(!tables[1024+i]);
    display.latched();
    assert(display.stage(&frames[5],0,bytes,addr));
    assert(frames[4].pins && frames[3].pins && !frames[1].pins);
    cb[0x58/4]=0x40000002u;
    cb[0x60/4]=0x14001000;
    cb[0x64/4]=2;
    assert(!display.poll() && !display.ready() && display.held());
    assert(messageCount==1 && display.fsr()==0x40000002u && display.far()==0x214001000ull);
    assert(held==5); // all slots stay wired until GOP latch
    assert(display.close() && cb[2]==1 && !cb[0x58/4]);
    restored();
    for(auto &f:frames) assert(f.refs==1 && !f.pins);
}
static void readbackMasks() {
    // Exercise the actual programming, ownership, polling and shutdown
    // paths. A fixed read bit is not a device write or a failed MMIO read.
    for(auto pair : {0u,1u,2u,3u,4u,5u}) {
        constexpr uint32_t ignored[]={0xb0202806u,0x18u,0xff000000u,0x40000068u,0x40u,0xffffff00u};
        reset();
        distortOff=offsets[pair];distortBits=ignored[pair];distortAfter=1;
        assert(open() && display.poll() && display.translationOwned() && !display.readback()[3]);
        if(distortOff==0x20) distortBits=0; // the saved TTBR geometry differs
        assert(display.close() && !display.reason());restored();
    }
    // TTBR1 is disabled for scanout. The firmware's saved context has
    // EPD1 clear, so restore must also check its upper geometry fields.
    reset();assert(open());
    distortOff=0x30;distortBits=0xff3f0000;
    assert(display.poll() && display.translationOwned());
    assert(!display.close() && display.held() && held==1 && !(cb[0]&1));
    assert(display.readback()[0]==0x30 && display.readback()[3]==0xffffffbf);
    distortBits=0;assert(display.close());restored();
    // Preserve non-selected attributes and cover both ASID widths.
    reset();cb[4]|=0x70u;cb[14]|=0x12345600u;
    assert(open() && cb[4]==0x38072u && cb[14]==0x12345644u);
    cb[9]^=1u<<31;
    assert(!display.poll() && display.readback()[3]==UINT32_MAX);
    cb[9]^=1u<<31;
    assert(display.close() && cb[4]==(initial[3]|0x70u) && cb[14]==0x123456ffu);
    // A single changed active bit must stop use and deny retirement.
    constexpr uint32_t masks[]={0x4fdfd7f9u,0xffffffe0u,0x00ffffffu,0x38f17u,0xc0ffbfu,0xffu};
    unsigned rejected=0;
    for(unsigned i=0;i<6;++i) for(unsigned b=0;b<32;++b) {
        const uint32_t bit=1u<<b;
        if(!(masks[i]&bit)) continue;
        reset();assert(open());
        const auto num=writes,off=offsets[i],want=cb[off/4];
        distortOff=off;distortBits=bit;
        assert(!display.poll() && display.reason()==19 && messageCount==1);
        const auto *r=display.readback();
        assert(r[0]==off && r[1]==want && r[2]==(want^bit) && r[3]==masks[i]);
        assert(!display.close() && display.held() && held==1 && writes==num);
        assert(display.reason()==19 && messageCount==1 && r[0]==off && r[2]==(want^bit));
        distortBits=0;assert(display.close());restored();++rejected;
    }
    // A first failure in close() is also observable. Offset zero is valid.
    reset();assert(open());distortOff=0;distortBits=0x20;
    assert(!display.close() && display.reason()==25 && display.readback()[0]==0 &&
           display.readback()[2]==0x47 && display.readback()[3]==masks[0]);
    distortBits=0;assert(display.close());restored();
    reset();assert(open() && !display.readback()[3]);assert(display.close());restored();
    printf("PASS CB4 masked program, poll, restore, two ASID widths and %u active-bit faults\n",rejected);
}
static void failures() {
    uint32_t address=0;
    IOMemoryDescriptor frame;
    reset(); assert(open());
    for(uint64_t pa:{0ull,0x40000000ull,0x880000001ull,0x10000000000ull,0xe4800000ull}) {
        frame.pa=pa;
        assert(!display.stage(&frame,0,bytes,address) && !frame.pins && !address);
        assert(display.ready() && !display.maps() && !tables[1024] && display.importReason()==5);
    }
    frame.pa=0x880400000ull;
    assert(!display.stage(&frame,1,bytes-1,address));
    assert(!display.stage(&frame,0,bytes-1,address) && !frame.pins && !tables[1024]);
    assert(!display.stage(&frame,4096,bytes,address));
    assert(!display.stage(&frame,0,0,address) && display.importReason()==1);
    failClean=cleans+1;
    assert(!display.stage(&frame,0,bytes,address) && frame.pins);
    assert(display.close());restored();
    reset(); assert(open());
    hang=true;
    assert(!display.stage(&frame,0,bytes,address) && frame.pins && !display.ready());
    assert(!display.close() && display.held() && frame.pins); // quarantine on TLB timeout
    hang=false; assert(display.close());restored();
    reset(); assert(open());
    assert(display.stage(&frame,0,bytes,address));
    failedComplete=1;
    assert(!display.close() && frame.pins && display.held());
    assert(display.close());restored();
    reset();assert(open());
    duringPrepare=[] {regs[0][0x804/4]=0x80001c00;};
    const auto beforeRouteChange=writes;
    assert(!display.stage(&frame,0,bytes,address) && !frame.pins && !tables[1024]);
    assert(!display.close() && writes==beforeRouteChange && display.held());
    regs[0][0x804/4]=0x80021c00;
    assert(display.close());restored();
    reset();assert(open());
    duringPrepare=[] {cb[8]^=4096;};
    const auto beforeContextChange=writes;
    assert(!display.stage(&frame,0,bytes,address) && !frame.pins && !tables[1024]);
    assert(!display.close() && writes==beforeContextChange && display.held());
    cb[8]^=4096;
    assert(display.close());restored();
    reset();assert(open());
    regs[0][0xc04/4]=5;
    assert(!display.stage(&frame,0,bytes,address));
    assert(!display.close() && display.held()); // routing changed, no more writes
}
int main() {
    conditions();
    readbackMasks();
    flips();
    failures();
    puts("PASS Yoga CB4: discontiguous 40-bit PAs, four slots, active repeat, PTE-only BBM, FAR, rollback and retained pins");
}
