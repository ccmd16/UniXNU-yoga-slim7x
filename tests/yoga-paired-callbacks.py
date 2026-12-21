#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Test name matching on arm64e declarations only. No SDK or kernel link."""
from pathlib import Path
from runpy import run_path
import shutil
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
audit=run_path(str(root/"tools/build-yoga-hid-profile-object.py"))
check=audit["publisher_edges"]
nm=shutil.which("llvm-nm-18") or shutil.which("llvm-nm")
if not nm:
    raise SystemExit("llvm-nm required")

with tempfile.TemporaryDirectory() as work:
    obj=Path(work)/"callbacks.o"
    code=['#include "YogaNativeKeyboard.h"', '#include "YogaNativeEventPointer.h"']
    for family in ("native_keyboard","event_pointer"):
        for op in ("start","deliver","stop"):
            name=f"yoga_{family}_{op}"
            code.append(f"auto ref_{name} = &{name};")
    code += ["void *(*open_mouse)(void *,void *,uint32_t,uint32_t,uint32_t) = &yoga_mouse_open;",
             "bool (*emit_mouse)(void *,uint32_t,int32_t,int32_t) = &yoga_mouse_emit;",
             "void (*close_mouse)(void *) = &yoga_mouse_close;"]
    subprocess.run(["clang++","-target","arm64e-apple-ios27.0","-std=c++17",
                    "-ffreestanding","-I",str(root/"package/yoga-input-lab"),
                    "-x","c++","-c","-","-o",str(obj)],check=True,
                   input=chr(10).join(code),text=True)
    actual=audit["import_names"](subprocess.check_output([nm,"-ju",str(obj)],text=True))

keys={name for name in actual if name.startswith("_yoga_native_keyboard_")}
ptrs={name for name in actual if "yoga_event_pointer_" in name}
assert {name for name in actual if "yoga_mouse_" in name} == {
    "_yoga_mouse_open","_yoga_mouse_emit","_yoga_mouse_close"}
assert len(keys)==len(ptrs)==3
assert len(check(actual,keys,ptrs))==3
def reject(needed,k,p):
    try:
        check(needed,k,p)
    except SystemExit:
        return
    raise AssertionError("unexpected acceptance")

for symbol in keys|ptrs:
    reject(set(actual)-{symbol},keys,ptrs)
    reject(actual,keys-{symbol},ptrs-{symbol})
    reject(actual,keys|{symbol},ptrs|{symbol})
for symbol in ptrs:
    reject(actual,keys,(ptrs-{symbol})|{symbol+"i"})
    reject(actual+[symbol+"i"],keys,ptrs)
print("PASS: six paired and three SS0 mouse arm64e callback references, 24 negative cases. No IOKit linkage.")
