#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile the experimental keyboard against a prepared real UniXNU macOS profile, without linking."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
from runpy import run_path
import shutil
import subprocess
import sys
import tomllib

CORE = "6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4"
HID = "e31e90a24c27ad6cbe981650d12a1a4124065b03"
DONOR = "a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8"
DEVICE = Path(__file__).resolve().parents[1]
DONOR_SRC = "Snapintosh/drivers/snap-i2c-hid/src"
OBJDIR = Path("build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837")

def need(value, message):
    if not value:
        raise SystemExit(message)

def capture(command, timeout=40):
    return subprocess.check_output(command, text=True, timeout=timeout).strip()

def rev(path):
    return capture(["git", "-C", str(path), "rev-parse", "HEAD"])

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def import_names(names):
    return sorted({line.strip() for line in names.splitlines() if line.strip().startswith("_")})

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--unixnu-root",type=Path,required=True)
    ap.add_argument("--tree",type=Path,required=True,help="prepared output/tree, after build kernel --skip-prelink")
    ap.add_argument("--donor",type=Path,required=True)
    ap.add_argument("--out",type=Path,required=True,help="new compile-only output directory")
    ap.add_argument("--sealed-kernel",type=Path,help="optional exact sealed #94 to compare imported symbol names")
    ap.add_argument("--registrar-source-audit",action="store_true",
                    help="also compile exact upstream registrar patch in a disposable source copy (not linked)")
    args = ap.parse_args()
    core, tree, donor, out = (p.resolve() for p in (args.unixnu_root,args.tree,args.donor,args.out))
    need(platform.system()=="Darwin" and shutil.which("xcrun"),
         "requires the real macos-26 profile runner with Apple's xcrun and SDK; refusing host stand-ins")
    need(rev(core)==CORE, "wrong UniXNU core checkout")
    prf=core/"profiles/os/macos-27.3-26C5035r/profile.toml"
    profile=tomllib.loads(prf.read_text())
    actual={pin["name"]:pin["commit"] for pin in profile.get("source",[]) if "commit" in pin}
    need(actual.get("IOHIDFamily")==HID and profile["os"]["arch"]=="arm64e" and
         profile["os"]["ios_version"]=="27.0", "wrong selected IOHID or kernel profile")
    header_source=tree/"refer/IOHIDFamily"
    need(rev(header_source)==HID and rev(donor)==DONOR, "wrong prepared HID checkout or donor headers")
    sdk=Path(capture(["xcrun","--sdk","macosx","--show-sdk-path"]))
    kernel_sdk=sdk/"System/Library/Frameworks/Kernel.framework/Versions/A/Headers"
    generated=kernel_sdk/"HIDDriverKit/IOHIDDevice.h"
    need(generated.is_file(), "Apple SDK is missing generated kernel HIDDriverKit/IOHIDDevice.h")
    os.environ.update(UNIXNU_XNU_ARCH="arm64e",UNIXNU_IOS_VERSION="27.0")
    target=run_path(str(core/"scripts/kernel_target.py"))
    helpers=run_path(str(core/"scripts/build-sheng-source-drivers.py"))
    recorded=tree/OBJDIR/"iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
    upstream=json.loads(recorded.read_text().strip().rstrip(","))
    workdir=Path(upstream["directory"]).resolve()
    need(workdir.is_relative_to(tree), "kernel compilation record is not from this prepared output tree")
    target["check_object"]((workdir/"IOPlatformExpert.cpo").read_bytes(),"actual selected-profile C++ object")
    appleclang=Path(upstream["arguments"][0])
    need(appleclang.is_absolute() and appleclang.is_file(), "recorded XNU compiler missing")
    version=capture([str(appleclang),"--version"]).splitlines()[0]
    need("clang" in version.lower(), "unexpected recorded XNU compiler")

    out.mkdir(parents=True,exist_ok=False)
    includes=out/"include"
    inputs={}
    # Read exact commit objects, even if the checkout has unrelated changes.
    for path, rel in (("IOHIDFamily","IOKit/hid"),("IOHIDSystem/IOKit/hidsystem","IOKit/hidsystem")):
        dst=includes/rel
        dst.mkdir(parents=True,exist_ok=True)
        names=capture(["git","-C",str(header_source),"ls-tree","-r","--name-only",HID,"--",path])
        for name in sorted(names.splitlines()):
            if "/" in name.removeprefix(path+"/") or not name.endswith(".h"):
                continue
            blob=subprocess.check_output(["git","-C",str(header_source),"show",HID+":"+name],timeout=10)
            dest=dst/Path(name).name
            dest.write_bytes(blob)
            inputs[str(dest.relative_to(includes))]=sha(dest)
    donorheaders=includes/"snap-donor"
    donorheaders.mkdir()
    for name in ("geni-i2c.h","hid-rdesc.h","i2c-hid.h","hid-keyboard.h","hid-pointer.h"):
        dest=donorheaders/name
        dest.write_bytes(subprocess.check_output(
            ["git","-C",str(donor),"show",DONOR+":"+DONOR_SRC+"/"+name],timeout=10))
        inputs[str(dest.relative_to(includes))]=sha(dest)
    src=DEVICE/"package/yoga-input-lab/YogaNativeKeyboard.cpp"
    obj=out/"YogaNativeKeyboard.o"
    cmd=helpers["compile_command"](upstream,src,obj,
        ["-I",str(includes),"-I",str(donorheaders),"-idirafter",str(kernel_sdk)],
        ["-I",str(tree/".cache/xnu-work/osfmk")])
    with (out/"compile.log").open("w") as log:
        result=subprocess.run(cmd,cwd=workdir,stdout=log,stderr=subprocess.STDOUT,timeout=180)
    if result.returncode:
        raise SystemExit("real profile compilation failed:\n"+(out/"compile.log").read_text()[-5000:])
    target["check_object"](obj.read_bytes(),"native keyboard profile object")
    undefined=import_names(capture(["xcrun","nm","-j","-u",str(obj)]))
    defined=import_names(capture(["xcrun","nm","-j",str(obj)]))
    need(any("11IOHIDDevice" in name for name in undefined) and "_OSKextRegisterBoardClasses" in undefined,
         "the real object did not record the mandatory IOHIDDevice/board registrar imports")
    need("___GLOBAL__sub_I_YogaNativeKeyboard.cpp" in defined or
         "__GLOBAL__sub_I_YogaNativeKeyboard.cpp" in defined, "missing late metaclass initializer")
    registrar=None
    if args.registrar_source_audit:
        records=list((tree/OBJDIR).rglob("OSKext.cpo.json"))
        need(len(records)==1,"expected one real selected-profile OSKext C++ compilation record")
        manifest=records[0]
        original=json.loads(manifest.read_text().strip().rstrip(","))
        original_dir=Path(original["directory"]).resolve()
        original_src=(original_dir/Path(original["file"])).resolve()
        need(original_dir.is_relative_to(tree) and original_src.is_relative_to(tree)
             and original_src.name=="OSKext.cpp","unsafe or mismatched OSKext compilation record")
        target["check_object"]((original_dir/"OSKext.cpo").read_bytes(),"selected-profile OSKext object")
        isolated=out/"registrar-source"
        scratch=isolated/"libkern/c++/OSKext.cpp"
        scratch.parent.mkdir(parents=True)
        shutil.copyfile(original_src,scratch)
        patch=DEVICE/"package/yoga-input-lab/xnu-board-class-registration.patch"
        subprocess.run(["git","apply","--check",str(patch)],cwd=isolated,check=True,timeout=40)
        subprocess.run(["git","apply",str(patch)],cwd=isolated,check=True,timeout=40)
        registrar_obj=out/"OSKext-registry-audit.o"
        registrar_cmd=helpers["compile_command"](original,scratch,registrar_obj,
            ["-iquote",str(original_src.parent)],[])
        with (out/"registrar-compile.log").open("w") as log:
            result=subprocess.run(registrar_cmd,cwd=original_dir,stdout=log,stderr=subprocess.STDOUT,timeout=180)
        if result.returncode:
            raise SystemExit("isolated registrar compile failed:\\n"+(out/"registrar-compile.log").read_text()[-5000:])
        target["check_object"](registrar_obj.read_bytes(),"isolated registrar profile object")
        names=import_names(capture(["xcrun","nm","-j",str(registrar_obj)]))
        need("_OSKextRegisterBoardClasses" in names,"compiled registrar definition missing")
        registrar=dict(exact_patch_sha256=sha(patch),original_source_sha256=sha(original_src),
                       patched_source_sha256=sha(scratch),object_sha256=sha(registrar_obj),
                       registration_runtime_test=False)
    if args.sealed_kernel:
        audit=capture([sys.executable,str(DEVICE/"tools/check-yoga-native-hid-link-contract.py"),
                       str(args.sealed_kernel.resolve()),"--publisher-object",str(obj)])
    else:
        audit="not run; supply exact hash-pinned sealed #94 for stock symbol-name audit"
    report=dict(profile="macos-27.3-26C5035r",architecture="arm64e-apple-ios27.0",
        core_commit=CORE, hid_public_commit=HID, donor_commit=DONOR, selected_compiler=version,
        kernel_recipe_sha256=sha(recorded), generated_hid_header_sha256=sha(generated),
        header_sha256=inputs,publisher_sha256=sha(src), object_sha256=sha(obj),
        undefined_imports=undefined, isolated_registrar=registrar, sealed_stock_named_import_comparison=audit,
        compile_pass=True,link_qualified=False,runtime_qualified=False,publisher_enabled=False)
    (out/"report.json").write_text(json.dumps(report,indent=2)+"\n")
    print("PASS real profile arm64e keyboard object/import audit (not linked, deployed or registered)")
    print(audit)

if __name__=="__main__":
    main()
