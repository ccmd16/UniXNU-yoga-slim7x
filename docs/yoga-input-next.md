# Yoga peripheral bring-up after #91

The #91 fileset contains AppleUSBXHCI, IOUSBHostFamily and IOUSBHostHIDDevice. Build #91 log sequence 2403 showed the census running but returned ambiguous null matching results. Count an actual stable IOService plane traversal now (including hubs), distinguishing observed zero from allocation failure or an unstable/truncated scan. Counts are attached registry services, not proof of a working physical port or Type-C negotiation.

On this Yoga, Windows ACPI allocated URS0/QCOM0C8B at 0x0a600000, URS1/QCOM0C8C at 0x0a800000, and URS2/QCOM0D07 at 0x0a000000. The tested dock enumerated USB2 and USB3 on URS1, and the external boot disk was on URS2; never probe or switch URS2. URS1 is shared with optional early CDC; the #91 default does not request early CDC. This evidence does not by itself prove a role conflict.

Optional yoga-usb-ss0-probe=1 and yoga-usb-ss1-probe=1 are off by default. The host status reader validates the matching GCC power/clock page before accessing a non-root DWC3 core, verifies host role before reading xHCI, and never issues a command or changes any clock, PHY, power, or route. SS1 is skipped without mapping when early CDC is requested or owns the core. PORTSC power is logical, not a VBUS measurement.

YogaInputWire.h implements descriptor and input-packet handling for the exact keyboard/trackpad endpoints, and parses standard USB boot keyboard/mouse interfaces. The I2C parser uses actual report IDs and wire lengths instead of length heuristics. These run on host tests only in this round. They do not attach a service, transfer on the real I2C bus, program a USB controller, implement a hub route, or deliver keyboard/mouse events to macOS.

Run the production-worker and wire tests:

```sh
python3 tests/yoga-worker.py
python3 tests/yoga-peripherals.py
```

With a read-only diagnostic boot explicitly authorized, use only the option for the
verified jack and leave the other one off. The protected boot disk remains on URS2.
If xHCI is absent, inspect the controller clock and DWC3 role before implementing a
host bridge. If the controller reports a connected root-hub port but no USB hub
service attaches, verify the root-hub and hub driver match, before looking at an
individual HID profile. If the hubs attach but USB HID stays zero, try a known
working wired device in the same hub and a direct connection to separate
downstream enumeration from HID binding. On an ordinary boot do not enable both
early CDC and the SS1 probe.

Mainline reference: torvalds/linux arch/arm64/boot/dts/qcom/hamoa.dtsi and
x1e80100-lenovo-yoga-slim7x.dts, drivers/clk/qcom/gcc-x1e80100.c, and
drivers/usb/dwc3/core.h. Windows location paths and assigned resources were read
with the regular device enumerator in the running Windows installation; no
hardware access, USB role switch, or reboot was performed by that inventory.
