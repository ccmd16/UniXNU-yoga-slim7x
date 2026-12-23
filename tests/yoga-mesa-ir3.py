#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the pinned IR3 edit, parallel option reads and build isolation."""
import os
from pathlib import Path
import runpy
import shlex
import subprocess
import sys
import tempfile


overlay = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'scripts/yoga_mesa_ir3.py'))
guard, source = overlay['parallel_ir3'], overlay['SOURCE']
original = (Path(sys.argv[1]) / source).read_bytes()
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    target = root / source
    target.parent.mkdir(parents=True)
    target.write_bytes(original)
    with guard(root):
        data = target.read_bytes()
        assert data.replace(overlay['AFTER'], overlay['BEFORE']) == original
        block = data[data.index(b'      static int cached_gcm'):data.index(b'      nir_opt_peephole_select_options')]
        (root / 'option.inc').write_bytes(block)
    assert target.read_bytes() == original
    try:
        with guard(root):
            raise InterruptedError
    except InterruptedError:
        pass
    assert target.read_bytes() == original
    target.write_bytes(original + b'\n')
    try:
        with guard(root):
            raise AssertionError('Changed Mesa input accepted')
    except ValueError:
        pass
    assert target.read_bytes() == original + b'\n'

    # Exercise the production selection including both non-default GCM modes.
    (root / 'check.c').write_text(r'''
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
static int mode;
static unsigned calls, start;
static long long debug_get_num_option(const char *key, long long fallback) {
    assert(strcmp(key, "GCM") == 0 && fallback == 0);
    __atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED);
    return mode;
}
#define OPT(s, pass, aggressive) ((aggressive) ? 1 : 2)
static int optimize(void) {
    int progress = 0;
#include "option.inc"
    return progress;
}
static void *worker(void *arg) {
    (void)arg;
    while (!__atomic_load_n(&start, __ATOMIC_ACQUIRE)) {}
    for (int i = 0; i < 4096; ++i)
        assert(optimize() == mode);
    return NULL;
}
int main(int argc, char **argv) {
    assert(argc == 2);
    mode = atoi(argv[1]);
    pthread_t jobs[12];
    for (unsigned i = 0; i < 12; ++i)
        assert(!pthread_create(&jobs[i], NULL, worker, NULL));
    __atomic_store_n(&start, 1, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < 12; ++i)
        assert(!pthread_join(jobs[i], NULL));
    assert(calls >= 1 && calls <= 12);
}
''')
    subprocess.run([*shlex.split(os.environ.get('CC', 'clang')), '-pthread', '-std=c11',
                    '-O2', '-Wall', '-Werror', 'check.c', '-o', 'check'], cwd=root, check=True)
    for value in ('0', '1', '2'):
        subprocess.run([*shlex.split(os.environ.get('YOGA_QEMU', '')), './check', value],
                       cwd=root, check=True, timeout=20)
print('PASS pinned Mesa IR3 optimizer, 3 GCM policies x 12 compiler workers, rollback and drift')
