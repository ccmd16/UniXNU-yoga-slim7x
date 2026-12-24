#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the injected first-install policy with the pinned UniXNU builder."""
import ast
import os
from pathlib import Path
import plistlib
import runpy
import shutil
import subprocess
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
        assert generated.count(f'yoga_seed_policy({volume}, {verify}, args.user and args.skip_setup and args.auto_login)') == 1
    module = ast.parse(generated)
    module.body = [n for n in module.body if isinstance(n, ast.FunctionDef)
                   and n.name in ('yoga_seed_policy', 'write_root')]
    ctx = dict(os=os, plistlib=plistlib)
    exec(compile(module, str(source), 'exec'), ctx)
    policy = ctx['yoga_seed_policy']
    def check(volume, verify):
        policy(volume, verify, False)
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
    assert not (mount / 'private/var/ab').exists()
    assert not (mount / 'private/var/diag').exists()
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

    # Only the paired desktop needs the Mach name before launchd starts.
    # Model an old override for both board jobs and an unrelated job.
    desktop = directory / 'desktop'
    old = scratch / relative / 'disabled.plist'
    selected = {'com.apple.BlueTool': True, 'org.unixnu.yoga.bluetool': False,
                'org.unixnu.yoga.bluetool.start': False}
    old.write_bytes(plistlib.dumps({'test.preserved': True, **{k: not v for k, v in selected.items()}}))
    policy(scratch, False, True)
    shutil.copytree(scratch, desktop)
    policy(desktop, True, True)
    copied = desktop / relative / 'disabled.plist'
    assert plistlib.loads(copied.read_bytes()) == {'test.preserved': True, **selected}
    diag = desktop / 'private/var/diag'
    original = (root / 'tools/yoga-diag.sh').read_bytes()
    assert diag.read_bytes() == original
    diag.write_bytes(original + b'# accidental change')
    must_fail(lambda volume, verify: policy(volume, verify, True), desktop)
    diag.write_bytes(original)
    copied.write_bytes(plistlib.dumps({**selected, 'com.apple.BlueTool': False}))
    must_fail(lambda volume, verify: policy(volume, verify, True), desktop)
    wrapper = desktop / 'private/var/ab'
    source = wrapper.read_text()
    assert source == (root / 'tools/yoga-route.sh').read_text()
    target = directory / 'route'
    ref = '/Library/Preferences/org.unixnu.yoga.ws-route'
    assert source.count(ref) == 1 and ref in (root / 'package/yoga-metal/YogaGlass.h').read_text()
    # Never query or restart any real login session.
    launch = directory / 'mock-launchctl'
    launch.write_text('#!/bin/sh\necho "$*" >> invocations\necho "pid = 42"\n')
    launch.chmod(0o755)
    ps = directory / 'mock-ps'
    ps.write_text('#!/bin/sh\necho /System/Library/WindowServer\n')
    ps.chmod(0o755)
    local = source.replace(ref, './route').replace('/bin/launchctl print "$job"', './mock-launchctl print "$job"')
    local = local.replace('/bin/ps -p', './mock-ps -p')
    modes = [(m,m) for m in 'u t ut b e f c bc m bcm wb we wf wc wbc wm wbcm'.split()]
    for arg, expected in [*modes, ('s', 'sysmem'), ('g', 'gmem'), ('typo', 'gmem')]:
        attempt = subprocess.run(['/bin/sh', '-c', local, 'ab', arg], cwd=directory, capture_output=True)
        assert attempt.returncode == (2 if arg == 'typo' else 0)
        if arg.startswith("w"):
            assert b"new WindowServer within 300 s" in attempt.stdout
            assert b"sudo /bin/launchctl kickstart -kp system/com.apple.WindowServer" in attempt.stdout
            assert b"Save all work" in attempt.stdout
        elif arg != 'typo':
            assert b"kickstart" not in attempt.stdout
            assert (b'30 s' if arg in ('s','g','u','t','ut') else b'300 s') in attempt.stdout
        assert target.read_text() == expected + '\n' and target.stat().st_mode & 0o777 == 0o644
        assert not list(directory.glob('route.*'))
    subprocess.run(['/bin/sh', '-c', local, 'ab', 'a'], check=True, capture_output=True)
    assert not target.exists()
    assert (directory/'invocations').read_text().splitlines() == ['print system/com.apple.WindowServer']*7
    ps.write_text('#!/bin/sh\necho /some/other/daemon\n')
    mismatch = subprocess.run(['/bin/sh','-c',local,'ab','wbcm'],cwd=directory,capture_output=True,check=True)
    assert b'kickstart' not in mismatch.stdout and b'Log out' in mismatch.stdout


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
                assert len(owner.call_args_list) == 5
                assert all(call.args[1:] == (0, 0) for call in owner.call_args_list)
        finally:
            os.chdir(previous)
    print('PASS: scratch and copied Data, launchd ownership, unrelated jobs, invalid policy and route A/B')
