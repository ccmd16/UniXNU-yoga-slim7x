# SPDX-License-Identifier: MIT
"""Stage Yoga's retirement query and observability in a private Adreno740 build."""

from hashlib import sha256
from pathlib import Path


REVISION = "fabdf173f4de125f4e5d09c961539658694e95f6"
PINS = {
    "NativeAdrenoPublish.cpp": "ffd06dbf568b63ac9b1a47bb4d831d83954b8aeea140897ecb799cc0282cc244",
    "NativeAdrenoSubmit.cpp": "970e35d1668347e1680cc9c1766595dcf47c57b8e1180114bff61f8759ae8012",
    "NativeAdrenoSubmit.h": "1b5743f87ffa6ecb51fd224f41b30318d571b0eb0e7c917c2232e3482e871cc4",
}
BRIDGE = Path(__file__).resolve().parents[1] / "package/yoga-usb/YogaAdrenoRetirement.inc"
ISSUED = Path(__file__).resolve().parents[1] / "package/yoga-usb/YogaAdrenoIssued.inc"
SAMPLE = BRIDGE.with_name("YogaGpuSample.h")


def telemetry(publisher):
    # Keep the XNU ABI and the existing open and dispatch decisions. Count
    # results at their source so the board's kernel self-test is excluded.
    for anchor, extra in (
        ('/* The plugin\'s telemetry table', '''#include "YogaGpuSample.h"

static uint32_t yogaPluginMilestones, yogaWindowServerMilestones, yogaPluginNameReads;
static uint32_t yogaMounts, yogaMountRefusals, yogaWaits, yogaWaitErrors;
// Protected by the publisher lock, alongside the device fence cursors.
static uint32_t yogaAccepted, yogaRejected, yogaLastFence, yogaLastSubmitStatus;
static uint32_t yogaWindowServerAccepted;
extern "C" unsigned yoga_ui_event(unsigned);

'''),
        ('        const uint32_t value=type&0xffff,slot=native_adreno_metal_diag.marks_total&15;', '''
        if (owningTask != kernel_task && value >= 0x5901u && value <= 0x5920u) {
            const uint32_t bit = 1u << (value - 0x5901u);
            char caller[20] = {};
            proc_selfname(caller, sizeof(caller));
            __atomic_fetch_or(&yogaPluginMilestones, bit, __ATOMIC_RELAXED);
            if (isRenderServer(caller, sizeof(caller)))
                __atomic_fetch_or(&yogaWindowServerMilestones, bit, __ATOMIC_RELAXED);
            return kIOReturnUnsupported;
        }
'''),
        ('        if(record) {record->refused=record->refused+1;record->last_refusal=uint32_t(refusal);}', '''
        if (!kernel) __atomic_fetch_add(&yogaMountRefusals, 1u, __ATOMIC_RELAXED);
'''),
        ('    native_adreno_metal_diag.opens=native_adreno_metal_diag.opens+1;', '''
    if (!kernel) __atomic_fetch_add(&yogaMounts, 1u, __ATOMIC_RELAXED);
'''),
        ('        native_adreno_metal_diag.name_reads=native_adreno_metal_diag.name_reads+1;', '''
        __atomic_fetch_add(&yogaPluginNameReads, 1u, __ATOMIC_RELAXED);
'''),
        ('        if(method==NativeAdrenoMethodSubmit || method==NativeAdrenoMethodSubmitManifest || method==NativeAdrenoMethodWaitFence)', '''        if (is_submit && !connection->kernel_) {
            yogaLastSubmitStatus = uint32_t(status);
            if (status) {
                ++yogaRejected;
            } else {
                ++yogaAccepted;
                if (isRenderServer(connection->name_, sizeof(connection->name_))) {
                    ++yogaWindowServerAccepted;
                    (void)yoga_ui_event(4u); // yoga::ui::Submit, after successful admission
                }
                NativeAdrenoAbiSubmitReply result{};
                if (output && output_size == sizeof(result)) {
                    memcpy(&result, output, sizeof(result));
                    yogaLastFence = uint32_t(result.fence);
                }
            }
        }
'''),
        ('    native_adreno_metal_diag.last_status=uint32_t(status);\n    return status;', '''    if (method == NativeAdrenoMethodWaitFence && !connection->kernel_)
        __atomic_fetch_add(status ? &yogaWaitErrors : &yogaWaits, 1u, __ATOMIC_RELAXED);
'''),
    ):
        if publisher.count(anchor) != 1:
            raise ValueError("Review changed Adreno740 telemetry site: " + anchor)
        before = anchor.startswith(("/*", "        if(method", "    native_adreno_metal_diag.last_status"))
        publisher = publisher.replace(anchor, extra + anchor if before else anchor + extra)
    return publisher


def materialize(driver):
    for name, digest in PINS.items():
        text = (driver / name).read_text(encoding="utf-8")
        if sha256(text.encode()).hexdigest() != digest:
            raise ValueError(f"Review the Yoga retirement query against changed Adreno740 {name}")
        if name == "NativeAdrenoPublish.cpp":
            publisher = text
        if name == "NativeAdrenoSubmit.cpp":
            submit = text
    bridge = BRIDGE.read_text(encoding="utf-8")
    issued = ISSUED.read_text(encoding="utf-8")
    # Keep the two different retirement rules. Only their source of the
    # newest issued sequence is shared. No changes to job or class layout.
    anchor = "bool NativeAdrenoSubmit::fenceProgress("
    for old, new in (
        (anchor, issued + "\n" + anchor),
        ("uint32_t done[2]={},issued=fence_issued_;",
         "uint32_t done[2]={},issued=yogaAdrenoIssued(rings_,ring_count_,fence_issued_);"),
        ("        if((int32_t)(ring(i)->lastSubmitted()-issued)>0)issued=ring(i)->lastSubmitted();\n", ""),
        ("uint32_t issued=fence_issued_;",
         "uint32_t issued=yogaAdrenoIssued(rings_,ring_count_,fence_issued_);"),
    ):
        if submit.count(old) != 1:
            raise ValueError("Review changed Adreno740 issue counter: " + old)
        submit = submit.replace(old, new)
    return {
        "NativeAdrenoPublish.cpp": telemetry(publisher) + '\n#line 1 "YogaAdrenoRetirement.inc"\n' + bridge,
        "NativeAdrenoSubmit.cpp": submit,
    }
