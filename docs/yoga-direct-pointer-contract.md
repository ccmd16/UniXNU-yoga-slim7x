# Yoga touchpad event publication: scope after stock audit #107

The [exact stock-only audit][audit] for macOS 27.3 build 26C5035r found
no **qualified** ordinary Generic Desktop Mouse personality. This is a
normal-mode matcher proof requirement for the existing raw IOHIDDevice
branch, not a claim that every stock DriverKit personality is absent.
The Safe Boot pointing shim requires an additional compatibility
property; neither using Safe Boot nor synthesizing that property is part
of this route.

## Distinguish two possible routes

- **Stock DriverKit candidate, not qualified:** the exact pointer receipt's
  `AppleUserHIDEventDriver` with provider `IOHIDInterface`, class
  `AppleUserHIDEventService`, and user server
  `com.apple.driverkit.AppleUserHIDDrivers` explicitly lists usage pair
  `1/2` (Generic Desktop Mouse). Its extra key,
  `IOUserServerOneProcess`, controls DriverKit user server reuse in the
  [reviewed public XNU source][public-xnu]. This is evidence for a
  *candidate*, not for working executable attach, which needs positive
  observations on the exact target OS. In particular it doesn't prove
  support during Setup Assistant or prior to user-server availability.
  No change is made to the conservative stock gate or any HID property.
- **Direct native IOHIDEventService:** [the donor's provider][donor-publish]
  starts an explicit `IOHIDEventService` independently of IOHIDDevice
  matching. [Its pointer class][donor-pointer] converts legacy motion and
  wheel reports to integer dispatch, and uses the fixed-point APIs for
  contact-to-pointer and phased scroll in Precision Touchpad mode. This
  avoids counting stock personality matching as the test for a custom
  direct publisher. The [reviewed public HID header][public-hid] has
  these four typed methods. Our [exact Yoga fixture][device-fixture]
  proves only IOHIDDevice size/slots and its four class bindings, not
  IOHIDEventService slots, class size, constructor/destructor or imported
  dispatch targets. Donor runtime observations and public prototypes do
  not replace that exact ABI evidence.

The source witness is syntax-only, with no registration, allocation,
object, functional dispatch, profile changes or ABI overrides. Run it using
the reviewed exact XNU/KDK header search path when one is available:

```sh
c++ -std=c++17 -fsyntax-only -DYOGA_POINTER_SIGNATURE_ONLY \
  [exact compiler header include flags] tools/yoga-pointer-event-signatures.cpp
```

The offline test extracts only the four declarations from the pinned
public header into a declaration fixture. It compiles the witness and
rejects wrong timestamp signatures, as well as modified source/receipt
provenance. It does not compile a KDK, build a Mach-O driver, link, or
claim that a genuine user server starts:

```sh
python3 tests/yoga-pointer-event-contract.py \
  yoga-stock-legacy-pointer.json hid-device-26C5035r.json \
  IOService.cpp IOHIDEventService.h
```

### Intended next boundary

Independently pin and extract the exact IOHIDEventService ABI from the
same authorized 26C5035r fileset, prove base size and relevant
authenticated virtual slots plus direct function imports, then compile
an inert candidate with the exact target toolchain. Any later prototype
must bind to the same genuinely owned QUP0 endpoint and preserve stop /
all-clear ordering. First validate relative motion, clicks and wheel
without enabling touchpad mode. Fixed-point motion/scroll from PTP
frames is *not native multitouch*: Apple's precise gesture/frame consumer,
contact identity and handover need separate proof. The donor's private
multitouch publication and any injected test input remain out of scope.

[audit]: https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50221512312/artifacts/17194530524
[public-xnu]: https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/iokit/Kernel/IOService.cpp#L4996
[public-hid]: https://github.com/apple-oss-distributions/IOHIDFamily/blob/777ccd9698845aadf711e32d843c8c9b777431d9/IOHIDFamily/IOHIDEventService.h
[device-fixture]: https://github.com/UniXNU/UniXNU-sheng/blob/632d260e/scripts/hid-device-26C5035r.json
[donor-publish]: https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input/SnapI2CHID/publish.cpp
[donor-pointer]: https://github.com/sqlsec/Snapdragon-Hackintosh/blob/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input/SnapI2CHID/pointer.cpp
