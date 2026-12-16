# Yoga: opt-in XR10-to-BGRA Metal application lab

This is an after-login user-space experiment, not a boot-time driver, a
WindowServer hook, or direct display scanout. It does not touch the GOP
mapping, EFI, the USB boot drive, firmware, board register state, or #93.
The executable has no automatic startup and does not run without
`--run`. App-window presentation is a separate `--present` opt-in.

## Build and later run

On a Mac with the Apple macOS SDK and standard toolchain:

```sh
bash tools/build-yoga-xr10-metal-lab.sh
# After reaching a usable test desktop, on request:
./build/yoga-xr10-metal-lab --run
./build/yoga-xr10-metal-lab --run --present
# Control on another Metal GPU, not evidence about Yoga:
./build/yoga-xr10-metal-lab --run --allow-other-gpu
```

The lab selects a device whose public Metal name contains "NativeMetal"
or "Adreno". Check the printed device name and registry ID; this is not
an attestation of the path selected for the system compositor. No device
means failure rather than CPU emulation. The control flag permits a
different hardware GPU, not a software substitute. Expected compute
result: 131,072 output pixels match the CPU SDR integer reference after
command-buffer completion. The optional window separately tests a
buffer-to-drawable blit and completes the present command; actual on-screen
output must be observed, not inferred from command-buffer completion.
Neither test is a throughput or compositor-FPS benchmark.

A fallback host-only compile on a machine without Apple's SDK:

```sh
bash tools/build-yoga-xr10-metal-lab.sh --object-only
```

This produces an arm64e Mach-O object using declaration-only shims.
It does not compile the Metal shader, link Apple frameworks, produce a
runnable executable, or execute GPU work. The normal build tests
real framework declarations and linkage; the shader compiles at runtime.

## What must precede a system-wide presenter

- Obtain the actual compositor IOSurface and establish per-plane width,
  height, pitch, offset, byte extent, allocation extent and linear vs.
  tiled/UBWC layout; bind by Metal's plane-aware API. The existing pinned
  NativeMetal has a b3a8 specific zero-BPR workaround using 64-byte aligned
  rows and next-plane bounds. Use it only when the observed geometry and
  offsets agree. Never import a guessed physical address. At 2944×1840,
  expected tightly packed color pitch is 11,776 bytes and color extent
  21,667,840 bytes; full-opacity BGRA8 ignores separate A8 only as the
  existing opaque SDR laboratory reference. Test separate A8 and verify
  color/range metadata and patterns before promising real XR/HDR.
- Allocate a separate linear BGRA8 GPU result with documented DMA access
  and lifetime. The app uses a compositor-owned drawable, not this
  handoff. In the board's display backend, `native_legacy_gpu_offer`
  refuses offers and `native_gop_handoff_call` returns unsupported; no
  GPU-owned mapping, GPU completion or safe takeover of the live GOP
  target is wired. The pinned `NativeGOPWire.h` lacks a b3a8/plane/fence
  contract. Do not route b3a8 through the old BGRX enum.
- Match producer and conversion fences to one sequence and generation.
  Do not read a live producer buffer, publish a late frame, or release
  GPU-pending memory on timeout. For direct scanout specifically, DPU
  latch/retire must release the old framebuffer independently.
  Never fall back to CPU writes against an address a GPU or DPU still
  owns. Further steps need failed-fence, reset and panel evidence.
