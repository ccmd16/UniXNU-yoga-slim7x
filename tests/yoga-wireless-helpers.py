#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the real addon and trust verification with synthetic signed-file identities."""
import argparse
from contextlib import redirect_stdout
from io import StringIO
import os
from pathlib import Path
import plistlib
import runpy
import struct
import subprocess
import tempfile
from unittest.mock import patch
import zlib

ROOT = Path(__file__).resolve().parents[1]
builder = runpy.run_path(str(ROOT / 'tools/build-yoga-gpu-addon-ci.py'))
wpa = runpy.run_path(str(ROOT / 'package/yoga-wifi/supplicant.py'))
wifi, bt = wpa['WPA'], wpa['BT']


def rejected(fn, *args):
    try:
        fn(*args)
    except (ValueError, SystemExit):
        return
    raise AssertionError('accepted invalid input')


def entry(name, body):
    key = name.encode() + b'\0'
    data = zlib.compress(body)
    return (struct.pack('<IIQQ', len(key), 0o755, len(body), len(data)) +
            key + bytes(-len(key) % 8) + data + bytes(-len(data) % 8))


def bundle(modules):
    start = 4 + 4 * len(modules)
    result = struct.pack('<I', len(modules))
    for module in modules:
        result += struct.pack('<I', start)
        start += len(module)
    return result + b''.join(modules)


def module(hashes):
    return (struct.pack('<I16sI', 2, bytes(16), len(hashes)) +
            b''.join(bytes.fromhex(h) + bytes([2, 0, 0, 0]) for h in hashes))


def fixture_build(work):
    # Mock the SDK tools, not the file allowlist or the two signing passes.
    source = work / 'source'
    source.mkdir()
    (source / 'README').write_bytes(b'Redistribution and use\nFeatures\n--------\n')
    identities = {'wpa_supplicant': '22' * 20, 'yoga-bluetool': '33' * 20}
    signed = []
    def sdk(args, **kwargs):
        if args[0] == 'sh':
            out = args[2]
            out.mkdir()
            (out / 'yoga-bluetool').write_bytes(struct.pack('<4I', 0xfeedfacf, 0x0100000c, 2, 2) + b'b')
            for suffix in ('', '.start'):
                name = wpa['BT_LABEL'] + suffix + '.plist'
                (out / name).write_bytes((ROOT / 'package/yoga-wireless' / name).read_bytes())
        elif args[0] == 'codesign':
            assert args[args.index('--pagesize')+1] == '4096'
            signed.append(args[-1].name)
        elif args[0] == 'xcrun':
            assert args[1] == 'lipo' and args[-1] in ('arm64', 'arm64e')
        elif args[0] == 'plutil':
            assert plistlib.loads(args[-1].read_bytes())['Label'] == wpa['LABEL']
        else:
            assert 'wpa_supplicant' in args and kwargs['cwd'] == source
            kwargs['stdout'].write('driver_sheng.o nw_control_client.o nw_supplicant_frontend.o -DCONFIG_DRIVER_SHENG')
            (source / 'wpa_supplicant').write_bytes(struct.pack('<4I', 0xfeedfacf, 0x0100000c, 0, 2) + b'w')
        return subprocess.CompletedProcess(args, 0)
    build = wpa['build']
    with patch.dict(build.__globals__, stage=lambda *_: source), \
            patch.object(subprocess, 'check_output', side_effect=['test.sdk', 'clang']), \
            patch.object(subprocess, 'run', side_effect=sdk):
        files, expected = build(work, work, lambda path: identities[path.name])
    assert signed == list(identities)
    assert set(files) == {wifi, bt, wpa['BT_JOB'], wpa['BT_SERVICE'], wpa['CONFIG'], wpa['JOB'], wpa['NOTICE']}
    assert files[wpa['CONFIG']] == (0o600, b'ap_scan=1\n')
    assert files[wpa['JOB']] == (0o644, wpa['job']())
    assert files[bt][0] == files[wifi][0] == 0o755
    path = wpa['BT_JOB']
    mode, starter = files[path]
    desc = plistlib.loads(starter)
    assert path == 'Library/LaunchDaemons/org.unixnu.yoga.bluetool.start.plist' and mode == 0o644
    assert desc['Label'] == 'org.unixnu.yoga.bluetool.start'
    assert desc['ProgramArguments'] == ['/private/var/ngpu/' + bt, '--start']
    assert desc['RunAtLoad'] and not desc.get('KeepAlive') and 'MachServices' not in desc
    for bad in ({'MachServices': {'com.apple.BlueTool':True}}, {'KeepAlive':True},
                {'ProgramArguments':['/usr/sbin/BlueTool']}, {'Label':'com.apple.BlueTool'}):
        invalid = work / 'bad-launcher.plist'
        invalid.write_bytes(plistlib.dumps({**desc, **bad}))
        rejected(lambda p: wpa['bt_job'](p, starter=True), invalid)
    mode, service = files[wpa['BT_SERVICE']]
    owner = plistlib.loads(service)
    assert mode == 0o644 and owner['Label'] == wpa['BT_LABEL']
    assert owner['ProgramArguments'] == ['/private/var/ngpu/' + bt]
    assert owner['KeepAlive'] and owner['RunAtLoad']
    assert owner['MachServices'] == {'com.apple.BlueTool': True}
    helper=(ROOT/'package/yoga-wireless/YogaBlueTool.c').read_text()
    assert wpa['BT_SERVICE'] == 'Library/UniXNUWireless/' + owner['Label'] + '.plist'
    assert path == 'Library/LaunchDaemons/' + desc['Label'] + '.plist'
    assert [p for p, (_, data) in files.items() if p.endswith('.plist') and
            'com.apple.BlueTool' in plistlib.loads(data).get('MachServices', {})] == [wpa['BT_SERVICE']]
    assert '"bootstrap", "system", BOARD_PLIST' in helper and '"/usr/sbin/BlueTool"' not in helper
    assert '#define BOARD_DIR "/Library/UniXNUWireless"' in helper
    assert '#define BOARD_PLIST BOARD_DIR "/' + owner['Label'] + '.plist"' in helper
    for bad in ({'MachServices': {}}, {'KeepAlive':False}, {'UserName':'nobody'},
                {'ProgramArguments':desc['ProgramArguments']}, {'Label':'com.apple.BlueTool'}):
        invalid.write_bytes(plistlib.dumps({**owner, **bad}))
        rejected(wpa['bt_job'], invalid)
    return files, expected


