#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Replay GitHub Actions 50230649027 artifact 17198331138, without extraction."""
import hashlib
import json
from pathlib import Path
from runpy import run_path
import sys
import subprocess
from zipfile import ZipFile

root=Path(__file__).resolve().parents[1]
audit=run_path(str(root/"tools/check-yoga-event-pointer-object.py"))
need=audit["ABI"]["require"]
sha=lambda raw: hashlib.sha256(raw).hexdigest()
archive=Path(sys.argv[1])
need(sha(archive.read_bytes())=="0a39e5fadcadb43c1fc9f0921b7737a2cc22638c27f8b32f56682a066caa0edd",
     "wrong Actions receipt")
with ZipFile(archive) as z:
    def read(name):
        return z.read("yoga-relative-event-audit/"+name)
    hashes={name:h for h,name in (line.split() for line in read("SHA256SUMS").decode().splitlines())}
    for name in ("YogaNativeEventPointer.o","EventServiceSizeWitness.o","publisher-undefined-nm.txt","report.json"):
        need(sha(read(name))==hashes[name],"member differs: "+name)
    obj=read("YogaNativeEventPointer.o")
    witness=read("EventServiceSizeWitness.o")
    report=json.loads(read("report.json"))
    undefined=read("publisher-undefined-nm.txt").decode().splitlines()
lab=root/"package/yoga-input-lab"
if sys.argv[2:] not in ([],["--historical"]):
    raise SystemExit("expected an artifact path and optional --historical")
current=(lab/"YogaNativeEventPointer.cpp").read_bytes()
publisher=current
if sys.argv[2:]:
    # Compare to the pre-change file from this repository, never use this
    # historical receipt to attest a different working-tree publisher.
    publisher=subprocess.check_output(["git","-C",str(root),"show",
        "87492221e8a3b0d023735bf16ea7ef0d06da8f9a:package/yoga-input-lab/YogaNativeEventPointer.cpp"])
    print("HISTORICAL ONLY. Current publisher matches prior bytes:",current==publisher)
need(sha(obj)==report["object_sha256"] and
     sha(publisher)==report["publisher_sha256"] and
     sha((lab/"YogaEventServiceDeclarations.h").read_bytes())==report["event_declaration_adapter_sha256"],
     "publisher or declaration adapter has diverged from the real compile")
build=run_path(str(root/"tools/build-yoga-hid-profile-object.py"))
need(report["core_commit"]==build["CORE"] and
     report["header_sha256"]["IOKit/hidevent/IOHIDEventService.h"]==build["EVENT_DECL_SHA"],
     "wrong reference headers")
_,symbols=audit["ABI"]["layout"](obj)
need(len(undefined)==344 and set(undefined)=={n for n,k,section,_ in symbols if k==1 and not section},
     "undefined names do not match the compiler object")
fixture=(root/"tests/fixtures/yoga-eventservice-104-slots.json").read_bytes()
# The immutable receipt predates keyboard LED output. Never use it to
# qualify a production publisher, even if every discriminator matches.
slots,own,result=audit["_inspect_event"](obj,witness,fixture,report["profile"])
need(len(own)==15 and slots[285]==("__ZN17IOHIDEventService15setElementValueEjjj",0xe604)
     and slots[286]==("__ZN17IOHIDEventService15getElementValueEjj",0x8660),
     "historical LED entries or override count changed")
try:
    audit["verify"](obj,witness,fixture,report["profile"])
except ValueError as error:
    need("wrong keyboard LED hook" in str(error),"unexpected production rejection")
else:
    raise AssertionError("accepted historical publisher for the LED build")
need(all(result[k]==v for k,v in report["event_class"].items()),"historical size or slot checks differ")
need(result["inherited_control_symbols"]=={
    "12":"__ZN17IOHIDEventService8DispatchE5IORPC",
    "16":"__ZN15OSMetaClassBase25_RESERVEDOSMetaClassBase3Ev"} and
    not result["inherited_targets_verified"] and not result["initialization"]["final_execution_verified"],
    "historical control targets must remain unqualified")
try:
    audit["initializer"](witness)
except ValueError as error:
    need("one pointer initializer section" in str(error),"unexpected negative control")
else:
    raise AssertionError("accepted a size witness as a publisher")
print("PASS historical publisher only: 344 imports, 326 slots, one initializer. Slot 16 reserved3. No paired build or link.")
