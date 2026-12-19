# Yoga 83ED active timing handoff

The [board adapter](../package/yoga-dpu/YogaPanelClock.h) is included by
[YogaDisplay.cpp](../package/yoga-usb/YogaDisplay.cpp) in the existing
[GopFramebuffer build](../scripts/build-yoga-display.py). After validating
the console twice the driver hands off the active GOP width, height, stride,
depth and rotation through `bindGop` before starting the display. The board
supplies only the framebuffer range. With no MDP and eDP owner the path
retains the current `vsync=60` software setting and performs no register reads.

## Upstream interface

[NativeLegacyDisplay.cpp](https://github.com/UniXNU/GopFramebuffer/blob/2bb3503f0d6206a14011abe5104448e82700f19d/NativeLegacyDisplay.cpp#L367)
provides the weak `native_legacy_refresh_hz` hook.
`startVsync` at line 1333 caches the interval. `registerService` at line
1491 and `getRefreshAttributes` at line 1503 query again. The board's
strong definition calls `rateForStart` and freezes the first choice.
With no qualified measurement it returns the existing boot setting, including
missing, disabled and invalid values. The hook executes no hardware callbacks.
The existing direct path at line 722 requires a separate platform mapping and
state contract. This adapter supplies neither and leaves that path disabled.

The tests use [sqlsec's same-model X1EDpuTiming.h](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display/X1EDpuTiming.h)
as an external BSD-2-Clause-Patent reference. The board derives the five
timing words from the [two EDID modes](yoga-dpu-preflight.md) and checks
the observed period and vertical blanking in both engines. The tests compare
each mode with `x1eReadTiming5` and `x1eComputeMilliHz`. The callbacks cover
INTF5 timing enable, configuration, programmable fetch, sync, period,
display start/end, frame and line, and eDP version, active, total and start.
[XnuDisplay::initDpuVsync](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L7524)
searches interfaces and may enable counters. The Yoga adapter confines
observations to INTF5. If both line and frame counters are not already
enabled at offset `+0xa8`, it returns `CountersOff`. There are no write,
IRQ, sleep or mode switch callbacks. The upstream MDSS interrupt path at
line 9521 needs a separate controller mapping and interrupt ownership.

## Contract for the next board integration

1. Before attaching the primary display, its platform owner must establish
   the active LEN8AC2 path and validate power, clocks, pixel clock, GOP
   geometry, INTF5 routing, and separately owned MDP and eDP windows.
   GOP framebuffer memory alone supplies no such capability. The provider
   must confine every read to its grant and reject a stale generation.
   A successful acquire pins the windows until exactly one release.
2. Call `sampleForStart` twice on the serialized owner workloop, 1–2 seconds
   apart during other startup work. It does no waiting. Within one sample
   the same frame must bracket both five-word reads in at most 1 ms. Across
   samples the generation and mode must agree. Frequency tolerance is
   1,200 mHz for integer frame quantization and read skew. The owner must
   bump the generation on a mode, power or mapping change. Independent
   `readBeam` calls can report a bracketed frame number, line, total lines,
   first active line and timestamp. Blanking is inferred from the observed
   line position. This is a snapshot without an IRQ or latch notification.
3. After the second sample proceed immediately to attach under that same
   owner. If evidence arrives late, keep the software setting for this
   lifecycle. On cancellation or grant loss before attach, discard the
   result via `resetWhileStopped`. After attach, quiesce consumers and
   stop the upstream timer before resetting. The adapter retains no mappings,
   provider pointers or lease handles.
4. Before testing the board, compile and link the real Darwin target
   with its pinned XNU headers and verify which hook won symbol resolution.
   A future read-only run should log status, frame delta, elapsed ns,
   measured mHz and software timer rate together. A consistent rate confirms
   cadence only. Hardware vblank, panel latch, GPU completion, XR10 colour
   and alpha ownership and frame retirement still need separate evidence.
   A panel mode switch requires separate hardware support.

## Offline verification

From the board checkout with Clang, LLVM nm and an AArch64 Linux toolchain,
supply the two pinned source directories.

```sh
python3 -B tests/yoga-dpu-timing.py "$GOP_FRAMEBUFFER" "$SQLSEC_NATIVE_DISPLAY" --qemu --link
```

The test checks normalized upstream file hashes and extracts the unchanged
weak function and the actual board override for standalone links. It tests
the weak function alone and with the board override under ASan and UBSan.
The owner fixture injects faults at all 21 reads, generation changes, revocation, torn timing,
counter wrap, missing evidence and late samples. The optional QEMU run
uses the same tests in an AArch64 Linux user process. The freestanding
arm64e object uses a test declaration of `PE_parse_boot_argn` and checks
the strong symbol and single import with llvm-nm. The optional `--link`
uses ld64.lld and a test boot-argument stub, then checks that the Mach-O
link map selects the board hook. There is no complete
IOKit build or device deployment in this check. Hardware status is NOT RUN.
