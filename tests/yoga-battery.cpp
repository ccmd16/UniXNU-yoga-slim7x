// SPDX-License-Identifier: MIT
#include "../package/yoga-power/YogaPmicLink.h"
#include <cassert>
#include <cstdio>
#include <cstring>
using namespace yoga_batt;

struct Fake {
    static constexpr uint32_t toc=smemSize-4096, partition=0x1000, desc=partition+48;
    static constexpr uint32_t tx=desc+32, rx=tx+128+16;
    uint32_t ram[smemSize/4], writes, kicks, fault;
    uint32_t &at(uint32_t off) {
        assert(off<smemSize && !(off&3));
        return ram[off/4];
    }
    void reset() {
        std::memset(this,0,sizeof(*this));
        at(toc)=0x434f5424; at(toc+4)=1; at(toc+8)=1;
        at(toc+32)=partition; at(toc+36)=4096; at(toc+44)=2<<16;
        at(partition)=0x54525024; at(partition+4)=2<<16; at(partition+8)=4096;
        at(partition+12)=rx+1024-partition; at(partition+16)=4096;
        at(desc-16)=(478<<16)|0xa5a5; at(desc-12)=16;
        at(tx-16)=(479<<16)|0xa5a5; at(tx-12)=128;
        at(rx-16)=(480<<16)|0xa5a5; at(rx-12)=1024;
        fault=UINT32_MAX;
    }
    bool read(uint32_t offset,uint32_t &v) {
        v=at(offset);
        return offset!=fault;
    }
    bool write(uint32_t offset,uint32_t v) {
        assert(offset==desc+4 || offset==desc+8 || (offset>=tx && offset<tx+128));
        ++writes;
        at(offset)=v;
        return offset!=fault;
    }
    bool kick() { ++kicks; return true; }
    void barrier() {}
    void post(uint32_t op,uint32_t cid,uint32_t arg,const void *payload=nullptr,
              uint32_t bytes=0,uint32_t left=0) {
        auto &idx=at(desc+12);
        auto postWord=[&](uint32_t w){ at(rx+idx)=w; idx=(idx+4)%1024; };
        postWord(Link::header(op,cid)); postWord(arg);
        if (op==Link::Data || op==Link::Continue) { postWord(bytes); postWord(left); }
        for (uint32_t n=0; n<Link::align8(bytes); n+=4) {
            uint32_t w=0;
            if (n<bytes) std::memcpy(&w,static_cast<const uint8_t *>(payload)+n,bytes-n<4?bytes-n:4);
            postWord(w);
        }
    }
    void consume() { at(desc)=at(desc+4); }
    void expectRequest(uint32_t op) {
        const uint32_t expected[]={Link::header(Link::Data,1),17,16,0,32778,1,op,0};
        assert(at(desc+4)==(at(desc)+32)%128);
        for (uint32_t i=0;i<8;++i) assert(at(tx+(at(desc)+4*i)%128)==expected[i]);
        consume();
    }
} bus;

static Link fresh() {
    bus.reset();
    Link link{};
    assert(survey(bus,link.layout)==Good);
    return link;
}

static void gates() {
    assert(excludesSmem(0,smemBase) && excludesSmem(smemBase+smemSize,4096));
    assert(!excludesSmem(smemBase-1,2) && !excludesSmem(UINT64_MAX,1));
    auto l=fresh();
    bus.at(Fake::toc+36)=UINT32_MAX;
    assert(survey(bus,l.layout)==Format);
    bus.reset(); bus.at(Fake::toc+8)=2;
    bus.at(Fake::toc+80)=Fake::tx; bus.at(Fake::toc+84)=128;
    assert(survey(bus,l.layout)==Format && !bus.writes);
    bus.reset(); bus.at(Fake::rx-12)=UINT32_MAX;
    assert(survey(bus,l.layout)==Format);
    bus.reset(); bus.at(Fake::rx-16)=(479<<16)|0xa5a5;
    assert(survey(bus,l.layout)==Format);
    bus.reset(); bus.at(Fake::rx-16)=(481<<16)|0xa5a5;
    assert(survey(bus,l.layout)==Missing);
    bus.reset(); bus.fault=Fake::toc+4;
    assert(survey(bus,l.layout)==Access && !bus.writes);
    for (unsigned off=0; off<=8; off+=4) {
        l=fresh();
        bus.post(Link::Version,1,1);
        bus.at(Fake::desc+off)=8;
        assert(l.step(bus)==Owned && !bus.writes && !bus.kicks);
    }
    l=fresh();
    bus.at(Fake::desc+12)=1024;
    assert(l.step(bus)==Format && !bus.writes);
    l=fresh(); bus.post(Link::OpenAck,1,0);
    assert(l.step(bus)==NoVersion && !bus.writes);
    l=fresh();
    for (int n=1;n<100;++n) assert(l.step(bus)==Good);
    assert(l.step(bus)==NoVersion && !bus.writes && !bus.kicks);
    l=fresh(); bus.fault=Fake::rx;
    bus.post(Link::Version,1,1);
    assert(l.step(bus)==Access && !bus.writes);
}

