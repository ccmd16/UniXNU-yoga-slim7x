// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Portable preflight evidence only. No display ownership, MMIO, DMA mapping,
// programming, descriptor discovery or mode changes are implemented here.
namespace yoga::dpu_evidence {
struct PanelMode {
    uint32_t pixelHz, hActive, hBlank, hFront, hSync, vActive, vBlank, vFront, vSync;
    bool progressive;
    constexpr uint32_t hTotal() const { return hActive+hBlank; }
    constexpr uint32_t vTotal() const { return vActive+vBlank; }
};
constexpr PanelMode decodeDtd(const uint8_t *d, unsigned bytes) {
    if (!d || bytes!=18 || !(d[0] || d[1])) return {};
    return {(uint32_t(d[1])*256u+d[0])*10000u,
            uint32_t(d[2])+((uint32_t(d[4])&0xf0u)<<4),
            uint32_t(d[3])+((uint32_t(d[4])&0x0fu)<<8),
            uint32_t(d[8])+((uint32_t(d[11])&0xc0u)<<2),
            uint32_t(d[9])+((uint32_t(d[11])&0x30u)<<4),
            uint32_t(d[5])+((uint32_t(d[7])&0xf0u)<<4),
            uint32_t(d[6])+((uint32_t(d[7])&0x0fu)<<8),
            uint32_t(d[10]>>4)+((uint32_t(d[11])&0x0cu)<<2),
            uint32_t(d[10]&15u)+((uint32_t(d[11])&3u)<<4),
            !(d[17]&0x80u)};
}
constexpr bool yogaPanelTiming(const PanelMode &m) {
    // The captured LEN8AC2 modes and same-model donor agree on these totals.
    // A different EDID/panel requires separate timing validation.
    return m.progressive && m.pixelHz==522540000 && m.hActive==2944 && m.vActive==1840 &&
           m.hBlank==80 && m.hFront==8 && m.hSync==32 &&
           (m.vBlank==1040 || m.vBlank==80) && m.vFront==8 && m.vSync==8;
}
struct TimingWords {
    uint32_t intfPeriod, intfStart, intfEnd, dpTotal, dpStart;
};
constexpr TimingWords dualPipeTiming(const PanelMode &m) {
    if (!yogaPanelTiming(m)) return {};
    const uint32_t half=m.hTotal()/2;
    return {half*m.vTotal(), half*m.vBlank+m.hBlank/2, half*m.vTotal()-1,
            (m.vTotal()<<16)|m.hTotal(),
            ((m.vBlank-m.vFront)<<16)|(m.hBlank-m.hFront)};
}
struct Plane {
    uint64_t offset, stride; // From actual plane metadata; never infer from a global stride.
    uint32_t width, height, bytesPerPixel;
};
struct Surface {
    uint32_t format, planes;
    uint64_t allocation, scanoutSlotBytes;
    Plane colour, alpha;
    bool planeMetadataValidated, linear, opaqueFullscreen;
    bool xr10PipelineConfirmed; // Actual BGR packing and PCC/colour processing.
};
enum class Admission { BadFormat, MissingProof, WrongGeometry, BadLayout, Eligible };
constexpr bool planeSpan(const Plane &p,uint64_t limit) {
    return p.width && p.height && p.bytesPerPixel && p.offset<=limit &&
           p.stride>=uint64_t(p.width)*p.bytesPerPixel &&
           p.height<=(limit-p.offset)/p.stride;
}
constexpr Admission inspect(const PanelMode &m,const Surface &s) {
    if (s.format!=0x62336138u || s.planes!=2) return Admission::BadFormat; // b3a8
    if (!s.planeMetadataValidated || !s.linear || !s.opaqueFullscreen ||
        !s.xr10PipelineConfirmed) return Admission::MissingProof;
    if (!yogaPanelTiming(m) || s.colour.width!=m.hActive || s.colour.height!=m.vActive ||
        s.alpha.width!=m.hActive || s.alpha.height!=m.vActive) return Admission::WrongGeometry;
    if (s.colour.bytesPerPixel!=4 || s.alpha.bytesPerPixel!=1 ||
        s.colour.offset%4096u || s.colour.stride%4u || s.colour.stride>65535u ||
        !planeSpan(s.colour,s.allocation) || !planeSpan(s.alpha,s.allocation) ||
        s.colour.height>s.scanoutSlotBytes/s.colour.stride) return Admission::BadLayout;
    if (s.colour.offset+s.colour.height*s.colour.stride>s.alpha.offset &&
        s.alpha.offset+s.alpha.height*s.alpha.stride>s.colour.offset) return Admission::BadLayout;
    return Admission::Eligible;
}
struct PendingFlip {
    uint64_t serial, generation, submitVblank;
    bool producerReadyAtSubmission, ownsFullWindow;
};
struct FlipObservation {
    uint64_t doneSerial, generation, vblank;
    bool cameFromHardware, gpuDone, matchingPipeMaskKnown, flushStillPending, timedOut;
};
enum class FlipProof { Wait, HoldForRecovery, Confirmed };
constexpr FlipProof confirm(const PendingFlip &p,const FlipObservation &o) {
    if (o.timedOut) return FlipProof::HoldForRecovery;
    if (!p.serial || !p.generation || !p.ownsFullWindow || !p.producerReadyAtSubmission ||
        o.generation!=p.generation || p.serial!=o.doneSerial ||
        !o.gpuDone || !o.cameFromHardware || o.vblank<=p.submitVblank ||
        !o.matchingPipeMaskKnown || o.flushStillPending) return FlipProof::Wait;
    return FlipProof::Confirmed;
}
}
