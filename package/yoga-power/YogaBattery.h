// SPDX-License-Identifier: MIT
// Board protocol and power-source fields adapted from sqlsec/Snapdragon-Hackintosh
// c0d3d9870e02ab16f64d8cd9a497426002b2ec89, tools/stage1-kc/native-display/
// X1EBattery.h, X1EAdspSurvey.h and X1EGopDisplay.cpp. See LICENSE.sqlsec.
#pragma once
#include <stdint.h>

namespace yoga_batt {

enum Stage : uint8_t { Off, Starting, Survey, AwaitVersion, Opening, AwaitInfo, AwaitStatus,
                       Decoded, Published, Stopped };
enum Error : uint8_t { Good, Registration, Thread, Memory, Mapping, Access, Format, Missing,
                       Owned, NoVersion, Channel, Timeout, Packet, Measurement, Publisher, Halt };
constexpr uint32_t smemSize = 0x200000;
constexpr uint64_t smemBase = 0xffe00000ULL;
constexpr uint32_t ipccBase = 0x408000;
constexpr uint32_t batteryOwner = 32778, infoOp = 9, statusOp = 1;
constexpr char channelName[] = "PMIC_RTR_ADSP_APPS";

struct Region { uint32_t offset, size; };
struct Layout { Region desc, tx, rx; };
struct Info { uint32_t unit, design, full, designMv, cycles; };
struct Sample {
    uint32_t percent, mv, cycles, remainingMah, maxMah, designMah, deciK;
    int32_t ma;
    bool external, charging, critical, currentKnown, full;
};

// braw contains only named measurements, never INFO strings, IDs or padding.
enum Reject : uint32_t { Accepted, InfoSize, Unit, Full, StatusSize, State, Capacity, Power };
struct Raw {
    uint32_t reject, rejected, infoBytes;
    Info info;
    uint32_t statusBytes, state, capacity, rate, mv, powerState, source, deciK;
};
static_assert(sizeof(Raw)==16*sizeof(uint32_t), "braw format");

inline uint64_t report(Stage stage, Error error, uint32_t count, const Sample &sample) {
    uint64_t word = stage | uint64_t(error) << 24 | uint64_t(count) << 32;
    if (stage == Published)
        word |= uint64_t(sample.percent) << 8 | uint64_t(sample.external) << 16 |
                uint64_t(sample.charging) << 17;
    return word;
}

// X1E80100 uses the SC8280XP reply layouts (Linux v6.19 qcom_battmgr.c).
// A last full capacity is needed for SOC. Design data is not a denominator
// and can be absent, including for packs reporting energy in mWh.
inline Reject decodeInfo(const uint32_t *p, uint32_t bytes, Info &out, Raw &raw) {
    raw.infoBytes=bytes;
    if (bytes != 724 && bytes != 728) return InfoSize;
    const Info i{p[0], p[1], p[2], p[4], p[7]};
    raw.info=i;
    if (i.unit > 1) return Unit;
    if (!i.full || i.full > 200000) return Full;
    out = i;
    return Accepted;
}
inline bool voltageValid(uint32_t mv) { return mv>=3000 && mv<=25000; }
inline Reject decodeStatus(const uint32_t *p, uint32_t bytes, const Info &i, Sample &out, Raw &raw) {
    raw.statusBytes=bytes;
    if (bytes != 28) return StatusSize;
    raw.state=p[0]; raw.capacity=p[1]; raw.rate=p[2]; raw.mv=p[3];
    raw.powerState=p[4]; raw.source=p[5]; raw.deciK=p[6];
    const uint32_t flags=p[0], capacity=p[1], rate=p[2], mv=voltageValid(p[3]) ? p[3] : 0;
    const bool discharging = flags & 1, charging = flags & 2;
    if (flags>7 || (charging && discharging)) return State;
    if (!i.full || capacity > i.full) return Capacity;
    // charging_source enumerates AC/USB/wireless. Unknown is not proof of
    // external power. BAT_STATUS can report online independently of source.
    const bool sourceKnown=p[5]<=3, powerKnown=p[4]!=UINT32_MAX;
    if (!sourceKnown && !powerKnown && !charging) return Power;
    const bool external=charging || (powerKnown && (p[4]&1)) || (sourceKnown && p[5]);
    const auto mah = [&i](uint32_t value) {
        if (i.unit) return value;
        return voltageValid(i.designMv) ? uint32_t(uint64_t(value)*1000/i.designMv) : 0u;
    };
    const bool known = (i.unit || mv) && rate <= 500000 &&
                       (charging || discharging || rate == 0);
    int32_t ma = known ? int32_t(i.unit ? rate : uint64_t(rate)*1000/mv) : 0;
    if (discharging) ma = -ma;
    const uint32_t percent = uint32_t((uint64_t(capacity)*100+i.full/2)/i.full);
    out = {percent,mv,i.cycles,mah(capacity),mah(i.full),i.design<=200000 ? mah(i.design) : 0u,
           p[6],ma,external,charging,bool(flags&4),known,
           external && !charging && !discharging && capacity==i.full};
    return Accepted;
}

// The active 83ED profile uses an 8 GiB high window and explicitly lists
// low memory offered to XNU. Refuse any alias with that offer.
inline bool excludesSmem(uint64_t base, uint64_t length) {
    return length <= UINT64_MAX-base &&
           (!length || base+length <= smemBase || base >= smemBase+smemSize);
}

// Bus reads are guarded word accesses into the existing APPS/ADSP partition.
// No allocation in SMEM, no writes to the hardware mutex or SMP2P.
template<class Bus>
Error survey(Bus &bus, Layout &out) {
    constexpr uint32_t toc = smemSize-4096;
    uint32_t tag, version, count;
    if (!bus.read(toc,tag) || !bus.read(toc+4,version) || !bus.read(toc+8,count)) return Access;
    if (tag != 0x434f5424 || version != 1 || count > (4096-32)/48) return Format;
    uint32_t base=0, size=0, hosts=0, selected=0;
    for (uint32_t n=0; n<count; ++n) {
        uint32_t e=toc+32+48*n, pair;
        if (!bus.read(e+12,pair)) return Access;
        if (pair!=2 && pair!=0x20000) continue;
        if (base) return Format;
        if (!bus.read(e,base) || !bus.read(e+4,size)) return Access;
        if (!base || base>=toc || size<32 || size>toc-base || ((base|size)&7)) return Format;
        hosts=pair;
        selected=n;
    }
    if (!base) return Missing;
    // Refuse a corrupt TOC pointing our descriptor into another edge.
    for (uint32_t n=0; n<count; ++n) {
        if (n==selected) continue;
        uint32_t e=toc+32+48*n, start, length;
        if (!bus.read(e,start) || !bus.read(e+4,length)) return Access;
        if (length && start<base+size && uint64_t(start)+length>base) return Format;
    }
    uint32_t pair, bytes, end, cached;
    if (!bus.read(base,tag) || !bus.read(base+4,pair) || !bus.read(base+8,bytes) ||
        !bus.read(base+12,end) || !bus.read(base+16,cached)) return Access;
    if (tag!=0x54525024 || pair!=hosts || bytes!=size || end<32 || end>cached ||
        cached>size || (end&7)) return Format;
    Layout layout{};
    uint32_t visited=0;
    for (uint32_t at=32; at<end;) {
        uint32_t pads;
        if (++visited>512 || end-at<16) return Format;
        if (!bus.read(base+at,tag) || !bus.read(base+at+4,bytes) ||
            !bus.read(base+at+8,pads)) return Access;
        const uint32_t front=pads>>16, back=pads&65535;
        if ((tag&65535)!=0xa5a5 || back>bytes || front>end-at-16 ||
            bytes>end-at-16-front || ((front|bytes)&7)) return Format;
        const uint32_t id=tag>>16;
        Region *r = id==478 ? &layout.desc : id==479 ? &layout.tx : id==480 ? &layout.rx : nullptr;
        if (r) {
            if (r->offset || ((bytes-back)&7)) return Format;
            *r={base+at+16+front,bytes-back};
        }
        at+=16+front+bytes;
    }
    if (!layout.desc.offset || !layout.tx.offset || !layout.rx.offset) return Missing;
    if (layout.desc.size<16 || layout.tx.size<128 || layout.rx.size<1024) return Format;
    out=layout;
    return Good;
}
} // namespace yoga_batt
