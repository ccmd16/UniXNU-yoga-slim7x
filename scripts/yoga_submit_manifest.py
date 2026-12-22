# SPDX-License-Identifier: MIT
"""Add the negotiated NativeMetal v2 compact submit to the private X1-85 driver."""
from hashlib import sha256

PINS = {
    "NativeAdrenoABI.h": "055e552912dc5ca9da76e8ad3fbe6eabbe0adf05364bb9611dc4c7790ab2a4b0",
    "NativeAdrenoUserClient.cpp": "83b904f65c6bfd95a1f8a63988d3095cf036b588ed308f34469cce729920b3b7",
    "NativeAdrenoVm.h": "53a8025b06394b4e3d1f3b69d9252806df21fed8adec156fd3b2a1036243abac",
    "NativeAdrenoVm.cpp": "49ba19b5298867d87148f3ebe2ded320dd0489163f0f5b1df9f6d1b69709802d",
}


def change(text, old, new, count=1):
    if text.count(old) != count:
        raise ValueError("Review changed Adreno submit site: " + old)
    return text.replace(old, new)


def abi(text):
    # NativeMetal 7b8620cb, rust/backend-xnu-adreno/src/abi.rs. Keep 19/20 intact.
    text = change(text, "    NativeAdrenoMethodGetSurfaceGen = 20,",
                  """    NativeAdrenoMethodGetSurfaceGen = 20,
    NativeAdrenoMethodSubmitManifestFlex = 21,
    NativeAdrenoAbiMaxManifestFlexBuffers = 32,
    NativeAdrenoAbiMaxManifestFlexAccesses = 160,
    NativeAdrenoAbiMaxManifestFlexEntries = 168,
    NativeAdrenoAbiMaxManifestFlexWireBytes = 4080,""")
    text = change(text, "    NativeAdrenoParamsImportRwCoherent =",
                  """    NativeAdrenoParamsSubmitManifestFlex = 64,
    NativeAdrenoParamsImportRwCoherent =""")
    return change(text, "struct NativeAdrenoAbiSurfaceGenQuery {", """struct NativeAdrenoAbiSubmitManifestFlexHdr {
    uint32_t buffer_count, access_count, manifest_flags, reserved;
    uint64_t queue, wait_fence, wait_timeout_ns, manifest_seq;
};
static_assert(sizeof(NativeAdrenoAbiSubmitManifestFlexHdr)==48, "compact submit header");
static_assert(sizeof(NativeAdrenoAbiSubmitBuffer)==sizeof(NativeAdrenoAbiSubmitAccess), "compact stride");
static_assert(sizeof(NativeAdrenoAbiSubmitManifestFlexHdr)+
    NativeAdrenoAbiMaxManifestFlexEntries*sizeof(NativeAdrenoAbiSubmitAccess)==
    NativeAdrenoAbiMaxManifestFlexWireBytes, "compact wire size");
struct NativeAdrenoAbiSurfaceGenQuery {""")


# The header and each descriptor are copied once into aligned local records.
# Reuse the client's off-stack IB and manifest scratch, then the normal submit
# path for queue ownership, dependency, IB, VM, cache and fence validation.
FLEX = """
        using Header=NativeAdrenoAbiSubmitManifestFlexHdr;
        using Access=NativeAdrenoAbiSubmitAccess;
        if(!input || !output || input_size<sizeof(Header) ||
           input_size>NativeAdrenoAbiMaxManifestFlexWireBytes ||
           output_size!=sizeof(NativeAdrenoAbiSubmitReply))return kIOReturnBadArgument;
        if(!open_)return kIOReturnNotReady;
        Header h;
        memcpy(&h,input,sizeof(h));
        constexpr uint32_t required=NativeAdrenoManifestFlagHasManifest | NativeAdrenoManifestFlagHasCpuTags;
        if(h.reserved || !h.buffer_count || h.buffer_count>NativeAdrenoAbiMaxManifestFlexBuffers ||
           h.access_count>NativeAdrenoAbiMaxManifestFlexAccesses ||
           h.buffer_count+h.access_count>NativeAdrenoAbiMaxManifestFlexEntries ||
           input_size!=sizeof(h)+(h.buffer_count+h.access_count)*sizeof(Access) ||
           (h.manifest_flags & ~NativeAdrenoManifestFlagKnownMask) ||
           (h.manifest_flags & required)!=required)return kIOReturnBadArgument;
        auto &sub=submit_request_;
        sub.buffer_count=h.buffer_count;
        sub.reserved=0;
        sub.queue=h.queue;
        sub.wait_fence=h.wait_fence;
        sub.wait_timeout_ns=h.wait_timeout_ns;
        const uint8_t *wire=static_cast<const uint8_t *>(input)+sizeof(h);
        memcpy(sub.buffers,wire,h.buffer_count*sizeof(sub.buffers[0]));
        wire+=h.buffer_count*sizeof(sub.buffers[0]);
        auto &snap=submit_manifest_snapshot_;
        memset(&snap,0,sizeof(snap));
        snap.has_manifest=snap.has_cpu_tags=true;
        snap.seq=h.manifest_seq;
        snap.reasons=(h.manifest_flags>>NativeAdrenoManifestReasonShift)&NativeAdrenoManifestReasonMask;
        snap.complete=!snap.reasons && (h.manifest_flags&NativeAdrenoManifestFlagComplete);
        for(uint32_t i=0;i<h.access_count;++i) {
            Access a;
            memcpy(&a,wire+i*sizeof(a),sizeof(a));
            Entry *e=find(a.handle);
            const uint32_t pages=a.pages_and_flags&NativeAdrenoAccessPageCountMask;
            const uint8_t access=static_cast<uint8_t>(a.pages_and_flags>>30);
            if(!e || !e->mapped_state || !access || !pages ||
               (uint64_t(a.offset_pages)+pages)>(e->memory.bytes()>>12))return kIOReturnBadArgument;
            snap.entries[snap.count++]={e->mapped,a.offset_pages,pages,access,a.cpu_tag};
        }
        NativeAdrenoAbiSubmitReply reply{};
        const IOReturn result=submitInner(&sub,&snap,&reply,clock);
        if(!result)memcpy(output,&reply,sizeof(reply));
        return result;
"""


