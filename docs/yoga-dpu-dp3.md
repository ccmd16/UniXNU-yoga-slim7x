# Yoga 83ED / X1E DP3 read-only handoff

[YogaDp3ReadPort](../package/yoga-dpu/YogaDp3ReadPort.h) is an independent
read-only adapter for the existing `package/yoga-dpu/YogaPanelClock.h`.
Hardware status is **NOT RUN**. No provider has been found on this board
that can issue a current display grant. There are no physical addresses,
register mappings, IRQ operations, boot argument changes, device claims
or writes in the adapter.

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

## Required platform integration

A native platform driver must already own active MDSS power and interconnects,
the MMCX power vote, display interface and MDP clocks, and the DP3 link, PHY
and pixel clock. It must be able to bind the current GOP consumer to that panel
and invalidate access atomically with power, remap, mode or route transitions.
Hamoa's DT describes static topology. It cannot create these live grants.

1. The trusted driver supplies a nonzero display identity and `Service`.
   `pin` returns a fresh token with a display-unique, non-reusable generation
   and the attested sizes of three separate resources. Keep the resources
   and power pinned through `unpin`. Reject a token from any other display.
   No token or function pointer comes from the device tree.
2. The driver validates and performs each `readPinned` under its own lifetime
   lock. Any failed read terminates the sample. Even a malformed pinned grant
   must be releasable once. `unpin` always releases and reports whether the
   snapshot remained valid.
3. After `bindGop`, call `ReadPort(service, id).sample()` from the serialized
   display workloop twice during existing startup work, before the first
   refresh query. If timing or authorization is unavailable the existing
   boot rate remains in effect. Keep the current boot-rate path when no owner
   exists. Clear stale evidence on detach or cancellation while stopped.
   Use `beam(out)` for one independently authorized snapshot. A successful
   snapshot does not acknowledge presentation or retire any surface.
4. The next integration test needs proof of a real owner plus a real Darwin
   build. Do not use a successful fixture, a firmware framebuffer, an idle
   controller, a DT address or an externally observed EDID as permission.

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
the pinned sqlsec timing constants. No hardware service implementation,
Darwin kernel link or real panel run is part of these checks.
