#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fail-closed native Yoga HID slot/layout qualification; no binding or patch writes."""
import argparse,hashlib,json
from pathlib import Path
from struct import unpack_from,iter_unpack

HID_FIXTURE_BLOB="11dbf0ab7b766e772ee32fc2e6c10043ac822b31"
ORIGINAL_KC="d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9"
CLASS="18YogaNativeKeyboard"
TABLE="__ZTV"+CLASS
DESCRIPTOR="__ZNK"+CLASS+"19newReportDescriptorEPP18IOMemoryDescriptor"
POINTER_CLASS="23YogaNativeLegacyPointer"
POINTER_TABLE="__ZTV"+POINTER_CLASS
POINTER_DESCRIPTOR="__ZNK"+POINTER_CLASS+"19newReportDescriptorEPP18IOMemoryDescriptor"

def require(ok,message):
    if not ok:
        raise ValueError(message)

def digest(data):
    return hashlib.sha256(data).hexdigest()

def load_fixture(raw):
    key=hashlib.sha1(f"blob {len(raw)}\0".encode()+raw).hexdigest()
    require(key==HID_FIXTURE_BLOB,"HID fixture is not the exact reviewed 26C5035r Git object")
    f=json.loads(raw)
    require(f["kernelcache_sha256"]==ORIGINAL_KC and f["base_slots"]==272 and len(f["slots"])==334
            and int(f["instance_size"],16)==0xd0,"wrong original class ABI fixture")
    return f

def layout(data):
    magic,cpu,sub,kind,count,total=unpack_from("<6I",data)
    require((magic,cpu,sub&255,kind)==(0xfeedfacf,0x100000c,2,1),"not an arm64e Mach-O object")
    off,end=32,32+total
    sections=[]
    tables=[]
    versions=[]
    for _ in range(count):
        cmd,size=unpack_from("<II",data,off)
        require(8<=size<=end-off and end<=len(data),"invalid Mach-O commands")
        if cmd==0x19:
            n=unpack_from("<I",data,off+64)[0]
            require(72+80*n<=size,"truncated Mach-O sections")
            for i in range(n):
                _,_,va,length,where,_,rel,rn,_,_,_,_=unpack_from("<16s16sQQ8I",data,off+72+i*80)
                sections.append((va,length,where,rel,rn))
        elif cmd==2:
            tables.append(unpack_from("<4I",data,off+8))
        elif cmd==0x32:
            versions.append(unpack_from("<II",data,off+8))
        off+=size
    require(off==end and versions==[(2,27<<16)] and len(tables)==1,"wrong iOS kernel deployment or symbol table")
    so,n,strings,slen=tables[0]
    require(so+16*n<=len(data) and strings+slen<=len(data),"truncated Mach-O symbol records")
    st=data[strings:strings+slen]
    syms=[]
    for ix,k,sec,_,va in iter_unpack("<IBBHQ",data[so:so+16*n]):
        require(0<=ix<len(st),"symbol outside string table")
        syms.append((st[ix:st.index(0,ix)].decode(),k,sec,va))
    return sections,syms

def witness_size(image):
    secs,syms=layout(image)
    found=[(sec,v) for n,k,sec,v in syms if n=="_YogaHidBaseSizeWitness" and k&0xe==0xe and 0<sec<=len(secs)]
    require(len(found)==1,"missing unique compiler base-size witness")
    (sec,v),=found
    va,length,where,_,_=secs[sec-1]
    require(0<=v-va<=length-8 and where+v-va+8<=len(image),"size witness outside its section")
    return unpack_from("<Q",image,where+v-va)[0]

