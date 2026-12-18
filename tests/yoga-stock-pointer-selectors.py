#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse
import copy
import json
from pathlib import Path
import plistlib
import subprocess
from unittest.mock import patch
from tempfile import TemporaryDirectory
from runpy import run_path

root = Path(__file__).resolve().parents[1]
model = run_path(str(root / "tools/inspect-yoga-stock-hid.py"))
classify = model["classify"]
simple = {"IOProviderClass": "IOHIDInterface"}
mouse = {**simple, "Transport": "I2C", "PrimaryUsagePage": 1, "PrimaryUsage": 2}
pair = {**simple, "DeviceUsagePairs": [{"DeviceUsagePage": 1, "DeviceUsage": 2}]}
assert classify(mouse, True) == classify(pair, True) == "generic-pointer-candidate"
assert classify(mouse) == "different-primary-usage"
assert classify(pair) == "different-usage"
keyboard = {**simple, "PrimaryUsagePage": 1, "PrimaryUsage": 6}
assert classify(keyboard) == "generic-keyboard-candidate"
assert classify(keyboard, True) == "different-primary-usage"
assert classify({**mouse, "IOProviderClass": "IOUSBHostInterface"}, True) == "other-provider"
assert classify({**mouse, "Transport": "USB"}, True) == "different-transport"
assert classify({**mouse, "ProductID": 1}, True) == "device-specific"
assert classify({**mouse, "IOPropertyMatch": {"ExampleCondition": True}}, True) == "additional-match-requirements"
assert classify({**mouse, "PrimaryUsagePage": 0x0d, "PrimaryUsage": 5}, True) == "different-primary-usage"
assert classify({**simple, "DeviceUsagePairs": [{"DeviceUsagePage": 0x0d, "DeviceUsage": 5}]}, True) == "different-usage"
print("PASS: exact-OS receipt checker separates generic I2C mouse from keyboard, specific/USB and precision touchpad matches")

def rejected(fn, reason):
    try:
        fn()
    except ValueError as e:
        assert reason in str(e),str(e)
    else:
        raise AssertionError("accepted invalid matcher proof: "+reason)

scope=run_path(str(root/"tools/prepare-usb-root-ci.py"))["stock_hid_scan_scope"]
keyboard_env={"GITHUB_ACTIONS":"true","GITHUB_REF":"refs/heads/lab/yoga-native-keyboard-source"}
pointer_env={"GITHUB_ACTIONS":"true","GITHUB_REF":"refs/heads/lab/yoga-shared-legacy-pointer"}
k={"YOGA_VERIFY_STOCK_HID":"1"}
t={"YOGA_VERIFY_STOCK_LEGACY_POINTER":"1"}
assert scope({})==(False,False)
assert scope({**keyboard_env,**k})==(True,False)
assert scope({**pointer_env,**k,**t})==(True,True)
assert scope({**pointer_env,**t})==(False,True)
for wrong in ({**keyboard_env,**t},t,{**pointer_env,**k},{**pointer_env,**t,"GITHUB_ACTIONS":"false"}):
    rejected(lambda:scope(wrong),"isolated")

gate=run_path(str(root/"tools/qualify-yoga-legacy-pointer.py"))
pin=gate["PIN"]
select=model["verified_legacy_pointer_candidates"]
assert classify({**mouse,"UnexpectedMatchSelector":1},True)=="unreviewed-selector"
assert classify(simple,True)=="no-explicit-mouse-usage"
assert classify({**simple,"DeviceUsagePairs":[{"DeviceUsagePage":1,"DeviceUsage":2,"unknown":1}]},True)=="unreviewed-usage-pairs"
assert classify({**simple,"DeviceUsagePairs":False},True)=="unreviewed-usage-pairs"

