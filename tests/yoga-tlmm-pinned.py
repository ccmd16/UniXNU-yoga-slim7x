#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the actual patched ArmCpu route with a synthetic distributor."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OLD = '2cd25309c342db1f2a09d04e9981b02d95b94bd35d9e691ab89c1fef12bbb56a'
NEW = '5400b5198e4fd72d6b3b0e9cf87a008b151176b80480308cadeb7585c10dea0e'


def replay(source, dest):
    data = source.read_bytes().replace(b'\r\n',b'\n')
    if hashlib.sha256(data).hexdigest() != OLD:
        raise ValueError("Expected exact Hamoa + owned-QUP ArmCpu.cpp")
    target = dest/'ArmCpu.cpp'
    target.write_bytes(data)
    command = ['git','-c','core.autocrlf=false','apply','--no-index',
               str(ROOT/'patches/armcpu/yoga-tlmm-gpio67.patch')]
    subprocess.run(command + ['--check'], cwd=dest, check=True)
    subprocess.run(command, cwd=dest, check=True)
    if hashlib.sha256(target.read_bytes()).hexdigest() != NEW:
        raise ValueError("Patched ArmCpu.cpp differs from the inspected source")
    return target.read_text()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('owned',type=Path,help='ArmCpu.cpp after the two #130 patches')
    parser.add_argument('--qemu',action='store_true')
    parser.add_argument('--sanitize',action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='yoga-tlmm-') as work:
        d = Path(work)
        text = replay(args.owned.resolve(), d)
        # Keep public attach/share/mask, the actual dispatch, the QUP owner,
        # topology and ISR lifetime checks unchanged. Replace only the CPU
        # accessors with the register model in the fixture.
        table = text[text.index('#define ARMCPU_SPI_SLOTS'):text.index('volatile uint64_t armcpu_spi_unhandled')]
        table = table[:table.rindex('extern "C" {')]
        api = text[text.index('static IOService *gYogaKbdMaskedOwner;'):text.index('// One text row of the statistics')]
        (d/'routes.inc').write_text(table + api)
        exe = d/'route'
        common = [os.environ.get('CXX','clang++'),'-std=c++17','-Wall','-Wextra','-Werror','-O2','-pthread',
                  '-I',str(d),'-I',str(ROOT/'package/yoga-input-lab'),str(ROOT/'tests/yoga-tlmm-gic.cpp')]
        flags = ['-fsanitize=address,undefined','-fno-sanitize-recover=all'] if args.sanitize else []
        subprocess.run([*common,*flags,'-o',exe],check=True)
        subprocess.run([exe],timeout=30,check=True)
        if args.qemu:
            subprocess.run([*common,'-static','-o',exe],check=True)
            subprocess.run(['qemu-aarch64',exe],timeout=90,check=True)


if __name__ == '__main__':
    main()
