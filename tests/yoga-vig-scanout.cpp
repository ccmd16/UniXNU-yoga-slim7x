// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the real VIG/CTL/PCC transaction with synthetic MMIO and clock.
// Each pipe and the DSPP acknowledge separately. Never access the panel.
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <map>
#include <vector>
#include "../package/yoga-dpu/YogaVigScanout.h"

using yoga::dpu::hamoa::VigScanout;
using Result=VigScanout::Result;
constexpr uint32_t gop=0xe4800000,slot[]={0x10000000,0x12000000,0x14000000,0x16000000};
constexpr uint32_t ctl=0x15018,frame=0x390ac,colour=1u<<29,half=(1840u<<16)|1472;
constexpr uint32_t vig[]={0x4000,0x6000},pcc[]={0x55700,0x57700};
constexpr uint32_t fmt8=0x237ff,fmt10=0x276ff;
constexpr uint32_t saved(unsigned h,unsigned i){return i?0x100*h+3*i:0;}
constexpr bool ready(){return true;}

struct Bus {
    std::map<uint32_t,uint32_t> words;
    std::vector<uint32_t> writes;
    unsigned barriers{}, failBarrier{}, failWrite{}, checks{}, failCheck{}, ticks{};
    uint64_t elapsedUs{};
    uint32_t mask{}, stuck{}, badRead{}, corrupt{}, failLayout{};
    bool lost{}, clockStopped{}, crossDuringStore{};
    Bus() {
        words[ctl]=0;
        words[frame]=0xffffffffu;
        words[0x150fc]=0x30000;
        for(unsigned h=0;h<2;++h){
            const uint32_t v=vig[h];
            words[v]=words[v+12]=half;
            words[v+8]=1472*h;
            words[v+0x14]=gop;
            words[v+0x24]=2944*4;
            words[v+0x30]=fmt8;
            words[v+0x34]=0x03020001;
            words[v+0x38]=0x80000000;
            words[v+0x44]=0xc0000101;
            words[v+0x48]=0x87;
            for(unsigned i=0;i<13;++i) words[pcc[h]+4*i]=saved(h,i);
        }
    }
    void resetTrace(){
        elapsedUs+=1000ull*ticks; // reset trace counters, keep the bus clock monotonic
        barriers=failBarrier=failWrite=checks=failCheck=ticks=mask=stuck=badRead=corrupt=failLayout=0;
        lost=clockStopped=false;
        writes.clear();
    }
    bool rd(uint32_t off,uint32_t &value){
        assert(words.count(off));
        if(lost || (badRead && off==badRead)) return false;
        value=words.at(off);
        if(corrupt && off==corrupt && !writes.empty()) value^=1;
        if(failLayout && off==failLayout && mask && !words.at(ctl)) value^=1;
        return true;
    }
    bool wr(uint32_t off,uint32_t value){
        bool allowed=(off==ctl);
        for(unsigned h=0;h<2;++h){
            allowed|=off==vig[h]+0x14 || off==vig[h]+0x30 ||
                     (off>=pcc[h] && off<=pcc[h]+48 && !(off&3)) ||
                     (off==0x1513c+4*h && value==16);
        }
        assert(allowed); // no timing, clock, split or mode writes
        if(lost || writes.size()+1==failWrite) return false;
        if(off==ctl){
            assert(barriers==1 && (value==3 || value==(3|colour)));
            mask=value;
        } else assert(barriers==0);
        if(crossDuringStore && off==vig[1]+0x14) ++words[frame];
        writes.push_back(off);
        words[off]=value;
        return true;
    }
    // A DSB has no return code. Model a bus lost at either ordering point
    // by failing the next transaction after that barrier.
    void barrier(){if(++barriers==failBarrier) lost=true;}
    bool healthy(){return ++checks!=failCheck;}
    uint32_t rate=60000;
    uint32_t cadenceMilliHz() const{return rate;}
    uint64_t us() const{return elapsedUs+(clockStopped?0:1000ull*ticks);}
    void advance(){
        assert(mask && barriers==2 && ticks<130);
        ++ticks;
        if(!(ticks%16)) ++words[frame];
        uint32_t ack=ticks>=4?1:0;
        if(ticks>=16) ack|=2;
        if(ticks>=17) ack|=colour;
        words[ctl]&=~(ack&~stuck);
    }
    Result finish(VigScanout &s,Result result){
        if(result!=Result::Pending) return result;
        assert(!ticks && s.dirty && s.pending.mask);
        while(result==Result::Pending) {
            advance();
            result=s.poll(*this);
        }
        return result;
    }
    void front(uint32_t addr,bool wide,bool decode) const{
        assert(!words.at(ctl));
        // Constants include negative S3.15 offsets in 18-bit two's complement.
        constexpr uint32_t xr[]={1,237472,237472,237472,65729,0,0,0,65729,0,0,0,65729};
        for(unsigned h=0;h<2;++h){
            assert(words.at(vig[h]+0x14)==addr && words.at(vig[h]+0x30)==(wide?fmt10:fmt8));
            for(unsigned i=0;i<13;++i)
                assert(words.at(pcc[h]+4*i)==(decode?xr[i]:saved(h,i)));
        }
    }
    void trace(bool fmt,bool pccChange) const{
        assert(barriers==2 && ticks==(pccChange?17u:16u));
        assert(mask==(3|(pccChange?colour:0)));
        unsigned j=0;
        for(unsigned h=0;h<2;++h){
            if(pccChange){
                for(unsigned i=1;i<=12;++i) assert(writes.at(j++)==pcc[h]+4*i);
                assert(writes.at(j++)==pcc[h]); // enable last
                assert(writes.at(j++)==0x1513c+4*h);
            }
            if(fmt) assert(writes.at(j++)==vig[h]+0x30);
            assert(writes.at(j++)==vig[h]+0x14);
        }
        assert(writes.at(j++)==ctl && j==writes.size());
    }
};