paths=model["BUNDLES"]
with TemporaryDirectory() as td:
    stock=Path(td)/"os"
    # Model the macOS var/private-var alias even on Linux.
    alias=Path(td)/"os-aliased"
    alias.symlink_to(stock.resolve(),target_is_directory=True)
    def fixture(path, bundle, flags, pairs):
        rel=stock/path/"Contents"/"Info.plist"
        rel.parent.mkdir(parents=True,exist_ok=True)
        rel.write_bytes(plistlib.dumps({
            "CFBundleIdentifier":bundle,"OSBundleRequired":flags,
            "IOKitPersonalities":pairs
        }))
    ordinary={"IOClass":"IOHIDEventDriver",**pair}
    fixture(paths[2],"com.apple.iokit.IOHIDEventDriver","Console",{"Hybrid":ordinary})
    fixture(paths[3],"com.apple.iokit.IOHIDEventDriverSafeBoot","Safe Boot",
            {"Compatibility":{**ordinary,"HIDCompatibilityInterface":True}})
    old=model["receipt_for_root"](stock,pin)
    assert not old["bundles"][str(paths[2])]["personalities"]
    rejected(lambda:select(old,pin),"pointer-specific")
    full=model["receipt_for_root"](stock,pin,legacy_pointer=True)
    assert select(full,pin)==[{"bundle":"com.apple.iokit.IOHIDEventDriver","personality":"Hybrid"}]
    assert model["receipt_for_root"](alias,pin,legacy_pointer=True)==full
    # Canonicalizing the trusted root must not admit an actual escape. Use
    # existing sibling files with matching path prefixes (not a string check).
    plist=stock/paths[2]/"Contents/Info.plist"
    outside=stock.with_name("os-another-volume")
    outside.mkdir()
    copied=outside/"Info.plist"
    copied.write_bytes(plist.read_bytes())
    plist.unlink()
    plist.symlink_to(copied.resolve())
    rejected(lambda:model["receipt_for_root"](alias,pin,legacy_pointer=True),"symlink escaped")
    plist.unlink()
    plist.write_bytes(copied.read_bytes())
    rejected(lambda:select(full,"wrong-pin"),"pinned")
    altered=copy.deepcopy(full)
    altered["bundles"][str(paths[2])]["personalities"][0]["all_selector_keys"].append("ExtraRestriction")
    rejected(lambda:select(altered,pin),"unreviewed")
    altered=copy.deepcopy(full)
    altered["bundles"][str(paths[2])]["personalities"]=[]
    rejected(lambda:select(altered,pin),"no ordinary")
    altered["bundles"].pop(str(paths[3]))
    rejected(lambda:select(altered,pin),"complete scan")

ap=argparse.ArgumentParser(description=__doc__)
ap.add_argument("--old-stock-receipt",type=Path)
ap.add_argument("--clang",help="optional clang with ARM64e Mach-O target")
ap.add_argument("--llvm-objcopy",type=Path,help="optional helper to exercise actual Mach-O constructor stripping")
args=ap.parse_args()
if args.old_stock_receipt:
    exact=json.loads(args.old_stock_receipt.read_text())
    assert exact["os_image_sha256"]==pin
    rejected(lambda:select(exact,pin),"pointer-specific")
    rows=exact["bundles"][str(paths[3])]["personalities"]
    shim=next(x for x in rows if x["name"]=="HID Pointing Shim Driver")
    assert shim["selectors"]["HIDCompatibilityInterface"] is True
    assert classify(shim["selectors"],True)=="additional-match-requirements"
    print("PASS exact old CI receipt is incomplete for normal pointer; Safe Boot shim would need an extra selector")
print("PASS scoped receipt generation, explicit mouse selector, extra matching conditions, same read-only stock-path model")

native=gate["NATIVE"]
abi=native["ABI"]
assert (abi["POINTER_CLASS"], len("YogaNativeLegacyPointer"))==("23YogaNativeLegacyPointer",23)
fake_fixture={"instance_size":"0xd0","base_slots":272,"pure_target":"0x1010",
              "slots":[("0x1000","0x1f"),("0x1010","0x2f")]}