static Link openChannel() {
    auto l=fresh();
    bus.post(Link::Version,1,1);
    assert(l.step(bus)==Good && l.opened && !l.completed);
    assert(bus.at(Fake::tx)==Link::header(Link::Version,1));
    assert(bus.at(Fake::tx+8)==Link::header(Link::VersionAck,1));
    assert(bus.at(Fake::tx+16)==Link::header(Link::Open,1));
    assert(!std::memcmp(&bus.at(Fake::tx+24),channelName,sizeof(channelName)));
    bus.consume();
    bus.post(Link::VersionAck,1,1);
    bus.post(Link::Open,5,sizeof(channelName),channelName,sizeof(channelName));
    bus.post(Link::OpenAck,1,0);
    uint32_t offer[]={16,17};
    bus.post(Link::Intent,5,1,offer,sizeof(offer));
    assert(l.step(bus)==Good && l.offered && l.peer==5);
    bus.consume();
    assert(l.step(bus)==Good && l.expected==infoOp);
    bus.expectRequest(infoOp);
    return l;
}

static void exchange() {
    auto l=openChannel();
    uint32_t info[185]={32778,1,9,0,77200,69480,1,7720,0,0,24};
    const uint32_t status[]={32778,1,1,1,34740,8000,8000,2,0,3000};
    bus.post(Link::Reuse,5,17);
    bus.post(Link::Data,5,1,info,21,sizeof(info)-21);
    assert(l.step(bus)==Good && !l.completed && l.expected==infoOp);
    bus.post(Link::Continue,5,1,reinterpret_cast<uint8_t *>(info)+21,sizeof(info)-21);
    assert(l.step(bus)==Good && !l.completed && l.expected==statusOp);
    assert(bus.at(Fake::tx+bus.at(Fake::desc))==Link::header(Link::Reuse,1));
    bus.at(Fake::desc)=(bus.at(Fake::desc)+8)%128;
    bus.expectRequest(statusOp);
    bus.post(Link::Reuse,5,17);
    bus.post(Link::Data,5,1,status,sizeof(status));
    assert(l.step(bus)==Good && l.completed==1);
    const auto &s=l.sample;
    assert(s.percent==50 && s.ma==-1000 && s.cycles==24 && s.deciK==3000);
    assert(!s.external && !s.charging && s.remainingMah==4500 && s.maxMah==9000);
    const uint32_t raw[]={0,0,728,0,77200,69480,7720,24,28,1,34740,8000,8000,2,0,3000};
    assert(sizeof(raw)==sizeof(l.raw) && !std::memcmp(&l.raw,raw,sizeof(raw)));
    assert(report(Published,Good,1,s)==(1ULL<<32|50u<<8|8));
    assert(report(Stopped,Timeout,1,s)==(1ULL<<32|11u<<24|9));
    bus.consume();
    for (int n=0;n<50;++n) assert(l.step(bus)==Good);
    bus.expectRequest(infoOp);
    bus.post(Link::Reuse,5,17);
    bus.post(Link::Data,5,1,info,sizeof(info)-4); // wrapped RX
    assert(l.step(bus)==Good && l.expected==statusOp);
    for (int n=0;n<99;++n) assert(l.step(bus)==Good);
    assert(l.step(bus)==Timeout);
}

static void malformed() {
    auto l=openChannel();
    const uint32_t other[]={32779,1,9};
    bus.post(Link::Data,5,1,other,sizeof(other));
    assert(l.step(bus)==Good && l.expected==infoOp && !l.completed);
    uint32_t bad[]={32778,1,9};
    bus.post(Link::Data,5,1,bad,sizeof(bad));
    assert(l.step(bus)==Packet && !l.completed);
    assert(l.raw.reject==InfoSize && l.raw.rejected==1 && !l.raw.info.full);
    l=openChannel();
    bus.post(Link::Continue,5,1,bad,sizeof(bad));
    assert(l.step(bus)==Packet);
    l=openChannel();
    bus.post(Link::Data,5,1,bad,sizeof(bad),UINT32_MAX);
    assert(l.step(bus)==Packet);
    l=openChannel();
    const auto before=bus.writes;
    bus.at(Fake::desc+4)^=8;
    assert(l.step(bus)==Owned && bus.writes==before);
}

