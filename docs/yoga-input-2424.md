# #93 boot 2424: internal input lab boundary

## Evidence
- External log's CRC-valid snapshot `2424` (prior `2403`), panic=0, through about 135 s. The new XR10 fields and SS0 probe identify #93. No new Data journal; the previous verified #93 menu selected RAM-only Data.
- GENI0 `0x00b80000`: `hid=read_ok hid_fw=771 hid_protocol=3 hid_clock=33 hid_fifo_disable=0 hid_check=idle`. This verifies the guard's known clocks, I铏廋 firmware and divider, exact packing/FIFO capability, idle primary/secondary, empty FIFOs and no sampled error. It does **not** record IRQ enable, SCL counters/line state, GPIO or protocol traffic. There is no affirmative ownership handoff, no matching service and no keyboard/touchpad descriptor yet. Independently parsed all 25 sealed ADT nodes: no I²C, GENI, QUP, QTEC or QCOM0C10 name/compatible and no reference to the 0x00b80000 resource in a reg/ranges/AAPL,address property.
- SS0 reports xHCI halted while two logical ports report power/connection. Stable service traversal returns zero xHCI, host devices, hubs and HID services, not #91's unknown. The user no longer has external input to test. Keep the external boot port URS2 untouched.
- Exact Windows ACPI and same-model public device tree maps internal `QTEC0001` to address `0x3a` / descriptor pointer `0x01` on I铏廋1 and `QTEC0002` to `0x2c` / `0x20` on the same controller. I铏廋9 touchscreen is out of this experiment.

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
