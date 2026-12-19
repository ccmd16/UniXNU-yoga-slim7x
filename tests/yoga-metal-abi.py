#!/usr/bin/env python3
"""Compare the pinned Adreno740 C++ wire layout against NativeMetal's actual Rust ABI."""
import difflib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

if len(sys.argv) != 3:
    raise SystemExit(f'usage: {sys.argv[0]} <NativeMetal> <Adreno740>')
metal, kernel = (Path(p).resolve() for p in sys.argv[1:])
abi = metal / 'rust/backend-xnu-adreno/src/abi.rs'
header = re.sub(r'/\*.*?\*/', '', (kernel/'NativeAdrenoABI.h').read_text(), flags=re.S)

# Compare the two compilers' answers, including all field offsets, instead of
# duplicating expected lengths from either side. No SDK or hardware needed.
cpp = ['#include "NativeAdrenoABI.h"', '#include <cstdio>', '#include <cstddef>', 'int main() {']
rust = ['#![allow(dead_code)]', 'mod abi;', 'use abi::*;', 'fn main() {']


def compare(label, c_value, rust_value):
    cpp.append(f'printf("{label} %llu\\n", (unsigned long long)({c_value}));')
    rust.append(f'println!("{label} {{}}", {rust_value});')


compare('version', 'NativeAdrenoAbiVersion', 'NATIVE_ADRENO_ABI_VERSION')
for prefix, module, count in [('Method', 'method', 20), ('Params', 'params_flags', 8)]:
    names = re.findall(r'NativeAdreno' + prefix + r'(\w+)\s*=', header)
    assert len(names) == count, names
    for name in names:
        constant = re.sub(r'(?<!^)(?=[A-Z])', '_', name).upper()
        compare(prefix + name, 'NativeAdreno' + prefix + name, module + '::' + constant)

records = re.findall(r'struct (NativeAdreno\w+) \{(.*?)\};', header, re.S)
fields = 0
for record, body in records:
    compare(record, f'sizeof({record})', f'std::mem::size_of::<{record}>()')
    compare(record + '.align', f'alignof({record})', f'std::mem::align_of::<{record}>()')
    for field in re.findall(r'\b(\w+)(?:\[[^\]]+\])?;', body):
        rs_field = 'surface_gen' if (record, field) == ('NativeAdrenoAbiSurfaceGenReply', 'gen') else field
        compare(record + '.' + field, f'offsetof({record},{field})', f'std::mem::offset_of!({record},{rs_field})')
        fields += 1

assert len(records) >= 25 and fields >= 75
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    (root/'check.cpp').write_text('\n'.join(cpp + ['}']))
    (root/'abi.rs').write_bytes(abi.read_bytes())
    (root/'check.rs').write_text('\n'.join(rust + ['}']))
    subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++20', '-I', kernel,
                    'check.cpp', '-o', 'c-abi'], cwd=root, check=True)
    subprocess.run(['rustc', '--edition=2024', 'check.rs', '-o', 'rs-abi'], cwd=root, check=True)
    c, rs = (subprocess.check_output([root/p], text=True).splitlines(True) for p in ('c-abi', 'rs-abi'))
    if c != rs:
        raise SystemExit(''.join(difflib.unified_diff(c, rs, 'Adreno740', 'NativeMetal')))
    print(f'PASS: NativeAdrenoABI v2, 20 methods, 8 capability flags, {len(records)} records, {fields} offsets')