def client(text):
    text = change(text, "NativeAdrenoParamsSubmitManifest | NativeAdrenoParamsSubmitManifestSeed |",
                  "NativeAdrenoParamsSubmitManifest | NativeAdrenoParamsSubmitManifestSeed | NativeAdrenoParamsSubmitManifestFlex |")
    # The legacy arrays have 20 rows and are shared with unmodified clients.
    # Fold 21 into the manifest bucket there. The publisher splits them out.
    text = change(text, "    Tally tally(method,&tally_result,clock);",
                  """    if(method==NativeAdrenoMethodSubmitManifestFlex) {
        const auto dispatchFlex = [&]() -> IOReturn {
""" + "\n".join("    " + line for line in FLEX.splitlines()[1:]) + """
        };
        Tally compact(NativeAdrenoMethodSubmitManifest,&tally_result,clock);
        tally_result=dispatchFlex();
        return tally_result;
    }
    Tally tally(method,&tally_result,clock);""")
    return change(text, "    case NativeAdrenoMethodSubmitManifest:return sizeof(NativeAdrenoAbiSubmitReply);",
                  """    case NativeAdrenoMethodSubmitManifestFlex:
    case NativeAdrenoMethodSubmitManifest:return sizeof(NativeAdrenoAbiSubmitReply);""")


def publisher(text):
    text = change(text, "method==NativeAdrenoMethodSubmit || method==NativeAdrenoMethodSubmitManifest",
                  "method==NativeAdrenoMethodSubmit || method==NativeAdrenoMethodSubmitManifest || method==NativeAdrenoMethodSubmitManifestFlex", 3)
    text = change(text, "sizeof(NativeAdrenoAbiSurfaceGenReply)}};",
                  """sizeof(NativeAdrenoAbiSurfaceGenReply)},
        {&action,0,kIOUCVariableStructureSize,0,sizeof(NativeAdrenoAbiSubmitReply)}};""")
    text = change(text, "static uint32_t yogaWindowServerAccepted;", """static uint32_t yogaWindowServerAccepted;
static uint32_t yogaFlow[7];
extern "C" void yoga_gpu_flow(uint32_t *out)
{
    for(unsigned i=0;i<7;++i)out[i]=__atomic_load_n(yogaFlow+i,__ATOMIC_RELAXED);
}""")
    marker = "        if (owningTask != kernel_task && value >= 0x5901u"
    text = change(text, marker, """        if (owningTask != kernel_task && value >= 0x5921u && value <= 0x5925u) {
            char caller[20] = {};
            proc_selfname(caller,sizeof(caller));
            if(isRenderServer(caller,sizeof(caller)))
                __atomic_store_n(yogaFlow+2+(value-0x5921u),1u,__ATOMIC_RELAXED);
            return kIOReturnUnsupported;
        }
""" + marker)
    return change(text, "            yogaLastSubmitStatus = uint32_t(status);",
                  """            if(method==NativeAdrenoMethodSubmitManifestFlex)
                __atomic_fetch_add(yogaFlow+(status?1:0),1u,__ATOMIC_RELAXED);
            yogaLastSubmitStatus = uint32_t(status);""")


def materialize(driver, staged):
    for name, digest in PINS.items():
        source = (driver / name).read_text(encoding="utf-8")
        if sha256(source.encode()).hexdigest() != digest:
            raise ValueError("Review Adreno manifest adapter against changed " + name)
        staged[name] = source
    staged["NativeAdrenoABI.h"] = abi(staged["NativeAdrenoABI.h"])
    staged["NativeAdrenoUserClient.cpp"] = client(staged["NativeAdrenoUserClient.cpp"])
    staged["NativeAdrenoPublish.cpp"] = publisher(staged["NativeAdrenoPublish.cpp"])
    staged["NativeAdrenoVm.h"] = change(staged["NativeAdrenoVm.h"],
                                         "entries[NativeAdrenoAbiMaxManifestLegacyAccesses]",
                                         "entries[NativeAdrenoAbiMaxManifestFlexAccesses]")
    staged["NativeAdrenoVm.cpp"] = change(staged["NativeAdrenoVm.cpp"],
                                           "NativeAdrenoAbiMaxManifestAccesses",
                                           "NativeAdrenoAbiMaxManifestFlexAccesses", 3)
    staged["NativeAdrenoVm.cpp"] = change(staged["NativeAdrenoVm.cpp"],
                                           "*resolved={};", "memset(resolved,0,sizeof(*resolved));")
    # The pinned submit header was checked by yoga_adreno_source above.
    submit = (driver / "NativeAdrenoSubmit.h").read_text(encoding="utf-8")
    staged["NativeAdrenoSubmit.h"] = change(submit, "JobWriteMax=16",
                                             "JobWriteMax=NativeAdrenoAbiMaxManifestFlexAccesses")
    # This layout is private to the staged driver. All translation units
    # (including the local runtime) must agree on the in-memory manifest size.
    return staged


def stage(driver, target, staged, units):
    target.mkdir(parents=True, exist_ok=True)
    for path in (*driver.glob("*.h"), *(driver / name for name in units)):
        source = staged[path.name].encode() if path.name in staged else path.read_bytes()
        (target / path.name).write_bytes(source)
