#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host syntax-only witness using declarations from the exact public header (not a KDK)."""
from pathlib import Path
import os
import re
from runpy import run_path
import subprocess
import sys
from tempfile import TemporaryDirectory

root=Path(__file__).resolve().parents[1]
gate=run_path(str(root/"tools/check-yoga-direct-pointer-evidence.py"))
stock, device, xnu, header=(Path(p).read_bytes() for p in sys.argv[1:])
result=gate["classify"](stock,device,xnu)
assert result["stock_driverkit"]["interface_mouse_metadata"]
assert not any(result[key] for key in ("precise_multitouch_proved","runtime_qualified","stock_gate_override","hardware_active"))
for i in range(3):
    evidence=[stock,device,xnu]
    evidence[i]+=b"\n"
    try:
        gate["classify"](*evidence)
    except ValueError as exc:
        assert "wrong" in str(exc)
    else:
        raise AssertionError("accepted altered stock or source proof")
assert gate["blob"](header)==gate["PUBLIC_HEADER_BLOB"]
text=header.decode()
names=("dispatchRelativePointerEvent","dispatchScrollWheelEvent",
       "dispatchRelativePointerEventWithFixed","dispatchScrollWheelEventWithFixed")
decl=[]
for name in names:
    matches=re.findall(r"^[ \t]*(?:virtual\s+)?void\s+"+name+r"\s*\([^;{}]+\);",text,re.M)
    assert len(matches)==1,name
    decl+=matches

with TemporaryDirectory() as td:
    mock=Path(td)/"IOKit/hidevent/IOHIDEventService.h"
    mock.parent.mkdir(parents=True)
    prefix=("#include <stdint.h>\nusing AbsoluteTime=uint64_t; using UInt32=uint32_t; "
            "using SInt32=int32_t; using IOFixed=int32_t; using IOOptionBits=uint32_t;\n"
            "class IOHIDEventService { protected:\n")
    cmd=[os.environ.get("CXX","c++"),"-std=c++17","-Wall","-Wextra","-Werror","-fsyntax-only",
         "-DYOGA_POINTER_SIGNATURE_ONLY","-I"+td,str(root/"tools/yoga-pointer-event-signatures.cpp")]
    mock.write_text(prefix+"\n".join(decl)+"};\n")
    subprocess.run(cmd,check=True)
    for i in range(len(decl)):
        wrong=decl[:]
        wrong[i]=wrong[i].replace("AbsoluteTime","UInt32",1)
        mock.write_text(prefix+"\n".join(wrong)+"};\n")
        rejected=subprocess.run(cmd,capture_output=True,text=True)
        assert rejected.returncode and "signature changed" in rejected.stderr
print("PASS exact #107 metadata, class fixture boundary, three pin negatives and four reference signatures/negatives; host syntax only.")
