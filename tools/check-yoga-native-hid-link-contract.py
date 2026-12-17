#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check only standard Mach-O metadata and named dependencies in exact sealed #94."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
from runpy import run_path
from struct import iter_unpack,unpack_from

p=argparse.ArgumentParser(description=__doc__)
p.add_argument('kernel',type=Path)
group=p.add_mutually_exclusive_group()
group.add_argument('--publisher-object',type=Path,help='actual arm64e relocatable from the profile compiler; named import availability only')
group.add_argument('--publisher-report',type=Path,help='trusted provenance-verified compile receipt; compare its reported imports')
args=p.parse_args()
image=args.kernel.read_bytes()
if sha256(image).hexdigest()!='c9966006cc307d10b26a7cafd0e9f2a05111e42dada1dfc75a2f3737fe1cbd63':
    p.exit(1,'not the recorded sealed #94 kernel\n')
legacy=run_path(str(Path(__file__).with_name('check-yoga-legacy-input-link.py')))
off=legacy['select'](image,b'com.apple.iokit.IOHIDFamily')
cmds=list(legacy['commands'](image,off))
source_version=[unpack_from('<Q',raw,8)[0] for cmd,raw in cmds if cmd==0x2a]
if len(source_version)!=1:
    p.exit(1,'expected one IOHIDFamily source-version declaration\n')
v=source_version[0]
version=(v>>40,(v>>30)&1023,(v>>20)&1023,(v>>10)&1023,v&1023)
if version!=(2360,60,6,0,0):
    p.exit(1,'wrong IOHIDFamily source version\n')
defs=legacy['definitions'](image,off)
device={
    '__ZN11IOHIDDevice10gMetaClassE',
    '__ZN11IOHIDDeviceC2EPK11OSMetaClass',
    '__ZTV11IOHIDDevice',
    '__ZN11IOHIDDevice4initEP12OSDictionary',
    '__ZN11IOHIDDevice5startEP9IOService',
    '__ZN11IOHIDDevice4stopEP9IOService',
    '__ZN11IOHIDDeviceD2Ev',
    # An actual #94 subclass defining the same descriptor override.
    '__ZNK15IOHIDUserDevice19newReportDescriptorEPP18IOMemoryDescriptor',
    '__ZN11IOHIDDevice12handleReportEP18IOMemoryDescriptor15IOHIDReportTypej',
}
missing=sorted((device|legacy['KEYBOARD']|legacy['POINTING'])-defs)
if missing:
    p.exit(1,'missing expected global definitions: '+', '.join(missing)+'\n')
native=[]
for cmd,raw in legacy['commands'](image,0):
    if cmd!=0x80000035:continue
    _,_,idx,_=unpack_from('<2Q2I',raw,8)
    name=raw[idx:].split(b'\x00',1)[0].lower()
    if any(key in name for key in (b'snapi2chid', b'yogahid', b'yogainput')):
        native.append(name.decode('ascii'))
print('IOHIDFamily source version: '+'.'.join(map(str,version)))
print('Named definitions present: IOHIDDevice and IOHIKeyboard/IOHIPointing')
print('IOHIDFamily export trie:', 'present' if any(c==0x80000033 for c,_ in cmds) else 'not in fileset member')
print('Native Yoga HID fileset modules:', ', '.join(native) or 'none')
kernel=legacy['definitions'](image,legacy['select'](image,b'com.apple.kernel'))
if '__ZN24IOBufferMemoryDescriptor9withBytesEPKvmjb' not in kernel:
    p.exit(1,'kernel board memory-descriptor allocation export missing\\n')
registrar='_OSKextRegisterBoardClasses' in kernel
print('Board-class registrar in #94 kernel:', 'present' if registrar else 'absent (source prerequisite)')
u=None
if args.publisher_object:
    obj=args.publisher_object.read_bytes()
    magic,cpu,subtype,kind=unpack_from('<4I',obj)
    if (magic,cpu,subtype&255,kind)!=(0xfeedfacf,0x0100000c,2,1):
        p.exit(1,'expected an arm64e Mach-O relocatable object\\n')
    tabs=[unpack_from('<4I',raw,8) for c,raw in legacy['commands'](obj,0) if c==2]
    if len(tabs)!=1:
        p.exit(1,'expected one named publisher object symbol table\\n')
    sym,count,chars,size=tabs[0]
    if sym+16*count>len(obj) or chars+size>len(obj):
        p.exit(1,'object symbols outside file\\n')
    names=obj[chars:chars+size]
    u=set()
    for idx,kind,section,_,_ in iter_unpack('<IBBHQ',obj[sym:sym+16*count]):
        if 0<idx<len(names) and kind==1 and section==0:
            u.add(names[idx:names.index(0,idx)].decode('ascii'))
elif args.publisher_report:
    receipt=json.loads(args.publisher_report.read_text())
    pinned={"profile":"macos-27.3-26C5035r","architecture":"arm64e-apple-ios27.0",
            "core_commit":"6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4",
            "hid_public_commit":"e31e90a24c27ad6cbe981650d12a1a4124065b03",
            "donor_commit":"a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8",
            "compile_pass":True,"link_qualified":False,"runtime_qualified":False,"publisher_enabled":False}
    if any(receipt.get(k)!=v for k,v in pinned.items()):
        p.exit(1,'not an exact profile compile-only receipt\\n')
    source=Path(__file__).resolve().parents[1]/'package/yoga-input-lab/YogaNativeKeyboard.cpp'
    if sha256(source.read_bytes().replace(b'\\r\\n',b'\\n')).hexdigest()!=receipt.get("publisher_sha256"):
        p.exit(1,'receipt publisher bytes do not match checkout\\n')
    imports=receipt.get("undefined_imports")
    if not isinstance(imports,list) or not all(isinstance(x,str) and x.startswith('_') for x in imports):
        p.exit(1,'invalid audited import list\\n')
    u=set(imports)
    print('Using receipt import names; verify run/artifact provenance separately')
if u is not None:
    base={n for n in u if '11IOHIDDevice' in n}
    if not base or '_OSKextRegisterBoardClasses' not in u:
        p.exit(1,'object does not carry the native publisher and required class registrar imports\\n')
    missing=sorted(base-defs)
    if missing:
        p.exit(1,'native publisher imports unavailable in exact IOHIDFamily: '+', '.join(missing)+'\\n')
    print(f'{len(base)} publisher IOHIDDevice imports have named definitions in #94; signatures, slots and pointers still need real qualification')
print('ABI registration not validated: matching headers/generated ABI, a real link and supported registration entry still required')