static void preflight(){
    for(uint64_t addr:{0ull,0xe4800001ull,0xfffff000ull,0x100000000ull}){
        Bus b; VigScanout s{};
        assert(s.adopt(b,addr)==Result::Fault && b.writes.empty() && s.restore(b)==Result::Visible);
    }
    // The inherited layout, addresses and pitch must all agree.
    Bus ref;
    for(const auto &word:ref.words){
        if(word.first==frame || word.first==ctl || word.first>=pcc[0] ||
           (word.first&0xfff)==0x44 || (word.first&0xfff)==0x48) continue;
        Bus b; VigScanout s{};
        b.words[word.first]^=1;
        assert(s.adopt(b,gop)==Result::Fault && b.writes.empty() && !s.valid);
    }
    Bus b; VigScanout s{};
    {
        Bus plain; VigScanout linear{};
        plain.badRead=pcc[1]+48;
        assert(linear.adopt(plain,gop)==Result::Ready);
        assert(plain.finish(linear,linear.present(plain,slot[0],true,ready))==Result::Visible);
        plain.resetTrace();plain.badRead=pcc[1]+48;
        assert(linear.present(plain,slot[1],true,ready,true)==Result::Fault);
        assert(linear.issue.stage==7 && linear.issue.offset==pcc[1]+48 && plain.writes.empty());
    }
    b.words[ctl]=2;
    assert(s.adopt(b,gop)==Result::Pending && !s.valid && b.writes.empty());
    b.words[ctl]=0;
    assert(s.adopt(b,gop)==Result::Ready && s.adopt(b,gop)==Result::Fault && s.restore(b)==Result::Visible);
    for(uint32_t addr:{0u,gop,0x10000001u,0x18000000u,0x17fff000u})
        assert(s.present(b,addr,false,ready)==Result::Fault);
    assert(s.present(b,slot[0],false,ready,true)==Result::Fault);
    b.words[ctl]=2;
    assert(s.present(b,slot[0],false,ready)==Result::Pending && !s.dirty);
    b.words[ctl]=0;
    b.failCheck=b.checks+1;
    assert(s.present(b,slot[0],false,ready)==Result::Fault);
    unsigned calls=0;
    auto stale=[&]{++calls;assert(b.writes.empty());return false;};
    assert(s.present(b,slot[0],true,stale,true)==Result::Retry && calls==1);
    assert(!s.dirty && s.front==gop && b.writes.empty() && !b.barriers);
}

static void inherited(){
    Bus b; VigScanout s{};
    for(unsigned h=0;h<2;++h) {
        b.words[vig[h]+0x24]|=0x80000000;
        b.words[vig[h]+0x30]=fmt8&~0x100u;
        b.words[vig[h]+0x38]=0;
        b.words[pcc[h]]=1;
    }
    assert(s.adopt(b,gop)==Result::Ready);
    const auto initial=b.words;
    assert(s.present(b,slot[0],true,ready,true)==Result::Fault && !s.dirty);
    assert(s.issue.stage==6 && s.issue.offset==pcc[0] && !s.issue.expected && s.issue.actual==1);
    assert(b.finish(s,s.present(b,slot[0],true,ready))==Result::Visible);
    b.resetTrace();
    b.words[ctl]=2;
    assert(s.present(b,slot[0],true,ready)==Result::Visible && b.writes.empty());
    b.words[ctl]=0;
    assert(b.finish(s,s.restore(b))==Result::Visible);
    for(const auto &item:initial) if(item.first!=frame) assert(b.words.at(item.first)==item.second);
}

