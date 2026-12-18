#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile a real experimental Yoga HID profile object, without linking."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
from runpy import run_path
import shutil
import subprocess
import sys
import tomllib

CORE = "6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4"
HID = "e31e90a24c27ad6cbe981650d12a1a4124065b03"
DONOR = "a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8"
DEVICE = Path(__file__).resolve().parents[1]
EVENT_DECL_SHA = "9f9e51072c66a315f68438872303fa8cf851fedb96988db0216324008390f620"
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

def replay_oskext_command(record, source, output):
    """Replay the same XNU C++ rules. Never add, drop or reorder semantic flags."""
    args = list(record["arguments"])
    # A response/config file could hide a second original input/output.
    need(not any(a.startswith(("@", "--config")) for a in args[1:]),
         "cannot safely relocate a recorded response/config argument")
    file = record["file"]
    remaining = 0
    replacements = 0
    output_count = 0
    rebuilt = [args[0]]
    # Prevent all of Clang's ordinary auxiliary writes from touching the
    # already built tree. Preserve the original option text and its order.
    destinations = {
        "-o": output, "-MF": output.with_suffix(".d"),
        "-MT": output, "-MQ": output, "-MJ": output.with_suffix(".json"),
        "-serialize-diagnostics": output.with_suffix(".dia"),
        "--serialize-diagnostics": output.with_suffix(".dia"),
    }
    index = 1
    while index < len(args):
        a = args[index]
        if a in destinations:
            need(index+1 < len(args) and args[index+1] != file,
                 f"missing destination in recorded option {a}")
            rebuilt.extend([a,str(destinations[a])])
            output_count += a == "-o"
            index += 2
            continue
        if a.startswith(("-MF", "-MT", "-MQ", "-MJ")):
            flag = a[:3]
            rebuilt.append(flag+str(destinations[flag]))
        elif a.startswith(("-fdiagnostics-serialization-file", "-serialize-diagnostic-file",
                           "-fmodule-output", "-index-store-path", "-save-temps")):
            raise SystemExit(f"cannot safely relocate compiler side output {a.split('=')[0]}")
        elif a == file:
            rebuilt.append(str(source))
            replacements += 1
        else:
            rebuilt.append(a)
            remaining += a == "-c"
        index += 1
    need(replacements == 1 and output_count == 1 and remaining == 1,
         "expected a single compile input, -o destination and -c in real OSKext recipe")
    return rebuilt

def sanitize_diagnostics(data, paths):
    text = (data or b"").decode(errors="replace") if isinstance(data,bytes) else data or ""
    for path,name in sorted(((str(p),n) for p,n in paths), key=lambda e: -len(e[0])):
        if path:
            text = text.replace(path,name)
    return re.sub(r"(?i)\b(?:github_pat_|gh[opusr]_)[a-z0-9_]{20,}\b", "[redacted]", text)

def compile_logged(command, workdir, log, roots):
    """Keep all compiler lines, and print the first errors without tail truncation."""
    try:
        r = subprocess.run(command,cwd=workdir,stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,timeout=180)
        status, data = r.returncode,r.stdout
    except subprocess.TimeoutExpired as e:
        status, data = 124,(e.stdout or b"")+b"\nCompile timed out.\n"
    diag=sanitize_diagnostics(data,roots)
    log.write_text(diag)
    if status:
        lines=diag.splitlines()
        errors=[i for i,line in enumerate(lines) if re.search(r"\b(?:fatal )?error:",line)]
        indexes=sorted(set(j for i in errors[:18] for j in range(max(i-1,0),min(i+3,len(lines)))))
        print(f"{log.name}: compiler exit {status}. Full sanitized diagnostics retained.")
        excerpt=("\n".join(lines[j] for j in indexes) if indexes else "\n".join(lines[:50]))
        print(excerpt[:14000])
    return status

def make_registrar_source(scratch, original):
    """Keep the recorded quote-include search route for both scratch sources."""
    scratch.parent.mkdir(parents=True)
    for sibling in original.parent.iterdir():
        if sibling.name != original.name:
            (scratch.parent/sibling.name).symlink_to(sibling,target_is_directory=sibling.is_dir())
    shutil.copyfile(original,scratch)

def save_report(path, report):
    tmp=path.with_suffix(".tmp")
    tmp.write_text(json.dumps(report,indent=2)+"\n")
    tmp.replace(path)


