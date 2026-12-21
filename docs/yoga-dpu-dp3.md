# Yoga 83ED / X1E DP3 and constrained dual-pipe scanout

[YogaDp3ReadPort](../package/yoga-dpu/YogaDp3ReadPort.h) is an independent
read-only adapter for the existing `package/yoga-dpu/YogaPanelClock.h`.
[YogaHamoaMdss](../package/yoga-dpu/YogaHamoaMdss.h) supplies that read
service and, with a separate exclusive grant, the actual dual-pipe submit
and latch backend. The hardware status is **NOT RUN**.
[YogaDisplay](../package/yoga-usb/YogaDisplay.cpp) now passes the retained
console mapping from the successful primary framebuffer start to
[YogaMdssPlatform](../package/yoga-dpu/YogaMdssPlatform.h) on its workloop.
The firmware framebuffer remains the initial presentation path. A missing
board provider keeps that path and prevents all display MMIO.

## Present boundary

* [UEFI GOP](https://uefi.org/specs/UEFI/2.10/12_Protocols_Console_Support.html#efi-graphics-output-protocol)
  supplies framebuffer memory and graphics mode information.
  [DarwinBoot at 59fcf5d4](https://github.com/UniXNU/DarwinBoot/blob/59fcf5d493a579d1a8a81b758a06686ff23f3910/DarwinBootPkg/Driver/BootVideo.h)
  passes six video words for base, display, row bytes, width, height and
  depth. There are no MDP or DP3 resource leases in those fields.
* [ArmDTPlatform](https://github.com/UniXNU/ArmDTPlatform/blob/e8bd8d5de395c6cbc00d762c1bef57dbd15a448d/ArmDTPlatform.cpp#L164)
  publishes actual arm-io children. The optional `--mdss` board description
  adds `yoga-mdss` under that bus with exact named resource lists. The GOP
  nub keeps its own single memory descriptor.
  [ArmCpu::mapGic](https://github.com/UniXNU/ArmCpu/blob/7620b6517dd101e13467d1bf7eb27602ea6b2d2a/ArmCpu.cpp#L411)
  requires the existing single 24-byte range. Preserve this tuple, as the
  board's `tools/prepare-yoga-qup0-resource-adt.py` also requires.
  The selected [SM8750 feed](https://github.com/IssacL04/UniXNU-sm8750-common/blob/feaa135df4763e3c19a155402e6b17b124a12e13/soc.toml)
  targets a different board. Its SoC resources do not establish a Yoga
  display owner.
* [Hamoa](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/hamoa.dtsi)
  routes INTF5 to DP3. The [Yoga board](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/x1e80100-lenovo-yoga-slim7x.dts)
  routes DP3 to the embedded Samsung panel. The [DP controller binding](https://github.com/torvalds/linux/blob/master/Documentation/devicetree/bindings/display/msm/dp-controller.yaml)
  splits AHB, AUX, LINK, P0 and P1 into separate windows.
  The [DPU 9.2 catalog](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/disp/dpu1/catalog/dpu_9_2_x1e80100.h#L338)
  assigns INTF5 to DP controller 3 and distinguishes VSYNC bit 23 from
  underrun bit 22. Parent MDSS SPI 83 (INTID 115), MDSS child indices and
  individual DPU status bits represent different resources. None is claimed.
* [Same-model sqlsec source](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L7552-L7589)
  checks counter motion. [YogaIntf5Counters](../package/yoga-dpu/YogaIntf5Counters.h)
  observes the active engine, writes 3 to FRAME_LINE_COUNT_EN on a stall
  with missing enable bits and samples again on the workloop timer. A
  non-echoing enable register requires independent frame progress.

## Three separate views

| Existing sampler input | Trusted service resource | Relative byte positions |
| --- | --- | --- |
| MDP | MDP resource 0 | INTF5 + 08, 0c, 1c, 24, a8, ac, b0, 26c hex |
| eDP 0 | DP3 AHB resource 0 | 0 |
| eDP 41c, 420, 428 hex | DP3 LINK resource 2 | 1c, 20, 28 hex |

The logical upper bound in the original sampler does not grant a contiguous
aperture. The read port rejects AUX, P0/P1, status/clear, the other interfaces,
unaligned offsets and every other address. The owner must additionally enforce
its own permissions on every individual access.

## Firmware boot mode

The driver accepts one published `IOPlatformDevice` on the correct DT bus.
It checks each named board property and opens the nub exclusively. It also
requires the existing sleep-disabled board policy, the active framebuffer
power state and an active [idle sleep assertion](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/iokit/IOKit/pwr_mgt/IOPM.h#L328-L333).
It checks [MDSS GDSC and display clock branches](https://github.com/torvalds/linux/blob/master/drivers/clk/qcom/dispcc-x1e80100.c)
and [GCC DISP HF AXI](https://github.com/torvalds/linux/blob/master/drivers/clk/qcom/gcc-x1e80100.c)
through read-only mappings before each operation. `BootTiming` and
`BootPresent` rely on the continuing firmware power and bandwidth setup.
The kernel issues no new PHY, RPMh, MMCX or interconnect votes. The assumption
that the firmware keeps these resources stable still needs physical testing.

The eDP profile records Vsync status for diagnostics. Running DP3 link,
interface and pixel clocks may rely on shared votes. During CB4 operation
the DP3 observer shares the owner's MDP mapping through a restricted read
interface and has no queue ticket. An asynchronous 1020 ms observation
requires advancing frames and a measured cadence in 45–125 Hz. The vertical
total must agree with DP3, allowing a fractional final line. The MDP
clock count per line may differ from the DP3 link width. The owner logs
TIMING_ENGINE_EN independently of the live INTF_STATUS bit. The paired
owner checks CTL0 routing before counter writes, import, latch and restore. A frozen counter prevents the driver from even opening the DMA
domain. A valid clock sample permits examination of the existing dual VIG
configuration.

### Paired CB4 profile

The `mdss-smmu-cb4` property supplies a writable window for CB4 only.
[YogaDpuSmmu](../package/yoga-dpu/YogaDpuSmmu.h) checks the live stage-1
routing for SID 0x1c00 and for 0x1c02 when present. It saves the context,
keeps the boot raster identity mapped and starts four 32 MiB import slots
at 0x10000000. At least three measured edges must follow the CB4 switch.
Programming, polling and restore share the [CB4 readback rules](yoga-141-review.md).
The first failed comparison survives teardown in `fb_cb_readback`.
The first timer covers three periods rounded up plus 1 ms. Each new slot updates up to
eleven leaf pages for the 2944 × 1840 plane, with L2 and TLB synchronization.
An active hit rechecks format, producer and scanout state.

[YogaVigScanout](../package/yoga-dpu/YogaVigScanout.h) snapshots both VIGs
and preserves the firmware split, including unequal widths and combined
byte displacement and X crop. Source and output sizes must match. The
two spans must cover the entire row exactly. Additional X1E DMA or VIG
fetchers prevent handoff. The b3a8 UNORM path leaves PCC untouched.
Only explicit XR-range conversion snapshots PCC. The workloop timer checks
a frame edge after the last CTL store, flush completion and the
two addresses before retirement. An uncertain fetch keeps the memory wired.
Use `fb_cb4` to count hardware latches, as described in the
[log guide](yoga-native-drivers.md).

### Earlier private-buffer profile

A dedicated openable IOMapper must belong to that provider.
On a board with no mapper property, [YogaHamoaDma](../package/yoga-dpu/YogaHamoaDma.h)
can instead check the existing firmware identity context through its three
fixed read-only windows. Translated or ambiguous contexts stay on GOP.
The MMU-500 check accepts matching SIDs 0x1c00 and 0x1c02 in a stage-1
context with translation disabled, both routed through CB4. A different
context bank, a translation-enabled stream, ambiguous matches and an S2CR
bypass are all distinct refusals. This older profile relies on the inherited translation state.

The extended VM aperture can already be occupied by the high memory bank.
In that case [the early XNU reservation](../patches/xnu/yoga-8g-bootstrap.patch)
selects three disjoint runs of 21,667,840 bytes from the loader's otherwise
unused conventional low RAM. The explicit `outside-bs=0` and
`outside-splash-tail=0` controls, display geometry, both exclusion lists,
loader inputs and the console aperture are checked first. Every slot must
fit one accepted run below 4 GiB. A partial set is unusable. These pages
remain outside the general VM allocator and are never donated on teardown.
[YogaMdssBuffers](../package/yoga-dpu/YogaMdssBuffers.h) prepares three
kernel-owned descriptors, verifies every 4 KiB translation and cleans completed
CPU conversions before submission. Only `BootPresent` can write the VIG
addresses and CTL flush in this profile. XR10 still incurs a CPU conversion
to BGRA. Only the paired CB4 path imports IOSurfaces directly.

Sleep uses a deferred acknowledgement. Power-off and restart use a bounded
wait outside the display workloop because [the halt notifications](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/iokit/Kernel/IOPMrootDomain.cpp#L6111-L6129)
are synchronous. An uncertain latch leaves the mappings and wired buffers held.
`yoga_mdss_status()` exports the current Resource in bits 0–7, the last
refusal in bits 8–15, DMA reason in bits 16–23 and buffer reason in
bits 24–31. Phase 17 is timing only.
Phase 18 means the channel attached. The separate queue and confirmation
counters distinguish submitted frames from verified panel latches.

A logical display blank parks the session only after a confirmed firmware
latch. Logical wake must still belong to the same primary console and pass
the acquisition, timing and memory checks in a new epoch. A machine halt,
uncertain latch or owner withdrawal cannot use this path to reopen the
display. After the identity check the owner updates the software timer
and refresh properties to the nearest measured Hz on the same workloop.
The firmware mode is untouched. Check actual client pacing separately.

## Platform and board responsibilities

The separate fully managed `TimingOnly` / `Present` profile requires a
platform driver that owns active MDSS power and interconnects,
the MMCX power vote, display interface and MDP clocks, and the DP3 link, PHY
and pixel clock. It must be able to bind the current GOP consumer to that panel
and invalidate access atomically with power, remap, mode or route transitions.
Hamoa's DT describes static topology. It cannot create these live grants.

1. On the serialized display workloop after `bindGop`, the trusted owner
   supplies `bindPanel` with three retained, uncached kernel-task IOMemoryMaps
   and a nonzero display identity and increasing epoch. The board checks
   [map metadata and physical segments](https://github.com/apple-oss-distributions/xnu/blob/main/iokit/IOKit/IOMemoryDescriptor.h#L840-L891)
   against the exact [MDP](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/hamoa.dtsi#L5237-L5258)
   and [DP3](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/hamoa.dtsi#L5529-L5547)
   subresources. AHB and LINK are read-only. The AUX gap is never read.
   No platform callback, mapping or token may originate in the device tree.
2. The owner keeps these mappings and the mode valid through successful
   unbind. Its nonblocking `pin` serializes against competing operations,
   denies new pins before any revocation and protects the hardware for the
   whole transaction. `current` rechecks authority before each access and
   `unpin` must always release and return the final validity verdict.
   The separate `TimingOnly` path requires read-only MDP, verified DP3 and
   LEN8AC2 binding, link/PHY, clocks, power and interconnects and zero
   scanout IOVAs. Counters must already be enabled.
3. The startup rate remains frozen at first use. Timing observations can
   track the panel independently. In the absence of a valid owner, neither
   startup nor presentation attempts to enable counters or guess a mode.
4. `Present` additionally requires exclusive CTL0/VIG0/VIG1 ownership,
   a working display SMMU, stable linear BGRA8888 and an immutable set
   of four independently backed, readable display-domain mappings. Keep
   the original GOP mapping and three private buffers. Each address must
   be nonzero and page aligned. Each exact 21,667,840 byte interval must fit
   in 32 bits without intersecting any other. The provider cannot infer
   disjoint physical backing from disjoint IOVAs. The owner verifies both
   the physical backing and the producer-fence and cache-clean completion
   in its program pin. No page-table entries are changed by this backend.

## Private-buffer submit and retirement

* The Hamoa path keeps the existing 2944 × 1840 split and 11776-byte pitch.
  It verifies timing, fetch selection, both cropped spans, unchanged
  stride, linear format, unpack pattern, operation mode and old addresses.
  It only writes [VIG0 and VIG1 source addresses](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/disp/dpu1/dpu_hw_sspp.c#L18-L30)
  then orders the two writes before [CTL0 pipe flush](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/disp/dpu1/dpu_hw_ctl.c#L176-L186).
  No timing engine, layer, pixel format, cursor, stride, interrupt control
  or global cache control register is modified. Firmware with any other
  layout remains unsupported. The profile needs confirmation on this unit.
* The [same-model driver](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L9287-L9307)
  uses two VIGs and [defers completion until flush bits clear](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L8639-L8665).
  Here both flush bits must first be observed pending. A later coherent
  hardware INTF5 frame, drained flush, matching mode, two matching source
  readbacks and the same epoch together qualify a latch. An immediate
  self-clear that cannot be witnessed is treated as uncertain. A software
  timer can request another check but cannot establish presentation.
* A refusal before any store leaves the old frame intact. After a partial
  store, failed validation or timeout the affected buffers stay held.
  An orderly return to GOP submits the original IOVA and waits for the same
  latch proof. An uncertain transition requires a positive `fetchStopped`
  from the owner before teardown. A stopped engine by itself does not
  restore the original mode. The platform must re-establish scanout.

### Frame lifetime during power and producer transitions

The platform retries calibration after a power transition during the
initial 10 ms delay or the 1020 ms measurement window. A running DP3
counter alone cannot enable flips. An active pair of VIGs, a valid DMA
lease and three private buffers remain mandatory.

A paired GPU publisher also gates the first BGRA frame. Each transfer
rechecks the queue identity, power generation and producer before it
exposes the prepared frame. A blank request carries the same queue
identity. A changed GPU generation discards the copy. The display
worker does not block the submitter. CPU writes outside the submission
tracker still need independent synchronization.

When recovering the firmware scanout address, the provider first
copies the last confirmed slot and verifies its entire contents.
A failed check leaves the held slots reserved. Firmware fallback uses
a private staging buffer for paired BGRA and scalar XR10 conversion.
That last copy to the active framebuffer still has a tearing risk.

## Offline checks

Run from the device checkout with the pinned sqlsec
`tools/stage1-kc/native-display` directory.

```sh
python3 -B tests/yoga-dpu-dp3.py "$SQLSEC_NATIVE_DISPLAY"
```

Clang ASan/UBSan and static AArch64 Linux QEMU user mode passed. The tests
cover 12 exact words, all byte offsets in both logical views below 0x90000,
18 invalid grants with zero reads, all 21 read-failure positions, pin refusal,
revocation, release count, minimum-size windows and generation changes. The
freestanding arm64e object had zero unresolved imports. Test fixtures use
the pinned sqlsec timing and 10-bit headers for reference. The native
backend runs against memory-backed map objects. Its checks cover all
45 authorization positions during submit and 41 during latch, rollover,
cross-frame refusal, map and IOVA rejection, quarantine, and a return
to GOP. A freestanding arm64e link includes the provider and the extracted
production observation call. The separate `-fapple-kext` build checks
external references to the state owned by `YogaDisplay.cpp`. That compiler
mode internalizes inline variables and would split the producer and consumer.
The platform fixture also runs real board admission, the MMU-500 verifier,
buffer mapping, clock checks, a frozen counter, clock loss and PM recovery
against test doubles for IOKit and the registers.
These tests cannot establish the firmware
layout, IOKit runtime, SMMU ownership, actual latch or panel frame rate.
