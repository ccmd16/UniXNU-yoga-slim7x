#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the actual pinned Snapintosh transport and its original fixture through Yoga's gate."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

DONOR = 'a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8'
ORIG = 'Snapintosh/drivers/snap-i2c-hid'
SOURCES = ['geni-i2c.c', 'i2c-hid.c', 'hid-rdesc.c', 'hid-keyboard.c',
           'hid-pointer.c', 'hid-ptp.c', 'hid-mt2.c']
HEADERS = [str(Path(src).with_suffix('.h')) for src in SOURCES]
ROOT = Path(__file__).resolve().parents[1]

def git(repo, *args):
    return subprocess.check_output(['git', '-C', str(repo), *args])

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('snapintosh', type=Path, help='local donor git checkout; no download or checkout change')
    parser.add_argument('--arm64e-objects', type=Path,
                        help='new path for an opt-in, freestanding ARM64e iOS 27.0 compile-only archive')
    args = parser.parse_args()
    assert git(args.snapintosh, 'rev-parse', DONOR + '^{commit}').decode().strip() == DONOR
    inputs = [f'{ORIG}/LICENSE'] + [f'{ORIG}/src/{x}' for x in SOURCES + HEADERS]
    inputs += [f'{ORIG}/src/hid-ptp/{x}.c' for x in ('engine','layout','switch')]
    inputs += [f'Snapintosh/tools/{x}' for x in ('test-snap-i2c-hid.c','test-snap-i2c-hid-fixture.h')]

    with tempfile.TemporaryDirectory(prefix='yoga-snap-donor-') as work:
        work = Path(work)
        for path in inputs:
            dst = work / path
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(git(args.snapintosh, 'show', DONOR + ':' + path))
        # Clang UBSan diagnoses the old test's memcpy(nonnull,NULL,0);
        # preserve the fixture bytes and production donor sources, putting
        # the zero-length guard only on the temporary mock keyboard helper.
        model_test = work / 'Snapintosh/tools/test-snap-i2c-hid.c'
        text = model_test.read_text(encoding='utf-8')
        anchor = '    memcpy(r + 3, k, nk);'
        assert text.count(anchor) == 1
        model_test.write_text(text.replace(anchor, '    if (nk) memcpy(r + 3, k, nk);'),
                              encoding='utf-8')
        src = work / ORIG / 'src'
        model = work / 'Snapintosh/tools'
        out = work / 'yoga-snap-donor-test'
        compiler = os.environ.get('CC', 'clang')

        cmd = [compiler, '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
               '-I', str(src), '-I', str(model), str(ROOT / 'tests/yoga-snap-donor-proof.c'),
               str(ROOT / 'package/yoga-input-lab/YogaSnapI2CProof.c'),
               str(ROOT / 'package/yoga-input-lab/YogaPhysicalInput.c'),
               str(ROOT / 'package/yoga-input-lab/YogaOwnedInputSession.c'),
               str(ROOT / 'package/yoga-input-lab/YogaKeyboardWorker.c'),
               str(ROOT / 'package/yoga-input-lab/YogaPointerWorker.c'),
               *(str(src / f) for f in SOURCES), '-o', str(out)]
        subprocess.run(cmd, check=True, timeout=90)
        subprocess.run([str(out)], check=True, timeout=60)
        route = work / 'yoga-physical-input-test'
        subprocess.run([compiler,'-std=c11','-O1','-g','-Wall','-Wextra','-Werror',
            '-fsanitize=address,undefined','-fno-sanitize-recover=all','-I',str(src),
            str(ROOT / 'tests/yoga-physical-input.c'),
            str(ROOT / 'package/yoga-input-lab/YogaPhysicalInput.c'),
            *(str(src / p) for p in ('hid-rdesc.c','hid-keyboard.c','hid-pointer.c')), '-o', str(route)],
            check=True, timeout=90)
        subprocess.run([str(route)],check=True,timeout=60)
        # Execute the real source publisher against controlled IOHID callbacks.
        # Models only lifecycle and deterministic bytes, not a target kernel ABI.
        mock = work/'iokit-model'
        for header in ('IOKit/hid/IOHIDDevice.h','IOKit/IOBufferMemoryDescriptor.h','IOKit/IOService.h',
                       'libkern/OSKextLib.h','libkern/c++/OSString.h','mach/kmod.h'):
            path = mock/header
            path.parent.mkdir(parents=True,exist_ok=True)
            path.write_text('#include "yoga-keyboard-iokit-model.h"\n',encoding='ascii')
        publisher=work/'yoga-keyboard-publication-test'
        cxx=os.environ.get('CXX','clang++')
        subprocess.run([cxx,'-std=c++17','-Wall','-Wextra','-Werror','-O1','-g',
                       '-fsanitize=address,undefined','-fno-sanitize-recover=all',
                       '-I',str(mock),'-I',str(src),'-I',str(ROOT/'tests'),
                       str(ROOT/'tests/yoga-native-keyboard-publisher.cpp'),
                       str(ROOT/'package/yoga-input-lab/YogaNativeKeyboard.cpp'),'-o',str(publisher)],
                       check=True,timeout=90)
        for mode in ('publish','no-start','failed-registrar'):
            subprocess.run([str(publisher),mode],check=True,timeout=20)
        common=['-Wall','-Wextra','-Werror','-O1','-g','-fsanitize=address,undefined',
                '-fno-sanitize-recover=all','-I',str(src)]
        geometry=[]
        for c_file in ('hid-rdesc.c','hid-pointer.c'):
            obj=work/(c_file+'.o')
            subprocess.run([compiler,'-std=c11',*common,'-c',str(src/c_file),'-o',str(obj)],check=True)
            geometry.append(str(obj))
        mouse=work/'yoga-inert-native-pointer'
        subprocess.run([cxx,'-std=c++17',*common,'-I',str(mock),'-I',str(ROOT/'tests'),
                        str(ROOT/'tests/yoga-native-pointer-publisher.cpp'),
                        str(ROOT/'package/yoga-input-lab/YogaNativeLegacyPointer.cpp'), *geometry,
                        '-o',str(mouse)],check=True,timeout=90)
        for mode in ('publish','no-start','failed-registrar'):
            subprocess.run([str(mouse),mode],check=True,timeout=20)
        if args.arm64e_objects:
            # The adapter + these three unchanged donor objects use only
            # standard C memory primitives. No IOKit or SDK shim: this checks
            # the real ARM64e object ABI but does not pretend to link an SDK.
            dest=args.arm64e_objects.resolve()
            shim=work/'c-freestanding'
            shim.mkdir()
            (shim/'string.h').write_text(
                "#include <stddef.h>\n"
                "void *memcpy(void *, const void *, size_t);\n"
                "void *memmove(void *, const void *, size_t);\n"
                "void *memset(void *, int, size_t);\n"
                "int memcmp(const void *, const void *, size_t);\n",
                encoding='ascii')
            cc=[compiler, '--target=arm64e-apple-ios27.0', '-ffreestanding',
                '-fvisibility=hidden', '-std=c11', '-Wall', '-Wextra', '-Werror',
                '-O2', '-I', str(shim), '-I', str(src)]
            files=[ROOT / 'package/yoga-input-lab/YogaSnapI2CProof.c',
                   ROOT / 'package/yoga-input-lab/YogaPhysicalInput.c',
                   ROOT / 'package/yoga-input-lab/YogaOwnedInputSession.c',
                   ROOT / 'package/yoga-input-lab/YogaKeyboardWorker.c',
                   ROOT / 'package/yoga-input-lab/YogaPointerWorker.c',
                   *(src / f for f in ('geni-i2c.c','i2c-hid.c','hid-rdesc.c','hid-keyboard.c','hid-pointer.c'))]
            objects=[]
            for file in files:
                obj=work/(file.stem+'.arm64e.o')
                subprocess.run([*cc, '-c', str(file), '-o', str(obj)], check=True, timeout=60)
                objects.append(obj)
                # Mach-O 64-bit little endian; low 24 bits subtype 2 == arm64e.
                import struct
                raw=obj.read_bytes()
                magic,cpu,subtype,kind,cmds=struct.unpack_from('<5I',raw,0)
                assert (magic,cpu,subtype & 255,kind)==(0xfeedfacf,0x0100000c,2,1)
                off=32
                deployment=[]
                for _ in range(cmds):
                    lc,n=struct.unpack_from('<II',raw,off)
                    assert n>=8 and off+n<=len(raw)
                    if lc==0x32:
                        deployment.append(struct.unpack_from('<II',raw,off+8))
                    off+=n
                assert deployment==[(2,27<<16)],deployment
            archiver=os.environ.get('LLVM_AR','llvm-ar')
            a=work/'yoga-native-keyboard-trial.a'
            subprocess.run([archiver,'rcs',str(a),*(str(x) for x in objects)],check=True,timeout=30)
            with dest.open('xb') as f: f.write(a.read_bytes())
            print('PASS: iOS 27.0 ARM64e Mach-O adapter and five authentic donor objects (no IOKit link)', flush=True)


if __name__ == '__main__':
    main()
