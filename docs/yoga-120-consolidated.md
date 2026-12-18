# Post-120 Yoga input, display and peripheral qualification

Base: device branch f2b9f5316d99d0d7f7fdac242673947d2e833408, with #120
hardware code at fa53a0eb97217ddf6a248507b84b3b7c9bc49030.
No new system image has been packaged or installed.

## Hardware baseline, not this branch

The #120 snapshot 2653 reached 207.075660 s without a captured panic.
It recorded seven keyboard frames (four transitions down, three up), 552
relative pointer frames, and 586 attention withdrawals. There were no
keyboard empty, malformed or route-filtered reports in that record. The
owner reported repeated selection scrolling and visible display corruption.
The supplied video shows graphics, not the physical key press and release.
The log does not locate a lost release. Its 1,922 XR10 GOP copies (850
striped), zero recorded frame-vsync events and root/RAM/iSC error counters
of zero are not frame-rate measurements or a diagnosis of the recovery
alert.

## Changes and source boundaries

- Input: a numbered transport-valid report with no keyboard event no
  longer ends the two-read keyboard pass. The second attempt still requires
  attention; empty/malformed/withdrawn/terminal reads end the pass. The
  pointer still gets its existing slot. No fabricated key-up or new I/O.
  The model queues a rollover before a real release while the pointer is
  active. The keyboard log's optional `ykb_cancel_stage=a/b/c` splits the
  previous aggregate into initial withdrawal, withdrawal before staging
  RX length and withdrawal after staging a length that was restored.
  These are counts, not key contents. This does not establish which stage
  caused the #120 symptom. [Same-model donor bounded
  input reads](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input/i2c-hid.c#L418-L476);
  [Snapintosh MIT notice](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input/LICENSE).
  This patch does not switch the touchpad from relative reports to PTP.
- Display: do not consider a temporary unavailable fence query evidence
  that source pixels are ready. Let the same upstream `gpuWrote` snapshot
  and timer handle it. No compiled fence interface retains CPU-only copy;
  linked interface without an admissible retry does not copy or signal
  success. This is source ordering, not panel latch/tear-free scanout.
  Hardware DPU design and board wiring references:
  [GopFramebuffer](https://github.com/UniXNU/GopFramebuffer),
  [donor pacing helper with upstream attribution](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display/X1EDisplayPacing.h),
  [Linux Yoga panel wiring](https://github.com/torvalds/linux/blob/8cb5c17be3a2fadc41075d04ce1c24c831546aaf/arch/arm64/boot/dts/qcom/x1e80100-lenovo-yoga-slim7x.dts#L1104-L1141).
- USB: report the existing one-time preflight sampling report and distinguish
  PORTSC.PED from CCS and PP. This changes no reads, writes or ownership.
  PP is not measured voltage, and an early sample is not fresh registration.
  [Linux same-board SS0/SS1/SS2](https://github.com/torvalds/linux/blob/8cb5c17be3a2fadc41075d04ce1c24c831546aaf/arch/arm64/boot/dts/qcom/x1e80100-lenovo-yoga-slim7x.dts#L53-L142).
  The [same-model donor](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-usb/X1EUsbXhci.cpp#L1445-L1463)
  initializes all controllers; not appropriate for this live SS2 external
  root. `hid_total` counts IOHIDDevice, not the native IOHIDEventService.
- For reuse, keep common SoC logic separate from normal board resources
  and exact OS ABI. [Sheng feeds](https://github.com/UniXNU/UniXNU-sheng/blob/main/feeds.toml)
  illustrate a pinned common layer on another SoC. [Dell 7455](https://github.com/haol666/UniXNU-latitude-7455/blob/dc3acb43c27f25022a681c5d2a21a01e3b1db4f2/porting.toml)
  is an X1E same-family wiring comparison, not a tested laptop baseline;
  [Planck](https://github.com/hacksynth/UniXNU-planck/blob/0880d4cb6a807800d0150090a4418635a6f6ff2d/README.md)
  is SDM850 and targets the kernel video console. Do not lift incompatible
  register constants, camera sensor setup or license-incompatible driver code.

## Reproducible host evidence and next gate

- `bash tests/yoga-114-host.sh /path/to/snap-i2c-hid/src`
- `CXX=clang++ python3 -B tests/yoga-peripherals.py`
- `python3 -B tests/yoga-xr10-upstream-fence.py /path/to/GopFramebuffer` compiles the generated Yoga XR10 gate and actual pinned fence/cancellation methods together with an updated host mock. The untouched upstream harness at this commit omits newer fields and cannot compile against its own source. This local extension models the global fence only.
- `LLVM_AR=llvm-ar-18 python3 -B tools/test-yoga-snap-donor.py /path/to/pinned/Snapintosh-X1E --arm64e-objects /tmp/yoga-120-arm64e-input.a`
- `clang++ --target=arm64e-apple-ios27.0 -ffreestanding -std=c++17 -Ipackage/yoga-usb -O2 -Wall -Wextra -Werror -c tests/yoga-120-cxx-portable.cpp -o /tmp/yoga-120-cxx-portable.o` produces a Mach-O ARM64e object for the portable display and USB logic, SHA256 4f4a3488db37303d55ddcab4d257c7cdf0e0be95e45857320aa61666bf86b128.
- ARM64e compile-only archive SHA256 431ef95c5a71968368cb0db53feb6e37ae2f2efac2f0ff0d66af8ffc23993a2f.
  Includes the input C sources; no IOKit link, display framework link or final
  kernel build. All new runtime outcomes remain unverified.
- Existing Stage 1 recipe selects the paired package/retirement backport
  by an exact branch and creation event. Do not relabel another branch or
  use the default runner as evidence of package equivalence. A reviewed
  supported build path with exact #120 paired/ABI configuration is still
  needed before another real-machine test. The exact C++ profile audit requires Darwin, Xcode xcrun and the Apple SDK; neither this Windows host nor its WSL provides them. Existing #120 remains untouched.
- In that test, compare repeated real press/release vs published transitions
  and withdrawal stage, pointer-focused movement/click/drag and up events,
  and image artifacts separately from GPU queue/fence and panel timing.
  Sample SS0 with the hub attached; leave right SS2 external root alone.
