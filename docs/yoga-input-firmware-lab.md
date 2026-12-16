# Yoga input: native blocker, donor and ancillary firmware proof

This is a local lab branch off the sealed #93 commit b7072e8cfbbf6c90d2a3641f3b0d8ec4e93642b4, not a new boot bundle. Hardware: NOT RUN for the code below. The deployed #91 and the #89 rollback were not changed.

## Fastest native route

1. Keyboard and touchpad: Windows ACPI confirms ECKB/QTEC0001 at 0x3a and TCPD/QTEC0002 at 0x2c, 400 kHz on I2C1/QUP0 SE0 at 0x00B80000-0x00B83FFF (Linux i2c0). This FIFO path does not require USB DMA. IDEA4001/TSC1 is the touchscreen, 0x14 on I2C9/QUP1 SE0 at 0x00A80000; the AI5K sensor is a third endpoint, not an input proxy. Do not dispatch to either by reusing the keyboard/touchpad lease.
2. Only after explicitly authorized deployment and one real boot of #93: keep the external boot disk on URS2, the same dock at the spare URS0 jack, and a known wired boot keyboard/mouse in that dock if available. Wait through Setup Assistant and return to Windows for the new CRC-valid snapshot. Compare SS0 clocks/host/link, stable USB host-device/hub/HID counts, and the GENI clock/config result. A ready GENI status establishes observed idle protocol/clock/packing, not the exclusive ownership or the masked-IRQ guard below. A future identical lab probe can read M_IRQ_EN on the same known page without changing it when this additional ownership evidence is needed.
3. Attach the reused Snapintosh keyboard/touchpad transport using a provider that actually owns Yoga GENI0. Publish through a shared physical IOHIDDevice class only with matching 26C5035r HIDDriverKit generated declarations/ABI and a verified in-kernel source-adapter or supported extension link/load path. The current native prelink only selects existing collection roots; do not use stock symbol addresses as a substitute for ABI, loading and matching.
4. Stock USB has additional blockers: SS0 (URS0) is a DWC3/xHCI master behind APPS SMMU at 0x15000000, stream 0x1420, GIC SPI355. A port-owned DMA domain/IOVA allocator and genuine xHCI provider must be established; do not transfer SS2 raw rings/DMA or reset SS1. The current AppleUSBXHCI bundle has no provider personality. The prelinked USB HID "Generic Keyboard" matches USB boot keyboard (3/1/1) only, not boot mouse (3/1/2). Normal CDC discards incoming payload by design; no existing pre-login authorized input relay is available.

## Authentic donor, not a substitute transport

Pinned donor: ccmd16/Snapintosh-X1E a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8, directory Snapintosh/drivers/snap-i2c-hid/src.

The lab uses the unchanged donor geni-i2c.c, i2c-hid.c and hid-rdesc.c for actual descriptor exchange and validation. hid-keyboard.c, hid-pointer.c, hid-ptp.c/helpers and hid-mt2.c are linked only for the donor's original host-test suite, not for emitting macOS input in this proof. The donor's SnapI2CHID/ C++ provider, guest ADT, AuxKC setup, Apple event publisher, and mode switching are not pasted into native Yoga. Original GENI source checks clocks/packing rather than setting them; commands/FIFOs and the optional IRQ/cleanup policy assume controller ownership.

YogaSnapI2CProof.c imposes an additional guard: exact bus/address, an external exclusive lease checked at every IO callback, idle FIFOs and clean status, IRQ already masked, no IRQ mask write even to the same value, only two descriptor read pairs. It will not let the donor take its recovery exception at startup, reset or power a HID device, hand an input event to IOHID, or keep polling. This is a model test only; no hardware binder can supply the lease in this tree.

Run with WSL clang (ASan/UBSan), a local git checkout of the exact donor, and no downloads:

```sh
python3 tools/test-yoga-snap-donor.py /path/to/snapintosh-source
```

Original host test: 1248 checks across 34 groups, then the Yoga adapter tests (two endpoints, bad owner/IRQ/status, ownership lost during an owned transaction). The harness adds an if(nk) guard to a zero-length memcpy only in a temporary original keyboard-test fixture, to satisfy Clang's nonnull sanitizer. All driver C source bytes are read by exact git object from the original donor commit.

## Ancillary firmware proof (not a Setup Assistant fix)

Tools/yoga-efi-input-proof.c is an ARM64 EFI application; it counts cached USB device/interface descriptors from already-installed firmware protocols and test movement/button transitions from Simple Pointer. It does not probe unclaimed ports, reset devices, open DMA, read a keypress or transfer filesystem contents. It cannot run after ExitBootServices and is not needed in the #93 test.

Built against TianoCore edk2-stable202511 46548b1adac82211d8d11da12dd914f41e7aa775. Example with clang/lld-link and SDK set to the local pinned MdePkg/Include:

```sh
clang --target=aarch64-unknown-windows-msvc -fshort-wchar -ffreestanding -fno-builtin \
  -fno-stack-protector -mno-stack-arg-probe -O2 -Wall -Wextra -Werror \
  -I "$SDK" -I "$SDK/AArch64" -c tools/yoga-efi-input-proof.c -o input-proof.obj
lld-link /machine:arm64 /subsystem:efi_application /nodefaultlib /entry:UefiMain \
  /timestamp:0 /out:YogaInputProof.efi input-proof.obj
clang -fshort-wchar -std=c17 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$SDK" -I "$SDK/X64" tests/yoga-efi-input-proof.c -o probe-host-test
./probe-host-test
```

The linked PE is ARM64 EFI Application. The host mock exercised movement/buttons, absent protocols, truncation and error retirement. It is not written to or launched from the user's boot disk; no EFI/OS security settings were changed.
