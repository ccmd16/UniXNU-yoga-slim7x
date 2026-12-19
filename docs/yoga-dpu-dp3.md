# Yoga 83ED / X1E DP3 and constrained dual-pipe scanout

[YogaDp3ReadPort](../package/yoga-dpu/YogaDp3ReadPort.h) is an independent
read-only adapter for the existing `package/yoga-dpu/YogaPanelClock.h`.
[YogaHamoaMdss](../package/yoga-dpu/YogaHamoaMdss.h) supplies that read
service and, with a separate exclusive grant, the actual dual-pipe submit
and latch backend. The hardware status is **NOT RUN**. No current Yoga
platform service has demonstrated the required live grant. Without that
owner the session is absent, no display registers are touched and the
firmware framebuffer remains the presentation path.

## Present boundary

* [UEFI GOP](https://uefi.org/specs/UEFI/2.10/12_Protocols_Console_Support.html#efi-graphics-output-protocol)
  supplies framebuffer memory and graphics mode information.
  [DarwinBoot at 59fcf5d4](https://github.com/UniXNU/DarwinBoot/blob/59fcf5d493a579d1a8a81b758a06686ff23f3910/DarwinBootPkg/Driver/BootVideo.h)
  passes six video words for base, display, row bytes, width, height and
  depth. There are no MDP or DP3 resource leases in those fields.
* [ArmDTPlatform](https://github.com/UniXNU/ArmDTPlatform/blob/e8bd8d5de395c6cbc00d762c1bef57dbd15a448d/ArmDTPlatform.cpp#L164)
  publishes actual arm-io children. The active Yoga DTS supplies no MDSS
  child, and `YogaDisplay.cpp` currently assigns one GOP memory descriptor.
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
* [Same-model sqlsec source](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L7524)
  scans timing engines and can turn counters on. Here the port permits
  only INTF5 reads and the production sampler refuses disabled counters.

## Three separate views

| Existing sampler input | Trusted service resource | Relative byte positions |
| --- | --- | --- |
| MDP | MDP resource 0 | INTF5 + 00, 04, 08, 0c, 14, 1c, 24, a8, ac, b0, 170 hex |
| eDP 0 | DP3 AHB resource 0 | 0 |
| eDP 41c, 420, 428 hex | DP3 LINK resource 2 | 1c, 20, 28 hex |

The logical upper bound in the original sampler does not grant a contiguous
aperture. The read port rejects AUX, P0/P1, status/clear, the other interfaces,
unaligned offsets and every other address. The owner must additionally enforce
its own permissions on every individual access.

## Platform and board responsibilities

A native platform driver must already own active MDSS power and interconnects,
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

## Submit and retirement

* The Hamoa path keeps the existing 2944 × 1840 split and 11776-byte pitch.
  It verifies timing, fetch selection, both cropped halves, unchanged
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

## Offline checks

Run from the device checkout with the pinned sqlsec
`tools/stage1-kc/native-display` directory.

```sh
python3 -B tests/yoga-dpu-dp3.py "$SQLSEC_NATIVE_DISPLAY"
```

Clang ASan/UBSan and static AArch64 Linux QEMU user mode passed. The tests
cover 15 exact words, all byte offsets in both logical views below 0x90000,
18 invalid grants with zero reads, all 21 read-failure positions, pin refusal,
revocation, release count, minimum-size windows and generation changes. The
freestanding arm64e object had zero unresolved imports. Test fixtures use
the pinned sqlsec timing and 10-bit headers for reference. The native
backend runs against memory-backed map objects. Its checks cover all
45 authorization positions during submit and 41 during latch, rollover,
cross-frame refusal, map and IOVA rejection, quarantine, and a return
to GOP. A freestanding arm64e link includes the provider and the extracted
production observation call. These tests cannot establish the firmware
layout, IOKit runtime, SMMU ownership, actual latch or panel frame rate.
