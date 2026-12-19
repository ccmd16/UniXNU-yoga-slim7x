# Yoga Slim 7x 83ED Wi-Fi on PCIe4

## Board evidence

Windows PnP reports Qualcomm `17cb:1107`, Lenovo `17aa:e0e9`, revision 01,
class `028000` at `PCI4.RP1.WLN`. The [Linux Yoga DTS](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/x1e80100-lenovo-yoga-slim7x.dts#L1087-L1108)
places the WCN7850 at `pcie4_port0`. The prior board study in local branch
`codex/yoga-connectivity-lab` at `3e645b1ae01dfe1748d686f8cd5c21cee9c6cdd6`,
`tools/wcn7850/topology.md`, records segment 4, bus 1, device 0, function 0,
requester 0x100 and board variant LES790. That branch is separate from this
checkout. Native ownership is unverified.

The [same-model X1E implementation](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/5057ceb07ad04c1c72740349e64fd7367c243d57/tools/stage1-kc/native-wifi/X1EWifi.cpp)
reports a 2 MiB BAR, a 32-vector MSI capability at 0x50 and PCIe capability
at 0x70. It [builds from Ath12kWifi 61c3fac](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/5057ceb07ad04c1c72740349e64fd7367c243d57/tools/stage5-wifi/prepare-ath12k.sh)
with a separate overlay. Only its board observations are used here. Neither
these offsets nor the donor's DMA addresses are constants in the Yoga helper.

## Board interface and checks

`package/yoga-wifi/YogaWifiPci.c` accepts a conventional PCI configuration
snapshot in ordinary memory. A future provider supplies its segment and
requester ID. The helper validates endpoint identity and walks the linked
capabilities. It returns the MSI and PCIe offsets, address width and MSI
capacity. It rejects missing or duplicate capabilities, bad capability
pointers, loops, overlaps with consumed fields and unsupported endpoint types.
Only the conventional 256 bytes and first 20 PCIe capability bytes have been
reviewed for offset translation. Unknown capability bodies remain opaque.

The [nw_board interface](https://github.com/UniXNU/Ath12kWifi/blob/61c3fac122ccfdc54c4adc70eae93c545918928c/include/nw_abi.h)
takes `device_id` and `msi_cap`. Its configuration callbacks can resolve
bit-31 PCIe-relative requests via `yoga_wifi_cfg_offset`. The provider still
owns access policy, teardown synchronization and width-specific operations.
No hook is registered or called against hardware here.

The host test compiles the exact upstream `src/nw_pci.c` and `include/nw_abi.h`
pair. Minimal host definitions stand in for kernel types. All PCI operations
target a RAM fixture. A second fixture moves both capabilities and uses 64-bit
MSI. The test exercises real PCI registration, subsystem lookup, Device Control
translation, MSI programming and malformed-input rejection.

| Reviewed source | Observed default max read request in the fixture |
| --- | --- |
| [Current project pin](https://github.com/UniXNU/Ath12kWifi/blob/61c3fac122ccfdc54c4adc70eae93c545918928c/src/nw_pci.c#L53-L65) | 128 bytes |
| [Updated UniXNU catalog](https://github.com/UniXNU/UniXNU/blob/e7b934c3bc393ad328243474311d2b9c2b9c2c79/components.toml) at [a1f9737](https://github.com/UniXNU/Ath12kWifi/blob/a1f973758545c7d0adbe77067f2f0686d258fcef/src/nw_pci.c#L60-L79) | 512 bytes |
| [Ath12kWifi b5c542a](https://github.com/UniXNU/Ath12kWifi/blob/b5c542ab11c9341020e7ce4a008fe51d8c6d308c/src/nw_pci.c#L60-L79) | 512 bytes |

Rebuild all board objects together when changing the ABI and explicitly
review `pci_mrrs`. These are driver defaults in tests, not throughput results.
Reproduce on a Linux host with Clang, ASan and UBSan from the device checkout
using a local source tree at any of the three revisions.

```sh
python3 -B tests/yoga-wifi-pci.py /path/to/Ath12kWifi
clang -target arm64e-apple-ios26.0 -std=c11 -Wall -Wextra -Werror -ffreestanding -fno-builtin -fsyntax-only package/yoga-wifi/YogaWifiPci.c
```

## Before any hardware test

1. Establish PCIe4 provider ownership, verify the boot's configuration and
   BAR, and validate WLAN power and resets against the shared Bluetooth
   domain. Keep this separate from input and graphics startup.
2. Prove a dedicated DMA domain and mapping lifetime. The earlier IORT
   study assigns Wi-Fi SID 0x40100 and storage SID 0x60100 to the same
   SMMUv3. Coherency alone does not establish identity DMA. The component
   defaults to a 32-bit DMA mask. Require a bounded `map_phys` callback.
3. Resolve the active interrupt route. [Hamoa](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/hamoa.dtsi#L3504-L3526)
   lists both ITS mapping and controller MSI interrupts beginning at SPI 141.
   The donor's SPI and the IORT-derived ITS ID 0xc0100 are distinct. Check
   32-bit MSI addressability, vector budget, registration and readback.
   Upstream `pci_alloc_irq_vectors` does not check every configuration
   callback result. Its positive return alone cannot prove delivery.
4. Confirm live QMI identity and LES790 calibration before binding firmware,
   then verify MHI, event delivery, interface publication and network service.
   Keep GPL Ath12kWifi separate and use its documented board interface.

Hardware: NOT RUN. No device access, firmware, driver installation or change
to the stage-1 image is part of this check.
