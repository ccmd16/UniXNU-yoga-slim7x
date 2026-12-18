# Relative EventService source lab

This software-only branch implements the first, deliberately small path from
[sqlsec/Snapdragon-Hackintosh at b7eb8dd7]## What the upstream implementations establish

* [SQLsec's X1EI2CHID manifest](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/build-kc-x1e.sh#L527-L563)
  declares a native kext, IOHIDFamily dependency and a bus personality.
  This block has no vtable specification. The [slot 16 exclusion](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/build-kc-x1e.sh#L678-L684)
  belongs to X1EUsbTouchNative. It does not establish inherited targets
  for the I2C publishers. The [bus publishes children](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input/SnapI2CHID/publish.cpp#L13-L66)
  after checking their layouts. Its keyboard event service expects a
  different report layout from Yoga's QTEC keyboard.
* [DroidVMInput](https://github.com/Droid-VM/macOS-DroidVM/blob/68afa90f8a39b41d1dfbfc30572a0a3b71986007/overlay/kext/DroidVMInput.json#L41-L50)
  does exclude slot 16 for its own IOHIDDevice subclass.
  [The checker](https://github.com/Droid-VM/macOS-DroidVM/blob/68afa90f8a39b41d1dfbfc30572a0a3b71986007/scripts/kc-build.py#L575-L605)
  skips that comparison. The [invocation](https://github.com/Droid-VM/macOS-DroidVM/blob/68afa90f8a39b41d1dfbfc30572a0a3b71986007/scripts/kc-build.py#L327-L329)
  iterates only declared classes. This is a reference version. The
  [short revision 2681bf7](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kernel/prepare-tree.sh)
  identifies the prepared XNU checkout, without pinning the builder.
* [Snapintosh desktop](https://github.com/Snapintosh/Snapintosh/blob/940eeb95ba637528dc45ba098e6b8091163dd489/tools/build-auxkc-desktop.sh#L1-L18)
  uses AuxKC with kmutil and a matching KDK. [UniXNU's observation](https://github.com/UniXNU/UniXNU/blob/6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4/scripts/data/ioaccelerator-base-abi-26C5035r.json#L21)
  also distinguishes kernel and kext slot 16 on this build. Neither
  establishes a final HID binding in Yoga's built-in archive.
* [XNU's KXLD implementation](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/libkern/kxld/kxld_vtable.c#L516-L640)
  handles certain inherited differences during kext linking. Its presence
  in XNU source does not establish that this linker runs for Yoga.
  The [public reserved method](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/libkern/c++/OSMetaClass.cpp#L149-L152)
  panics if called. Keep the slot check and require final target evidence.

## Class initialization and service publication

[XNU's kext runtime](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/libkern/c++/OSRuntime.cpp#L439-L530)
runs constructors under the metaclass load lifecycle. [UniXNU T76](https://github.com/UniXNU/UniXNU/blob/6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4/docs/devices/asteroids.md#L153-L154)
records the lock order for explicitly registered board classes. Confirm
exactly one of these paths per class before allocation.

For live services the [pinned Apple base](https://github.com/apple-oss-distributions/IOHIDFamily/blob/e31e90a24c27ad6cbe981650d12a1a4124065b03/IOHIDFamily/IOHIDEventService.cpp#L313-L318)
normally requests asynchronous registration. [IOService](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/iokit/Kernel/IOService.cpp#L5535-L5536)
sets the registered bit during matching. Never infer a missing request
from the bit immediately after start. The host test covers deferred and
immediate matching, suppressed registration and revocation during start.
It cannot establish that a user-space consumer opened the device.

Descriptor probe failures now preserve the endpoint when paired and
the first refusal phase when available. State 261 (0x105) is an attach
refusal after acquiring the claim. State 33 with reason 21 is a poll
refusal after startup. The first case does not synthesize a poll reason.

[donor]: validate a genuine relative
mouse collection, then publish a native IOHIDEventService and dispatch integer
pointer and vertical wheel events with an ordinary lifecycle. Its license is
MIT (Copyright (c) 2026 The Snapintosh contributors). Reused infrastructure
remains under its existing license. No AppleMultitouch identity, synthetic
gesture, user-server workaround, or Safe Boot compatibility property.

The optional ADT transform adds 0x2c/0x20 and the read-only GPIO3 aperture to
the existing Yoga QUP0 owner, not to a second bus node. The compile-only paired
owner always starts the keyboard first. An explicitly enabled pointer uses
the same reservation and work loop. Each tick polls each enabled endpoint
at most once. A terminal input failure retires both and prevents another
controller access. Separate endpoint counters identify a pointer failure
even when the keyboard delivered its frame in that tick.
Do not compile or enable an alternate provider on the same bus simultaneously.
This branch contains no runtime arm, signed/packed kernel or boot entry.

The existing #104 keyboard log reached publisher-online before transport
refusal (21). A pointer source and a correct event ABI cannot cure a failed
QUP0 transfer in either endpoint. Avoid importing the donor's controller
cancel/abort/re-init or copying its complete SET_POWER/RESET sequence into
the verified narrow lease; record the exact first failing guard under that
lease, then qualify the real Yoga post-initialization path. Do not infer
continued working input from successful descriptor read or service count.

## Evidence and compile

The read-only reference from the exact #104 sealed IOHIDFamily records an
EventService size of 200 bytes in its class metadata constructor and 326
authenticated callable slots. It is not the original KC equivalence witness.
The initial #104 fileset did **not** link this publisher. The current
host integration exercises the actual source via test doubles, including a
single physical owner, true mouse identity, reports, and teardown without
a stuck button. Do not equate it with the exact Apple SDK compilation.

The independent compiler entry uses `--relative-event-pointer
--retained-event-slots PATH` on the original pinned macOS 26 runner with
the genuine generated HIDDriverKit EventService header and the existing
prepared UniXNU/native records; no fake header fallback. It compares the
object's actual compiler size witness and authenticated slot ordering
against the exact #104 ABI receipt and rejects intercepted dispatch slots.
The owner and keyboard publisher use the same recorded profile. The audit
checks that all six callback names imported by the paired owner have an
unambiguous definition in the intended publisher. These are project-local
edges only. The inherited slot 16 discrepancy still blocks qualification.
The keyboard size and slot receipt is a separate required check.

Replay the [publisher compile](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50230649027)
from commit 6fb6565bdc433eddf6039c1bbff83274e991aa04 with
`python3 tests/yoga-event-receipt.py /path/to/artifact-17198331138.zip --historical`.
This explicitly selects the pre-change publisher from local revision
87492221e8a3b0d023735bf16ea7ef0d06da8f9a. The default check rejects
the old object against the current source.
The archive digest, four member hashes, publisher and declaration adapter
are checked against this historical compile. The pinned header exposes
the class without private event payloads. The previous source here omitted
that declaration adapter. Matching these files does not qualify the new
owner. The old object has one automatic initializer relocation and 344
undefined names. Its slot 12 names EventService Dispatch and slot 16
names OSMetaClassBase reserved3. No private RPC is supplied here.

The paired owner requests pointer class registration once for a validated
ytp endpoint, before scheduling work. Its cross-file reference requires
the exported late constructor. The audit checks that the disposable pointer
object has no automatic initializer and preserves each authenticated slot.
Only this late form could be considered for a future link. The boot recipe
still excludes it. Neither this object check nor registerService proves
that initialization ran on hardware.

Run tests/yoga-paired-callbacks.py with Clang and llvm-nm for the declaration
check. tools/test-yoga-snap-donor.py drives the real transport entry through
a modeled controller and mocked publisher callbacks. After RX length setup,
injected loss of GPIO attention, read failure, lease loss, command write
failure and final clock rejection give reason 21 with phases 8, 13, 11, 9
and 16 respectively. All are possible explanations to distinguish in future
logs. Snapshot 2461 does not identify a phase. Normal/gesture
runtime and the source/original target mapping remain independently gated.

## What the upstream implementations establish

* [SQLsec's X1EI2CHID manifest](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/build-kc-x1e.sh#L527-L563)
  declares a native kext, IOHIDFamily dependency and a bus personality.
  This block has no vtable specification. The [slot 16 exclusion](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/build-kc-x1e.sh#L678-L684)
  belongs to X1EUsbTouchNative. It does not establish inherited targets
  for the I2C publishers. The [bus publishes children](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input/SnapI2CHID/publish.cpp#L13-L66)
  after checking their layouts. Its keyboard event service expects a
  different report layout from Yoga's QTEC keyboard.
* [DroidVMInput](https://github.com/Droid-VM/macOS-DroidVM/blob/68afa90f8a39b41d1dfbfc30572a0a3b71986007/overlay/kext/DroidVMInput.json#L41-L50)
  does exclude slot 16 for its own IOHIDDevice subclass.
  [The checker](https://github.com/Droid-VM/macOS-DroidVM/blob/68afa90f8a39b41d1dfbfc30572a0a3b71986007/scripts/kc-build.py#L575-L605)
  skips that comparison. The [invocation](https://github.com/Droid-VM/macOS-DroidVM/blob/68afa90f8a39b41d1dfbfc30572a0a3b71986007/scripts/kc-build.py#L327-L329)
  iterates only declared classes. This is a reference version. The
  [short revision 2681bf7](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kernel/prepare-tree.sh)
  identifies the prepared XNU checkout, without pinning the builder.
* [Snapintosh desktop](https://github.com/Snapintosh/Snapintosh/blob/940eeb95ba637528dc45ba098e6b8091163dd489/tools/build-auxkc-desktop.sh#L1-L18)
  uses AuxKC with kmutil and a matching KDK. [UniXNU's observation](https://github.com/UniXNU/UniXNU/blob/6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4/scripts/data/ioaccelerator-base-abi-26C5035r.json#L21)
  also distinguishes kernel and kext slot 16 on this build. Neither
  establishes a final HID binding in Yoga's built-in archive.
* [XNU's KXLD implementation](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/libkern/kxld/kxld_vtable.c#L516-L640)
  handles certain inherited differences during kext linking. Its presence
  in XNU source does not establish that this linker runs for Yoga.
  The [public reserved method](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/libkern/c++/OSMetaClass.cpp#L149-L152)
  panics if called. Keep the slot check and require final target evidence.

## Class initialization and service publication

[XNU's kext runtime](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/libkern/c++/OSRuntime.cpp#L439-L530)
runs constructors under the metaclass load lifecycle. [UniXNU T76](https://github.com/UniXNU/UniXNU/blob/6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4/docs/devices/asteroids.md#L153-L154)
records the lock order for explicitly registered board classes. Confirm
exactly one of these paths per class before allocation.

For live services the [pinned Apple base](https://github.com/apple-oss-distributions/IOHIDFamily/blob/e31e90a24c27ad6cbe981650d12a1a4124065b03/IOHIDFamily/IOHIDEventService.cpp#L313-L318)
normally requests asynchronous registration. [IOService](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/iokit/Kernel/IOService.cpp#L5535-L5536)
sets the registered bit during matching. Never infer a missing request
from the bit immediately after start. The host test covers deferred and
immediate matching, suppressed registration and revocation during start.
It cannot establish that a user-space consumer opened the device.

Descriptor probe failures now preserve the endpoint when paired and
the first refusal phase when available. State 261 (0x105) is an attach
refusal after acquiring the claim. State 33 with reason 21 is a poll
refusal after startup. The first case does not synthesize a poll reason.

[donor]: https://github.com/sqlsec/Snapdragon-Hackintosh/tree/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input
