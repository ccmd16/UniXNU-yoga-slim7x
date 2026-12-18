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

Attribution: MIT Snapintosh contributors (2026), also credited in the
[sqlsec/Snapdragon-Hackintosh donor][donor]; the contained controller
pipeline keeps the same upstream Snapintosh source pin. The transport
refactor does not import firmware, automatic bus recovery, trust changes,
or a second physical owner.

[donor]: https://github.com/sqlsec/Snapdragon-Hackintosh/tree/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input
