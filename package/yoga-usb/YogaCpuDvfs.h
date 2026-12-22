// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// X1E80100 AP CPUCP TX0, Linux v6.16 arch/arm64/boot/dts/qcom/x1e80100.dtsi.
// SCMI Performance protocol as in drivers/firmware/arm_scmi/perf.c.
// DESCRIBE_LEVELS is 4. Never send 5 (LIMITS_SET) or change thermal limits.
namespace yoga::cpu {
constexpr unsigned Clusters=3, MaxLevels=64, MaxWords=(512-32)/4;
constexpr uint32_t Unknown=UINT32_MAX;
enum Command : unsigned { Version=0, Attributes=1, Domain=3, Describe=4, Limits=6, Set=7, Get=8 };
enum State : unsigned {
    Off, Starting, Probed, Running, Thermal, Waiting, Halted,
    ThreadError=16, Mapping, Busy, Access, Timeout, Channel, Header, Length, Rejected,
    Unsupported, BadTable, BadLevel, Changed, Unconfirmed, BadLimits, SensorFault
};

struct Sample {
    unsigned mhz=0,duty=0;
    int peak=-1;
    bool valid=false;
    uint32_t packed() const {
        return mhz|(duty<<13)|((peak<0?2047u:unsigned(peak))<<20)|(uint32_t(valid)<<31);
    }
};

struct Cluster {
    uint32_t levels[MaxLevels]{};
    unsigned count=0,initial=0,current=0,low=0,high=0;
    unsigned hold=0,quiet=0;
    uint32_t request=Unknown,observed=Unknown;
    bool limits=false,changed=false;
    unsigned rank(uint32_t level) const {
        for(unsigned i=0;i<count;++i) if(levels[i]==level) return i;
        return MaxLevels;
    }
    unsigned target(const Sample &sample,int hottest,bool ready,unsigned hint=0) {
        if(!changed && (!ready || (!sample.mhz && hottest<750))) return current;
        // Use ranks from this cluster's own table. No MHz-to-level guesses.
        const unsigned mid=count/2, light=count/4;
        // Target the middle ranks independently, including short UI work
        // diluted by a 50 ms AMU sample. Require a recent, nonzero AMU sample.
        const unsigned top=count-1;
        unsigned goal=sample.duty>=78?top:sample.duty>=60?(top*3+3)/4:
                      sample.duty>=35?mid:sample.duty>=18?(top*3+7)/8:light;
        if(hint && ready && sample.mhz && hottest<750) {
            const unsigned floor=hint==3?(top*5+5)/6:hint==2?(top*2+2)/3:mid;
            if(goal<floor) goal=floor;
        }
        if(!ready || !sample.mhz) {
            hold=quiet=0;
            // No speculative initial SET, and never increase a missing sample.
            goal=!changed?current:!ready?low:(initial<light?initial:light);
            if(goal>current) goal=current;
        } else if(goal>=current) {
            hold=hint?1:3; quiet=0;
        } else if(hold) {
            --hold; goal=current;
        } else if(++quiet<2) {
            goal=current;
        } else {
            quiet=0;
            if(goal+2<current) goal=current-2;
        }
        const unsigned cap=hottest>=850?0:hottest>=800?light:hottest>=750?mid:count-1;
        if(goal>cap) goal=cap;
        if(hottest>=750 && goal>current) goal=current;
        if(goal>high) goal=high;
        if(goal<low) goal=low;
        if(goal>current && (!ready || !sample.mhz || hottest>=750)) return current;
        return goal;
    }
};

// Single serialized AP owner. All channel accesses go through checked
// 32-bit I/O. An uncertain handoff permanently closes this writer.
struct Governor {
    Cluster cluster[Clusters]{};
    uint32_t reply[MaxWords]{},token=0,lastHeader=0,words=0;
    unsigned ticks=0;
    State state=Off;
    uint32_t detail=0;
    bool failed() const {return state>=ThreadError;}
    bool fail(State error) {state=error;return false;}
    uint32_t status() const {return uint32_t(state)|detail;}
    template<class Bus> bool transfer(Bus &bus,Command cmd,unsigned c=0,uint32_t arg=0) {
        if(failed() || state==Halted) return false;
        if(bus.halting()) return fail(Halted);
        detail=unsigned(cmd)<<8;
        if(c>=Clusters || !(cmd==Version || cmd==Attributes || cmd==Domain ||
           cmd==Describe || cmd==Limits || cmd==Get || cmd==Set)) return fail(Unsupported);
        if(cmd==Set && cluster[c].rank(arg)>=cluster[c].count) return fail(BadLevel);
        uint32_t channel=0,previous=0;
        if(!bus.read(4,channel) || !bus.read(24,previous)) return fail(Access);
        if(channel!=1) return fail(Busy);
        if(lastHeader && previous!=lastHeader) return fail(Changed);
        const unsigned n=(cmd==Version || cmd==Attributes)?0:(cmd==Set || cmd==Describe)?2:1;
        token=(token+1)&1023;
        const uint32_t header=(token<<18)|(0x13u<<10)|unsigned(cmd);
        // Once the channel is claimed, finish the bounded transaction
        // even if shutdown starts. Never clear an unacknowledged request.
        if(bus.halting()) return fail(Halted);
        if(!bus.write(4,0) || !bus.write(16,0) || !bus.write(20,4+n*4) ||
           !bus.write(24,header) || (n && !bus.write(28,c)) ||
           (n==2 && !bus.write(32,arg)) || !bus.ring()) return fail(Access);
        for(unsigned i=0;;++i) {
            if(!bus.read(4,channel)) return fail(Access);
            if(channel==1) break;
            if(channel) return fail(Channel);
            if(i==500) return fail(Timeout);
            bus.wait();
        }
        bus.acquire();
        uint32_t echoed=0,length=0,code=0;
        if(!bus.read(24,echoed) || !bus.read(20,length)) return fail(Access);
        if(echoed!=header) return fail(Header);
        if(length<8 || (length&3) || length>8+MaxWords*4) return fail(Length);
        if(!bus.read(28,code)) return fail(Access);
        detail|=code<<16;
        if(code) return fail(Rejected);
        words=(length-8)/4;
        for(unsigned i=0;i<words;++i)
            if(!bus.read(32+4*i,reply[i])) return fail(Access);
        if(!bus.read(4,channel) || !bus.read(24,echoed)) return fail(Access);
        if(channel!=1 || echoed!=header) return fail(Changed);
        lastHeader=header;
        return true;
    }
    template<class Bus> bool readLevel(Bus &bus,unsigned c) {
        if(!transfer(bus,Get,c)) return false;
        if(words!=1) return fail(Length);
        auto &d=cluster[c];
        d.observed=reply[0];
        d.current=d.rank(d.observed);
        return d.current<d.count || fail(BadLevel);
    }
    template<class Bus> bool readLimits(Bus &bus,unsigned c) {
        auto &d=cluster[c];
        if(!d.limits) return true;
        if(!transfer(bus,Limits,c)) return false;
        if(words!=2) return fail(Length);
        d.high=d.rank(reply[0]); d.low=d.rank(reply[1]);
        return (d.high<d.count && d.low<=d.high) || fail(BadLimits);
    }
    template<class Bus> bool probe(Bus &bus) {
        if(state!=Off) return false;
        state=Starting;
        if(!transfer(bus,Version)) return false;
        const unsigned version=reply[0]>>16;
        if(words!=1 || version<2 || version>4) return fail(Unsupported);
        if(!transfer(bus,Attributes)) return false;
        if(words!=4 || (reply[0]&65535)<Clusters) return fail(Unsupported);
        for(unsigned c=0;c<Clusters;++c) {
            auto &d=cluster[c];
            if(!transfer(bus,Domain,c)) return false;
            if(words!=8 || !(reply[0]&(1u<<30)) || (reply[1]&0xfffffu)>100000)
                return fail(Unsupported);
            d.limits=reply[0]&(1u<<31);
            const bool indexed=version==4 && (reply[0]&(1u<<25));
            const unsigned stride=version==4?5:3;
            unsigned total=0;
            uint32_t prev=0;
            do {
                if(!transfer(bus,Describe,c,d.count)) return false;
                if(!words) return fail(Length);
                const unsigned n=reply[0]&65535,remaining=reply[0]>>16;
                if(!n || words!=1+n*stride || d.count+n+remaining>MaxLevels ||
                   (total && d.count+n+remaining!=total)) return fail(BadTable);
                total=d.count+n+remaining;
                for(unsigned i=0;i<n;++i) {
                    const auto *entry=&reply[1+i*stride];
                    const auto level=entry[indexed?4:0];
                    if(level==Unknown || (d.count && entry[0]<=prev) ||
                       d.rank(level)!=MaxLevels) return fail(BadTable);
                    prev=entry[0];
                    d.levels[d.count++]=level;
                }
            } while(d.count<total);
            if(d.count<3) return fail(BadTable);
            d.high=d.count-1;
            if(!readLimits(bus,c) || !readLevel(bus,c)) return false;
            d.initial=d.current;
        }
        state=Probed; detail=0;
        return true;
    }
    template<class Bus> bool tick(Bus &bus,const Sample (&sample)[Clusters],unsigned hint=0) {
        if(state<Probed || state>Waiting) return false;
        if(bus.halting()) return fail(Halted);
        const bool refresh=++ticks%10==0;
        bool ready=true,active=false;
        int peak=-1;
        for(const auto &s:sample) {
            ready&=s.valid;
            active|=s.mhz!=0;
            if(s.peak>peak) peak=s.peak;
        }
        state=!ready?Waiting:peak>=750?Thermal:active?Running:Waiting;
        for(unsigned c=0;c<Clusters;++c) {
            auto &d=cluster[c];
            const unsigned target=d.target(sample[c],peak,ready,hint);
            if(target==d.current && !refresh) continue;
            const unsigned old=d.current;
            // Refresh the limit and actual level before each transition.
            // A competing agent or a firmware cap takes precedence.
            if(!readLimits(bus,c) || !readLevel(bus,c)) return false;
            if(d.current!=old) return fail(Changed);
            if(target==old || target<d.low || target>d.high || (!ready && target>old)) continue;
            d.request=d.levels[target];
            if(!transfer(bus,Set,c,d.request)) return false;
            if(words) return fail(Length);
            d.changed=true;
            bus.settle();
            if(!readLevel(bus,c)) return false;
            if(d.current!=target) return fail(Unconfirmed);
        }
        detail=0;
        return true;
    }
};
} // namespace yoga::cpu
