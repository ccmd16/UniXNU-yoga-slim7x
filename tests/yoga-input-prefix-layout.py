#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare the pre-existing publisher-facing C layout using real host and iOS-target Clang.

No driver execution or linking. Old build objects are never reused.
"""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
from struct import unpack_from
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BASE = "26ebb5c59623bf72269c181a05ebbe2644d27d8a"
DONOR = "a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8"
LAYOUT = ("report","route","owner","sink","target","retire_reason","first_denial",
          "withdrawn","empty","malformed","ignored","withdrawn_at_start",
          "withdrawn_before_length","withdrawn_restored_length","attempted","prepared","online")
OWN = ("package/yoga-input-lab/YogaOwnedInputSession.h","package/yoga-input-lab/YogaPhysicalInput.h",
       "package/yoga-input-lab/YogaSnapI2CProof.h","package/ScopedGeniHid/ScopedGeniHidConfig.h",
       "package/ScopedGeniHid/ScopedGeniHidTransport.h")
DONOR_H = ("geni-i2c.h","hid-rdesc.h","i2c-hid.h","hid-keyboard.h","hid-pointer.h","hid-ptp.h")
OPTIONAL = "package/yoga-input-lab/YogaPrecisionTouchpad.h"


def git(tool, repo, *args):
    cwd = str(repo)
    if tool.lower().endswith(".exe"):
        cwd = subprocess.check_output(["wslpath","-w",cwd],text=True,timeout=10).strip()
    return subprocess.check_output([tool,"-C",cwd,*args],timeout=30)


def witness(root, inc, cc, arch, new):
    header=root/"package/yoga-input-lab"
    offset=[f"offsetof(struct yoga_input_session,{k})" for k in LAYOUT]
    fields=["sizeof(struct yoga_input_session)","_Alignof(struct yoga_input_session)",*offset]
    if new:
        fields.append("offsetof(struct yoga_input_session,counters)")
    text='#include <stddef.h>\n#include "YogaOwnedInputSession.h"\n'
    text+='const unsigned long long yoga_prefix_layout[] = { '+', '.join(fields)+' };\n'
    src=root/"layout_probe.c"
    src.write_text(text,encoding="ascii")
    cmd=[cc,*arch,"-std=gnu11","-ffreestanding","-Wall","-Wextra","-Werror",
         "-I",str(header),"-I",str(inc)]
    ir=subprocess.check_output([*cmd,"-S","-emit-llvm",str(src),"-o","-"],timeout=30,text=True)
    line=next((s for s in ir.splitlines() if s.startswith("@yoga_prefix_layout = ")),None)
    if line is None:
        raise ValueError("compiler did not emit the layout witness")
    values=tuple(int(s) for s in re.findall(r"i64 ([0-9]+)",line))
    if len(values)!=len(fields):
        raise ValueError("layout witness field count differs")
    obj=root/"layout_probe.o"
    subprocess.run([*cmd,"-c",str(src),"-o",str(obj)],timeout=30,check=True)
    raw=obj.read_bytes()
    if arch:
        magic,cpu,subtype,kind=unpack_from("<4I",raw)
        if (magic,cpu,subtype&255,kind)!=(0xfeedfacf,0x0100000c,2,1):
            raise ValueError("expected genuine arm64e Mach-O relocatable")
    return values,sha256(raw).hexdigest()


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("donor",type=Path,help="local repository containing the pinned public Snapintosh source")
    p.add_argument("--git",default="git",help="use git.exe on a Windows worktree viewed through WSL")
    p.add_argument("--clang",default="clang")
    args=p.parse_args()
    donor=args.donor.resolve()
    fingerprints={"base":{},"candidate":{},"donor":{}}
    with tempfile.TemporaryDirectory(prefix="yoga-input-abi-prefix-") as directory:
        top=Path(directory)
        inc=top/"donor";inc.mkdir()
        base=top/"base";now=top/"current"
        for name in DONOR_H:
            raw=git(args.git,donor,"show",DONOR+":Snapintosh/drivers/snap-i2c-hid/src/"+name)
            (inc/name).write_bytes(raw)
            fingerprints["donor"][name]=sha256(raw).hexdigest()
        for path in OWN:
            for label,tree,raw in (
                ("base",base,git(args.git,ROOT,"show",BASE+":"+path)),
                ("candidate",now,(ROOT/path).read_bytes().replace(b"\r\n",b"\n"))):
                dest=tree/path;dest.parent.mkdir(parents=True,exist_ok=True)
                dest.write_bytes(raw)
                fingerprints[label][path]=sha256(raw).hexdigest()
        if (ROOT/OPTIONAL).is_file():
            raw=(ROOT/OPTIONAL).read_bytes().replace(b"\r\n",b"\n")
            (now/OPTIONAL).write_bytes(raw)
            fingerprints["candidate"][OPTIONAL]=sha256(raw).hexdigest()
        print(json.dumps({"base_source":BASE,"donor_source":DONOR,"headers":fingerprints},sort_keys=True),flush=True)
        rejected=[]
        for platform,triple in (("host",()),("iOS arm64e",("-target","arm64e-apple-ios27.0"))):
            before,ob=witness(base,inc,args.clang,triple,False)
            after,oc=witness(now,inc,args.clang,triple,True)
            old_size,old_align,*old_members=before
            new_size,new_align,*tail=after
            before_fields=dict(zip(LAYOUT,old_members))
            after_fields=dict(zip(LAYOUT,tail[:-1]))
            delta={key:(before_fields[key],after_fields[key]) for key in LAYOUT
                   if before_fields[key]!=after_fields[key]}
            print(json.dumps({"target":platform,"before_size":old_size,"after_size":new_size,
                "before_alignment":old_align,"after_alignment":new_align,"shifted":delta,
                "new_tail_starts":tail[-1],"old_object_sha256":ob,"current_object_sha256":oc}),flush=True)
            if delta or new_align!=old_align or tail[-1]<old_size:
                rejected.append(platform)
        if rejected:
            raise SystemExit("REJECT "+", ".join(rejected)+": diagnostics overlap or move the historic publisher prefix")
    print("PASS: compiler layouts retain every old member and the full old prefix on host and arm64e")


if __name__=="__main__":
    main()