def compile_owned_yoga(core, tree, donor, out, target, helpers, upstream, workdir, includes,
                       donorheaders, kernel_sdk, roots, report, *, relative_event=False):
    """Compile one real hardware-owner stack; do not activate any driver."""
    root = DEVICE / "package/yoga-input-lab"
    inputs = out / "owned-input"
    inputs.mkdir(exist_ok=False)
    owner = root / "YogaQup0KeyboardOwner.cpp"
    own_out = inputs / "YogaQup0KeyboardOwner.o"
    owner_flags = ["-DYOGA_RELATIVE_EVENT_TRIAL=1"] if relative_event else []
    cmd = helpers["compile_command"](
        upstream, owner, own_out, ["-I", str(includes), "-I", str(donorheaders),
                                 "-idirafter", str(kernel_sdk), *owner_flags],
        ["-I", str(tree/".cache/xnu-work/osfmk")])
    need(compile_logged(cmd,workdir,out/"owned-provider-compile.log",roots)==0,
         "exact arm64e provider failed to compile")
    target["check_object"](own_out.read_bytes(),"exact-profile keyboard owner")
    # Use the real profile C record used by the existing native storage
    # recipe, not an inferred user-space triple or branch-protection mode.
    c_record = tree / OBJDIR / "osfmk/DEVELOPMENT/startup.o.json"
    base_c = json.loads(c_record.read_text().strip().rstrip(","))
    c_workdir = Path(base_c["directory"]).resolve()
    need(c_workdir.is_relative_to(tree),"non-profile C compile directory")
    donor_src = donor / DONOR_SRC
    donor_names = ("geni-i2c.c","hid-rdesc.c","i2c-hid.c","hid-keyboard.c","hid-pointer.c")
    owned_names = ("YogaPhysicalInput.c","YogaOwnedInputSession.c","YogaSnapI2CProof.c","YogaKeyboardWorker.c")
    if relative_event:
        owned_names += ("YogaPointerWorker.c",)
    names_paths = [(donor_src,n) for n in donor_names] + [(root,n) for n in owned_names]
    objects = {own_out.name: sha(own_out)}
    for directory,name in names_paths:
        source=directory/name
        output=inputs/(name[:-2]+".o")
        cmd=helpers["compile_command"](base_c,source,output,
                                         ["-I",str(donorheaders),"-I",str(root)],[])
        need(compile_logged(cmd,c_workdir,out/("owned-"+name+".log"),roots)==0,
             f"real profile physical input unit failed to compile: {name}")
        target["check_object"](output.read_bytes(),name)
        objects[output.name]=sha(output)
    report["owned_provider_compile"]={"objects": objects,"without_auto_registration": True,
        "armcpu_binding_included":False,"hardware_active":False}
    save_report(out/"report.json",report)