static void splitAndEdge(){
    Bus b; VigScanout s{};
    b.words[vig[1]+8]=0;
    b.words[vig[1]+0x14]=gop+1472*4;
    assert(s.adopt(b,gop)==Result::Ready);
    b.crossDuringStore=true;
    assert(s.present(b,slot[1],true,ready)==Result::Pending);
    assert(b.words[vig[1]+0x14]==slot[1]+1472*4);
    b.words[ctl]=0;
    assert(s.poll(b)==Result::Pending && s.front==gop);
    ++b.words[frame];
    assert(s.poll(b)==Result::Visible);
    b.resetTrace();b.crossDuringStore=false;
    assert(b.finish(s,s.restore(b))==Result::Visible && b.words[vig[1]+0x14]==gop+1472*4);
    Bus other; VigScanout bad{};
    other.words[vig[1]+0x14]+=4;
    assert(bad.adopt(other,gop)==Result::Fault && bad.issue.stage==6);
    assert(bad.issue.offset==vig[1]+0x14 && bad.issue.expected==gop && bad.issue.actual==gop+4);
    puts("PASS VIG: equivalent split address, first mismatch, late frame edge during CTL submission");
}

static void dynamicLayout(){
    // Different source splits are equivalent only when each row covers
    // the entire console once, without overlap or a gap.
    for(uint32_t split:{1344u,1472u,1600u}) for(uint32_t x:{0u,128u,split}) {
        Bus b; VigScanout s{};
        const auto delta=(split-x)*4;
        b.words[0x150fc]|=0x80400000u; // outside the X1E fetch table
        for(unsigned h=0;h<2;++h) {
            const auto v=vig[h];
            b.words[v]=b.words[v+12]=(1840u<<16)|(h?2944-split:split);
            b.words[v+8]=h?x:0;
            b.words[v+0x14]=h?gop+delta:gop;
            b.words[v+0x24]|=(0x56a0u+h)<<16;
            b.words[v+0x30]=(fmt8|(1u<<18))^(h<<8);
            b.words[v+0x38]=h?0x80050002u:0x30004u;
            b.words[v+0x44]=0x40000000u+h;
            b.words[v+0x48]=0x100087u+h;
        }
        const auto initial=b.words;
        assert(s.adopt(b,gop)==Result::Ready && b.writes.empty());
        assert(b.finish(s,s.present(b,slot[0],false,ready))==Result::Visible);
        b.trace(false,false);
        assert(b.words.at(vig[1]+0x14)==slot[0]+delta);
        b.resetTrace();
        assert(b.finish(s,s.present(b,slot[3],true,ready))==Result::Visible);
        b.trace(true,false);
        for(unsigned h=0;h<2;++h) assert(b.words.at(vig[h]+0x30)==fmt10);
        assert(b.words.at(vig[1]+0x14)==slot[3]+delta);
        const auto end=b.words.at(vig[1]+0x14)+(1839*2944+x+2944-split)*4;
        assert(end==slot[3]+2944*1840*4);
        b.resetTrace();
        assert(s.present(b,slot[3],true,ready)==Result::Visible && b.writes.empty());
        assert(b.finish(s,s.restore(b))==Result::Visible);
        for(const auto &item:initial) if(item.first!=frame) assert(b.words.at(item.first)==item.second);
    }
    puts("PASS VIG: inherited X1E flags, asymmetric crop + address splits, final byte and exact GOP restore");
}

