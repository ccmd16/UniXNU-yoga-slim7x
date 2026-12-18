#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fail-closed comparison against the exact #104 retained EventService vtable."""
from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from runpy import run_path

ABI=run_path(str(Path(__file__).with_name("check-yoga-hid-slot-abi.py")))
FIXTURE="b6cc6986d8b4fde2a6f9be3784824c611f1a22e626fbdf6d21ad4db3d4b43dc5"
TABLE="__ZTV22YogaNativeEventPointer"
SIZE=200
OWN={0,1,7,190,191,215,272,274,276,278,279,282,295,303,304}

def verify(obj,witness,receipt):
    ABI["require"](sha256(receipt).hexdigest()==FIXTURE,"not the exact sealed #104 EventService slot evidence")
    f=json.loads(receipt)
    rows=f["event_service"]["slot_metadata"]
    ABI["require"](f["known_control_matching_discriminators"]==334 and len(rows)==326 and
                   f["event_service"]["trailing_zero_word_indices"]==[326],"unexpected exact slot contract")
    size=ABI["witness_size"](witness)
    ABI["require"](size==SIZE,f"real profile base size {size}, retained MetaClass declares {SIZE}")
    actual=ABI["slots"](obj,len(rows),table=TABLE)
    ABI["require"](all(i==a["index"] and pair[1]==a["discriminator"]
                       for i,(pair,a) in enumerate(zip(actual,rows))),"authenticated slot sequence differs")
    for slot, suffix in ((288,"28dispatchRelativePointerEventEyiijj"),(290,"24dispatchScrollWheelEventEyiiij")):
        ABI["require"](actual[slot][0]=="__ZN17IOHIDEventService"+suffix,
                       "expected native dispatch slot is intercepted")
    own={index for index,(name,_) in enumerate(actual) if "22YogaNativeEventPointer" in name}
    ABI["require"](own==OWN,f"unexpected EventService override slots: {sorted(own^OWN)}")
    return dict(base_instance_size=size,authenticated_slots=len(actual),override_count=len(own),
                retained_profile_only=True,link_qualified=False,runtime_qualified=False)

if __name__=="__main__":
    p=ArgumentParser(description=__doc__)
    for key in ("object","size-witness","retained-slots"):
        p.add_argument("--"+key,type=Path,required=True)
    a=p.parse_args()
    try:
        print(json.dumps(verify(a.object.read_bytes(),a.size_witness.read_bytes(),a.retained_slots.read_bytes()),indent=2))
    except (OSError,ValueError,KeyError,IndexError) as e:
        p.exit(1,f"Rejected EventService object: {e}\n")