def slots(image, expected, *, table=TABLE):
    sections,syms=layout(image)
    matched=[(sec,va) for name,k,sec,va in syms if name==table and k&0xe==0xe and 0<sec<=len(sections)]
    require(len(matched)==1,"expected one definition of the Yoga native vtable")
    (sect,va),=matched
    start,span,fileoff,rel,nrel=sections[sect-1]
    begin=va-start+16
    end=begin+expected*8
    require(16<=begin<end and fileoff+span<=len(image),"invalid vtable start or section file bounds")
    successors=[at-start for _,k,sec,at in syms if k&1 and k&0xe==0xe and sec==sect and at>va]
    bound=min(successors,default=span)
    require(rel+8*nrel<=len(image),"truncated vtable relocations")
    found={}
    for at,info in iter_unpack("<iI",image[rel:rel+8*nrel]):
        if not begin<=at<bound:
            continue
        require((at-begin)%8==0 and at not in found,"unaligned or overlapping virtual relocation")
        idx=info&0xffffff
        require(info>>28==11 and (info>>25)&7==7 and not (info>>24)&1 and idx<len(syms),
                "virtual slot is not an external ARM64 authenticated pointer")
        word=unpack_from("<Q",image,fileoff+at)[0]
        require((word>>63)==1 and ((word>>48)&1)==1 and ((word>>49)&3)==0 and (word&0xffffffff)==0,
                "wrong pointer-auth key, address diversity, or unexpected addend")
        found[at]=(syms[idx][0],(word>>32)&0xffff)
    require(end<=bound and len(found)==expected and set(found)==set(range(begin,end,8)),
            f"publisher vtable contains {len(found)} relocatable slots; original class requires {expected}")
    return [found[begin+8*i] for i in range(expected)]

def compare(actual,f,header_bytes, *, descriptor=DESCRIPTOR):
    size=int(f["instance_size"],16)
    require(header_bytes==size,
            f"profile IOHIDDevice instance size {header_bytes:#x} differs from original {size:#x}")
    expected=f["slots"]
    require(len(actual)==len(expected),"vtable slot count mismatch")
    names=[]
    errors=[]
    for i,((name,got),(target,div)) in enumerate(zip(actual,expected)):
        if got!=int(div,16):
            errors.append(f"slot {i} ({name}): actual discriminator {got:#x}, original {div}")
        if target==f["pure_target"] and name!=descriptor:
            errors.append(f"slot {i}: stock abstract slot is not the exact Yoga descriptor override ({name})")
        names.append(name)
    if names.count(descriptor)!=1:
        errors.append("descriptor override absent or duplicated")
    require(not errors,f"{len(errors)} class slot mismatches; no binding:\n"+"\n".join(errors[:32]))
    return dict(instance_size=size,slots=len(actual),base_slots=f["base_slots"],
                descriptor_slot=names.index(descriptor),slot_layout_pass=True,link_qualified=False)

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--receipt",type=Path,required=True)
    p.add_argument("--object",type=Path,required=True)
    p.add_argument("--fixture",type=Path,required=True)
    p.add_argument("--size-witness",type=Path,required=True)
    p.add_argument("--legacy-pointer",action="store_true")
    a=p.parse_args()
    receipt=json.loads(a.receipt.read_text()); obj=a.object.read_bytes(); witness=a.size_witness.read_bytes()
    require(receipt.get("architecture")=="arm64e-apple-ios27.0" and
            receipt.get("profile")=="macos-27.3-26C5035r" and receipt.get("compile_pass") is True and
            receipt.get("object_sha256")==digest(obj) and receipt.get("size_witness_sha256")==digest(witness),
            "objects are not bound to a provenance-verified real profile receipt")
    endpoint="legacy-pointer" if a.legacy_pointer else "keyboard"
    require(receipt.get("endpoint","keyboard")==endpoint,"object receipt belongs to a different HID endpoint")
    f=load_fixture(a.fixture.read_bytes())
    table=POINTER_TABLE if a.legacy_pointer else TABLE
    descriptor=POINTER_DESCRIPTOR if a.legacy_pointer else DESCRIPTOR
    result=compare(slots(obj,len(f["slots"]),table=table),f,witness_size(witness),descriptor=descriptor)
    print(json.dumps(result,indent=2))

if __name__=="__main__":
    try:
        main()
    except (ValueError,KeyError,IndexError,OSError) as e:
        raise SystemExit(f"HID ABI cannot be linked: {e}")
