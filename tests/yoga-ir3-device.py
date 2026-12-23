#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare both X1-85 device IDs with the pinned Mesa device table and IR3 initializer."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

mesa = Path(sys.argv[1]).resolve()
cc = shlex.split(os.environ.get("CC", "clang"))
src = mesa / "src"
nir = src / "compiler/nir"
fd = src / "freedreno"
common = fd / "common"
with tempfile.TemporaryDirectory() as td:
    root = Path(td)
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
    subprocess.run([sys.executable, '-B', nir / 'nir_intrinsics_c.py', '--out', root / 'nir_intrinsics.c'],
                   cwd=root, check=True)
    flags = ["-Wno-initializer-overrides", '-DNDEBUG', '-DMESA_DEBUG=0', '-D_GNU_SOURCE', '-DNM_AIR_HAS_MESA=1',
             '-DHAVE_FUNC_ATTRIBUTE_PACKED=1', '-DUTIL_ARCH_LITTLE_ENDIAN=1', '-DUTIL_ARCH_BIG_ENDIAN=0',
             '-DHAVE_PTHREAD=1', '-DHAVE_TIMESPEC_GET=1', '-DHAVE_STRUCT_TIMESPEC=1',
             '-O1', '-fdata-sections', '-ffunction-sections']
    for path in (root, g, g / 'compiler', g / 'compiler/nir', mesa / 'include',
                 src, src / 'compiler', nir, src / 'freedreno', src / 'freedreno/ir3', src / 'freedreno/common'):
        flags.extend(['-I', str(path)])

    reg = fd / "registers"
    generate(reg / "gen_header.py", root / "a6xx.py", "--rnn", reg, "--xml",
             reg / "adreno/a6xx.xml", "py-defines")
    generate(common / "freedreno_devices.py", root / "freedreno_devices.h", "-p", root)
    # Use the original initializer. Omit debug environment setup and disk
    # cache creation. Neither compiler opens a disk cache in NativeMetal.
    compiler = (fd / "ir3/ir3_compiler.c").read_text()
    compiler = compiler.replace("   ir3_compiler_debug_init();", "")
    compiler = compiler.replace("      ir3_disk_cache_init(compiler);", "      abort();")
    (root / "compiler.c").write_text(compiler)
    subprocess.run([*cc, "-std=gnu11", *flags, root / "compiler.c", common / "freedreno_dev_info.c",
                    src / "util/ralloc.c", root / "nir_intrinsics.c", Path(__file__).with_suffix(".c").resolve(),
                    "-Wl,--gc-sections", "-o", "device", "-lm", "-lpthread"], cwd=root, check=True)
    subprocess.run(["./device"], cwd=root, check=True)
