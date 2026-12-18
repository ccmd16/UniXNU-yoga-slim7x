// SPDX-License-Identifier: MIT
#include "YogaDpuEvidence.h"
#include <cassert>
#include <cstdio>
#ifdef YOGA_COMPARE_DONOR_TIMING
#include "X1EDpuTiming.h"
#endif
using namespace yoga::dpu_evidence;
// DTD timing bytes from the owner's LEN8AC2 EDID, no serial or EDID blob.
static constexpr uint8_t dtd60[]{0x1e,0xcc,0x80,0x50,0xb0,0x30,0x10,0x74,
    0x08,0x20,0x88,0x00,0x38,0xc3,0x10,0x00,0x00,0x1b};
static constexpr uint8_t dtd90[]{0x1e,0xcc,0x80,0x50,0xb0,0x30,0x50,0x70,
    0x08,0x20,0x88,0x00,0x38,0xc3,0x10,0x00,0x00,0x1b};
constexpr auto m60=decodeDtd(dtd60,sizeof(dtd60)), m90=decodeDtd(dtd90,sizeof(dtd90));
static_assert(yogaPanelTiming(m60) && yogaPanelTiming(m90));
static_assert(m60.pixelHz==522540000 && m90.pixelHz==m60.pixelHz);
static_assert(m60.hTotal()==3024 && m90.hTotal()==3024 && m60.vTotal()==2880 && m90.vTotal()==1920);
static_assert(m90.hFront==8 && m90.hSync==32 && m90.vFront==8 && m90.vSync==8);
#ifdef YOGA_COMPARE_DONOR_TIMING
constexpr bool match(TimingWords own,x1e_dpu::X1EDpuTiming5 donor) {
    return own.intfPeriod==donor.intfVsyncPer && own.intfStart==donor.intfDispVStart &&
           own.intfEnd==donor.intfDispVEnd && own.dpTotal==donor.dpTotalHv &&
           own.dpStart==donor.dpStartHv;
}
static_assert(match(dualPipeTiming(m60),x1e_dpu::kTiming60));
static_assert(match(dualPipeTiming(m90),x1e_dpu::kTiming90));
#endif
int main() {
    const PanelMode modes[]{m60,m90};
    for(const auto &m:modes)
        std::printf("EDID %ux%u, totals %ux%u, %.5f Hz\n",m.hActive,m.vActive,m.hTotal(),
                    m.vTotal(),double(m.pixelHz)/(m.vTotal()*m.hTotal()));
    assert(!yogaPanelTiming(decodeDtd(dtd90,17)));
    assert(!yogaPanelTiming(decodeDtd(nullptr,18)));
    auto alien=m90; alien.pixelHz=521540000;
    assert(!dualPipeTiming(alien).intfPeriod);
    alien=m90; alien.progressive=false;
    assert(!dualPipeTiming(alien).intfPeriod);
    constexpr uint64_t colourBytes=2944u*1840u*4, alphaBytes=2944u*1840u;
    const Surface valid{0x62336138,2,colourBytes+alphaBytes,colourBytes,
        {0,11776,2944,1840,4},{colourBytes,2944,2944,1840,1},true,true,true,true};
    assert(inspect(m90,valid)==Admission::Eligible); // synthetic, not hardware
    auto s=valid; s.planeMetadataValidated=false;
    assert(inspect(m90,s)==Admission::MissingProof); // #120 guess is not metadata
    s=valid; s.xr10PipelineConfirmed=false;
    assert(inspect(m90,s)==Admission::MissingProof);
    s=valid;s.colour.stride=2944;
    assert(inspect(m90,s)==Admission::BadLayout);
    s=valid;s.colour.offset=1;
    assert(inspect(m90,s)==Admission::BadLayout);
    s=valid;s.colour.offset=UINT64_MAX-4095;
    assert(inspect(m90,s)==Admission::BadLayout);
    s=valid;s.alpha.offset=colourBytes-4;
    assert(inspect(m90,s)==Admission::BadLayout);
    s=valid;--s.allocation;
    assert(inspect(m90,s)==Admission::BadLayout);
    s=valid;--s.scanoutSlotBytes;
    assert(inspect(m90,s)==Admission::BadLayout);
    s=valid;s.opaqueFullscreen=false;
    assert(inspect(m90,s)==Admission::MissingProof);
    s=valid;s.format=0x42475241;
    assert(inspect(m90,s)==Admission::BadFormat);
    assert(inspect(alien,valid)==Admission::WrongGeometry);
    const PendingFlip pending{340,7,22,true,true};
    const FlipObservation ok{340,7,23,true,true,true,false,false};
    assert(confirm(pending,ok)==FlipProof::Confirmed);
    auto o=ok;o.timedOut=true;
    assert(confirm(pending,o)==FlipProof::HoldForRecovery);
    o=ok;o.cameFromHardware=false;
    assert(confirm(pending,o)==FlipProof::Wait);
    o=ok;o.vblank=22;
    assert(confirm(pending,o)==FlipProof::Wait);
    o=ok;o.doneSerial=339;
    assert(confirm(pending,o)==FlipProof::Wait);
    o=ok;o.generation=8;
    assert(confirm(pending,o)==FlipProof::Wait);
    o=ok;o.flushStillPending=true;
    assert(confirm(pending,o)==FlipProof::Wait);
    o=ok;o.gpuDone=false;
    assert(confirm(pending,o)==FlipProof::Wait);
    auto abandoned=pending;abandoned.ownsFullWindow=false;
    assert(confirm(abandoned,ok)==FlipProof::Wait);
    std::puts("PASS: owner EDID / donor timing parity, explicit XR10 layout and hardware-only flip evidence");
}