def record_with_event_deployment(record):
    """Preserve the original recipe except explicit iOS deployment arguments."""
    original=record["arguments"]
    changed=[]
    args=[]
    targets=0
    for a in original:
        updated=a
        for form in ("", "-target=", "--target="):
            old=form+"arm64e-apple-ios27.0"
            if a in (old,old+".0"):
                updated=form+"arm64e-apple-ios26.0"
                targets+=1
                break
        if a in ("-miphoneos-version-min=27.0","-miphoneos-version-min=27.0.0",
                 "-mios-version-min=27.0","-mios-version-min=27.0.0"):
            updated=a.split("=",1)[0]+"=26.0"
        args.append(updated)
        if updated!=a: changed.append([a,updated])
    need(targets==1 and changed,"expected one exact recorded iOS 27.0 Apple arm64e target")
    return dict(record,arguments=args),changed


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--unixnu-root",type=Path,required=True)
    ap.add_argument("--tree",type=Path,required=True,help="prepared output/tree, after build kernel --skip-prelink")
    ap.add_argument("--donor",type=Path,required=True)
    ap.add_argument("--out",type=Path,required=True,help="new compile-only output directory")
    ap.add_argument("--sealed-kernel",type=Path,help="optional exact sealed #94 to compare imported symbol names")
    ap.add_argument("--hid-slot-fixture",type=Path,help="check actual compiler object against reviewed original IOHIDDevice ABI")
    ap.add_argument("--registrar-source-audit",action="store_true",
                    help="also compile exact upstream registrar patch in a disposable source copy (not linked)")
    ap.add_argument("--legacy-pointer",action="store_true",
                    help="compile the separate inert pointer, requiring the exact HID base fixture")
    ap.add_argument("--owned-provider",action="store_true",help="compile the exact native QUP owner (isolated lab)")
    ap.add_argument("--relative-event-pointer",action="store_true",
                    help="compile direct IOHIDEventService and the same serialized owner, no linkage")
    ap.add_argument("--retained-event-slots",type=Path,help="exact #104 pointer ABI receipt for compile comparison")
    ap.add_argument("--event-sdk-comparison", choices=("26.1-after","26.1-system"),
                    help="isolated real Apple header-only A/B using Xcode 26.1.1, no provider link")
    ap.add_argument("--event-deployment-comparison", choices=("26.0",),
                    help="existing isolated compile-only lane: change only iOS deployment, never link")
    args = ap.parse_args()
    if args.event_deployment_comparison:
        need(not args.event_sdk_comparison,"separate compiler target and SDK variables")
        need(args.relative_event_pointer and os.environ.get("GITHUB_ACTIONS") == "true" and
             os.environ.get("GITHUB_REF") == "refs/heads/lab/yoga-relative-event-ci",
             "deployment comparison restricted to existing compile-only CI branch")
    if args.event_sdk_comparison:
        need(args.relative_event_pointer and os.environ.get("GITHUB_ACTIONS") == "true" and
             os.environ.get("GITHUB_REF") == "refs/heads/lab/yoga-relative-event-ci",
             "comparison restricted to the existing compile-only CI branch")
    if args.relative_event_pointer:
        need(args.retained_event_slots and not any((args.legacy_pointer,args.hid_slot_fixture,
             args.registrar_source_audit,args.owned_provider,args.sealed_kernel)),
             "event pointer audit requires only its exact sealed slot fixture and source compile")
    if args.legacy_pointer:
        need(args.hid_slot_fixture and args.registrar_source_audit and not args.owned_provider and
             not args.sealed_kernel,
             "pointer audit requires exact typed fixture and registrar compile replay, no owner or link")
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
    kernel_search="-idirafter"
    if args.event_sdk_comparison:
        # Only the selected published Kernel headers vary. The original
        # recorded compiler executable, target and the rest of its argv
        # remain those of the control. Do not export DEVELOPER_DIR.
        dev=Path("/Applications/Xcode_26.1.1.app/Contents/Developer")
        need(dev.is_dir(),"official Xcode 26.1.1 is not present on this runner")
        alt=dict(os.environ,DEVELOPER_DIR=str(dev))
        def query(*argv):
            return subprocess.check_output(list(argv),env=alt,text=True,timeout=40).strip()
        need(query("xcrun","xcodebuild","-version").splitlines()[:2] ==
             ["Xcode 26.1.1","Build version 17B100"],"unrecognized comparison toolchain")
        sdk=Path(query("xcrun","--sdk","macosx26.1","--show-sdk-path")).resolve()
        need(sdk.is_relative_to(dev.resolve()) and query("xcrun","--sdk","macosx26.1",
             "--show-sdk-version")=="26.1","runner lacks the exact official public 26.1 SDK")
        kernel_search="-isystem" if args.event_sdk_comparison.endswith("-system") else "-idirafter"
    kernel_sdk=sdk/"System/Library/Frameworks/Kernel.framework/Versions/A/Headers"
    sdk_unit="IOHIDEventService.h" if args.relative_event_pointer else "IOHIDDevice.h"
    generated=kernel_sdk/"HIDDriverKit"/sdk_unit
    need(generated.is_file(), f"Apple SDK is missing generated kernel HIDDriverKit/{sdk_unit}")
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
    effective_record=upstream
    object_target=target
    deployment_arguments=[]
    if args.event_deployment_comparison:
        effective_record,deployment_arguments=record_with_event_deployment(upstream)
        # The original recorder and all baseline objects were already
        # checked against the selected profile. A second checker only
        # verifies the alternate experiment's MH_OBJECT build version.
        try:
            os.environ["UNIXNU_IOS_VERSION"]="26.0"
            object_target=run_path(str(core/"scripts/kernel_target.py"))
        finally:
            os.environ["UNIXNU_IOS_VERSION"]="27.0"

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
    if args.relative_event_pointer:
        # The reviewed stock header lives in IOHIDFamily's event subdir at
        # build install time. Use actual pinned code and generated Apple SDK
        # declarations, not the synthetic host IOKit model.
        event=includes/"IOKit/hidevent"
        event.mkdir(parents=True,exist_ok=True)
        for name in ("IOHIDEventService.h","IOHIDUtility.h"):
            blob=subprocess.check_output(["git","-C",str(header_source),"show",
                                          HID+":IOHIDFamily/"+name],timeout=10)
            need(name != "IOHIDEventService.h" or hashlib.sha256(blob).hexdigest() == EVENT_DECL_SHA,
                 "unpinned Apple EventService declaration ABI; review both declaration modes")
            into=event/name
            into.write_bytes(blob)
            inputs[str(into.relative_to(includes))]=sha(into)
    donorheaders=includes/"snap-donor"
    donorheaders.mkdir()
    for name in ("geni-i2c.h","hid-rdesc.h","i2c-hid.h","hid-keyboard.h","hid-pointer.h"):
        dest=donorheaders/name
        dest.write_bytes(subprocess.check_output(
            ["git","-C",str(donor),"show",DONOR+":"+DONOR_SRC+"/"+name],timeout=10))
        inputs[str(dest.relative_to(includes))]=sha(dest)
    unit=("YogaNativeEventPointer" if args.relative_event_pointer else
          "YogaNativeLegacyPointer" if args.legacy_pointer else "YogaNativeKeyboard")
    src=DEVICE/"package/yoga-input-lab"/(unit+".cpp")
    obj=out/(unit+".o")
    comparison_trace=["-H"] if args.event_sdk_comparison else []
    cmd=helpers["compile_command"](effective_record,src,obj,
        ["-I",str(includes),"-I",str(donorheaders),kernel_search,str(kernel_sdk),*comparison_trace],
        ["-I",str(tree/".cache/xnu-work/osfmk")])
    roots=((out,"<audit>"),(tree,"<xnu-tree>"),(core,"<core>"),
           (sdk,"<sdk>"),(DEVICE,"<device>"),(Path.home(),"<runner-home>"))
    if compile_logged(cmd,workdir,out/"compile.log",roots):
        raise SystemExit("real profile publisher compilation failed")
    object_target["check_object"](obj.read_bytes(),"native HID profile object")
    if args.relative_event_pointer:
        source=out/"EventServiceSizeWitness.cpp"
        source.write_text('#include "YogaEventServiceDeclarations.h"\n'
                          '#pragma clang diagnostic push\n'
                          '#pragma clang diagnostic ignored "-Wdeprecated-declarations"\n'
                          'extern "C" const unsigned long long YogaHidBaseSizeWitness=sizeof(IOHIDEventService);\n'
                          '#pragma clang diagnostic pop\n')
        witness=out/"EventServiceSizeWitness.o"
        check=helpers["compile_command"](effective_record,source,witness,
            ["-I",str(includes),"-I",str(DEVICE/"package/yoga-input-lab"),
             kernel_search,str(kernel_sdk),*comparison_trace],["-I",str(tree/".cache/xnu-work/osfmk")])
        need(compile_logged(check,workdir,out/"event-size.log",roots)==0,"retained EventService size witness failed")
        object_target["check_object"](witness.read_bytes(),"exact EventService size witness")
        verifier=run_path(str(DEVICE/"tools/check-yoga-event-pointer-object.py"))
        report=dict(profile="macos-27.3-26C5035r",architecture=object_target["TRIPLE"],
                    deployment_arguments=deployment_arguments, target_comparison=args.event_deployment_comparison,
                    core_commit=CORE,selected_compiler=version,header_sha256=inputs,
                    generated_event_header_sha256=sha(generated),publisher_sha256=sha(src),
                    event_declaration_adapter_sha256=sha(src.with_name("YogaEventServiceDeclarations.h")),
                    declaration_mode="pinned-apple-nonprivate-class-declarations",
                    object_sha256=sha(obj),kernel_recipe_sha256=sha(recorded),hardware_active=False,
                    sdk_comparison=args.event_sdk_comparison or "default-after",
                    sdk_name=sdk.name,sdk_kernel_search=kernel_search)
        typed=verifier["ABI"]["slots"](obj.read_bytes(),326,table=verifier["TABLE"])
        report["compiler_slot_targets"]={str(i):{"symbol":typed[i][0],"discriminator":typed[i][1]}
                                         for i in (12,16,288,290)}
        save_report(out/"report.json",report)
        report["event_class"]=verifier["verify"](obj.read_bytes(),witness.read_bytes(),args.retained_event_slots.read_bytes())
        save_report(out/"report.json",report)
        if args.event_deployment_comparison:
            print("PASS exact alternate deployment object shape (not linked or ABI-qualified)")
            return
        if args.event_sdk_comparison:
            print("PASS Apple SDK comparison object shape (not linked or ABI-qualified)")
            return
        compile_owned_yoga(core,tree,donor,out,target,helpers,upstream,workdir,includes,
                           donorheaders,kernel_sdk,roots,report,relative_event=True)
        print("PASS real exact EventService object, size/slot comparison and owner object; no linkage or boot")
        return
    undefined=import_names(capture(["xcrun","nm","-j","-u",str(obj)]))
    defined=import_names(capture(["xcrun","nm","-j",str(obj)]))
    need(any("11IOHIDDevice" in name for name in undefined) and "_OSKextRegisterBoardClasses" in undefined,
         "the real object did not record the mandatory IOHIDDevice/board registrar imports")
    need(any(prefix+unit+".cpp" in defined for prefix in
             ("___GLOBAL__sub_I_","__GLOBAL__sub_I_")), "missing late metaclass initializer")
    report=dict(profile="macos-27.3-26C5035r",architecture="arm64e-apple-ios27.0",
        core_commit=CORE, hid_public_commit=HID, donor_commit=DONOR, selected_compiler=version,
        kernel_recipe_sha256=sha(recorded), generated_hid_header_sha256=sha(generated),
        header_sha256=inputs,publisher_sha256=sha(src), object_sha256=sha(obj),
        undefined_imports=undefined, isolated_registrar=None,
        sealed_stock_named_import_comparison="not run; supply exact hash-pinned sealed #94 for stock symbol-name audit",
        compile_pass=True,link_qualified=False,runtime_qualified=False,publisher_enabled=False)
    if args.legacy_pointer:
        report["endpoint"]="legacy-pointer"
    filename=out/"report.json"
    save_report(filename,report)
    print("PASS real profile arm64e "+unit+" object/import audit (not linked, deployed or registered)",flush=True)
    if args.registrar_source_audit:
        registrar=dict(status="preparing",registration_runtime_test=False)
        report.update(isolated_registrar=registrar)
        save_report(filename,report)
        try:
            replay_registrar(tree,target,out,roots,registrar)
        except (OSError, SystemExit, subprocess.SubprocessError, ValueError) as e:
            if registrar["status"] not in {"stock_replay_failed","patch_compile_failed"}:
                registrar["status"]="failed"
            registrar["failure"]=sanitize_diagnostics(str(e),roots)[:2000]
            raise SystemExit(registrar["failure"])
        finally:
            save_report(filename,report)
    if args.hid_slot_fixture:
        try:
            qualify_hid_slots(tree,helpers,upstream,workdir,includes,donorheaders,kernel_sdk,out,roots,report,
                              args.hid_slot_fixture.resolve(),obj,filename)
        except (OSError,SystemExit,subprocess.SubprocessError,ValueError) as e:
            report["typed_slot_audit"]={"status":"failed","message":sanitize_diagnostics(str(e),roots)[:2500]}
            save_report(filename,report)
            raise SystemExit(report["typed_slot_audit"]["message"])
    if args.owned_provider:
        need(os.environ.get("GITHUB_ACTIONS")=="true" and
             os.environ.get("GITHUB_REF")=="refs/heads/lab/yoga-native-keyboard-source" and
             args.registrar_source_audit and args.hid_slot_fixture,
             "owned provider compilation requires isolated CI with exact provenance")
        compile_owned_yoga(core,tree,donor,out,target,helpers,upstream,workdir,includes,donorheaders,
                           kernel_sdk,roots,report)
    if args.sealed_kernel:
        audit=capture([sys.executable,str(DEVICE/"tools/check-yoga-native-hid-link-contract.py"),
                       str(args.sealed_kernel.resolve()),"--publisher-object",str(obj)])
        report["sealed_stock_named_import_comparison"]=audit
        save_report(filename,report)
        print(audit)