static void adjacentRefusals(){
    auto deny=[](uint32_t off,uint32_t value,uint32_t expected){
        Bus b; VigScanout s{};
        b.words.at(off)=value;
        assert(s.adopt(b,gop)==Result::Fault && !s.valid && !s.dirty && b.writes.empty());
        assert(s.issue.stage==6 && s.issue.offset==off && s.issue.actual==value &&
               s.issue.expected==expected);
    };
    // All actual VIG and DMA bits, including loss of either owned pipe.
    for(unsigned i:{0u,1u,2u,3u,4u,5u,16u,17u,18u,19u})
        deny(0x150fc,0x30000u^(1u<<i),0x30000u);
    for(auto v:vig) {
        for(unsigned i=0;i<32;++i) {
            if(i!=8 && i!=18) deny(v+0x30,fmt8^(1u<<i),fmt8);
            deny(v+0x34,0x03020001u^(1u<<i),0x03020001u);
            if(i!=1 && i!=2 && i!=16 && i!=17 && i!=18 && i!=31)
                deny(v+0x38,0x80000000u|(1u<<i),0);
        }
        for(unsigned i=0;i<16;++i) deny(v+0x24,11776u^(1u<<i),11776);
        deny(v+12,half+1,half);
        deny(v+8,1u<<16,v==vig[0]?0:1472);
        deny(v,1840u<<16,half);
        deny(v,half-(1u<<16),half);
    }
    deny(vig[0],(1840u<<16)|2944,half);
    deny(vig[1],half-1,half);
    deny(vig[1],half+1,half);
    deny(vig[1]+8,1473,1472);
    for(uint32_t gap:{0u,4u,8u}) {
        Bus b; VigScanout s{};
        b.words[vig[1]+8]=128;
        const auto want=gop+(1472-128)*4;
        b.words[vig[1]+0x14]=want-4+gap;
        if(gap==4) assert(s.adopt(b,gop)==Result::Ready);
        else {
            assert(s.adopt(b,gop)==Result::Fault && s.issue.offset==vig[1]+0x14);
            assert(s.issue.expected==want && s.issue.actual==want-4+gap);
        }
        assert(b.writes.empty());
    }
    puts("PASS VIG: all X1E fetchers, format, unpack, operation, pitch, scale, row gap and overlap refusals");
}

static void ownerChanges(){
    // Even the initially accepted tuning and non-pipe bits must remain
    // unchanged until retirement. Do not restore over a different owner.
    for(unsigned stage=0;stage<3;++stage)
        for(auto off:{0x150fcu,0x4000u,0x6008u,0x600cu,0x4014u,0x6014u,0x6024u,
                      0x4030u,0x6034u,0x4038u,0x6044u,0x4048u}) {
            Bus b; VigScanout s{};
            assert(s.adopt(b,gop)==Result::Ready);
            assert(b.finish(s,s.present(b,slot[0],true,ready))==Result::Visible);
            b.resetTrace();
            if(stage==2) {
                b.failWrite=2; // first address store succeeded, second failed
                assert(s.present(b,slot[1],true,ready)==Result::Fault && s.dirty);
                b.resetTrace();
            }
            const auto before=b.words.at(off);
            b.words.at(off)^=(off==0x150fc || off==0x6024)?0x80000000u:
                             off==0x4038?0x10000u:1u;
            if(stage<2)
                assert(s.present(b,slot[stage],true,ready)==Result::Fault);
            assert(s.restore(b)==Result::Fault && b.writes.empty() && s.front==slot[0]);
            if(stage<2) {
                assert(s.issue.stage==6 && s.issue.offset==off && s.issue.expected==before &&
                       s.issue.actual==b.words.at(off));
            } else assert(s.issue.stage==7 && s.issue.offset==vig[1]+0x14);
            b.words.at(off)=before;
            assert(b.finish(s,s.restore(b))==Result::Visible && !s.dirty && s.front==gop);
        }
    // A valid GOP address or XR format can still be foreign when neither
    // was part of the interrupted address-only transaction.
    for(auto off:{vig[0]+0x14,vig[0]+0x30}) {
        Bus b; VigScanout s{};
        assert(s.adopt(b,gop)==Result::Ready);
        assert(b.finish(s,s.present(b,slot[0],false,ready))==Result::Visible);
        b.resetTrace();
        b.failWrite=2;
        assert(s.present(b,slot[1],false,ready)==Result::Fault && s.dirty);
        b.resetTrace();
        const auto old=b.words.at(off);
        b.words.at(off)=off==vig[0]+0x14?gop:fmt10;
        assert(s.restore(b)==Result::Fault && b.writes.empty());
        b.words.at(off)=old;
        assert(b.finish(s,s.restore(b))==Result::Visible);
        b.trace(false,false); // no redundant format writes
    }
    puts("PASS VIG: foreign owner blocks repeat, flip and partial-store rollback without new writes");
}

