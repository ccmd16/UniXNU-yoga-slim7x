#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the linked Yoga storage scratch address using only XNU symbols."""
from pathlib import Path
from runpy import run_path
from struct import iter_unpack, unpack_from
import sys


def scratch_address(data):
    mach = run_path(str(Path(__file__).with_name('check-yoga-legacy-input-link.py')))
    kernel = mach['select'](data, b'com.apple.kernel')
    tables = [unpack_from('<4I', raw, 8) for cmd, raw in mach['commands'](data, kernel) if cmd == 2]
    if len(tables) != 1:
        raise ValueError('Expected one kernel symbol table')
    offset, count, strings, size = tables[0]
    if offset + count * 16 > len(data) or strings + size > len(data):
        raise ValueError('Truncated kernel symbol table')
    names = data[strings:strings + size]
    symbol = b'__ZN12_GLOBAL__N_18gScratchE\0'
    matches = [addr for i, kind, section, _, addr in
               iter_unpack('<IBBHQ', data[offset:offset + count * 16])
               if kind == 0x0e and section and names.startswith(symbol, i)]
    if len(matches) != 1 or not matches[0]:
        raise ValueError('Expected a unique defined local storage gScratch')
    return matches[0]


if __name__ == '__main__':
    address = scratch_address(Path(sys.argv[1]).read_bytes())
    if address % 64:
        raise SystemExit(f'Unaligned Yoga root gScratch {address:#x}')
    print(f'Yoga root gScratch {address:#x} aligned to 64 bytes')
