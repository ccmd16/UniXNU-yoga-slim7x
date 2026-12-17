# #93 boot 2424: internal input lab boundary

## Evidence
- External log's CRC-valid snapshot `2424` (prior `2403`), panic=0, through about 135 s. The new XR10 fields and SS0 probe identify #93. No new Data journal; the previous verified #93 menu selected RAM-only Data.
- GENI0 `0x00b80000`: `hid=read_ok hid_fw=771 hid_protocol=3 hid_clock=33 hid_fifo_disable=0 hid_check=idle`. This verifies the guard's known clocks, I閾忓粙 firmware and divider, exact packing/FIFO capability, idle primary/secondary, empty FIFOs and no sampled error. It does **not** record IRQ enable, SCL counters/line state, GPIO or protocol traffic. There is no affirmative ownership handoff, no matching service and no keyboard/touchpad descriptor yet. Independently parsed all 25 sealed ADT nodes: no I虏C, GENI, QUP, QTEC or QCOM0C10 name/compatible and no reference to the 0x00b80000 resource in a reg/ranges/AAPL,address property.
- SS0 reports xHCI halted while two logical ports report power/connection. Stable service traversal returns zero xHCI, host devices, hubs and HID services, not #91's unknown. The user no longer has external input to test. Keep the external boot port URS2 untouched.
- Exact Windows ACPI and same-model public device tree maps internal `QTEC0001` to address `0x3a` / descriptor pointer `0x01` on I閾忓粙1 and `QTEC0002` to `0x2c` / `0x20` on the same controller. I閾忓粙9 touchscreen is out of this experiment.

## Independently compiled descriptor transaction, not built into #93
`YogaSnapI2CProof` wraps audited, unmodified Snapintosh GENI, HID transport and Report Descriptor parser at `a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8`. New keyboard entry `yoga_snap_keyboard_trial` consumes one provider-owned per-boot token and takes preallocated work memory. It returns only outcome/lengths. It can issue exactly the two expected register-pointer/read pairs, does not ingest input reports, wipes the scratch buffer, and never logs keys, device serials or raw descriptor data.

Write operations follow a real owner callback plus live branch-clock/firmware/divider/idle/IRQ/line/FIFO guards. If the owner cannot prove exclusive controller use, there is no I/O. There are no IRQ-mask changes, no power/RESET, no DMA, no generic reads, no bus clear, no cancel/abort writes, no selected-pin changes and no retries. If transfer fails with an engine still active, mark failure and do not retry or claim clean release. On normal stop, revalidate quiescence and the exact preexisting lengths. Existing two-address host fixture tests remain; the native-facing entry only selects the keyboard. Use a new authorized stage to advance touchpad after proving the bus.

```sh
LLVM_AR=llvm-ar-18 python3 tools/test-yoga-snap-donor.py /path/to/local/Snapintosh-X1E \
  --arm64e-objects /new/local/yoga-2424-native-keyboard-trial.a
python3 tools/check-yoga-legacy-input-link.py /path/to/verified-93/kernel.macho
```
First check compiles the new adapter and three pinned donor C objects to freestanding ARM64e Mach-O, checks object headers and packs an archive. It also runs the donor suite and added gate/clock/timeout/privacy tests under ASan/UBSan. Archive is not an EFI application, boot KEXT or production linker input. Second check verifies exact #93 kernel SHA then checks only declared link names.