static void flips(){
    Bus b; VigScanout s{};
    assert(s.adopt(b,gop)==Result::Ready);
    auto frame=[&](unsigned index,bool wide,bool decode,bool formatChange,bool pccChange){
        b.resetTrace();
        // For b3a8 UNORM explicitly exercise the default, decode disabled.
        const auto r=decode?s.present(b,slot[index],wide,ready,true):s.present(b,slot[index],wide,ready);
        assert(r==Result::Pending && s.front!=slot[index] && s.dirty && b.ticks==0);
        assert(b.finish(s,r)==Result::Visible && s.front==slot[index] && !s.dirty && !s.colourDirty);
        assert(s.xrActive==wide && s.decoding==decode);
        b.trace(formatChange,pccChange);
        b.front(slot[index],wide,decode);
        const auto writes=b.writes.size();
        assert(s.present(b,slot[index],wide,ready,decode)==Result::Visible);
        assert(s.present(b,slot[index],wide,[]{return false;},decode)==Result::Retry);
        assert(writes==b.writes.size() && !s.dirty);
    };
    frame(0,false,false,false,false);
    frame(1,true,false,true,false);
    frame(2,true,true,false,true);
    frame(3,true,true,false,false);
    frame(0,true,false,false,true);
    frame(1,false,false,true,false);
    frame(2,true,true,true,true);
    b.resetTrace();
    assert(b.finish(s,s.restore(b))==Result::Visible && !s.dirty && !s.xrActive && !s.decoding && s.front==gop);
    b.trace(true,true);
    b.front(gop,false,false);
    b.resetTrace();
    assert(s.restore(b)==Result::Visible && b.writes.empty());
}

static void faults(){
    auto fault=[](Bus &b){
        VigScanout s{};
        assert(s.adopt(b,gop)==Result::Ready);
        assert(b.finish(s,s.present(b,slot[0],true,ready,true))==Result::Fault);
        assert(s.dirty && s.colourDirty && s.front==gop);
        assert(s.present(b,slot[1],false,ready)==Result::Fault);
        const auto ticks=b.ticks;
        if(s.pending.mask && b.words[ctl]){
            // Keep pins on an uncertain latch. A recovery can only start
            // after the pending transaction stops fetching.
            assert(s.restore(b)!=Result::Visible);
            b.words[ctl]=0;
            ++b.words[frame];
        }
        b.resetTrace();
        b.failCheck=1; // a latched FSR must not block switching back to GOP
        assert(b.finish(s,s.restore(b))==Result::Visible && !s.dirty && !s.colourDirty && !b.checks);
        b.trace(true,true);
        b.front(gop,false,false);
        return ticks;
    };
    for(unsigned i=1;i<=33;++i){Bus b;b.failWrite=i;fault(b);}
    for(unsigned i=1;i<=2;++i){Bus b;b.failBarrier=i;fault(b);}
    for(uint32_t bit:{1u,2u,colour}){Bus b;b.stuck=bit;assert(fault(b)==50);}
    Bus clock;clock.clockStopped=true;clock.stuck=3;assert(fault(clock)==128);
    Bus fsr;fsr.failCheck=8;assert(fault(fsr)==7);
    Bus late;late.failLayout=vig[1]+0x14;assert(fault(late)==17);
    Bus p;p.corrupt=pcc[1]+4;assert(!fault(p));

    Bus b; VigScanout s{};
    assert(s.adopt(b,gop)==Result::Ready);
    assert(b.finish(s,s.present(b,slot[2],true,ready,true))==Result::Visible);
    b.resetTrace();b.stuck=2;
    assert(b.finish(s,s.restore(b))==Result::Fault && s.front==slot[2] && s.dirty && b.ticks==50);
    // A failed fallback is not a GOP latch. Retry and retire only on success.
    b.resetTrace();
    b.words[ctl]=0;
    assert(s.restore(b)==Result::Visible && s.front==gop && !s.dirty);
    b.front(gop,false,false);
    // A self-clearing flush is insufficient until INTF5 advances.
    assert(s.present(b,slot[1],true,ready)==Result::Pending);
    b.words[ctl]=0;
    assert(s.poll(b)==Result::Pending && s.front==gop);
    ++b.words[frame];
    assert(s.poll(b)==Result::Visible && s.front==slot[1]);
}

int main(){
    for(bool drain:{false,true}) {
        Bus b; VigScanout s{};
        b.rate=90103;b.words[frame]=1946;
        assert(s.adopt(b,gop)==Result::Ready && s.present(b,slot[0],true,ready)==Result::Pending);
        b.words[ctl]=0;b.words[frame]=0;b.ticks=12;
        assert(s.poll(b,drain)==Result::Fault && s.pending.mask && s.dirty);
    }
    preflight();
    inherited();
    splitAndEdge();
    dynamicLayout();
    adjacentRefusals();
    ownerChanges();
    flips();
    faults();
    puts("PASS Yoga VIG: async dual-pipe latch, active repeat, transient CTL, PCC, stale fence, FSR, timeout and GOP rollback");
}
