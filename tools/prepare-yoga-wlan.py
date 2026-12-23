#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Prepare pinned Ath12kWifi, its separately compiled objects and the 83ED adapter."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys

ROOT=Path(__file__).resolve().parents[1]
SQL="c0d3d9870e02ab16f64d8cd9a497426002b2ec89"
ATH="61c3fac122ccfdc54c4adc70eae93c545918928c"

def run(*args,**kw):
    subprocess.run([str(a) for a in args],check=True,**kw)

def checkout(folder,repo,rev,paths=()):
    folder.mkdir(parents=True,exist_ok=False)
    def git(*args,**kw):
        run("git","-C",folder,*args,**kw)
    git("init","-q")
    git("remote","add","origin","https://github.com/"+repo+".git")
    if paths:
        git("config","remote.origin.promisor","true")
        git("config","remote.origin.partialclonefilter","blob:none")
    git("-c","protocol.version=2","fetch","--depth=1",*(["--filter=blob:none"] if paths else []),"origin",rev)
    if paths:
        git("sparse-checkout","init","--no-cone")
        git("sparse-checkout","set","--no-cone","--stdin",input=("\n".join(paths)+"\n").encode())
    git("checkout","-q","--detach",rev)
    if subprocess.check_output(["git","-C",folder,"rev-parse","HEAD"],text=True).strip()!=rev:
        raise ValueError("wrong checkout for "+repo)

def build(root,offline=False):
    src=root/"build/ath12k/src"
    donor=root/"tools/stage5-wifi/build-ath12k-objs.py"
    if not offline:
        checkout(root,"sqlsec/Snapdragon-Hackintosh",SQL)
        checkout(src,"UniXNU/Ath12kWifi",ATH)
        run("git","apply","--whitespace=nowarn",root/"patches/drivers/Ath12kWifi-x1e-overlay.patch",cwd=src)
        lock=json.loads((src/"tools/source-lock.json").read_bytes())
        for comp,repo in (("linux","gregkh/linux"),("freebsd","freebsd/freebsd-src")):
            checkout(src/"deps"/comp,repo,lock[comp]["commit"],lock[comp]["paths"])
        wpa=lock["supplicant"]
        archive=src/"deps"/wpa["archive"]
        run("curl","-fsSL","--retry","4",wpa["url"],"-o",archive)
        if hashlib.sha256(archive.read_bytes()).hexdigest()!=wpa["sha256"]:
            raise ValueError("wpa_supplicant release")
        # The release extractor validates every member and the imported file hashes.
        runpy.run_path(str(src/"tools/fetch-sources.py"))["resolve_archive"](wpa,False)
    run(sys.executable,"-B","tools/fetch-sources.py","--check",cwd=src)
    run("bash","tools/prepare.sh",cwd=src)
    # Both the 128 Ath12k objects and the board use this same status snapshot.
    runpy.run_path(str(ROOT/"package/yoga-wifi/board.py"))["prepare_rate_cache"](src)
    # Match the profile deployment and kernel FP policy. Keep function pointer
    # type discrimination on both sides of the C ABI.
    program=donor.read_text()
    if hashlib.sha256(program.encode()).hexdigest()!="1330b36a79959894dca73436b58cf71d94dd0a4e9e72565ec96192a184ac0488":
        raise ValueError("unreviewed Ath12k build recipe")
    program=program.replace("arm64e-apple-ios26.0","arm64e-apple-ios27.0").replace(
        '"-mkernel",','"-mkernel", "-mgeneral-regs-only", '
        '"-Daes_encrypt=yoga_nw_aes_encrypt", "-Dsock_release=yoga_nw_sock_release",')
    # Preserve the original kernelcache segment boundaries. Optimize the
    # Linux compat objects for code size without changing native XNU flags.
    program=program.replace('"-O2"', '"-Os"')
    if offline and sys.platform=="linux":
        # Older host clang can test the build and import list, not PAC.
        probe=subprocess.run([os.environ["CLANG"],"-target","arm64e-apple-ios27.0",
                              "-fptrauth-function-pointer-type-discrimination","-x","c","-fsyntax-only","-"],
                             input=b"",capture_output=True)
        if probe.returncode:
            print("Host-only object check without pointer discrimination. Release uses the native arm64e toolchain.")
            program=program.replace('"-fptrauth-function-pointer-type-discrimination",','')
    builder=donor.with_name("build-yoga-objects.py")
    builder.write_text(program)
    run(sys.executable,"-B",builder,cwd=root)
    objects=root/"build/ath12k/obj"
    units=json.loads((objects/"objects.json").read_bytes())
    if len(units)!=128 or len(set(units))!=128 or any(Path(f).parent!=objects or not Path(f).is_file() for f in units):
        raise ValueError("incomplete Ath12k components")
    # The Linux socket shim and supplicant library export names already
    # owned by XNU. Compile all definitions and consumers with private names.
    symbols=subprocess.check_output([os.environ["NM"],"-g",*units],text=True).splitlines()
    for old in ("aes_encrypt","sock_release"):
        new="_yoga_nw_"+old
        defs=[line for line in symbols if line.split()[-2:]==["T",new]]
        refs=[line for line in symbols if line.split()[-2:]==["U",new]]
        if len(defs)!=1 or not refs or any(line.split()[-1:]==["_"+old] for line in symbols):
            raise ValueError("non-private Ath12k symbol "+old)
        print(f"{new}: {len(defs)} definition and {len(refs)} references")
    imports=set((objects/"undefined.txt").read_text().split())
    required={"_nw_board_bhie","_nw_board_bhie_quiet","_nw_board_debug_mask_sink"}
    permitted=required|set("___stack_chk_fail ___stack_chk_guard _bzero _memcmp _memcpy _memmove _memset _snprintf _sscanf _strchr _strcmp _strlen _strncpy _strtoul _vsnprintf _bcmp _strnlen".split())
    if not required<=imports<=permitted:
        raise ValueError(f"Ath12k imports missing {required-imports} unknown {imports-permitted}")
    run(sys.executable,"-B",ROOT/"package/yoga-wifi/board.py",root,root/"build/yoga-radio")
    print("Yoga WCN7850: 128 radio objects, pinned bridge and 83ED adapter ready")

if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("root",type=Path)
    p.add_argument("--offline",action="store_true")
    args=p.parse_args()
    build(args.root.resolve(),args.offline)
