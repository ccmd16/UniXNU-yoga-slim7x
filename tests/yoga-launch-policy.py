#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the injected first-install policy with the pinned UniXNU builder."""
import ast
import os
from pathlib import Path
import plistlib
import runpy
import shutil
import sys
import tempfile
import tomllib
from unittest.mock import patch

root = Path(__file__).resolve().parents[1]
upstream = Path(sys.argv[1]).resolve() / 'scripts/make-macos-data-seed.py'
builder = runpy.run_path(str(root / 'tools/prepare-usb-root-ci.py'))['yoga_seed_builder']


def must_fail(check, directory):
    try:
        check(directory, True)
    except SystemExit:
        return
    raise AssertionError('Invalid seed accepted')


def exercise(directory):
    source = directory / 'scripts' / upstream.name
    source.parent.mkdir()
    shutil.copyfile(upstream, source)
    generated = Path(builder()).read_text()
    for volume, verify in [('scratch', False), ('mount', True)]:
        assert generated.count(f'yoga_watchdog_policy({volume}, {verify})') == 1
    module = ast.parse(generated)
    module.body = [n for n in module.body if isinstance(n, ast.FunctionDef)
                   and n.name in ('yoga_watchdog_policy', 'write_root')]
    ctx = dict(os=os, plistlib=plistlib)
    exec(compile(module, str(source), 'exec'), ctx)
    check = ctx['yoga_watchdog_policy']
    scratch = directory / 'scratch'
    mount = directory / 'mount'
    relative = Path('private/var/db/com.apple.xpc.launchd')
    base = scratch / relative
    base.mkdir(parents=True)
    (base / 'disabled.plist').write_bytes(plistlib.dumps({'test.preserved': False, 'com.apple.watchdogd': True}))
    check(scratch, False)
    shutil.copytree(scratch, mount)
    check(mount, True)
    path = mount / relative / 'disabled.plist'
    assert plistlib.loads(path.read_bytes()) == {'test.preserved': False}
    marker = path.with_name('disabled.migrated')
    assert marker.read_bytes() == b''
    marker.chmod(0o600)
    must_fail(check, mount)
    marker.chmod(0o644)
    marker.write_bytes(b'unexpected')
    must_fail(check, mount)
    marker.unlink()
    must_fail(check, mount)
    assert not marker.exists()
    marker.symlink_to(path)
    must_fail(check, mount)
    marker.unlink()
    os.link(path, marker)
    must_fail(check, mount)
    marker.unlink()
    marker.touch(mode=0o644)
    marker.chmod(0o644)
    path.write_bytes(plistlib.dumps({'com.apple.watchdogd': False}))
    must_fail(check, mount)


def check_seal_boot_args():
    board = tomllib.loads((root / 'board.toml').read_text(encoding='utf-8'))
    forbidden = {'validation_disables', 'serverperfmode', 'lcks'}
    for arg in board.get('payload', {}).get('kernel_args', []):
        key = str(arg).lstrip('-').split('=', 1)[0]
        assert key not in forbidden, f'board.toml boot-arg {arg!r} is rejected by corecrypto POST seal'


if __name__ == '__main__':
    check_seal_boot_args()
    with tempfile.TemporaryDirectory() as tmp:
        previous = Path.cwd()
        try:
            os.chdir(tmp)
            # The macOS seed builder runs as root. Model that identity only in
            # this unprivileged test, retaining real type, mode and link checks.
            stat = Path.stat
            def as_root(path, *args, **kwargs):
                result = stat(path, *args, **kwargs)
                return os.stat_result((*result[:4], 0, 0, *result[6:]))
            with patch('os.chown') as owner, patch.object(Path, 'stat', as_root):
                exercise(Path(tmp))
                assert len(owner.call_args_list) == 2
                assert all(call.args[1:] == (0, 0) for call in owner.call_args_list)
        finally:
            os.chdir(previous)
    print('PASS: scratch, copied Data, migration, unrelated jobs and invalid policy inputs')
