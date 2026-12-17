/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>

namespace yoga::keylease {
constexpr uint64_t GccBase = 0x00100000;
constexpr uint64_t GeniBase = 0x00b80000;
constexpr uint64_t TlmmBase = 0x0f100000;
constexpr uint32_t GccBranch = 0x42004, GccRcgr = 0x42010, GccDfs = 0x42024;
constexpr uint32_t GeniSelect = 0x7c, GeniDivider = 0x48, GeniScl = 0x278;
constexpr uint32_t KbdPin = 67, TpadPin = 3;

/* Linux hamoa.dtsi and GCC X1E/Pinctrl specifications define the offsets.
 * This predicate is deliberately only valid for the exact firmware-preserved
 * 19.2 MHz XO mode. A new calibrated board profile must qualify any other
 * mode; do not program a clock, route, power resource, pin or MMIO here. */
enum class Timing { Good, Unreadable, Changing, Halted, ParentUnknown,
                    ClockSelectionUnproven, TimingNotQualified };

constexpr bool rcgHasMatchingXo(uint32_t cfg) {
    // BI_TCXO parent code 0, no M/N mode, 5-bit QUP HID divider of 0 or 1.
    return (cfg & ((7u<<8)|(3u<<12))) == 0 && (cfg & 31u) <= 1;
}

struct ClockSnapshot { uint32_t branch, root, dfs, cfg, selected, divider, scl; };
constexpr uint32_t configOffset(uint32_t dfs) {
    const uint32_t level = (dfs >> 1) & 15;
    return (dfs & 1u) ? (level < 8 ? GccRcgr + 0x1c + 4*level : 0) : GccRcgr + 4;
}
constexpr bool same(const ClockSnapshot &a, const ClockSnapshot &b) {
    return a.branch==b.branch && a.root==b.root && a.dfs==b.dfs && a.cfg==b.cfg &&
           a.selected==b.selected && a.divider==b.divider && a.scl==b.scl;
}
/* read32 returns false on an inaccessible/non-adopted page. Inputs are
 * normalized offsets inside already-owned/named resource pages. Software
 * ownership and power-vote liveness are separate provider responsibilities. */
template <class Read> constexpr bool sample(Read &read, ClockSnapshot &x) {
    if(!read(GccBase+GccBranch,x.branch) || !read(GccBase+GccRcgr,x.root) ||
       !read(GccBase+GccDfs,x.dfs)) return false;
    const uint32_t offset=configOffset(x.dfs);
    return offset && read(GccBase+offset,x.cfg) && read(GeniBase+GeniSelect,x.selected) &&
           read(GeniBase+GeniDivider,x.divider) && read(GeniBase+GeniScl,x.scl);
}
template <class Read> constexpr Timing timing(Read &read, bool provenSelect, uint32_t selection) {
    if(!provenSelect) return Timing::ClockSelectionUnproven;
    ClockSnapshot first{}, second{};
    if(!sample(read,first) || !sample(read,second)) return Timing::Unreadable;
    if(!same(first,second) || (first.root & 0xf1u)) return Timing::Changing; // update or dirty fields
    if((first.branch | first.root) & (1u<<31)) return Timing::Halted;
    if(!rcgHasMatchingXo(first.cfg)) return Timing::ParentUnknown;
    if(first.selected!=selection) return Timing::ClockSelectionUnproven;
    // Firmware-preserved #94 tuple. For XO, 19.2 MHz/(2*24) is nominal 400 kHz;
    // does not claim measured pulse widths or substitute the Linux timing tuple.
    if(first.divider!=0x21 || first.scl!=0x00702818) return Timing::TimingNotQualified;
    return Timing::Good;
}

/* Low level is device attention, not an IRQ claim. Evaluate only after the
 * provider adopts the relevant pin. GPIO input alone is not ownership. */
template <class Read> constexpr int attention(Read &read, uint32_t pin) {
    if(pin!=KbdPin && pin!=TpadPin) return -1;
    uint32_t before=0, io=0, after=0;
    const uint64_t addr=TlmmBase + 0x1000*pin;
    if(!read(addr,before) || !read(addr+4,io) || !read(addr,after) || before!=after) return -1;
    if((before & (15u<<2)) || (before & (1u<<9)) ||
       ((before & (1u<<11)) && !(before & (1u<<12)))) return -1; // not GPIO input under APSS
    return io&1u ? 0 : 1;
}
} // namespace yoga::keylease
