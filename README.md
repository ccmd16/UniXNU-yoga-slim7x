# UniXNU on Lenovo Yoga Slim 7x

> 实验项目：在骁龙 Yoga 上从外置存储原生启动 macOS，保留 Windows 和内置盘布局。实测用的是 USB 外接硬盘，不限于 U 盘。已记录内核及显示输出；内置键盘、触控板和 Metal 加速尚未通过本项目的新版本真机验收。

A native ARM64 macOS bring-up for the Lenovo Yoga Slim 7x (83ED, Snapdragon X Elite X1E-78-100, Adreno X1-85, 2944×1840 OLED). The board profile targets macOS 27.3 build `26C5035r`, EL1, and a 4 KiB XNU kernel. The boot path is stock UEFI → UniXNU → DarwinBoot → XNU, without a Windows or Linux host at runtime.

The goal is a reproducible external-storage boot path on top of shared UniXNU components. The hardware trial used an external hard drive connected over USB, not a USB thumb drive. The current keyboard test profile reads the system from external storage and keeps Data writes in RAM; this is not an all-RAM boot. This is an experimental device port, not a daily-driver install guide.

## What actually works

| Area | Evidence | Limits |
| --- | --- | --- |
| UEFI, kernel and external USB root | The prior #94 build booted on the Yoga. In the 8cdd9ee hardware trial, CRC-checked kernel logs reached root initialization and about 100 seconds without a recorded panic. | The trial did not visibly reach Setup Assistant. |
| Built-in keyboard | The 8cdd9ee trial delivered one report to macOS before the worker stopped. [Build #104](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50107229735) contains a tested recovery for one possible cause and improved retirement diagnostics. | #104 native linking and the sealed bundle were independently verified; sustained keyboard input has not been tested on-device. |
| Internal OLED and Adreno | Native testing recorded framebuffer copies. #104 restores the packed XR10 shadow optimization and passes host pixel-parity tests. | Framebuffer copies are not panel FPS; this is not proof of working Metal acceleration or a smooth desktop. |
| Touchpad | Offline tests cover movement, click and wheel through the shared I²C transport. | The [stock macOS matching audit](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50110182503) failed before driver matching due to a missing CI dependency. No runtime touchpad or gesture support is claimed. |
| USB external input, Wi-Fi, Bluetooth, audio, camera and sleep | Work items; see [porting.toml](porting.toml). | Not verified for this test build. USB root access does not prove USB HID support. |

The device is listed in the [UniXNU device catalog](https://github.com/UniXNU/UniXNU/blob/main/devices.toml). Catalog inclusion links a device record; it does not mean the board-specific drivers are merged or certified upstream.

## Building and checking

From a companion [UniXNU](https://github.com/UniXNU/UniXNU) checkout:

```sh
./unixnu defconfig yoga_slim7x_macos_defconfig -D ../UniXNU-yoga-slim7x
./unixnu fetch -D ../UniXNU-yoga-slim7x
./unixnu status --json -D ../UniXNU-yoga-slim7x
python3 scripts/porting-record.py check --device ../UniXNU-yoga-slim7x
```

Use the matching branch and pinned component revisions from the workflow when reproducing an experimental build. The default branch and the keyboard RAM trial are separate. An experimental boot bundle can hang or fail to boot; use separate media and keep a known-working boot path. No Apple system image or Qualcomm/Lenovo firmware is provided by this project.

## Upstream and credits

- [Apple XNU](https://github.com/apple-oss-distributions/xnu): kernel source.
- [UniXNU](https://github.com/UniXNU/UniXNU), [DarwinBoot](https://github.com/UniXNU/DarwinBoot) and the UniXNU component maintainers: build system, UEFI loader, ARM platform, prelink and reusable drivers. [Adreno740](https://github.com/UniXNU/Adreno740) and [NativeMetal](https://github.com/UniXNU/NativeMetal) are the planned/experimental graphics stack.
- [UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng) and [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common): storage and display reference builds and shared Qualcomm platform inputs. [IssacL04/UniXNU-sm8750-common](https://github.com/IssacL04/UniXNU-sm8750-common): pinned base configuration and source material for the Hamoa topology adaptation.
- [Snapintosh SnapI2CHID](https://github.com/Snapintosh/SnapI2CHID) and its contributors: GENI/I²C-HID transport. The experimental keyboard build uses the pinned [Snapintosh-X1E donor](https://github.com/ccmd16/Snapintosh-X1E/tree/a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8); the Yoga-specific resource and publisher integration is maintained here.
- [sqlsec/Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh) and contributors: independent implementation and useful reference results for the same hardware. This credit does not imply their drivers are already incorporated into #104.

For contributions, keep reusable SoC/driver changes separate from board wiring and firmware policy; preserve source provenance and the applicable license for each imported file. Record host, CI and hardware results separately.