def qualify_hid_slots(tree,helpers,upstream,workdir,includes,donorheaders,kernel_sdk,out,roots,report,
                      fixture,obj,filename):
    # Reuse the same profile's real compiler/config; never infer sizeof or
    # flatten a target vtable. This witness is compiled and read, not loaded.
    witness=out/"YogaHidBaseSizeWitness.cpp"
    witness.write_text('#include <IOKit/hid/IOHIDDevice.h>\nextern "C" {\n'
        'unsigned long long YogaHidBaseSizeWitness __attribute__((used)) = sizeof(IOHIDDevice);\n}\n')
    witness_obj=out/"YogaHidBaseSizeWitness.o"
    cmd=helpers["compile_command"](upstream,witness,witness_obj,
        ["-I",str(includes),"-I",str(donorheaders),"-idirafter",str(kernel_sdk)],
        ["-I",str(tree/".cache/xnu-work/osfmk")])
    if compile_logged(cmd,workdir,out/"abi-size-compile.log",roots):
        raise SystemExit("actual IOHIDDevice sizeof witness did not compile")
    report["size_witness_sha256"]=sha(witness_obj)
    save_report(filename,report)
    abi_cmd=[sys.executable,str(DEVICE/"tools/check-yoga-hid-slot-abi.py"),
          "--receipt",str(filename),"--object",str(obj),"--fixture",str(fixture),
          "--size-witness",str(witness_obj)]
    if report.get("endpoint")=="legacy-pointer":
        abi_cmd.append("--legacy-pointer")
    r=subprocess.run(abi_cmd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=40)
    diag=sanitize_diagnostics(r.stdout,roots)
    (out/"abi-slot-check.log").write_text(diag)
    print(diag,flush=True)
    if r.returncode:
        raise SystemExit("compiler-derived HID slot/instance audit refused binding; see ABI log")
    typed=json.loads(diag)
    need(typed.get("slot_layout_pass") is True and typed.get("link_qualified") is False,
         "invalid compiler-derived HID evidence")
    report["typed_slot_audit"]={"status":"passed",**typed}
    save_report(filename,report)

