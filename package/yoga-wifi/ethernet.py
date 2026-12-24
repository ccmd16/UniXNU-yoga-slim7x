# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the infrastructure-only en0 adapter from sqlsec/Snapdragon-Hackintosh.

The board owns startup, the boot MAC, service registration and shutdown.
Keep the Apple80211 wire protocol, interface and packet paths together at
c0d3d9870e02ab16f64d8cd9a497426002b2ec89. Never patch the donor checkout.
"""

from hashlib import sha256
from pathlib import Path


def checked(path, digest):
    text = path.read_text(encoding="utf-8")
    if sha256(text.encode()).hexdigest() != digest:
        raise ValueError(f"Review changed en0 source {path.name}")
    return text


def verify_fixture(abi):
    if (abi["kernelcache_sha256"] != "d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9"
            or abi["base_slots"] != 272 or len(abi["slots"]) != 400
            or len(abi["interface_slots"]) != 346 or int(abi["instance_size"], 16) != 0x118
            or int(abi["interface_instance_size"], 16) != 0x148
            or not abi["bindings"].get("__ZN18IONetworkInterface19setInterfaceSubTypeEj")
            or not abi["bindings"].get("__ZN18IONetworkInterface8setFlagsEtt")):
        raise ValueError("Review en0 controller/interface ABI for 26C5035r")


def generate(root, output):
    base = Path(root) / "tools/stage1-kc"
    src = base / "native-display/X1EEthernet.cpp"
    ops = base / "native-wifi/X1EWifiEthernet.h"
    lines = checked(src, "a37adf5692b4cbdff1fd2686a75de41fdcf46c79c419bee3940735f685555aae").splitlines(True)
    checked(ops, "62af16b632a080433fb5c70437f1d1ee015aa0e7d676ea00ae5c352b06b602a6")

    # Inclusive source ranges, valid only for the digest above. Select only en0.
    # The en0 grant belongs on the published infrastructure interface only.
    # Use the pinned list on en0. The donor's optional AWDL interface stays absent.
    def take(*ranges):
        return "".join("".join(lines[a-1:b]) for a, b in ranges)

    parts = [
        take((1, 21)), "// (native-wifi/X1EApple80211.cpp).\n",
        take((56, 58), (69, 79), (83, 85)), "}\n", take((97, 99)),
        'extern "C" bool yoga_netif_flags(IONetworkInterface *, uint16_t, uint16_t)\n'
        '    __asm__("__ZN18IONetworkInterface8setFlagsEtt");\n',
        'extern "C" void yoga_wifi_power_reject(bool, uint32_t, int, bool);\n',
        'extern "C" void yoga_wifi_failure(bool, int32_t, int);\n',
        '''namespace {
constexpr char kYogaWifiClients[] =
    "airportd,sharingd,wifivelocityd,wifip2pd,rapportd,ControlCenter,SystemUIServer,WiFiAgent,System Settings,configd,symptomsd,nesessionmanager,UserEventAgent";
enum { Opened, AdminOpened, EarlyOpened, ScanDenied, AccessFields };
uint32_t en0Access[AccessFields];
// Observe the en0 wire boundary before the Apple80211 handler. Unknown
// envelopes must never be decoded as a request or expose their contents.
enum { Selectors, UnsupportedSelector, BeforeAttach, BadInputSize, InputReadFailed,
       UnknownIoctl, WireSets, LastCaps, WireFields };
uint32_t en0Wire[WireFields];
void wireCount(unsigned i) { __atomic_fetch_add(&en0Wire[i], 1u, __ATOMIC_RELAXED); }
void en0Count(unsigned field) { __atomic_fetch_add(en0Access + field, 1u, __ATOMIC_RELAXED); }

// GET 51 can fail before the radio handler. Observe the original request
// and the final copy at the en0 boundary, never the country or pointer.
enum : unsigned { CountryClient=1u<<11, CountryScalar=1u<<12, CountryOversize=1u<<13,
                  CountryNull=1u<<14, CountryDescriptorError=1u<<15 };
uint64_t countryTrace;
void countryReply(uint32_t requested, uint32_t room, uint32_t returned, unsigned flags, int error) {
    const auto clipped=[](uint32_t n) { return n < 65535u ? n : 65535u; };
    const uint32_t sizes = clipped(requested) | (clipped(room) << 16);
    const uint32_t status = flags | ((returned & 7u) << 8) | uint8_t(error+1);
    uint64_t old = __atomic_load_n(&countryTrace, __ATOMIC_RELAXED);
    for (;;) {
        const uint32_t calls = uint8_t((old >> 48) + 1);
        const uint32_t scalars = uint8_t((old >> 56) + (!error && returned && (flags & CountryScalar)));
        const uint64_t next = sizes | (uint64_t(status | (calls << 16) | (scalars << 24)) << 32);
        if (__atomic_compare_exchange_n(&countryTrace,&old,next,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) return;
    }
}
}
extern "C" void yoga_wifi_iouc(uint32_t *out) {
    for (unsigned i=0; i<WireFields; ++i) out[i]=__atomic_load_n(en0Wire+i,__ATOMIC_RELAXED);
}
extern "C" void yoga_wifi_country(uint32_t *out) {
    const uint64_t value = __atomic_load_n(&countryTrace, __ATOMIC_RELAXED);
    out[0]=uint32_t(value);
    out[1]=uint32_t(value >> 32);
}
extern "C" void yoga_wifi_access(uint32_t *out) {
    for (unsigned i=0; i<AccessFields; ++i) out[i]=__atomic_load_n(en0Access+i,__ATOMIC_RELAXED);
}
''',
        # IOUserClient with both bounded request formats and admin-only SET.
        take((130, 137), (147, 147), (151, 157), (303, 304), (306, 308),
             (316, 376)), take((391, 391))[4:], take((408, 441)),
        "        if (!args) return kIOReturnBadArgument;\n",
        take((442, 445)), "        case 5:\n", take((454, 459)),
        # BSD ioctl and IOServiceOpen type 0.
        take((462, 465), (468, 475)),
        """            if (cmd == X1E_SIOCSA80211 &&
                IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
                const auto *rq = static_cast<const x1e_apple80211req_wire *>(arg1);
                if (rq->req_type == 19) yoga_wifi_power_reject(false, rq->req_len, EPERM, true);
                if (rq->req_type == 10 || rq->req_type == 86) en0Count(ScanDenied);
                yoga_wifi_failure(true, rq->req_type, EPERM);
                return EPERM;
            }
