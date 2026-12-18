# Relative EventService source lab

This software-only branch implements the first, deliberately small path from
[sqlsec/Snapdragon-Hackintosh at b7eb8dd7][donor]: validate a genuine relative
mouse collection, then publish a native IOHIDEventService and dispatch integer
pointer and vertical wheel events with an ordinary lifecycle. Its license is
MIT (Copyright (c) 2026 The Snapintosh contributors). Reused infrastructure
remains under its existing license. No AppleMultitouch identity, synthetic
gesture, user-server workaround, or Safe Boot compatibility property.

The optional ADT transform adds 0x2c/0x20 and the read-only GPIO3 aperture to
the existing Yoga QUP0 owner, not to a second bus node. Keyboard-only output
remains byte-identical when this option is off. The compile-only owner variant
can select one physical endpoint per attach (relative pointer via the explicit
option); it preserves the original open/clock/IRQ/ownership checks, report
layout validation, endpoint-only command policy, and controller retirement.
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
It then compiles the ownership worker and keeps it unlinked. Normal/gesture
runtime and the source/original target mapping remain independently gated.

[donor]: https://github.com/sqlsec/Snapdragon-Hackintosh/tree/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input
