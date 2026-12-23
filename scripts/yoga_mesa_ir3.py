# SPDX-License-Identifier: MIT
"""Scope the X1-85 IR3 compiler change to the NativeMetal build."""
from contextlib import contextmanager
import hashlib
from pathlib import Path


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


@contextmanager
def parallel_ir3(mesa: Path):
    # The framework verifies and reuses mesa-work. Keep its checkout
    # byte-identical for subsequent configurations, including failed builds.
    path = mesa / SOURCE
    original = path.read_bytes()
    if (path.is_symlink() or hashlib.sha256(original).hexdigest() != SHA256 or
            original.count(BEFORE) != 1):
        raise ValueError('Review the pinned Mesa IR3 optimizer before patching')
    patched = original.replace(BEFORE, AFTER)
    path.write_bytes(patched)
    try:
        yield
    finally:
        if path.read_bytes() != patched:
            raise RuntimeError('Concurrent change to the IR3 optimizer during build')
        path.write_bytes(original)
