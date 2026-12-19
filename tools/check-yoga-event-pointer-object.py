#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fail-closed comparison against the exact #104 retained EventService vtable."""
from argparse import ArgumentParser
import json
from struct import unpack_from
from pathlib import Path
from runpy import run_path

ABI=run_path(str(Path(__file__).with_name("check-yoga-hid-slot-abi.py")))
SELECT=run_path(str(Path(__file__).with_name("select-hid-event-abi.py")))["select"]
TABLE="__ZTV22YogaNativeEventPointer"

def initializer(obj):
    """Check a project-owned relocatable object only, not final execution."""
    need=ABI["require"]
    sections,symbols=ABI["layout"](obj)
    expected="__GLOBAL__sub_I_YogaNativeEventPointer.cpp"
    offset=32
    entries=[]
    names=[]
    for _ in range(unpack_from("<I",obj,16)[0]):
        cmd,size=unpack_from("<II",obj,offset)
        if cmd==0x19:
            for i in range(unpack_from("<I",obj,offset+64)[0]):
                row=offset+72+i*80
                name,seg=unpack_from("<16s16s",obj,row)
                name,seg=name.rstrip(b"\0"),seg.rstrip(b"\0")
                names.append((seg,name))
                kind=unpack_from("<I",obj,row+64)[0]&255
                if kind in (9,0x16) or name in (b"__mod_init_func",b"__init_offsets"):
                    need((seg,name,kind)==(b"__DATA",b"__mod_init_func",9),
                         "unexpected pointer initializer section")
                    entries.append(sections[len(names)-1])
        offset+=size
    need(len(entries)==1,"expected one pointer initializer section")
    _,length,where,rel,count=entries[0]
    need(length==8 and count==1 and where+8<=len(obj) and rel+8<=len(obj)
         and obj[where:where+8]==bytes(8),"invalid pointer initializer extent or addend")
    at,info=unpack_from("<iI",obj,rel)
    idx=info&0xffffff
    need(at==0 and info>>24==14 and idx<len(symbols),"invalid pointer constructor relocation")
    symbol,kind,section,address=symbols[idx]
    need(symbol==expected and kind&0xee==0x0e and 0<section<=len(names)
         and names[section-1]==(b"__TEXT",b"__text")
         and sum(n==expected for n,*_ in symbols)==1,"wrong pointer constructor target")
    va,span,_,_,_=sections[section-1]
    need(va<=address<va+span,"constructor outside text")
    need(not any(n=="_OSKextRegisterBoardClasses" for n,*_ in symbols),
         "automatic and explicit registration need a new lifecycle audit")
    return dict(object_initializer=expected,final_execution_verified=False)


def _inspect_event(obj,witness,receipt,profile_name):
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
    controls={str(i):actual[i][0] for i in profile["inheritance_controls"]}
    ABI["require"](not own.intersection(profile["inheritance_controls"]),
                   "unexpected local override in inherited controls")
    return actual, own, dict(initialization=initializer(obj),inherited_control_symbols=controls,
                inherited_targets_verified=False,base_instance_size=size,authenticated_slots=len(actual),override_count=len(own),
                retained_profile_only=True,link_qualified=False,runtime_qualified=False)

def verify(obj,witness,receipt,profile_name):
    actual, own, result = _inspect_event(obj,witness,receipt,profile_name)
    fixed="__ZN17IOHIDEventService33dispatchScrollWheelEventWithFixedEyiiij"
    slots=[i for i,(name,_) in enumerate(actual) if name==fixed]
    ABI["require"](len(slots)==1 and slots[0] not in own,
                   "missing or ambiguous native fixed-point scroll dispatch")
    result["fixed_scroll_slot"]=slots[0]
    ABI["require"](len(own)==16 and actual[285]==("__ZN22YogaNativeEventPointer15setElementValueEjjj",0xe604)
                   and actual[286]==("__ZN17IOHIDEventService15getElementValueEjj",0x8660),
                   "wrong keyboard LED hook or inherited query")
    return result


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