""",
        take((509, 514)), "        if (!handler) return kIOReturnBadArgument;\n",
        # IOTimeSync needs en0 early. A type-0 connection opened before
        # the PCIe worker attaches can negotiate selectors 1/5/7 now.
        # Actual requests must wait for the handlers and DRIVER_AVAILABLE.
        take((515, 516), (519, 523), (525, 533)),
        """        en0Count(Opened);
        if (client->isAdministrator()) en0Count(AdminOpened);
        if (!__atomic_load_n(&gWifiKernelRequest,__ATOMIC_ACQUIRE)) en0Count(EarlyOpened);
""",
        take((537, 539)),
        """    // IONetworkInterface::setUnitNumber republishes the primary bit.
    // Its default checks the controller's provider (IOResources here), not
    // the IOBuiltin value on the Wi-Fi interface. Own only the en0 answer.
    bool isPrimaryInterface() const override { return getUnitNumber() == 0; }
""",
        take((540, 549), (561, 571)),
        "    IOEthernetAddress fAddress{}, fPendingAddress{};\n    bool fAddressPending = false;\n",
        take((574, 577), (579, 583), (589, 589), (594, 603), (605, 622),
             (624, 624), (626, 627), (629, 630)), "}\n",
        # The worker and original Yoga MAC derivation live in YogaEthernet.cpp.
        take((754, 764)),
        """    if (fAddressPending) gatedAddress(this, fPendingAddress.bytes, nullptr, nullptr, nullptr);
    const bool up = !gWifiAttached || (gWifiLink && !fAddressPending);
    setLinkStatus(kIONetworkLinkValid | (up ? kIONetworkLinkActive : 0), fMedium, up ? kLinkSpeed : 0);
