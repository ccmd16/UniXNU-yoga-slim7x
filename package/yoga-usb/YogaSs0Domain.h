// SPDX-License-Identifier: MIT
#pragma once
#include "YogaSs0Policy.h"

namespace yoga::mouse {
// X1E APPS MMU-500, classic SMRs. Unlike the shared identity domain in
// sqlsec c0d3d987 X1EUsbXhci, this owner can publish only the SS0 SID.
// The descriptor and tables remain wired until the controller is halted
// and the original route has been verified. No global invalidations.
struct Ss0Domain {
    static constexpr uint32_t bytes=256*1024, tableBytes=3*4096, iova=0x40000000;
    static constexpr uint32_t match=0x80000000|sid, none=128, faultMask=0xc00001fe;
    enum Reason : uint32_t { Ok, Read, Geometry, Alias, Shared, NoSlot, NoBank,
        Range, Changed, Write, Mismatch, Sync, Fault, Busy, Restore };
    struct Routes {
        uint32_t count, banks, first, oas, cr, slot, smr, binding;
        uint64_t used[2];
        bool busy(unsigned b) const {return used[b/64]&(1ull<<(b%64));}
    } old{};
    uint32_t mode{}, error{}, bank{}, fsr{}, at{}, actual{};
    bool touched{}, routed{};
    uint64_t bus{};
    uint32_t cb() const {return 0x80000+bank*4096;}
    uint32_t smr() const {return 0x800+old.slot*4;}
    uint32_t binding() const {return 0xc00+old.slot*4;}
    static constexpr uint32_t fields[]={0x10,0x30,0x20,0x24,0x38,0};
    static constexpr uint32_t masks[]={0x38f17,0xc0ffbf,0xffffffe0,0x00ffffff,0xff,0x4fdfd7f9};
    uint32_t saved[6]{},live[6]{},cbar{},cba2r{};
    bool fail(Reason reason,uint32_t offset=0,uint32_t value=0) {
        if(!error){error=reason;at=offset;actual=value;}
        return false;
    }
    template<class IO> bool rd(IO &io,uint32_t off,uint32_t &v) {
        return io.read(off,v) || fail(Read,off);
    }
    template<class IO> bool check(IO &io,uint32_t off,uint32_t expect,uint32_t mask=~0u) {
        uint32_t v;
        return rd(io,off,v) && (!((v^expect)&mask) || fail(Mismatch,off,v));
    }
    template<class IO> bool wr(IO &io,uint32_t off,uint32_t value,uint32_t mask=~0u) {
        // No path to global control, unrelated selectors or another bank.
        const auto field=off-cb();
        bool allowed=off==smr() || off==binding() || off==0x1000+4*bank ||
            off==0x1800+4*bank || field==0x618 || field==0x7f0;
        for(auto f:fields) if(field==f) allowed=true;
        if(!allowed || bank<=4 || bank>=old.banks || old.slot>=old.count ||
            !io.write(off,value)) return fail(Write,off);
        return !mask || check(io,off,value,mask);
    }
    template<class IO> bool scan(IO &io,Routes &r) {
        uint32_t id,id1,id2;
        if(!rd(io,0,r.cr) || !rd(io,0x20,id) || !rd(io,0x24,id1) || !rd(io,0x28,id2)) return false;
        r.count=id&255;r.banks=id1&255;r.first=(id1>>16)&255;r.oas=(id2>>4)&15;
        if((r.cr&9) || (id&0x48000000)!=0x48000000 || ((id>>9)&15)<13 ||
           !r.count || r.count>128 || (id1>>28)!=6 || r.banks<=4 || r.banks>128 ||
           r.first>=r.banks || !(id2&4096) || r.oas>5) return fail(Geometry);
        unsigned empty=none;
        r.slot=none;
        for(unsigned i=0;i<r.count;i++) {
            uint32_t m,b;
            if(!rd(io,0x800+i*4,m)) return false;
            if(!(m>>31)) {if(empty==none) empty=i;continue;}
            if(!rd(io,0xc00+i*4,b)) return false;
            if(!(b&0x30000)) {
                const auto n=b&255;
                if(n>=r.banks) return fail(Geometry);
                r.used[n/64]|=1ull<<(n%64);
            }
            if((m^sid)&(0x7fffu&~(m>>16))) continue;
            if((m&0x8000) || r.slot!=none) return fail(Alias);
            r.slot=i;r.smr=m;r.binding=b;
        }
        // Inherited, untranslated DMA needs no register change at all.
        if(r.slot==none && (r.cr&1024)) {
            if(empty==none) return fail(NoSlot);
            r.slot=empty;
            if(!rd(io,0x800+4*empty,r.smr) || !rd(io,0xc00+4*empty,r.binding)) return false;
        }
        return true;
    }
    static bool direct(const Routes &r) {
        return r.slot==none || ((r.smr>>31) && (r.binding&0x30000)==0x10000);
    }
    template<class IO> bool same(IO &io,bool installed) {
        Routes now{};
        if(!scan(io,now)) return false;
        if(old.slot!=now.slot || old.count!=now.count || old.banks!=now.banks ||
           old.oas!=now.oas || old.first!=now.first || ((old.cr^now.cr)&1024) ||
           now.smr!=(installed?match:old.smr) ||
           now.binding!=(installed?bank:old.binding)) return fail(Changed);
        if(!bank) return true;
        if(!installed) return !now.busy(bank) || fail(Changed);
        return exclusive(io);
    }
    template<class IO> bool exclusive(IO &io) {
        for(unsigned i=0;i<old.count;i++) {
            uint32_t m,b;
            if(i==old.slot) continue;
            if(!rd(io,0x800+4*i,m)) return false;
            if((m>>31) && (!rd(io,0xc00+4*i,b) || (b&0x300ff)==bank)) return fail(Changed);
        }
        return true;
    }
    template<class IO> bool flush(IO &io) {
        if(!wr(io,cb()+0x618,0,0) || !wr(io,cb()+0x7f0,0,0)) return false;
        for(unsigned i=0;i<1000;i++) {
            uint32_t status;
            if(!rd(io,cb()+0x7f4,status)) return false;
            if(!(status&1)) return true;
            io.delay(1);
        }
        return fail(Sync);
    }
    template<class IO> bool ownsBank(IO &io) {
        if(!check(io,smr(),match) || !check(io,binding(),bank,0x30300ff) ||
           !check(io,0x1800+4*bank,1,1) || !check(io,0x1000+4*bank,0x1f300,0x3f300)) return false;
        for(unsigned i=0;i<6;i++) if(!check(io,cb()+fields[i],live[i],masks[i])) return false;
        return true;
    }
    template<class IO> bool healthy(IO &io) {
        if(!bank) return true;
        uint32_t status;
        if(!rd(io,cb()+0x58,status)) return false;
        if(status&faultMask) {fsr=status;return fail(Fault);}
        return ownsBank(io);
    }
    template<class IO> bool open(IO &io,uint64_t pa,volatile uint64_t *tables) {
        if(mode || error || touched || !io.halted()) return fail(Busy);
        if(!scan(io,old)) return false;
        constexpr unsigned widths[]={32,36,40,42,44,48};
        if(!pa || (pa&65535u) || pa>(1ull<<widths[old.oas])-bytes-tableBytes) return fail(Range);
        if(direct(old)) {mode=1;bus=pa;return same(io,false);}
        if(old.smr>>31) {
            if(old.smr!=match || (old.binding&0x30000)==0x30000 ||
               (!(old.binding&0x30000) && (old.binding&255)==4)) return fail(Shared,smr(),old.smr);
        }
        if(!tables || (uintptr_t(tables)&4095)) return fail(Range);
        for(unsigned b=old.banks;b>5 && b>old.first;) {
            --b;
            if(old.busy(b) || !io.select(b)) continue;
            uint32_t ctl,status;
            if(!io.read(0x80000+b*4096,ctl) || (ctl&1) ||
               !io.read(0x80058+b*4096,status) || (status&faultMask)) continue;
            bank=b;break;
        }
        if(!bank) return fail(NoBank);
        if(!rd(io,0x1000+4*bank,cbar) || !rd(io,0x1800+4*bank,cba2r)) return false;
        for(unsigned i=0;i<6;i++) if(!rd(io,cb()+fields[i],saved[i])) return false;
        if(saved[5]&1) return fail(Busy);
        // Uncached contiguous pages after the ring arena. 32-bit IOVA,
        // normal-NC, RW, shareable, nG, PXN/UXN. Tables are not DMA data.
        const uint64_t pt=pa+bytes;
        for(unsigned i=0;i<tableBytes/8;i++) tables[i]=0;
        tables[iova>>30]=(pt+4096)|3;
        tables[512]=(pt+8192)|3;
        for(unsigned i=0;i<bytes/4096;i++) tables[1024+i]=(pa+4096*i)|0x60000000000f43ull;
        io.sync();
        live[0]=(7u<<15)|old.oas;live[1]=0x80a00020;
        live[2]=uint32_t(pt);live[3]=uint32_t(pt>>32)|(bank<<16);
        live[4]=(saved[4]&~255u)|0x44;live[5]=0x1027;
        if(!same(io,false) || !io.halted() || !check(io,cb(),0,1)) return fail(Busy);
        touched=true;
        if(!wr(io,0x1800+4*bank,1,1) || !wr(io,0x1000+4*bank,0x1f300,0x3f300)) return false;
        for(unsigned i=0;i<5;i++) if(!wr(io,cb()+fields[i],live[i],masks[i])) return false;
        if(!flush(io) || !wr(io,cb(),live[5],masks[5]) || !same(io,false) || !io.halted()) return fail(Busy);
        routed=true;
        if(!wr(io,binding(),bank,0x30300ff) || (old.smr!=match && !wr(io,smr(),match)) ||
           !same(io,true) || !healthy(io)) return false;
        bus=iova;mode=2;
        return true;
    }
    template<class IO> bool close(IO &io) {
        if(!touched) return true;
        if(!io.halted() || !exclusive(io)) return fail(Busy);
        if(mode==2 && (!same(io,true) || !ownsBank(io))) return fail(Changed);
        if(routed) {
            uint32_t m,b;
            if(!rd(io,smr(),m) || !rd(io,binding(),b) || (m!=match && m!=old.smr) ||
               (b!=bank && b!=old.binding)) return fail(Changed);
            // Unpublish a newly allocated selector before restoring its S2CR.
            if(m!=old.smr && !wr(io,smr(),old.smr)) return false;
            if(b!=old.binding && !wr(io,binding(),old.binding,0x30300ff)) return false;
            routed=false;
        }
        if(!same(io,false) || !wr(io,cb(),0,1) || !flush(io)) return false;
        for(unsigned i=0;i<5;i++) if(!wr(io,cb()+fields[i],saved[i],masks[i])) return false;
        if(!wr(io,0x1800+4*bank,cba2r,1) || !wr(io,0x1000+4*bank,cbar,0x3ffff) ||
           !wr(io,cb(),saved[5],masks[5])) return fail(Restore);
        touched=false;
        return true;
    }
};
}
