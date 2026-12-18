# Lenovo Yoga panel and XR10 direct-scanout preflight

This is a read-only capture and host validation. It does not enable DPU,
map a surface, install a build, configure Windows, or prove macOS 90 Hz.

## The actual owner machine

The active internal panel (`VideoOutputTechnology=Internal`) enumerated by
Windows is LEN8AC2. Its registry EDID has 384 bytes, SHA256
`ef6b329f55d22bf3b0e2c9b9378562e345c075baf333fc071c6bf064d333296b`.
Only the two timing descriptors, not the EDID blob or any machine identifiers,
are in the test. The monitor's Windows source-mode list and the raw timing
descriptors agree:

| Internal panel mode | Active | Total | Pixel clock | Calculated from EDID |
|---|---:|---:|---:|---:|
| Preferred | 2944×1840 | 3024×2880 | 522.540 MHz | 59.99917 Hz |
| Alternate | 2944×1840 | 3024×1920 | 522.540 MHz | 89.99876 Hz |

Read-only Microsoft [QueryDisplayConfig](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-querydisplayconfig)
reported the active **Windows** internal path at 59.998 Hz (total 3024×2880,
32-bpp source). The 90 Hz mode is in the EDID; it was not selected or tested
in this session. Neither Windows result proves macOS has negotiated 90 Hz.

`tests/yoga-dpu-evidence.cpp` computes timing words from those DTDs and
compares both modes with the unmodified same-model
[sqlsec X1EDpuTiming](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display/X1EDpuTiming.h)
(blob `3abf02bac75e9d3a074e98f0e14fd1cab5d2765a`). All five mode-specific
timing words match at both rates. Geometry agreement is necessary, not
permission or proof that the panel link and controller are ready to switch.

## #120 versus direct presentation

#120's 850 successful worker-stripe dispatches corroborate the exact
eligible **CPU** geometry: 2944×1840, GOP destination 11,776 bytes/row
(4-byte BGRA pixels), and effective colour source pitch 11,776 bytes/row.
The source is b3a8 (two-plane XR10 colour and alpha). The effective colour
pitch was inferred by the
[#120 CPU recipe](https://github.com/ccmd16/UniXNU-yoga-slim7x/blob/fa53a0eb97217ddf6a248507b84b3b7c9bc49030/scripts/build-yoga-display.py#L80-L94)
from width when the generic source stride was too small, not a live
per-plane IOSurface metadata measurement. A 11,776 × 1,840 destination
needs 21,667,840 bytes. The Windows 32-bpp source format is not evidence
of any macOS IOSurface pixel format or row pitch.

The donor's
[direct b3a8 path](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L9105-L9142)
reads the actual plane-0 row bytes and offset, and checks the mapping
window. Its
[linear flip path](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L9277-L9304)
accounts for XR10 unpack and PCC; X1E hardware scanout is not simply
reinterpreting a CPU colour conversion. Test admission explicitly
requires authenticated plane metadata from the owner, bounds/capacity,
opaque full-screen linear content, and qualified XR10 colour handling.
This reference excludes unproven variants rather than guessing physical
addresses or extrapolating a new live display configuration.

The host flip model requires ownership and producer-ready at submission,
a matching generation and sequence, a subsequent hardware vblank and a
qualified pipe flush result before the passive validator calls it latched.
A timeout is recovery state and never a successful hardware completion.

## Build and next gates

From the candidate checkout:

```sh
clang++ -DYOGA_COMPARE_DONOR_TIMING -std=c++17 -Wall -Wextra -Werror \
  -fsanitize=address,undefined -fno-sanitize-recover=all -Ipackage/yoga-usb \
  -I/path/to/pinned/sqlsec/tools/stage1-kc/native-display \
  tests/yoga-dpu-evidence.cpp -o /tmp/yoga-dpu-evidence
/tmp/yoga-dpu-evidence
```

The evidence checker is not called by the driver; no register operations,
hardware ownership, timing writes, or production scanout selection were
added. Next requirement: use a normal supported macOS profile build and
ordinary provider APIs to capture actual b3a8 plane metadata, buffer
ownership and hardware capability on this exact board. Qualify one
same-format flip at the existing hardware mode with verified producer,
hardware vblank and tracked old/new buffer lifetimes before attempting a
timing handoff and sustained 90 Hz. No testable image from these host
fixtures alone. The USB/keyboard/trackpad state is independent of this
display milestone.
