# Yoga peripheral bring-up after #91

The #91 fileset contains AppleUSBXHCI, IOUSBHostFamily and IOUSBHostHIDDevice. Build #91 log sequence 2403 showed the census running but returned ambiguous null matching results. Count an actual stable IOService plane traversal now (including hubs), distinguishing observed zero from allocation failure or an unstable/truncated scan. Counts are attached registry services, not proof of a working physical port or Type-C negotiation.

On this Yoga, Windows ACPI allocated URS0/QCOM0C8B at 0x0a600000, URS1/QCOM0C8C at 0x0a800000, and URS2/QCOM0D07 at 0x0a000000. The tested dock enumerated USB2 and USB3 on URS1, and moved to URS0 (USB2 + USB3) when the same dock was moved to the empty jack. The external boot disk remained on URS2; never probe or switch URS2. URS1 is shared with optional early CDC; the #91 default does not request early CDC. This evidence does not by itself prove a role conflict.

The independent lab candidate sets yoga-usb-ss0-probe=1 and yoga-hid-probe=1 in its packaged board arguments. Both code paths are absent unless requested by those exact arguments. SS1 stays off. The host status reader validates the matching GCC power/clock page before accessing a non-root DWC3 core, verifies host role before reading xHCI, and never issues a command or changes any clock, PHY, power, or route. SS1 is skipped without mapping when early CDC is requested or owns the core. PORTSC power is logical, not a VBUS measurement.

YogaInputWire.h implements descriptor and input-packet handling for the exact keyboard/trackpad endpoints, and parses standard USB boot keyboard/mouse interfaces. The I2C parser uses actual report IDs and wire lengths instead of length heuristics. The guarded GENI protocol and USB2 hub route/TT + interrupt endpoint setup also run end-to-end against fake bus owners. These input transactions run in host tests only; the shipped kernel has no caller of these templates. They do not attach a service, transfer on the real I2C bus, program a USB controller, implement a hub route, or deliver keyboard/mouse events to macOS.

Run the production-worker and wire tests:

```sh
python3 tests/yoga-worker.py
python3 tests/yoga-peripherals.py
```

Before an authorized lab boot, leave the boot disk on URS2, leave the dock on the now
verified URS0 jack, and attach a known wired keyboard/mouse to the dock (if the user
is ready to test it). The bundled menu requires no manual boot-argument edit. Start
XNU once and keep the dock fixed until Setup Assistant. On return to Windows, compare
the newest CRC-valid snapshot, SS0 clock/role/link, HID census, GENI clock/protocol,
and display timing. No actual USB or I2C input is expected to start from these probes.
A reserve fallback uses the existing verified menu and its corresponding payload, not
a hard reset or a change to the active root disk. For an existing #91 boot, retain its
current archive and use its own menu and Data journal to roll back.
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


Native handoff remaining: the pinned XnuPrelink 34c8064 selects roots already
present in the supplied kernel collection; it does not accept an extra signed
driver and its dependency relocations. The Apple source-based IOHIDDevice API
is a shared candidate (newReportDescriptor, handleReport, and base registration),
but there is no verified matching 26C5035r SDK/KDK and native linking/attach route
in this workspace. A KDK is not a solution by itself. No binary was downloaded
from a mirror, no active bus or firmware role was changed, and no synthetic or
virtual input was injected.