## Legacy publication candidate, still no keyboard events
- Actual sealed #93 stock IOHIDFamily has global `IOHIKeyboard::start(IOService*)`, `init(OSDictionary*)`, base constructor with OSMetaClass, vtable/metaclass, and `dispatchKeyboardEvent(unsigned,bool,uint64_t)`; `IOHIPointing::start` and `dispatchRelativePointerEvent(int,int,unsigned,uint64_t)` have analogous definitions. See the exact names checked in the link-audit utility.
- Apple historical but current OSS tag [IOHIKeyboard.h](https://github.com/apple-oss-distributions/IOHIDFamily/blob/IOHIDFamily-2238.120.5/IOHIDSystem/IOKit/hidsystem/IOHIKeyboard.h) and [IOHIKeyboard.cpp](https://github.com/apple-oss-distributions/IOHIDFamily/blob/IOHIDFamily-2238.120.5/IOHIDSystem/IOHIKeyboard.cpp#L164) use a legacy service/nub, not `IOHIDDevice.iig`. The [IOHIDSystem.cpp](https://github.com/apple-oss-distributions/IOHIDFamily/blob/IOHIDFamily-2238.120.5/IOHIDSystem/IOHIDSystem.cpp#L453) publishes observer matching `IOHIDevice` and opens registered keyboard sources. This is a plausible physical driver integration route, not permission to post user-side synthetic events. Public headers are not evidence of exact stock instance layout, vtable signing/discriminators or provider-open semantics for this boot.
- Before attempting a real descriptor run, add an actual exclusive Yoga provider lease/reservation based on a verified platform handoff; a single-thread lock or idle hardware alone cannot establish it. See source-owned storage adapter pattern for checked attachment. If actual publication is pursued, use verified same-version OS headers and linkage or an explicitly source-built base/metaclass route, proper physical modifier/usage mapping and native lifecycle, then compile/link the real object in that environment. Do not add an ad-hoc vtable or resolve fixed symbol addresses. Current prelink selection of stock roots is not an external-kext linker.
- No disk changes, UAC, runtime MMIO transaction experiment, push, CI or device reboot occurred in this source stage. Exact scope for the next experiment is only the built-in keyboard HID and report descriptor transfer, not claiming a cursor or Setup Assistant typing.


## Combined one-boot profile (optional, not deployed)
The normal packaging flags remain unchanged. For the independently chosen
GitHub workflow-dispatch input choose `input-display-2424`. It seals a menu
containing exactly the two additional flags `yoga-hid-lab-prereqs=1` and
`fb-xr10-raw-shadow=1`. The kernel does not call the donor experiment. Keep
the existing verified #93 fallback. If another lab boot is approved, input
readiness appears as `hid_lab=...` with `hid_irqmask / hid_scl / hid_ios`
only when guarded reads completed. An idle controller with all checks
passing remains `owner_unproven`. `xr10_raw` counts the optional CPU scanout
compare path. Use `xr10_*_ticks` and actual visual response together; do
not claim Metal acceleration or panel FPS. Only re-test once after
combining the changes; no external keyboard or mouse needed.


## #94 launch-length regression
The CI seal covered the packed 847-byte arguments, not the installer-appended
178 bytes: the deployed RAM menu was 1025 bytes. The exact DarwinBoot 59fcf5d
driver rejects input at index 1023, before opening the native kernel. #93's
known-good RAM menu was 981 bytes. The physical #94 early-return observation
left its shared log identical to the CRC-valid #93 sequence 2424.

The separately authorized menu-only correction has a 1007-byte argument line.
Only nine allowlisted numeric PE flags replace an explicit '=1' with the
equivalent bare spelling. Boot storage, log and ZAP argument bytes, loader,
kernel, trust and Data settings remain unchanged. The exact pinned Apple XNU
parser and the exact project source seal were tested offline against the pair;
each flag stayed integer 1 and the sealed kernel and POST report were unchanged.
The normal pack path reserves the longest RAM storage suffix, and this
independent future installer adds the correct RAM/Data reservation and checks
the concrete final line before the first ESP write.

Regression commands: python3 tests/yoga-lab-profile.py and PowerShell
tests/yoga-darwinboot-budget.ps1. The validated payload is 1023 ASCII
bytes maximum, excluding the required NUL. Defaults and fallbacks are retained.

## After #94: Windows-confirmed report routing (local source only)
Opened only the matching QTEC0001/0002 HID interfaces with zero desired access,
queried the Windows HID preparsed capability metadata, and decoded **synthetic
buffers in memory** with HidP APIs. No input reports were requested or read and
no events emitted. The non-vendor legacy keyboard's report 0x32 has one numbered
ID byte, an E0–E7 modifier byte, one ignored byte and six key-array slots. The
touchpad's distinct 0x06 relative mouse collection is ID + three low button bits
+ X/Y/wheel bytes, all signed relative eight-bit values with limits -127..127
verified through HidP_GetValueCaps. The 0x01 Precision Touchpad, 0x33 consumer and feature/control
reports are explicitly excluded. These are HID lengths **9 / 5**; the verified
I2C-HID prefix for those packet bodies must be **11 / 7**. Valid transfer
padding never counts as another event.

The source tests only bind the real class after its own HID report descriptor
matches those layouts. Use the original Snapintosh keyboard translation after
strict 0x32 normalization and its descriptor-driven mouse translation after
exact shape checks. These host tests consume synthetic descriptors/events,
not real Yoga I2C bytes. A real publisher still needs exclusive verified
ownership and a source-qualified IOHIKeyboard legacy ABI. First on-device
acceptance: a physical Tab key moves focus in Setup Assistant, with one clean press/release and no stuck modifier. The exact #93 standard
symbol table also defines the stock HID-to-legacy mapping and stock keymap:
Apple's [Cosmo table](https://github.com/apple-oss-distributions/IOHIDFamily/blob/IOHIDFamily-2238.120.5/IOHIDFamily/Cosmo_USB2ADB.c#L78)
maps page-7 Tab usage 0x2b to legacy keycode 0x30. Do not call the mapping
through a raw symbol address or inject fake operating-system events.


## Physical #94 result (CRC-valid snapshot 2436)
The compact #94 menu booted. CRC persisted through 100.747 s with no panic.
GENI retained I2C firmware 0x303, clock configuration 0x21 and enabled idle
FIFOs. SCL counters were 0x702818 and both bus lines sampled high (IOS=3).
M_IRQ_EN was 0x33c0007e on every sample: exactly the common GENI mask defined
in Linux's include/linux/soc/qcom/geni-se.h, not proof of any owner or of an
IRQ being pending. It has no DONE/RX/TX FIFO service bits. There was no HID
transfer; zero external xHCI/IOKit USB/HID counts and zero connected SS0 ports
do not establish a USB hardware failure when there is no device attached.

The isolated input prototype now preserves this entire physical IRQ mask; the
donor's requested mask changes are virtual and emit no IRQ-register writes.
It still requires an external exclusive controller lease, independently held
IRQ dispatch, exact clock/SCL/FIFO configuration, and both bus lines idle.
After validating the two actual device descriptors, it permits at most one
plain input-FIFO read per asserted endpoint attention, using the donor
classification and the measured report layouts. A failed lease/transport
retires the session and releases its held keys/buttons through the already
registered sink. No GPIO writes, DMA, power/reset/feature commands, hardware
recovery loop, report capture or logs. Touchpad test is only the 0x06
relative-mouse collection if the current device mode emits it; no gestures
or switch to that mode is implied.

Host end-to-end acceptance uses the original donor's bus model and generated
Windows-capability fixtures, not captured physical input. One Tab down/up
and relative move/button/wheel reach model sinks; media is ignored, no
attention sends no transfer, and lost IRQ ownership retires both sinks.
The freestanding arm64e compile does not link IOKit or install a driver.

### What a defensible native lease needs
* Use live board ACPI resources for identity (QUP0 SE0, I2C1 and its two
  devices/attention pins) and the pinned platform resources for matching,
  not the numerical IRQ register pattern. Existing #94 ADT has no
  mapped resource or native matching provider for it. A boot argument,
  disabled stock driver or IORegistry node is not sufficient ownership.
* Look for a documented UEFI platform handoff: PI I2C I/O protocols are
  preboot abstractions; PI 1.8 section 17 makes the post-ExitBootServices I2C
  configuration platform-specific. The current loader has no QUP0 handoff
  or supported firmware runtime claim. OpenProtocolInformation from a
  future firmware-only probe can identify Boot Services consumers, not
  certify firmware/SMM/remote-controller release after handoff. No evidence
  justifies unbinding firmware or writing these registers from #94.
* Implement one board-exact kernel provider with an assigned/checked MMIO
  range and IRQ domain ownership; require provenance for firmware release.
  Publish only an opt-in lab provider (no default matching); serialize start,
  reads, stop and terminal fault retirement. Disable/deregister its own
  claimed IRQ while polling with the pre-existing mask, never a bare
  whole-controller GIC write or guessed claim. Linux DTS and Windows
  ownership prove it is usable by those platform drivers, not by ours.
* Separately bind an exact-build supported physical HID publisher (currently
  no verified native ABI or external kext path). Standard XNU attach/open
  only establishes OS registry exclusivity, not firmware relinquishment.
  Do not substitute raw symbol addresses or synthetic OS key injection.
  Native acceptance requires a physical Tab moving Setup Assistant focus;
  model events alone do not satisfy it.


## Upstream native source reuse (local prototype, no shipped bootstrap)

[Sheng's arm64e public-source builder](https://github.com/UniXNU/UniXNU/blob/6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4/scripts/build-sheng-source-drivers.py)
is a compile audit, not a family link. The user is correct that source
adaptation is the normal route: [Asteroids' actual 24A446 recipe](https://github.com/filipnavara/UniXNU-asteroids/blob/9f07af3b0bb431a01de12ab92f531619a7104083/scripts/build-native-legacy-display-27.py#L392-L512)
compiles the IOHIDDevice publisher, qualifies stock ABI bindings, strips
the eager module initializer, and links the late object into its native board
archive. [The on-device input notes](https://unixnu.com/devices/asteroids-filipnavara#input)
record the later lock-order correction. This does not require a third-party
kext loader or user-space virtual HID service. Do not port old binary
addresses, slot fixtures, or the phone-specific event-driver gesture hook.

The Yoga macOS profile already pins the public IOHIDFamily 2238.120.5
(e31e90a24c27ad6cbe981650d12a1a4124065b03) at build time; the stock
26C5035r IOHIDFamily in the sealed fileset is newer (2360.60.6). Use the
known public source/SDK compile pipeline first, then verify the actual
target ABI/imports. A name table is never evidence of layout or runtime
registration. The optional --publisher-object report accepts only an actual
arm64e object from the selected profile compiler and checks the named import
set; it explicitly does not claim slot or ptrauth qualification.

The local YogaNativeKeyboard source is a deliberately minimal built-in
IOHIDDevice publisher. It accepts a previously matched physical QTEC
keyboard and checks the same provider lease *before* it will start. The bus
preparation step reads and verifies the real HID descriptor; only then can
an owning work loop instantiate the publisher and connect its sink. Each
successful physical poll supplies one standard full key state through
handleReport; final release precedes detach. No consumer/trackpad controls,
user-space equivalent, physical input capture, or automatic boot hooks.
ASan/UBSan exercises lifecycle, rejected ownership, descriptor-to-register
order, registrar/start failure, canonical Tab and final release in the host
model. It does not validate C++ layout or run the class in an Apple kernel.

Companion patch xnu-board-class-registration.patch is the exact upstream
Asteroids lock-order helper, checked with git apply --check against the
XNU source pinned by #94 (ac9718f, xnu-12377.121.6). It is deliberately
not in the kernel build series. It serializes the original board class
constructors with normal kext loading; it does not change any code-sign,
HID entitlement or boot policy. The actual installed #94 kernel has no such
registrar definition. Do not reuse naked preModLoad in a later matching
thread: upstream observed a lock inversion with postModLoad.

The Linux 32-MHz regression [reported on the exact Yoga model](https://lists.openwall.net/linux-kernel/2026/09/29/437)
is a real bring-up warning. Our CRC was clock divider 2, SCL high/low/cycle
7/10/24 (consistent with 400 kHz if the source is 19.2 MHz); it is not the
report's failing divider-4/high-3 setting. A clock-select readback plus
known rate or measurement is necessary to claim actual tSCL. Preserve the
current clock and timings until the owner is known; no clock writes added.


### Compile-only keyboard audit, still disabled on normal builds

The isolated device branch adds an optional keyboard_source_audit dispatch to
the same macos-26 workflow that produced #94. It uses the already built XNU
compile records and Apple generated Kernel.framework declarations. The
upstream board-class registration patch is compiled only in a disposable
source copy against the actual OSKext recipe; no active build series or boot
payload is changed. Audit mode intentionally skips prelink, packaging and
firmware. Its sole optional retained artifact is report.json (pins, hashes,
tool version and undefined symbol names; no kernel, SDK headers, code/signing
material, HID reports or system logs).

After verifying an approved run's provenance, feed the report and the
exact existing sealed #94 kernel into tools/check-yoga-native-hid-link-contract.py
with --publisher-report to compare the real compiler's IOHID imports with the
original family. That's a prerequisite for a target-aware link, not proof of
C++ layout, a cross-family linker binding or runtime registration. The Windows
executor cannot run Apple's compiler/SDK preparation; Windows tests use
models solely for behavior and do not substitute any header for Apple ABI.

### Second compile-only audit: isolate the registrar failure

Run the stock and patched OSKext source with the same actual recorded Clang
flags. Only the source, object output and dependency destinations are moved
to the temporary audit directory; the original build tree is not changed.
The previously working publisher emits its receipt before either replay.
The runner prints the first registrar errors and retains both complete
sanitized diagnostics even if the registrar fails. This is still not a
linked kernel artifact, device activation, or boot package.

### Exact 26C5035r class boundary

The pinned display-reference includes the same build's HID ABI fixture
(`hid-device-26C5035r.json`, Git blob 11dbf0ab). On the independently
sealed #94, the four fixture anchors land at precisely the tracked collection
placement. The real published compiler receipt resolves 77 names to the stock
HID family and 283 to the native kernel. The single missing name is the new
registrar, compiled in the same audit. A stricter optional real-compiler check
compares all 334 authenticated virtual slots and the compiled superclass
instance size before any real link. It never rewrites or bypasses pointer
authentication, activates the driver, or creates a boot package.

For a qualified follow-up, only the two project-authored relocatable audit
objects may accompany the receipt: the publisher and the minimal size
witness. Original Apple kernel/cache/header and both OSKext objects remain
runner-local. Both published object digests are recorded in the receipt.

### Inert native prelink (isolated CI only)

Once the exact 26C5035r publisher, 334 slots and registrar compile checks
pass, the isolated workflow derives the remaining original-family targets
from a fresh baseline fileset. The same archive builder used for native
GopFramebuffer/AES/Ethernet strips the keyboard's automatic initializer and
uses its proven original-method relocation path. A temporary runner checkout
adds the audited board-class Registrar into the native kernel source after
the original build; the isolated job never saves a patched baseline cache.

The second fileset must contain the class, dormant lifecycle entries and
the registrar and attest all 75 method relocations into the original
IOHIDFamily. The receipt is not an installable kernel package. There is no
boot-time registration or GENI transfer, and no controller, hardware,
or pre-login operation is implied. A regular build never enables this
runner-only path. The unresolved physical gate is a verified board resource
owner and exclusive post-ExitBootServices I2C lease.

### Native keyboard trial (`native-keyboard-ram`)

Only the exact source branch may run this build. The experimental
kernel links the 26C5035r typed publisher, masked ArmCpu IRQ
reservation, source-owned Yoga provider and audited Snapintosh
FIFO logic. Verification requires the stock generic keyboard
personality from the hash-pinned OS mount (not a spoofed Apple VID)
before a package can exist. CI leaves XNU caches restore-only.

The trial ADT exports the sole QUP0 SE0 register window and GPIO67
input as disjoint IOPlatformDevice resources, without moving the
existing first arm-io range or any old nub. The `ykb=1` command-line
boot profile remains within the checked RAM COW budget, refuses a
persistent journal and installs no stock System changes. No standard
profile activates the driver. Runtime adopts only an already coherent
source-clock/firmware state and an exclusive, already masked INTID405.
The donor polls only this physical QTEC keyboard and never programs
power, resets, DMA, clocks, pins, masks, or another controller. Failure
retires the driver and sends release if registered. The first runtime
check is a physical Tab key changing focus in Setup Assistant. Neither
the package nor prelink receipt asserts that hardware test passed.

CRC-latched diagnostics are aggregate only. `ykb_state=1/2/3/4` means
waiting/ambiguous/attaching/attach failed, `32/33` online/retired, and
`0x100 | (resource-status << 4) | transport-status` is the bounded start
failure (published as decimal). `ykb_frames` counts successfully
accepted reports only and does not log key identities or imply UI focus.

The 8cdd9ee Yoga trial reached state 32 and then state 33 with a single
accepted report. It did not record the cause or a focused UI response.
A deasserted attention signal before the donor launches a plain read is
not a transfer failure: the controller stays pristine, the worker remains
online and the next regular tick may poll again. No earlier register or IRQ
writes are allowed for this clean-idle path. Negative GPIO, failed lease,
clock or MMIO checks, or any write with uncertain completion still retire.

On newer snapshots state 33 also includes a non-sensitive terminal
`ykb_why`: 1 buffer, 2 endpoint offline, 3 lease lost before publish,
4 OS publisher rejected report, 5 GPIO unavailable, 6 already inactive,
7 timer scheduling error, or 16 + transport result. Example: 18 bus not
ready, 19 unsuccessful transfer, 21 access refused, 22 bus not quiescent.
No key usage IDs, reports or characters are written to these diagnostics.

### Isolated legacy touchpad preparation

Hardware: NOT RUN. No profile or timer starts the new publisher. The
existing keyboard CI candidate is unaffected. Reuse the controller's
single command gate, its original open and the masked INTID405 lease.
The experimental pointer binding needs its own explicit opt-in, exact
0x2c/0x20/GPIO3 metadata, and the exact separate 4 KiB read-only GPIO3
page. Reading it never grants access to any other pin, changes pinmux, or
adds a second controller/IRQ claim. The pinned [Linux Yoga board DTS](https://kernel.googlesource.com/pub/scm/linux/kernel/git/torvalds/linux/%2B/e739acbe05b06de78ef7089470f122432f651faa/arch/arm64/boot/dts/qcom/x1e80100-lenovo-yoga-slim7x.dts#817)
corroborates I2C0 at 400 kHz, touchpad 0x2c, descriptor 0x20 and GPIO3
active low; it does not prove firmware-preserved pin state in macOS. Keyboard-only claims
still use the same three stand-alone read-only maps and one write view.

The shared laboratory worker publishes only the hardware's ordinary 0x06
relative mouse collection. One four-byte report represents buttons, X/Y
relative motion and wheel; scroll-only frames do not replay prior movement.
0x01 precision/gestures, features and unrelated reports are unsupported.
No SET_POWER, RESET, DMA, event injection or input payload logging.

Before plugging it into a testable profile, collect the exact stock
`inspect-yoga-stock-hid.py --legacy-pointer` receipt, check the real
macOS 26C5035r arm64e compiler's pointer class vtable/imports against the
stock fileset, and strip its automatic class initializer before static
linking. Extend the existing board owner to select only the validated
endpoint for each synchronous operation, using 0x2c in the second
MMIO write envelope only during a pointer slot. Do not add a second
owner. Any shared transport/lease failure retires both endpoints; a
clean pointer publisher failure can retire only that endpoint after the
owner proves the bus idle. Emit a release before termination. Then run
the combined package hardware test: physical touchpad movement, one
click/release, scroll, and a separate physical keyboard press/release.
No precision or touchscreen support is implied by this test.

The exact keyboard-build receipt (artifact 17137953412) confirms only a
conditional Safe Boot pointing shim among the relevant rows it retained.
Because the keyboard projection deliberately removes `different-usage`
entries, it cannot prove there is no ordinary pointing matcher. Do not
manufacture `HIDCompatibilityInterface` or change Safe Boot policy.

For an isolated future run on `lab/yoga-shared-legacy-pointer`, set
`YOGA_VERIFY_STOCK_LEGACY_POINTER=1` for `prepare-usb-root-ci.py` after
preparing the pinned profile. This adds a read-only stock scan within the
same verified System mount. Optionally keep `YOGA_VERIFY_STOCK_HID=1`
to write both receipts. The selector gate requires the pointer-specific
receipt, reviewed selectors and a normal stock Generic Desktop Mouse
candidate. A refused receipt is a build gate, not a device finding.

Compile with the real profile using `build-yoga-hid-profile-object.py
--legacy-pointer --registrar-source-audit --hid-slot-fixture …` and the
pinned donor, then supply it, the separate stock-pointer scan, the original
ABI fixture, a baseline unsealed fileset + its verified kernel.json, and
LLVM objcopy to `qualify-yoga-legacy-pointer.py`. This produces only an
inert object and an original-target binding plan, not a linked fileset or
bootable proof. Its exact native execution and active hardware remain
unverified.

The first creation of the exact `lab/yoga-shared-legacy-pointer` remote
branch also runs stock-only; branch updates and deletions do not. To rerun
it explicitly, dispatch the already-registered Stage 1 workflow:
`gh workflow run stage1-kernel.yml --repo ccmd16/UniXNU-yoga-slim7x
--ref lab/yoga-shared-legacy-pointer -f boot_profile=default
-f pointer_audit=stock-only`. This downloads only the pinned OS image
and uploads two stock inspection receipts and the explicit eligibility
result. It does not depend on or start a compiler job. Substitute
`pointer_audit=link-contract` to ask for the extra exact-Mach-O check:
the expensive build is gated by a positive normal pointer match, and
restores only an exact native cache key, never publishes a new cache.
It prepares an unchanged baseline without making a Data seed, then
checks the dormant pointer source separately. Neither lane signs or
packages a kernel, writes an ESP, activates any device, or uploads
an OS image or kernel binary. If there is no positive matcher, retain
the diagnostic evidence and further investigate stock matching rather
than activate the class.
