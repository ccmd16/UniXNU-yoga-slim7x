# SPDX-License-Identifier: MIT
"""Scope the X1-85 IR3 compiler change to the NativeMetal build."""
from contextlib import contextmanager
import hashlib
from pathlib import Path
import subprocess
import tempfile


SOURCE = Path('src/freedreno/ir3/ir3_nir.c')
# 85fda3b36405, after the framework's recorded Mesa patch series.
SHA256 = '283b88466cfa300be6873e9dba14490715162432b1dabf15850f811dc15ef25c'

# As in sqlsec c0d3d987, parallel VS/FS compilers can enter the optimizer
# simultaneously. Only the integer is published. Do not change GCM's policy
# or serialize whole compiler jobs to guard the option cache.
BEFORE = b'''      static int gcm = -1;
      if (gcm == -1)
         gcm = debug_get_num_option("GCM", 0);'''
AFTER = b'''      static int cached_gcm = -1;
      int gcm = __atomic_load_n(&cached_gcm, __ATOMIC_RELAXED);
      if (gcm == -1) {
         gcm = (int)debug_get_num_option("GCM", 0);
         __atomic_store_n(&cached_gcm, gcm, __ATOMIC_RELAXED);
      }'''


SQL_PATCH = 'tools/stage4-native-metal/patches/mesa-85fda3b-x1e-ir3.patch'
SQL_SHA256 = '26c62b69f2a8400a0c4fbf26d25a5af7d4733eab25ce7f83eaa1aae31d1eec60'
FILES = (SOURCE, *(SOURCE.with_name(name) for name in (
    'ir3_lower_subgroups.c', 'ir3_nir_lower_io_offsets.c', 'ir3_nir_opt_preamble.c')))


def experiment(originals, sql):
    # sqlsec c0d3d987, package/yoga-metal/LICENSE.sqlsec. Stage in isolation,
    # including the donor's GCM hunk, then retain our original atomic GCM code.
    patch = (sql / SQL_PATCH).read_bytes()
    if hashlib.sha256(patch).hexdigest() != SQL_SHA256:
        raise ValueError('Unexpected 83ED Mesa comparison input')
    with tempfile.TemporaryDirectory() as scratch:
        temp = Path(scratch)
        (temp / SOURCE.parent).mkdir(parents=True)
        for rel, data in originals.items():
            (temp / rel).write_bytes(data)
        subprocess.run(['git', '-c', 'core.autocrlf=false', 'apply', '--no-index', '--whitespace=nowarn', '-'],
                       cwd=temp, input=patch, check=True)
        result = {rel: (temp / rel).read_bytes() for rel in FILES}

    def replace(rel, before, after):
        if result[rel].count(before) != 1:
            raise ValueError(f'Review 83ED comparison in {rel}')
        result[rel] = result[rel].replace(before, after)

    def gcm(data):
        return data[data.index(b'      static int gcm = -1;'):
                    data.index(b'      nir_opt_peephole_select_options')]

    replace(SOURCE, gcm(result[SOURCE]), gcm(originals[SOURCE]).replace(BEFORE, AFTER))
    replace(SOURCE, b'if (OPT(s, ir3_opt_hoist_and_simplify_imul))',
            b'if (yoga_mesa_ab() && OPT(s, ir3_opt_hoist_and_simplify_imul))')
    replace(FILES[1], b'nm_fuse_reduce_enabled())', b'yoga_mesa_ab() && nm_fuse_reduce_enabled())')
    # Keep even shift-by-zero lowering identical in the control group.
    replace(FILES[2], b"""   if (extra_shift > 0) {
      offset = nm_simplify_ssbo_rshift(b, offset, (unsigned)extra_shift);
   } else if (extra_shift < 0) {
      offset = nir_ishl_imm(b, offset, -extra_shift);
   }""", b"""   if (!yoga_mesa_ab()) {
      if (extra_shift > 0)
         offset = nir_ushr_imm(b, offset, extra_shift);
      else
         offset = nir_ishl_imm(b, offset, -extra_shift);
   } else if (extra_shift > 0) {
      offset = nm_simplify_ssbo_rshift(b, offset, (unsigned)extra_shift);
   } else if (extra_shift < 0) {
      offset = nir_ishl_imm(b, offset, -extra_shift);
   }""")
    replace(FILES[3], b'if (progress && !v->binning_pass) {\n      progress |= nm_dedup',
            b'if (progress && !v->binning_pass && yoga_mesa_ab()) {\n      progress |= nm_dedup')
    return {rel: b'extern int yoga_mesa_ab(void);\n' + data for rel, data in result.items()}


@contextmanager
def parallel_ir3(mesa: Path, sql=None):
    # Only the NativeMetal static library build sees the experiment. Restore
    # each edited source on normal return and build failure.
    paths = FILES if sql else (SOURCE,)
    original = {rel: (mesa / rel).read_bytes() for rel in paths}
    if (any((mesa / rel).is_symlink() for rel in paths) or
            hashlib.sha256(original[SOURCE]).hexdigest() != SHA256 or original[SOURCE].count(BEFORE) != 1):
        raise ValueError('Review the pinned Mesa IR3 optimizer before patching')
    patched = experiment(original, sql) if sql else {SOURCE: original[SOURCE].replace(BEFORE, AFTER)}
    written = []
    try:
        for rel, data in patched.items():
            path = mesa / rel
            try:
                path.write_bytes(data)
            except OSError:
                path.write_bytes(original[rel])
                raise
            written.append(rel)
        yield
    finally:
        changed = []
        for rel in written:
            path = mesa / rel
            if path.read_bytes() != patched[rel]:
                changed.append(rel)
            else:
                path.write_bytes(original[rel])
        if changed:
            raise RuntimeError(f'Concurrent change to IR3 during build: {changed}')
