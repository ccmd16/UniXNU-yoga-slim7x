#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build only the user-space components for the Yoga macOS addon.

Use Ath12kWifi's original release preparation and driver_sheng, with the en0
contract in sqlsec c0d3d987 tools/stage5-wifi/build-supplicant-macos.sh.
Neither the upstream installer nor the Apple BlueTool job is deployed.
"""
import hashlib
import json
from pathlib import Path
import plistlib
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile

LABEL = 'org.unixnu.yoga.wifi'
DIRECTORY = 'Library/UniXNUWireless'
WPA = DIRECTORY + '/yoga-wpa_supplicant'
CONFIG = DIRECTORY + '/yoga-wpa.conf'
NOTICE = DIRECTORY + '/wpa_supplicant.LICENSE'
JOB = 'Library/LaunchDaemons/' + LABEL + '.plist'
BT = 'Wireless/BlueTool'
BT_LABEL = 'org.unixnu.yoga.bluetool'
# Reuse the old filename in LaunchDaemons, so Data never has two starters.
BT_JOB = 'Library/LaunchDaemons/' + BT_LABEL + '.plist'
BT_SERVICE = DIRECTORY + '/' + BT_LABEL + '.plist'
SOURCE_SHA = '08e23937e16d0155e55cab2b51f51fbe10d80a1aa91c4e15442645059b737ef6'


def job():
    # The privileged kernel control socket can appear after launchd starts.
    # driver_sheng ends its event loop on transport loss. A clean exit also
    # needs a fresh session. Reattaching while off does not request power.
    return plistlib.dumps(dict(
        Label=LABEL, ProgramArguments=['/' + WPA, '-Dsheng', '-ien0', '-c/' + CONFIG, '-s', '-q'],
        RunAtLoad=True, KeepAlive=True, ThrottleInterval=5,
        UserName='root', Umask=0o077, ProcessType='Interactive',
    ))


def bt_job(path, *, starter=False):
    # Only the starter goes in the automatic launchd search path. Bootstrap
    # the signed implementation after H4, with exclusive Mach service ownership.
    data = path.read_bytes()
    expected = dict(Label=BT_LABEL, ProgramArguments=['/private/var/ngpu/' + BT],
                    RunAtLoad=True, UserName='root', ProcessType='Background', Umask=0o077)
    if starter:
        expected['Label'] += '.start'
        expected['ProgramArguments'].append('--start')
    else:
        expected.update(KeepAlive=True, ThrottleInterval=15, EnableTransactions=True,
                        EnablePressuredExit=False, MachServices={'com.apple.BlueTool': True})
    if plistlib.loads(data) != expected:
        raise ValueError('Unexpected Yoga Bluetooth job contract')
    return data


def check(path, expected):
    if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
        raise ValueError(f'Unexpected pinned Wi-Fi source: {path.name}')


def stage(sql, src, work):
    check(sql / 'tools/stage5-wifi/build-supplicant-macos.sh',
          '90d4eff3c039c20ab6587fecc1d5a2e6f61b9cd7811ed5a54718be79a5b66283')
    check(src / 'tools/prepare-supplicant.py',
          '8451babb75f3856c41ab677db77a3b52e4e5d22502454672fc7d49c817e188f6')
    check(src / 'userspace/supplicant.config',
          '8dedc9c1edbb077c1a8bab8718d9a713abd127589b2b64c42bc3c2602ee4dd90')
    check(src / 'deps/wpa_supplicant-2.12.tar.gz', SOURCE_SHA)
    # Private writable staging, no stale objects or executable from kernel CI.
    for part in ('include', 'userspace'):
        shutil.copytree(src / part, work / part)
    for part in ('tools/prepare-supplicant.py', 'tools/fetch-sources.py',
                 'tools/source-lock.json', 'src/nw_control_wire.c'):
        (work / part).parent.mkdir(exist_ok=True)
        shutil.copyfile(src / part, work / part)
    (work / 'deps').symlink_to((src / 'deps').resolve(strict=True), target_is_directory=True)
    subprocess.run([sys.executable, work / 'tools/prepare-supplicant.py'], check=True)
    base = work / 'out/wpa-src'
    identity = json.loads((base / 'native-adapter.json').read_text())
    if identity['archive_sha256'] != SOURCE_SHA or identity['authentication_algorithms_modified'] is not False:
        raise ValueError('Unexpected supplicant release or adapter')
    return base / 'wpa_supplicant'


def make_command(work, sdk, cc):
    target = ['-target', 'arm64-apple-macos15.0', '-isysroot', str(sdk)]
    flags = [*target, '-O2', '-Wall', '-MMD', '-Werror=implicit-function-declaration',
             '-fstack-protector-strong', *['-I' + str(work / name) for name in
             ('include', 'userspace', 'out/wpa-src/wpa_supplicant')]]
    return [shutil.which('gmake') or 'make', '-j6', 'wpa_supplicant', 'V=1',
            f'CC={shlex.quote(cc)}', f'BUILDDIR={work / "obj"}',
            'EXTRA_CFLAGS=' + shlex.join(flags), 'LDFLAGS=' + shlex.join(target)]


def signed(path, arch, identifier, verify):
    subprocess.run(['xcrun', 'lipo', path, '-verify_arch', arch], check=True)
    subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', '4096',
                    '--digest-algorithm', 'sha256', '--identifier', identifier, path], check=True)
    cdhash = verify(path)
    body = path.read_bytes()
    magic, cpu, subtype, kind = struct.unpack_from('<4I', body)
    if (magic, cpu, subtype & 255, kind) != (0xfeedfacf, 0x0100000c, 2 if arch == 'arm64e' else 0, 2):
        raise ValueError(f'Expected a thin {arch} Mach-O executable: {path.name}')
    return body, cdhash


def build(sql, src, verify):
    with tempfile.TemporaryDirectory(prefix='yoga-wpa-') as temp:
        work = Path(temp)
        wpa = stage(sql, src, work)
        sdk = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
        cc = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--find', 'clang'], text=True).strip()
        cmd = make_command(work, sdk, cc)
        with (work / 'build.log').open('w') as log:
            result = subprocess.run(cmd, cwd=wpa, stdout=log, stderr=subprocess.STDOUT)
        report = (work / 'build.log').read_text(errors='replace')
        if result.returncode:
            raise SystemExit('Wi-Fi supplicant build failed\n' + report[-8000:])
        if not all(item in report for item in ('driver_sheng.o', 'nw_control_client.o',
                                               'nw_supplicant_frontend.o', '-DCONFIG_DRIVER_SHENG')):
            raise ValueError('Supplicant build did not include the native station backend')
        wifi, wifi_hash = signed(wpa / 'wpa_supplicant', 'arm64', LABEL, verify)
        notice, separator, _ = (wpa / 'README').read_bytes().partition(b'\nFeatures\n--------')
        if not separator or b'Redistribution and use' not in notice:
            raise ValueError('Missing wpa_supplicant distribution notice')
        bt_dir = work / 'bluetooth'
        bt_script = Path(__file__).resolve().parents[1] / 'yoga-wireless/build-bluetool.sh'
        subprocess.run(['sh', bt_script, bt_dir], check=True)
        bt, bt_hash = signed(bt_dir / 'yoga-bluetool', 'arm64e', BT_LABEL, verify)
        service = bt_job(bt_dir / (BT_LABEL + '.plist'))
        launcher = bt_job(bt_dir / (BT_LABEL + '.start.plist'), starter=True)
        plist = job()
        (work / 'job.plist').write_bytes(plist)
        subprocess.run(['plutil', '-lint', work / 'job.plist'], check=True)
        # Explicit files only. No recursive staging of credentials, firmware,
        # temporary build logs, installers or system files.
        return {WPA: (0o755, wifi), CONFIG: (0o600, b'ap_scan=1\n'),
                NOTICE: (0o644, notice), JOB: (0o644, plist), BT: (0o755, bt),
                BT_SERVICE: (0o644, service), BT_JOB: (0o644, launcher)}, {
                    WPA: wifi_hash, BT: bt_hash}
