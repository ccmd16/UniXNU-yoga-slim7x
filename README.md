# UniXNU-yoga-slim7x

Native **macOS 27.3 (`26C5035r`, arm64e, EL1 4 KiB XNU)** bring-up repository for the **Lenovo Yoga Slim 7x (Qualcomm Snapdragon X Elite `X1E-78-100`, Adreno X1-85 `0x43050c01`)** built on [UniXNU](https://github.com/UniXNU/UniXNU).

## Hardware Target

| Component | Lenovo Yoga Slim 7x Specification |
| --- | --- |
| **SoC** | Qualcomm Snapdragon X Elite (`X1E-78-100`, 12x Oryon v1 cores, GICv3, 19.2 MHz ARM Generic Timer) |
| **GPU** | Qualcomm Adreno X1-85 (`0x43050c01`, A7xx architecture -> target `Adreno740` + `NativeMetal`) |
| **Display** | 14.5" 2944x1840 OLED eDP panel via stock ARM64 UEFI GOP (`GopFramebuffer`) |
| **Wireless** | Qualcomm WCN7850 Wi-Fi 7 (`17cb:1107`) & Bluetooth (`Ath12kWifi` + `QcaBluetooth`) |
| **USB** | Qualcomm DWC3 (`QcomDwc3`) |
| **Firmware** | Native Lenovo/Qualcomm ARM64 UEFI (no Mu-Silicium firmware port required) |

## Current evidence

[Native input, Hamoa display and Adreno retirement](docs/yoga-native-drivers.md)
tracks the hardware control from #135 and the current offline checks.
The paired profile routes GPIO67 through the TLMM summary (INTID 240).
Its [DP3 owner](docs/yoga-dpu-dp3.md) keeps the 60 Hz firmware mode and
scans IOSurface planes through SMMU CB4 and both VIGs. The paired workflow
builds the RAM profile by default and can run link checks separately.
Hardware: NOT RUN.

[Yoga #130 review, upstream choices and offline reproduction](docs/yoga-130-review.md)
covers the external-root desktop, lost keyboard releases, XR10 corruption and the remaining MDSS handoff.
The local driver changes have only been exercised offline. Hardware: NOT RUN.

## Bring-up areas

- **Stage 1**: Format 2 device repository, `yoga_slim7x.dts`, `macos-27.3-26C5035r` EL1 4 KiB kernel + `DarwinBoot` + `GopFramebuffer` (`vc-text=1`) console output via external USB ESP.
- **Stage 2**: Storage & Root mount (`QcomDwc3` external USB root first, followed by PCIe NVMe).
- **Stage 3**: Adreno X1-85 GPU hardware acceleration via `UniXNU/Adreno740` + `UniXNU/NativeMetal`.
- **Stage 4**: WCN7850 Wi-Fi 7 (`Ath12kWifi`), Bluetooth (`QcaBluetooth`), I2C-HID keyboard/touchpad, and power/battery.

## Quick Verification

From the companion `UniXNU` checkout:

```sh
./unixnu defconfig yoga_slim7x_macos_defconfig -D ../UniXNU-yoga-slim7x
./unixnu fetch -D ../UniXNU-yoga-slim7x
./unixnu status --json -D ../UniXNU-yoga-slim7x
python3 scripts/porting-record.py check --device ../UniXNU-yoga-slim7x
```
