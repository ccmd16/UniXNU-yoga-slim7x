#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Prepare an inert pointer link plan, without mutating XNU patches or enabling hardware."""
import argparse
import json
import platform
from pathlib import Path
from runpy import run_path
import subprocess
from tempfile import TemporaryDirectory
import tomllib

HERE=Path(__file__).resolve().parent
STOCK=run_path(str(HERE/"inspect-yoga-stock-hid.py"))
NATIVE=run_path(str(HERE/"qualify-yoga-hid-inert-link.py"))
ABI=NATIVE["ABI"]
REQUIRE=NATIVE["REQUIRE"]
SOURCE=HERE.parent/"package/yoga-input-lab/YogaNativeLegacyPointer.cpp"
PATCH=SOURCE.with_name("xnu-board-class-registration.patch")
PLAN="legacy-pointer-binding-plan.json"
PIN="40d8282eb8650da9b4d7437a981764c48d47ee4bdc5b8b362248f25ecbce0e70"
ENTRY={"_yoga_native_pointer_start","_yoga_native_pointer_deliver","_yoga_native_pointer_stop"}
LATE="__GLOBAL__sub_I_YogaNativeLegacyPointer.cpp"


def strip_initializer(source, staged, objcopy):
    before=source.read_bytes()
    NATIVE["check_no_mod_init"](before,True)
    # LLVM Mach-O objcopy accepts the symbol-table name including Darwin's
    # leading spelling; don't guess if the compiler emitted a different one.
    constructors=[(n,k) for n,k,sec,_ in ABI["layout"](before)[1]
                  if n in (LATE,"_"+LATE) and k&0xe==0xe and sec]
    REQUIRE(len(constructors)==1,"not one compiler-generated pointer metaclass constructor")
    (init,flags),=constructors
    strip=[str(objcopy),"--remove-section=__DATA,__mod_init_func"]
    if not flags&1:
        strip.append("--globalize-symbol="+init)
    subprocess.run([*strip,str(source),str(staged)],check=True,timeout=60)
    after=staged.read_bytes()
    NATIVE["check_no_mod_init"](after,False)
    definitions={n for n,k,sec,_ in ABI["layout"](after)[1] if k&0xf==0xf and sec}
    REQUIRE({init,ABI["POINTER_TABLE"],*ENTRY}<=definitions,
            "constructor removal damaged the explicit inert publisher entries")
    return init


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--unixnu-root",type=Path,required=True)
    p.add_argument("--stock-pointer-receipt",type=Path,required=True)
    p.add_argument("--audit",type=Path)
    p.add_argument("--fixture",type=Path)
    p.add_argument("--baseline",type=Path)
    p.add_argument("--llvm-objcopy",type=Path)
    p.add_argument("--out",type=Path,help="new folder for inert link inputs (not a boot artifact)")
    p.add_argument("--stock-status",action="store_true",help="return an explicit negative for a complete stock-only audit")
    a=p.parse_args()
    stock_pin=tomllib.loads((a.unixnu_root/"profiles/os/macos-27.3-26C5035r/profile.toml").read_text())["root"]["os_image_sha256"]
    REQUIRE(stock_pin==PIN,"wrong exact OS profile")
    has_build_inputs=any((a.audit,a.fixture,a.baseline,a.llvm_objcopy,a.out))
    REQUIRE(not (a.stock_status and has_build_inputs),"stock-status cannot authorize a build")
    reason=None
    try:
        candidates=STOCK["verified_legacy_pointer_candidates"](json.loads(a.stock_pointer_receipt.read_text()),stock_pin)
    except STOCK["NoLegacyPointerMatch"] as exc:
        if not a.stock_status:
            raise
        candidates=[]
        reason=str(exc)
    if not has_build_inputs:
        print(json.dumps({"stock_pointer_candidates":candidates,"runtime_qualified":False,
                          "eligible":bool(candidates),"reason":reason},indent=2))
        return
    REQUIRE(platform.system()=="Darwin" and all((a.audit,a.fixture,a.baseline,a.llvm_objcopy,a.out)),
            "need macOS exact compiler receipt, ABI fixture, baseline fileset + JSON, objcopy and isolated output")
    REQUIRE(not a.out.exists(),"refusing to alter an existing build/output directory")
    obj=a.audit/"YogaNativeLegacyPointer.o"
    witness=a.audit/"YogaHidBaseSizeWitness.o"
    receipt=json.loads((a.audit/"report.json").read_text())
    REQUIRE(receipt["publisher_sha256"]==ABI["digest"](SOURCE.read_bytes()) and
            receipt["isolated_registrar"]["exact_patch_sha256"]==ABI["digest"](NATIVE["patch_bytes"](PATCH)),
            "audit does not describe current isolated pointer and registrar sources")
    baseline, record=NATIVE["read_fileset"](a.baseline)
    fixture=ABI["load_fixture"](a.fixture.read_bytes())
    plan=NATIVE["derive"](fixture,obj.read_bytes(),witness.read_bytes(),receipt,baseline,record,legacy_pointer=True)
    # No results at destination if preparation fails in any way.
    a.out.parent.mkdir(parents=True,exist_ok=True)
    with TemporaryDirectory(dir=a.out.parent,prefix="legacy-pointer-preflight-") as td:
        late=Path(td)/"YogaNativeLegacyPointer.late.o"
        init=strip_initializer(obj,late,a.llvm_objcopy)
        late_bytes=late.read_bytes()
    plan.update(endpoint="legacy-pointer",stock_pointer_candidates=candidates,
                stock_pointer_receipt_sha256=ABI["digest"](a.stock_pointer_receipt.read_bytes()),
                late_object_sha256=ABI["digest"](late_bytes),late_initializer_symbol=init,
                stage="original-targets-qualified",link_qualified=False,
                runtime_qualified=False,hardware_active=False,boot_package=False)
    a.out.mkdir(exist_ok=False)
    (a.out/late.name).write_bytes(late_bytes)
    NATIVE["json_write"](a.out/PLAN,plan)
    print("PASS exact-stock matcher and original target slots; stripped ARM64e pointer object is NOT linked or runnable")


if __name__=="__main__":
    try:
        main()
    except (OSError,KeyError,ValueError,IndexError,subprocess.SubprocessError) as e:
        raise SystemExit(f"Legacy pointer preflight refused: {e}")