def replay_registrar(tree,target,out,roots,registrar):
    records=list((tree/OBJDIR).rglob("OSKext.cpo.json"))
    need(len(records)==1,"expected one real selected-profile OSKext C++ compilation record")
    manifest=records[0]
    original=json.loads(manifest.read_text().strip().rstrip(","))
    original_dir=Path(original["directory"]).resolve()
    original_src=(original_dir/Path(original["file"])).resolve()
    need(original_dir.is_relative_to(tree) and original_src.is_relative_to(tree)
         and original_src.name=="OSKext.cpp","unsafe or mismatched OSKext compilation record")
    target["check_object"]((original_dir/"OSKext.cpo").read_bytes(),"selected-profile OSKext object")
    result={}
    registrar.update(original_source_sha256=sha(original_src),record_sha256=sha(manifest),
                     compiler_flags_unchanged=True,replays=result)
    patch=DEVICE/"package/yoga-input-lab/xnu-board-class-registration.patch"
    registrar["exact_patch_sha256"]=sha(patch)
    for kind in ("stock","patched"):
        isolated=out/f"registrar-{kind}"
        src=isolated/"libkern/c++/OSKext.cpp"
        make_registrar_source(src,original_src)
        if kind=="patched":
            for mode in (["--check"],[]):
                r=subprocess.run(["git","apply",*mode,str(patch)],cwd=isolated,
                     stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=40)
                if r.returncode:
                    diag=sanitize_diagnostics(r.stdout,roots)
                    (out/"registrar-patch.log").write_text(diag)
                    raise SystemExit("isolated registrar patch did not apply:\n"+diag[:5000])
        obj=out/f"registrar-{kind}.o"
        command=replay_oskext_command(original,src,obj)
        code=compile_logged(command,original_dir,out/f"registrar-{kind}.log",roots)
        data=result[kind]=dict(exit_code=code,source_sha256=sha(src),object_sha256=None)
        if code==0:
            target["check_object"](obj.read_bytes(),f"isolated {kind} registrar profile object")
            names=import_names(capture(["xcrun","nm","-j",str(obj)]))
            data.update(object_sha256=sha(obj),
                        registrar_symbol="_OSKextRegisterBoardClasses" in names)
    if result["stock"]["exit_code"] or result["stock"]["registrar_symbol"]:
        registrar["status"]="stock_replay_failed"
        raise SystemExit("Stock OSKext replay did not provide a valid compiler control; compare both logs")
    if result["patched"]["exit_code"] or not result["patched"]["registrar_symbol"]:
        registrar["status"]="patch_compile_failed"
        raise SystemExit("Patched OSKext failed while exact stock replay compiled; see first errors and full logs")
    registrar["status"]="passed"
    print("PASS stock and patched OSKext compile with identical recorded flags; not linked or registered")

if __name__=="__main__":
    main()
