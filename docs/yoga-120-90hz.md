# Yoga #120: frame-time target and scanout evidence

## Measured baseline

The verified on-machine #120 snapshot 2653 (fa53a0e, no captured panic)
shows the following over its displayed 195.029–207.076 s kernel log window.
These are observed CPU presentation counters, not a display FPS measurement.

| Stage / signal | Observation |
|---|---|
| XR10 copies | 189 completed copies, 188 dispatched in stripes |
| Mean source map / cache operation / conversion and stores incl. worker join | 0.074 / 4.998 / 41.623 ms per copy (19.2 MHz counter) |
| Slow copies | 165/189 individually exceeded the existing 16.67 ms CPU-copy budget |
| Full-frame example | 21,667,284 bytes written, 904,980 ticks = 47.134 ms (~460 MB/s effective copy-path rate) |
| Fence availability | 176 observed ready, 13 previously unavailable; no per-fence timing distribution |
| Family validation and retirement | Both advanced 189 over the interval; not a panel latch/dropped-frame record |
| Panel | No recorded hardware latch cadence; #120 config requests software vsync 60 |

A 2944×1840×32-bit full-screen store path at 90 Hz requires 1.95 GB/s of
destination traffic before reading/conversion. Even removing the measured
cache operation altogether would leave the 42 ms average CPU path far over
the 11.11 ms frame budget. Small updates differ; this is the full-screen
case. The user's physical click response is already satisfactory and not the
acceptance target. During one 4.014 s interval when GOP copies stayed at
487, keyboard events still advanced (4→6); it does not prove any particular
compositor consumption or pixel delivery.

The verified NGPUADD2 bundle SHA256 is
`9a6bc4fd1721ba6a75aee8fb3b92448c0e292f03c8dcbcf3646935e707cf4861`.
Its only executable is NativeAdrenoMetal, pin
`aaaa1f9b3eea57bfb38d30433fcd37c8b524a5e9` for X1-85 with Mesa compiler
`85fda3b36405bcaea8bffc64aa4f2651dc90770d`. Its Mach-O dependencies include
Metal/IOSurface/IOGPU with no Vulkan loader or Turnip. The pinned recipe
uses AIR→NIR/IR3 shader compilation and PM4 submission, not a runtime
Metal→Vulkan translation. This does not establish an exact per-frame GPU
timeline. The confirmed XR10 path still converts and copies into GOP, so
native GPU rendering and native/direct panel scanout must not be conflated.

## Changes and limits

Near-saturated XR10 stripes now select a four-pixel checked fast path if
192 dispersed exact-visible-mask samples all changed. The hint does not
control correctness. The actual deltas still determine every store; all
fences, cache sequencing, original bounds, 32-bit ordered store width,
worker joins, barriers and shadow invalidation are unchanged.

On Yoga's ARM64 WSL, alternating A/B order against the same 23-stripe copy
sequence (10 warmups, 101 measured frames per case, serial mock dispatcher,
normal RAM, p50/p95/p99 in ms), sample run:

| Pixels edited | Previous | Candidate |
|---|---|---|
| 0% | 1.174/1.273/1.321 | 1.197/1.301/1.397 |
| 95% | 5.957/6.305/6.991 | 6.082/6.397/6.751 |
| 99.9% | 3.675/3.909/3.957 | 3.355/3.583/3.714 |
| 100% | 3.641/3.832/4.078 | 3.199/3.441/3.557 |

This is a moderate dense CPU-loop improvement, not predicted end-to-end
or real panel speedup, and mixed/sparse paths are not universally faster.
Run `clang++ -std=c++17 -O2 -Ipackage/yoga-usb tests/yoga-xr10-dense-latency.cpp -o /tmp/xr10-latency`
and `/tmp/xr10-latency --bench`; the byte-for-byte parity check also runs
without `--bench`.

## Upstream and the actual 90 Hz gate

