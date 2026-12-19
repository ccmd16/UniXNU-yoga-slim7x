# Yoga 83ED front camera

The only enabled operation in this directory is CPU processing of a packet
already supplied in memory. There is no device registration, stream reader,
device access, activation setting or boot image change. Hardware: NOT RUN.

## What the machine identifies

The 83ED Windows PnP inventory returned present devices with status OK for
Spectra 695 ISP (`QCOM0C25`), MIPI CSI (`QCOM0C98`), front sensor
(`QCOM0C06`) and auxiliary sensor (`QCOM0C99`). Its camera platform reports
`QCOM0C32`. These IDs identify controller functions. They do not identify the
physical sensors or grant a resource lease. The auxiliary path remains unknown.
The following query reports just the matching public function names and states.

```powershell
Get-PnpDevice -PresentOnly |
    Where-Object { $_.FriendlyName -match 'Spectra.*Camera' } |
    Select-Object FriendlyName, Status
```

The [Linux 83ED camera proposal][linux] names OV02C10 on CSIPHY4. The
[same-board sqlsec source][hw] specifies CCI1 master 1 at 7-bit address
`0x36`, expected chip ID `0x5602`, RAW10 type `0x2b`, and GRBG phase.
These form a provisional front-camera profile. No identity probe was made.
The [upstream benchmark][benchmark] describes real capture and shutter tests
in its own environment. None of those observations are results on this port.

## Reproduce the offline check

Use a local, LF checkout of [sqlsec/Snapdragon-Hackintosh][donor] at
`b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6` and Clang with ASan and UBSan.

```sh
python3 -B tests/yoga-camera-check.py /path/to/Snapdragon-Hackintosh
```

The test pins the bytes of three headers before compiling. It uses the
public [v1 header][abi] and actual [user-space ISP][isp] under their
BSD-2-Clause-Patent notices. The C++ test checks the profile against
`X1ECameraHw.h`. No third-party file is bundled. No image files are needed.

`yoga_front_bgra` validates an exact 120-byte header and 1092 rows of 2416
bytes. Each row contains 1928 packed ten-bit samples and six bytes of
padding. The even crop origin (4, 6) preserves GRBG and matches the
[CMIO scratch format][cmio] of 1920 × 1080, unmirrored BGRA. This
standalone conversion uses first-frame white balance for images and unity
gains for test patterns. The caller supplies the expected mode. No temporal
history or exposure boost is retained.

The host test covers both modes with generated pixels, including the
colour transition, low two bits, crop, source and destination padding,
truncation, mismatched fields, overlap, and closed or unknown shutters.
Only an explicit open flag permits conversion. The flag is a frame check,
never proof of capture authorization or fresh hardware state. Discard every
failed conversion. A malformed or blocked packet blanks a valid destination.
An invalid destination cannot be safely cleared.

## Conditions for further integration

- Confirm actual module identity, supply topology, CSI lane routing and
  power sequencing under a platform owner. Resolve exclusive access to
  shared clocks, GPIO, CCI, interrupts, CAMSS and DMA mappings first.
- Require shutter and indicator enforcement at the capture owner. Stop
  capture on closure or loss of authority, revoke mappings, and exclude
  stale frames and scene statistics across restart.
- Establish frame completion, cache synchronization, reader lifetime and
  timestamp ordering before introducing a signed, user-approved CMIO
  integration. The [upstream producer][producer] is a source reference.
  It is excluded from this host target. No camera component was selected
  in the pinned UniXNU catalog at `6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4`.

[linux]: https://lkml.indiana.edu/hypermail/linux/kernel/2611.3/11674.html
[donor]: https://github.com/sqlsec/Snapdragon-Hackintosh/tree/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6
[hw]: https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-camera/X1ECameraHw.h
[benchmark]: https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/docs/en/benchmarks.md
[abi]: https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-camera/X1ECameraABI.h
[isp]: https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage5-camera/x1e_isp.h
[cmio]: https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage5-camera/cmio/X1ECameraExtension.m#L190-L241
[producer]: https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-camera/X1ECamera.cpp#L817-L870
