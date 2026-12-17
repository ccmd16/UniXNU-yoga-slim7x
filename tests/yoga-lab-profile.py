#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import runpy
import tomllib
from pathlib import Path

tree=Path(__file__).resolve().parents[1]
pack=runpy.run_path(str(tree/"tools/pack-stage1-esp.py"))
arg=pack["compose_kernel_args"]
defaults=tomllib.loads((tree/"board.toml").read_text())["payload"]
standard=arg(defaults,True,"default")
assert standard.split()==defaults["kernel_args"]+["native-source-storage=1","yoga-usb-root=1"]
candidate=arg(defaults,True,"input-display-2424").split()
compact=pack["LAB_COMPACT"]
profile_values=defaults["kernel_args"]+["yoga-hid-lab-prereqs=1","fb-xr10-raw-shadow=1",
                                       "native-source-storage=1","yoga-usb-root=1"]
assert candidate==[t[:-2] if t.endswith("=1") and t[:-2] in compact else t for t in profile_values]
assert len(" ".join(candidate)+pack["MAX_USB_RAM_SUFFIX"])<=1023
checked=pack["checked_boot_args"]
assert len(checked("x"*1000,"y"*23))==1023
for extra in (24,25):
    try:
        checked("x"*1000,"y"*extra)
    except ValueError:
        pass
    else:
        raise AssertionError("DarwinBoot oversized arguments passed pack check")
off=arg(defaults,False,"default")
assert "yoga-usb-root=1" not in off and "fb-xr10-raw-shadow" not in off
def rejects(values,usb=True,profile="input-display-2424"):
    try:
        arg({"kernel_args": values},usb,profile)
    except ValueError:
        return
    raise AssertionError((values,usb,profile))
original=defaults["kernel_args"]
for extra in ("-yoga-hid-lab-prereqs=0","fb-xr10-raw-shadow=1","yoga-usb-ss1-probe=1",
              "yoga-early-usb-debug=1","fb-xr10-full-flush=1","-yoga-hid-probe=0","yoga-data-id=x",
              "yoga-gpu-live=0"):
    rejects(original+[extra])
rejects(original+["yoga-hid-lab-prereqs=1"],profile="default")
rejects(original,usb=False)
rejects(original,profile="anything-else")
keyboard=pack["KEYBOARD_LAB_PROFILE"]
kbd=arg(defaults,True,keyboard)
assert kbd.split()==original+["ykb=1","fb-xr10-raw-shadow=1","native-source-storage=1","yoga-usb-root=1"]
assert len(checked(kbd,pack["MAX_USB_RAM_SUFFIX"]))<=1023
for extra in ("fb-xr10-raw-shadow", "-fb-xr10-raw-shadow=0", "fb-xr10-raw-shadow=1",
              "ykb=1", "-ykb=0", "fb-xr10-diff=0", "fb-xr10-diff=1",
              "fb-xr10-full-flush=1", "yoga-data-lba=1", "yoga-data-id=x"):
    rejects(original+[extra],profile=keyboard)
rejects([x for x in original if x!="fb-xr10-diff=1"],profile=keyboard)
rejects(original,usb=False,profile=keyboard)
rejects(original+["fb-xr10-raw-shadow=1"],profile="default")
print("PASS: unchanged default, #2424 and native keyboard/display RAM profiles; conflicts rejected")