pointer_slots=[("_ordinary",0x1f),(abi["POINTER_DESCRIPTOR"],0x2f)]
assert abi["compare"](pointer_slots,fake_fixture,0xd0,descriptor=abi["POINTER_DESCRIPTOR"])["slot_layout_pass"]
rejected(lambda:abi["compare"](pointer_slots,fake_fixture,0xd0),"descriptor")
rejected(lambda:abi["compare"](pointer_slots,fake_fixture,0xc8,descriptor=abi["POINTER_DESCRIPTOR"]),"instance size")
bad_slots=pointer_slots[:]
bad_slots[1]=(abi["POINTER_DESCRIPTOR"],0x12)
rejected(lambda:abi["compare"](bad_slots,fake_fixture,0xd0,descriptor=abi["POINTER_DESCRIPTOR"]),"discriminator")

if args.clang or args.llvm_objcopy:
    assert args.clang and args.llvm_objcopy
    # This fixture tests stripping and symbol retention in real arm64e Mach-O.
    # The exact kernel compiler ABI is intentionally NOT claimed by this test.
    with TemporaryDirectory() as td:
        scratch=Path(td)
        source=scratch/"fixture.c"
        obj=scratch/"fixture.o"
        inert=scratch/"stripped.o"
        source.write_text("""
__attribute__((used)) void init_pointer(void) __asm__("__GLOBAL__sub_I_YogaNativeLegacyPointer.cpp");
void init_pointer(void) {}
__attribute__((used, section("__DATA,__mod_init_func,mod_init_funcs")))
static void (*const constructor_slot)(void)=init_pointer;
const void *pointer_vtable[2] __asm__("__ZTV23YogaNativeLegacyPointer")={0,0};
void yoga_native_pointer_start(void) {}
void yoga_native_pointer_deliver(void) {}
void yoga_native_pointer_stop(void) {}
""")
        subprocess.run([args.clang,"--target=arm64e-apple-ios27.0","-ffreestanding","-c",str(source),"-o",str(obj)],check=True)
        removed=gate["strip_initializer"](obj,inert,args.llvm_objcopy)
        assert removed==gate["LATE"]
        rejected(lambda:gate["strip_initializer"](inert,scratch/"unexpected.o",args.llvm_objcopy),
                 "unexpected automatic")
    print("PASS ARM64e Mach-O strip fixture removes auto initializer while retaining named explicit constructor and C entries")


# Check actual stock-only mount orchestration without a disk image, root,
# DarwinBoot checkout, any OS bytes, or a real hdiutil process.
mount=model["read_only_os_mount"]
with TemporaryDirectory() as td:
    image=Path(td)/"mock.dmg"
    image.touch()
    events=[]
    mounted={}
    def attach(cmd):
        assert cmd[:6]==["/usr/bin/hdiutil","attach","-readonly","-nobrowse","-noverify","-mountpoint"]
        assert cmd[7:]==["-plist",str(image.resolve())]
        point=Path(cmd[6])
        mounted["path"]=point
        (point/"sbin").mkdir()
        (point/"sbin/launchd").touch()
        events.append("readonly")
        return plistlib.dumps({"system-entities":[{"dev-entry":"/dev/disk77"},
            {"dev-entry":"/dev/disk77s1","mount-point":str(point if len(events)==1 else image)}]})
    def detach(cmd, *, check):
        assert check and cmd==["/usr/bin/hdiutil","detach","/dev/disk77"]
        (mounted["path"]/"sbin/launchd").unlink()
        (mounted["path"]/"sbin").rmdir()
        events.append("detached")
    with patch.object(subprocess,"check_output",attach),patch.object(subprocess,"run",detach):
        with mount(image) as path:
            assert (path/"sbin/launchd").is_file()
        assert events==["readonly","detached"]
        rejected(lambda: mount(image).__enter__(),"requested mount")
    assert events==["readonly","detached","readonly","detached"]
print("PASS: stock-only attaches read-only and detaches exactly its own image for both match and mismatch")
