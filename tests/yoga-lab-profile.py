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
native=arg(defaults,True,"native-keyboard-ram")
paired=pack["paired_args"]
normal=paired(native,native=True)
live=paired(native,native=True,live_cdc=True)
assert set(normal.split()) - set(live.split()) == {"yoga-cx-probe","yoga-gpu-bringup"}
assert set(live.split()) - set(normal.split()) == {"yoga-early-usb-debug=1","ycq=1"}
assert len(checked(live,pack["MAX_USB_RAM_SUFFIX"]))<=1023
assert "yoga-usb-cdc=1" in live.split()
for flags,receipt in [(native,False),(native.replace("yoga-gpu-live=1","yoga-gpu-live=0"),True),
                      (native.replace("yoga-usb-cdc=1",""),True)]+[
                          (native+" "+flag,True) for flag in
                          ("yoga-usb-ss1-probe=1","ycq=0","-ycq","yoga-early-usb-debug=1",
                           "yoga-usb-cdc=0","yoga-usb-root=0","yoga-data-id=x")]:
    try:
        paired(flags,native=receipt,live_cdc=True)
    except ValueError:
        continue
    raise AssertionError("ambiguous live CDC profile accepted")
print("PASS: optional live CDC, maximum suffix budget",len(live+pack["MAX_USB_RAM_SUFFIX"]))
print("PASS: unchanged default and exact #2424 lab profile flags; rejects duplicates and conflicts")