""",
        take((772, 785), (798, 909), (956, 959)),
        # Switch to the radio MAC once BSD has an interface. Do not publish
        # an address that ifnet rejected or print a device identifier.
        """    if (!m || (m[0] & 1u) || !(m[0] | m[1] | m[2] | m[3] | m[4] | m[5]))
        return kIOReturnBadArgument;
    // X1EWifi reports its MAC only once. BSD may still be attaching.
    if (m != self->fPendingAddress.bytes) memcpy(self->fPendingAddress.bytes, m, 6);
    self->fAddressPending = true;
    ifnet_t ifp = self->fInterface ? self->fInterface->getIfnet() : nullptr;
    if (!ifp) return kIOReturnNotReady;
    const errno_t error = ifnet_set_lladdr(ifp, m, 6);
    if (error) {
        IOLog("[x1e-net] ifnet_set_lladdr failed (%d)\\n", error);
        return kIOReturnError;
    }
    memcpy(self->fAddress.bytes, m, 6);
    if (!self->setProperty(kIOMACAddress, (void *)m, kIOEthernetAddressSize)) return kIOReturnError;
    self->fAddressPending = false;
""",
        take((969, 982)),
        """        if (this != gEth || !fInterface || !getCommandGate()) return kIOReturnNotReady;
        if (!ops->output || !ops->request || !ops->kernelRequest) return kIOReturnBadArgument;
