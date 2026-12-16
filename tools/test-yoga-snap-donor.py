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
                        help='new path for an opt-in, freestanding ARM64e compile-only archive')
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
               *(str(src / f) for f in SOURCES), '-o', str(out)]
        subprocess.run(cmd, check=True, timeout=90)
        subprocess.run([str(out)], check=True, timeout=60)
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
            cc=[compiler, '--target=arm64e-apple-macos26', '-ffreestanding',
                '-fvisibility=hidden', '-std=c11', '-Wall', '-Wextra', '-Werror',
                '-O2', '-I', str(shim), '-I', str(src)]
            files=[ROOT / 'package/yoga-input-lab/YogaSnapI2CProof.c',
                   *(src / f for f in ('geni-i2c.c','i2c-hid.c','hid-rdesc.c'))]
            objects=[]
            for file in files:
                obj=work/(file.stem+'.arm64e.o')
                subprocess.run([*cc, '-c', str(file), '-o', str(obj)], check=True, timeout=60)
                objects.append(obj)
                # Mach-O 64-bit little endian; low 24 bits subtype 2 == arm64e.
                import struct
                magic, cpu, subtype, kind = struct.unpack_from('<4I',obj.read_bytes(),0)
                assert (magic,cpu,subtype&0x00ffffff,kind)==(0xfeedfacf,0x0100000c,2,1)
            archiver=os.environ.get('LLVM_AR','llvm-ar')
            a=work/'yoga-native-keyboard-trial.a'
            subprocess.run([archiver,'rcs',str(a),*(str(x) for x in objects)],check=True,timeout=30)
            with dest.open('xb') as f: f.write(a.read_bytes())
            print('PASS: ARM64e Mach-O adapter and 3 authentic donor objects (no IOKit link)', flush=True)


if __name__ == '__main__':
    main()
