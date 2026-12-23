#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the staged AIR pixel-rounding expression with the pinned Mesa NIR."""
import os
from pathlib import Path
import runpy
import shlex
import shutil
import subprocess
import sys
import tempfile

repo = Path(__file__).resolve().parents[1]
nm, mesa = map(lambda p: Path(p).resolve(), sys.argv[1:])
cc = shlex.split(os.environ.get('CC', 'clang'))
cxx = shlex.split(os.environ.get('CXX', 'clang++'))
patch = runpy.run_path(str(repo / 'scripts/yoga_metal_fragment.py'))['patch_round']
src = mesa / 'src'
nir = src / 'compiler/nir'
with tempfile.TemporaryDirectory() as td:
    root = Path(td)
    air = root / 'air-to-nir'
    shutil.copytree(nm / 'cpp/air-to-nir', air)
    abi = air / 'include/air_to_nir/air_to_nir_cabi.h'
    # Use the chip declaration from the board patch without staging Metal.
    token, = (s[1:] for s in (repo / 'patches/nativemetal/x1-85.patch').read_text().splitlines()
              if s.startswith('+#define NM_AIR_CHIP_ADRENO_X185 '))
    abi.write_text(abi.read_text() + '\n' + token + '\n')
    patch(air)
    patch(air)
    lower = (air / 'src/air_to_nir.cpp').read_text()
    start = lower.index('if ((starts_with(op, "air.round.")')
    end = lower.index('if (starts_with(op, "air.fract.")', start)
    (root / 'round.inc').write_text(lower[start:end])

    def generate(script, destination, *args):
        with destination.open('w') as stream:
            subprocess.run([sys.executable, '-B', script, *args], cwd=root, stdout=stream, check=True)

    g = root / 'generated'
    (g / 'util/format').mkdir(parents=True)
    (g / 'compiler/nir').mkdir(parents=True)
    generate(src / 'util/format/u_format_table.py', g / 'util/format/u_format_gen.h',
             src / 'util/format/u_format.yaml', '--enums')
    generate(src / 'compiler/glsl/ir_expression_operation.py', g / 'compiler/ir_expression_operation.h', 'enum')
    subprocess.run([sys.executable, '-B', src / 'compiler/builtin_types_h.py',
                    g / 'compiler/builtin_types.h'], cwd=root, check=True)
    for name in ('nir_opcodes', 'nir_builder_opcodes'):
        generate(nir / (name + '_h.py'), g / 'compiler/nir' / (name + '.h'))
    for name in ('nir_intrinsics', 'nir_intrinsics_indices'):
        subprocess.run([sys.executable, '-B', nir / (name + '_h.py'),
                        '--out', g / 'compiler/nir' / (name + '.h')], cwd=root, check=True)
    generate(nir / 'nir_opcodes_c.py', root / 'nir_opcodes.c')
    generate(nir / 'nir_constant_expressions.py', root / 'nir_constant_expressions.c')
    subprocess.run([sys.executable, '-B', nir / 'nir_intrinsics_c.py', '--out', root / 'nir_intrinsics.c'],
                   cwd=root, check=True)
    flags = ['-DNDEBUG', '-DMESA_DEBUG=0', '-D_GNU_SOURCE', '-DNM_AIR_HAS_MESA=1',
             '-DHAVE_FUNC_ATTRIBUTE_PACKED=1', '-DUTIL_ARCH_LITTLE_ENDIAN=1', '-DUTIL_ARCH_BIG_ENDIAN=0',
             '-DHAVE_PTHREAD=1', '-DHAVE_TIMESPEC_GET=1', '-DHAVE_STRUCT_TIMESPEC=1',
             '-O1', '-fdata-sections', '-ffunction-sections']
    for path in (root, air / 'src', air / 'include', g, g / 'compiler', g / 'compiler/nir', mesa / 'include',
                 src, src / 'compiler', nir, src / 'freedreno', src / 'freedreno/ir3', src / 'freedreno/common'):
        flags.extend(['-I', str(path)])
    subprocess.run([*cxx, '-std=c++20', *flags, '-fsyntax-only', air / 'src/air_to_nir.cpp'], cwd=root, check=True)
    sources = list(root.glob('*.c'))
    sources += [nir / (name + '.c') for name in
                'nir nir_builder nir_control_flow nir_metadata nir_worklist nir_opt_constant_folding'.split()]
    sources += [src / 'util' / (name + '.c') for name in
                'ralloc hash_table set half_float u_math double float8 rb_tree softfloat u_dynarray u_printf'.split()]
    subprocess.run([*cc, '-std=gnu11', *flags, '-c', *sources], cwd=root, check=True)
    subprocess.run([*cxx, '-std=c++20', *flags, Path(__file__).with_suffix('.cpp').resolve(),
                    *root.glob('*.o'), '-Wl,--gc-sections', '-pthread', '-o', 'round'], cwd=root, check=True)
    subprocess.run([*shlex.split(os.environ.get('YOGA_QEMU', '')), './round'], cwd=root, check=True)