1. **Already reused:** the fixed
   [GopFramebuffer producer-fence/cancel implementation](https://github.com/UniXNU/GopFramebuffer/blob/2bb3503f0d6206a14011abe5104448e82700f19d/NativeLegacyDisplay.cpp#L878-L1008).
   Yoga waits on this producer path before CPU copying. For this pinned
   implementation, [`startVsync`](https://github.com/UniXNU/GopFramebuffer/blob/2bb3503f0d6206a14011abe5104448e82700f19d/NativeLegacyDisplay.cpp#L1332-L1345)
   schedules a software work-loop timer. It does not train or set the eDP
   link, even if a `vsync` value is advertised to consumers.
2. **Reference for the next hardware integration:** the same-device
   [sqlsec DPU/eDP timing tables](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display/X1EDpuTiming.h),
   [hardware refresh measurement and phase lock](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L7567-L7635),
   and [latch with sequence and CTL_FLUSH](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L8640-L8674).
   Its timeout recovery is not hardware-latch proof. The Linux
   [Yoga DT](https://github.com/torvalds/linux/blob/8cb5c17be3a2fadc41075d04ce1c24c831546aaf/arch/arm64/boot/dts/qcom/x1e80100-lenovo-yoga-slim7x.dts#L1104-L1141)
   corroborates board wiring, not this machine's negotiated mode. These are
   references, not parts of today's build. Use an owned eDP/DPU driver,
   corroborate panel model, supported modes and link/clock constraints,
   qualify formats/mapping including XR10 and verify hardware flush/latch
   and old-buffer release; default to a verified fallback if unsupported.
3. **Not a display fix:** upstream [UniXNU #385](https://github.com/UniXNU/UniXNU/pull/385)
   concerns XNU and Mesa IR3 compiler changes, not a Yoga scanout path.
   Do not reapply shader/compiler patches or claim effects on 90 Hz
   without separately measuring shader, GPU retirement and panel stages.

### Actual 83ED panel timing reference

Windows [monitor-source capability metadata](https://learn.microsoft.com/en-us/windows/win32/wmicoreprov/wmimonitorlistedsupportedsourcemodes)
was read from the integrated 83ED panel; no refresh setting or device state was changed. The Adreno
driver was reporting the low-rate mode, while the listed fractional modes
show the actual advertised rates rather than an integer 59/89 display:

| Active | Pixel clock | Htotal | Vtotal | Listed refresh |
|---|---:|---:|---:|---:|
| 2944 x 1840 | 522,540,000 Hz | 3024 | 2880 | 362875/6048 Hz (59.99917 Hz) |
| 2944 x 1840 | 522,540,000 Hz | 3024 | 1920 | 362875/4032 Hz (89.99876 Hz) |

These independent totals match the pinned same-board sqlsec DPU timing
table. The nominal 90 Hz identity has an 11.111264 ms theoretical period.
Do not reject a real high mode merely because an API truncates 89.998 Hz
to 89. Match hardware mode readback by geometry/timing and verify actual
vblanks, distinct frame latching and GPU render deadlines. The capability
query proves neither the macOS-selected mode nor presentation cadence.

Use a continuous distinct-frame workload for ≥60 s after warmup and capture
consistent per-frame IDs and timestamps for render start, GPU completion,
present submission and **hardware** latch, plus a lossless sequence of
hardware vblanks and panel mode readback. Gather phase distributions and
deadline misses; one mode report or software timer cannot verify it.
`python3 -B tools/yoga-present-90hz.py TRACE.csv --hardware-mode-hz 90`
accepts this normalized trace and reports p50/p95/p99 and losses. Its input
source is a prerequisite: it cannot turn GOP copy timing into hardware
scanout evidence, and #120 has no suitable trace. Check high-speed capture
or an independently measured scanout marker to corroborate visible cadence,
tearing, repeats and stable transitions. Current independent branch still
needs Apple's actual IOKit link and a physical Yoga test; no package or
boot media were changed.
