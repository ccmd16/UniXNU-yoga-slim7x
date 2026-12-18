# GENI HID portability contract

1. **Shared guarded transport**: `package/ScopedGeniHid` implements the
   bounded FIFO/descriptor path under an existing serialized lease. It
   accepts a checked configuration and a role, never assigns a QUP/IRQ or
   reads a platform register outside the existing board callbacks. It
   contains no Yoga endpoint address, GPIO or macOS ABI. Physical report
   parsing and native relative event publication are separate; neither
   chooses a bus address. The current translation unit preserves the old
   Yoga source names for the build and compatibility wrappers, which
   directly execute the shared translation unit. Other board owners can
   compile `ScopedGeniHidTransport.c` standalone with the same pinned donor
   headers; never compile both routes into one link.
2. **Board provider**: `configs/yoga_qup0_hid_board.def` is shared by the
   kernel resource check and the ADT transform. It holds the controller
   location, GPIO/pins, IRQ, HID descriptor registers, and firmware timing
   assumptions. A board may use another verified resource lease/config.
   The real Yoga owner is still a device adapter, not a general driver
   for arbitrary hardware. The second, synthetic board regression
   demonstrates real same-code probe and input reads at different controller
   and endpoint addresses/registers, and rejects a mismatched controller
   and duplicate endpoints. It does not prove any other hardware works.
3. **Per-OS adapter**: `configs/hid-abi/<upstream-os-profile>.toml` plus its
   receipt defines exact sealed evidence for one OS version/architecture.
   `tools/select-hid-event-abi.py` rejects unknown builds, similar build
   numbers, mutated receipts and nonmatching architecture. The size and
   PAC slots are data for an inert comparison, not literal transport code
   or kernel addresses to reuse after an update.

## Advancing the upstream pin

- Add a distinct reviewed upstream OS profile and generate a new read-only
  receipt from that exact same-fileset generation. Check independently
  validated size, complete authenticated virtual slot shape and ABI
  provenance. A reference from a prior build, even with the same method names,
  must fail closed. Don't add a fake shim or waive the parser/ABI check.
- Update the scoped native compiler recipe to read that exact profile and use
  its genuine Apple SDK/header inputs. Run the compiler audit and source
  integration tests before asking for hardware tests. A positive host bump
  check proves portable input/geometry and profile validation only.
- Run `.github/workflows/geni-hid-upstream-contract.yml` on the independent
  lab branch for the two board wiring and unsupported-ABI checks. The
  separate macOS compiler lane remains independently reviewable. No
  package/deploy job is triggered by the portability workflow.

## Paired polling and failure evidence

A missing endpoint uses a zero address and zero descriptor together. The
transport rejects both an incomplete pair and access to an absent role
before any bus callback. The Yoga event trial requires both real endpoints.
One gated timer selects the keyboard then the pointer. Each gets at most
one read per tick. A terminal result retires both before further bus I/O.

Snapshot 2461 predates the detailed diagnostics. For later paired builds,
`ykb_frames` and `ytp_frames` count successful publisher deliveries. A
retired pair records `yinput_endpoint` (1 keyboard, 2 pointer). The legacy
`ykb_why` encodes 16 plus the transport result for transport failures.
`yinput_denial` records the first observed guard failure only.

| Value | Observation |
| --- | --- |
| 1 / 2 | Read boundary / write policy |
| 3 / 4 | IRQ mask / serial divider mismatch |
| 5 / 6 / 8 | GPIO unavailable at entry / before length / after length |
| 7 / 9 | Length write / other write callback rejected |
| 10 | Time budget or clock monotonicity |
| 11 / 12 | Exclusive claim / independent IRQ check failed |
| 13 / 14 | Read callback failed / recovery request blocked |
| 15 / 16 | Idle recheck / clock source check failed |

Yoga's exclusive callback includes the masked IRQ reservation. Code 11 can
therefore include a lost IRQ. Code 14 identifies a blocked recovery request,
not the reason the original command stalled. Zero is inconclusive. A GPIO
deassertion before writes can return idle only after the original bus state
has been revalidated. No diagnostic includes report contents.

Attribution: MIT Snapintosh contributors (2026), also credited in the
[sqlsec/Snapdragon-Hackintosh donor][donor]; the contained controller
pipeline keeps the same upstream Snapintosh source pin. The transport
refactor does not import firmware, automatic bus recovery, trust changes,
or a second physical owner.

[donor]: https://github.com/sqlsec/Snapdragon-Hackintosh/tree/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input

Snapshot 2498 retired both devices at keyboard denial 8. The old code
could not distinguish an unreadable line from normal deassertion there.
Only an explicit zero before CMD0 can now cancel an armed length.
Verify exclusive ownership, IRQ reservation, clocks, idle bus, empty FIFOs
and the exact staged RX length before restoring the saved length. Recheck
the original state before returning idle. Do not issue a bus command or
retry in this tick. Unreadable GPIO and failed rollback remain terminal.