""",
        take((983, 996), (1010, 1011)),
    ]
    source = "".join(parts)
    for old, new in [
        ('fIsAwdl ? "awdl" : "en"', '"en"'),
        ("fIsAwdl ? gAwdlKernelRequest : gWifiKernelRequest", "__atomic_load_n(&gWifiKernelRequest,__ATOMIC_ACQUIRE)"),
        ("gWifiKernelRequest = ops->kernelRequest;", "__atomic_store_n(&gWifiKernelRequest,ops->kernelRequest,__ATOMIC_RELEASE);"),
        ("    bool initWithTask(task_t", "    bool isAdministrator() const { return fAdministrator; }\n    bool initWithTask(task_t"),
        ("if (set && !fAdministrator) {", """if (set && !fAdministrator) {
                    yoga_wifi_failure(true, type, EPERM);
                    if (type == 10 || type == 86) en0Count(ScanDenied);"""),
        ("fIsAwdl ? gAwdlRequest : gWifiRequest", "__atomic_load_n(&gWifiRequest,__ATOMIC_ACQUIRE)"),
        ("gWifiRequest = ops->request;", "__atomic_store_n(&gWifiRequest,ops->request,__ATOMIC_RELEASE);"),
        ("!fIsAwdl && name", "name"),
        ("return request(cmd, arg1);", """const auto *rq = static_cast<const x1e_apple80211req_wire *>(arg1);
            if (cmd != X1E_SIOCGA80211 || rq->req_type != 51) return request(cmd, arg1);
            const uint32_t requested = rq->req_len;
            const bool scalar = !requested && !rq->req_data;
            const unsigned flags = scalar ? CountryScalar : !rq->req_data ? CountryNull : 0u;
            const int error = request(cmd, arg1);
            const uint32_t bytes = scalar ? 4u : requested < rq->req_len ? requested : rq->req_len;
            countryReply(requested, scalar ? 4u : requested, error ? 0u : bytes, flags, error);
            return error;"""),
        ("switch (selector) {", """__atomic_fetch_or(&en0Wire[Selectors],
            1u << (selector < 31 ? selector : 31), __ATOMIC_RELAXED);
        switch (selector) {"""),
        ("default: return kIOReturnUnsupported;",
         "default: wireCount(UnsupportedSelector); return kIOReturnUnsupported;"),
        ("if (!handler)\n            return kIOReturnNotReady;",
         "if (!handler) { wireCount(BeforeAttach); return kIOReturnNotReady; }"),
        ("if (!inputSize)\n            return kIOReturnBadArgument;",
         "if (!inputSize) { wireCount(BadInputSize); return kIOReturnBadArgument; }"),
        ("if (have) {", "if (!have) wireCount(InputReadFailed);\n        if (have) {"),
        ("const bool set = code == X1E_SIOCSA80211;", """const bool set = code == X1E_SIOCSA80211;
            if (set) wireCount(WireSets);
            else if (code != X1E_SIOCGA80211) wireCount(UnknownIoctl);
            const uint32_t requested = length;"""),
        # answer_bytes reports the full size, including for a short GET.
        # A larger output descriptor must not publish an unwritten suffix.
        ("const void *from = length ?", """if ((type == 51 || type == 12) && requested && length > requested) length = requested;
                        const void *from = length ?"""),
        ("        }\n        IOFreeData(input, inputSize);", """            if (code == X1E_SIOCGA80211 && type == 12) {
                // 26C5035r uses caps 22 and 46 for named scans and completion.
                // Inspect only bytes copied successfully, including short GETs.
                const uint32_t n = result ? 0u : args->structureOutputDescriptor ?
                    args->structureOutputDescriptorSize : args->structureOutput ? args->structureOutputSize : 0u;
                const uint8_t *caps = input + kDataAt;
                const uint32_t detail = (1u << 31) | (result ? 1u << 30 : 0u) |
                    (n > 2 && (caps[2] & 0x40) ? 1u << 16 : 0u) |
                    (n > 5 && (caps[5] & 0x40) ? 1u << 17 : 0u) | (n & 0xffffu);
                __atomic_store_n(&en0Wire[LastCaps], detail, __ATOMIC_RELAXED);
            }
            if (code == X1E_SIOCGA80211 && type == 51) {
                const bool oversize = requested > dataMax || sent > dataMax;
                const bool vm = result == kIOReturnVMError;
                const unsigned flags = CountryClient | (!requested && room <= 4 ? CountryScalar : 0u) |
                    (oversize ? CountryOversize : 0u) | (vm ? CountryDescriptorError : 0u);
                const uint32_t returned = args->structureOutputDescriptor ? args->structureOutputDescriptorSize :
                    args->structureOutput ? args->structureOutputSize : 0;
                countryReply(requested, room, result ? 0u : returned, flags, oversize ? EINVAL : vm ? EFAULT : result);
            }
        }
        IOFreeData(input, inputSize);"""),
        # The caller's output capacity can exceed its input. Never turn
        # zero-filled padding into an instruction to switch off the radio.
        ("if ((set || code == X1E_SIOCGA80211) && length <= dataMax && sent <= dataMax) {",
         """int32_t type;
            memcpy(&type, input + requestAt + 16, sizeof type);
            const bool setPower = set && type == 19;
            // The descriptor and the SET input can have different sizes.
            // Deliver the actual radio record only, never its zero padding.
            if (setPower && (sent < 12 || length < 12 || sent > dataMax || length > dataMax)) {
                yoga_wifi_power_reject(true, sent, EINVAL, false);
                yoga_wifi_failure(true, type, EINVAL);
            } else if ((set || code == X1E_SIOCGA80211) && (length > dataMax || sent > dataMax)) {
                yoga_wifi_failure(set, type, EINVAL);
            } else if (set || code == X1E_SIOCGA80211) {
                if (setPower) {
                    if (length > sent) length = sent;
                    memcpy(input + requestAt + 24, &length, sizeof length);
                    if (!fAdministrator) yoga_wifi_power_reject(true, sent, EPERM, true);
                } else if (!set && type == 19 && length > room) {
                    length = room;
                    memcpy(input + requestAt + 24, &length, sizeof length);
                }"""),
        ("bool on = up != nullptr;", """if (up && self->fAddressPending)
        gatedAddress(self, self->fPendingAddress.bytes, nullptr, nullptr, nullptr);
    bool on = up != nullptr && self->fEnabled && !self->fAddressPending;"""),
        ("size_t room = mbuf_maxlen(n) - lead;",
         "if (lead > mbuf_maxlen(n)) break;\n        size_t room = mbuf_maxlen(n) - lead;"),
        ("mbuf_setdata(n, static_cast<uint8_t *>(mbuf_datastart(n)) + lead + kAlign, 0);",
         "if (mbuf_setdata(n, static_cast<uint8_t *>(mbuf_datastart(n)) + lead + kAlign, 0)) break;"),
    ]:
        if old not in source:
            raise ValueError(f"Missing en0 adaptation {old}")
        source = source.replace(old, new)
    if any(word in source for word in ("Awdl", "X1E_LAA_PREFIX", "%02x:")):
        raise ValueError("Unexpected en0 dependency or device identifier")
    output.write_text(source, encoding="utf-8")
    return src, ops
