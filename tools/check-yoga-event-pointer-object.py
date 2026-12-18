#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fail-closed comparison against the exact #104 retained EventService vtable."""
from argparse import ArgumentParser
import json
from pathlib import Path
from runpy import run_path

ABI=run_path(str(Path(__file__).with_name("check-yoga-hid-slot-abi.py")))
SELECT=run_path(str(Path(__file__).with_name("select-hid-event-abi.py")))["select"]
TABLE="__ZTV22YogaNativeEventPointer"

def verify(obj,witness,receipt,profile_name):
    profile,rows=SELECT(profile_name,"arm64e",receipt)
    size_expected=profile["original_event_service_instance_size"]
    relative=profile["dispatch_slots"]["relative"]
    wheel=profile["dispatch_slots"]["wheel"]
    size=ABI["witness_size"](witness)
    ABI["require"](size==size_expected,f"real profile base size {size}, retained MetaClass declares {size_expected}")
    actual=ABI["slots"](obj,len(rows),table=TABLE)
    ABI["require"](all(i==a["index"] and pair[1]==a["discriminator"]
                       for i,(pair,a) in enumerate(zip(actual,rows))),"authenticated slot sequence differs")
    for slot, suffix in ((relative,"28dispatchRelativePointerEventEyiijj"),(wheel,"24dispatchScrollWheelEventEyiiij")):
        ABI["require"](actual[slot][0]=="__ZN17IOHIDEventService"+suffix,
                       "expected native dispatch slot is intercepted")
    own={index for index,(name,_) in enumerate(actual) if "22YogaNativeEventPointer" in name}
    ABI["require"](own and relative not in own and wheel not in own,"unexpected override in pointing dispatch")
    return dict(base_instance_size=size,authenticated_slots=len(actual),override_count=len(own),
                retained_profile_only=True,link_qualified=False,runtime_qualified=False)

if __name__=="__main__":
    p=ArgumentParser(description=__doc__)
    for key in ("object","size-witness","retained-slots"):
        p.add_argument("--"+key,type=Path,required=True)
    p.add_argument("--profile",required=True)
    a=p.parse_args()
    try:
        print(json.dumps(verify(a.object.read_bytes(),a.size_witness.read_bytes(),a.retained_slots.read_bytes(),a.profile),indent=2))
    except (OSError,ValueError,KeyError,IndexError) as e:
        p.exit(1,f"Rejected EventService object: {e}\n")