static void measurements() {
    uint32_t p[]={1,10000,8500,0,7720,0,0,0};
    Info i{}; Sample s{}; Raw raw{};
    assert(decodeInfo(p,724,i,raw)==Accepted);
    p[2]=0; assert(decodeInfo(p,724,i,raw)==Full && !raw.info.full);
    p[0]=2; assert(decodeInfo(p,724,i,raw)==Unit);
    uint32_t st[]={2,1700,1200,7400,1,2,2940};
    assert(decodeStatus(st,28,i,s,raw)==Accepted && s.percent==20 && s.external && s.charging && s.ma==1200);
    assert(report(Published,Good,1,s)==(1ULL<<32|3u<<16|20u<<8|8));
    st[1]=0; st[2]=UINT32_MAX;
    assert(decodeStatus(st,28,i,s,raw)==Accepted && !s.percent && !s.currentKnown);
    st[1]=UINT32_MAX; assert(decodeStatus(st,28,i,s,raw)==Capacity);
    st[1]=1800; st[0]=3; assert(decodeStatus(st,28,i,s,raw)==State);
    assert(decodeStatus(st,24,i,s,raw)==StatusSize);

    p[0]=1; p[1]=UINT32_MAX; p[2]=8500; p[4]=0;
    assert(decodeInfo(p,728,i,raw)==Accepted);
    st[0]=0; st[1]=8500; st[4]=UINT32_MAX; st[5]=2;
    assert(decodeStatus(st,28,i,s,raw)==Accepted && s.full && !s.charging && s.external);
    assert(s.maxMah==8500 && s.remainingMah==8500 && !s.designMah);
    st[1]=8499;
    assert(decodeStatus(st,28,i,s,raw)==Accepted && !s.full && s.percent==100);
    st[5]=UINT32_MAX;
    assert(decodeStatus(st,28,i,s,raw)==Power);
    st[4]=2; st[0]=5; st[2]=500;
    assert(decodeStatus(st,28,i,s,raw)==Accepted && !s.external && s.critical && s.ma==-500);
    p[0]=0;
    assert(decodeInfo(p,724,i,raw)==Accepted);
    st[1]=4250; st[3]=UINT32_MAX;
    assert(decodeStatus(st,28,i,s,raw)==Accepted && s.percent==50 && !s.mv);
    assert(!s.currentKnown && !s.maxMah && !s.designMah && !s.remainingMah);
    st[0]=2; st[2]=7400; st[3]=7400; st[4]=4; st[5]=0;
    assert(decodeStatus(st,28,i,s,raw)==Accepted && s.charging && s.external && s.ma==1000);
}

static void recovery() {
    auto l=openChannel();
    uint32_t info[184]={32778,1,9,0,77000,0,1,0,0,0,27};
    info[3+17]=0xdeadbeef; // first model word must never reach diagnostics
    auto sendInfo=[&]() {
        bus.post(Link::Reuse,5,17);
        bus.post(Link::Data,5,1,info,sizeof(info));
        return l.step(bus);
    };
    auto retry=[&]() {
        bus.consume();
        for (int n=0;n<50;++n) assert(l.step(bus)==Good);
        bus.expectRequest(infoOp);
    };
    assert(sendInfo()==Good && l.raw.reject==Full && !l.completed && !l.expected);
    const uint32_t raw[]={Full,1,724,0,77000,0,0,27,0,0,0,0,0,0,0,0};
    assert(!std::memcmp(&l.raw,raw,sizeof(raw)));
    retry();
    info[5]=70000;
    assert(sendInfo()==Good && l.expected==statusOp);
    bus.consume();
    uint32_t status[]={32778,1,1,1,35000,8000,8000,2,0,3000};
    bus.post(Link::Reuse,5,17);
    bus.post(Link::Data,5,1,status,sizeof(status));
    assert(l.step(bus)==Good && l.completed==1 && !l.failures && l.raw.rejected==1);
    assert(l.sample.percent==50 && l.sample.ma==-1000 && !l.sample.maxMah);
    info[5]=UINT32_MAX;
    for (int n=1;n<=3;++n) {
        retry();
        assert(sendInfo()==(n==3 ? Measurement : Good));
        assert(l.completed==1 && l.raw.reject==Full && !l.raw.statusBytes && !l.raw.capacity);
    }
    assert(l.raw.rejected==4);
}

int main() {
    gates(); exchange(); malformed(); measurements(); recovery();
    std::puts("Yoga battery: SMEM ownership, GLINK framing, measurements, redaction, retry and expiry passed");
}
