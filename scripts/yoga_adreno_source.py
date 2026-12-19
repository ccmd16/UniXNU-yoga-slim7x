# SPDX-License-Identifier: MIT
"""Append Yoga's display retirement query only to a private Adreno740 build."""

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
        "NativeAdrenoPublish.cpp": publisher + '\n#line 1 "YogaAdrenoRetirement.inc"\n' + bridge,
        "NativeAdrenoSubmit.cpp": submit,
    }