def exercise(work):
    plist = wpa['job']()
    job = plistlib.loads(plist)
    assert job['ProgramArguments'] == ['/' + wifi, '-Dsheng', '-ien0', '-c/' + wpa['CONFIG'], '-s', '-q']
    assert job['UserName'] == 'root' and job['RunAtLoad'] and job['KeepAlive']
    assert job['ThrottleInterval'] == 5 and job['ProcessType'] == 'Interactive' and job['Umask'] == 0o077
    assert 'MachServices' not in job and not job['Label'].startswith('com.apple.')
    assert wpa['JOB'] == 'Library/LaunchDaemons/' + job['Label'] + '.plist'
    assert bt == 'Wireless/BlueTool'
    xnu_patch=(ROOT/'patches/xnu/yoga-radio-firmware.patch').read_text()
    assert '"/usr/sbin"' not in xnu_patch
    flags = ' '.join(wpa['make_command'](work, 'test.sdk', 'clang'))
    assert flags.count('arm64-apple-macos15.0') == 2 and '-fuse-ld=lld' not in flags
    exe = struct.pack('<4I', 0xfeedfacf, 0x0100000c, 0, 2)
    gpu = entry('GPUBundles/NativeAdrenoMetal.bundle/Contents/MacOS/NativeAdrenoMetal', exe + b'g')
    original = struct.pack('<8sIIQ', b'NGPUADD2', 1, 0, 24 + len(gpu)) + gpu
    addon = work / 'addon'
    addon.write_bytes(original)
    files, expected = fixture_build(work)
    package = builder['package_helpers']
    extract = builder['extract_addon_cdhashes']
    with patch.dict(os.environ, {}, clear=True):
        assert package(addon) == ({}, {}) and addon.read_bytes() == original
        os.environ['YOGA_WLAN_SRC'] = str(work)
        rejected(package, addon)
        os.environ['YOGA_SQLSEC_ROOT'] = str(work)
        with patch.object(runpy, 'run_path', return_value={'build': lambda *args: (files, expected)}):
            assert package(addon) == (files, expected)
    data = addon.read_bytes()
    assert struct.unpack_from('<8sIIQ', data) == (b'NGPUADD2', 8, 0, len(data))
    assert data[24:len(original)] == gpu
    assert b'com.apple.BlueTool' not in data and b'YogaFW/' not in data
    def verify(path):
        return {b'g': '11' * 20, b'w': expected[wifi], b'b': expected[bt]}[path.read_bytes()[-1:]]
    with patch.dict(extract.__globals__, verified_cdhash=verify), redirect_stdout(StringIO()):
        hashes = extract(addon, files, expected)
        assert hashes == ['11' * 20, '22' * 20, '33' * 20]
        rejected(extract, addon, files, {**expected, wifi: '00' * 20})
        rejected(extract, addon, {**files, wpa['CONFIG']: (0o644, b'ap_scan=1\n')}, expected)
        rejected(extract, addon, files, {wifi: expected[wifi]})
        builder['append_helpers'](addon, {bt: files[bt]})
        rejected(extract, addon, files, expected)
        addon.write_bytes(data.replace(b'NativeAdrenoMetal.bundle', b'AbsentAdrenoMetal.bundle'))
        rejected(extract, addon, files, expected)
    for path in ('Library/../target', 'YogaFW/amss.bin', '/Library/test', 'Wireless/a\0b'):
        rejected(builder['append_helpers'], addon, {path: (0o644, b'test')})
    original_modules = [module([str(i) * 40]) for i in range(4, 7)]
    base = bundle(original_modules)
    verify_extension = builder['verify_extension']
    extended = bundle(original_modules + [module(hashes)])
    verify_extension(base, extended, hashes)
    rejected(verify_extension, base, extended, hashes[:2])
    rejected(verify_extension, base, bundle(original_modules[::-1] + [module(hashes)]), hashes)
    rejected(verify_extension, base, bundle(original_modules + [module(hashes[::-1])]), hashes)
    rejected(verify_extension, base, base, hashes)
    print('PASS Yoga wireless helper paths, signed-file readback and four-module TrustCache membership')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stage', nargs=2, type=Path, metavar=('SQLSEC', 'ATH12K'))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exercise(Path(tmp))
    if args.stage:
        with tempfile.TemporaryDirectory() as tmp:
            supplicant = wpa['stage'](*args.stage, Path(tmp))
            assert 'CONFIG_DRIVER_SHENG=y' in (supplicant / '.config').read_text()
            assert (supplicant.parent / 'src/drivers/driver_sheng.c').is_file()
            print('PASS pinned WPA 2.12 release, source identity, driver_sheng and native control adapter')
