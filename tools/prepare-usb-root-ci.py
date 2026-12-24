#!/usr/bin/env python3
"""Prepare verified policy inputs from the pinned IPSW on the macOS runner."""
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import struct
import shutil
import subprocess
import sys
import tomllib


# IM4P SHA-256 pins for the k114cap Erase identity of 26C5035r, checked
# against the SHA-384 entries in the original BuildManifest. Static goes first.
TRUST_INPUTS = (
    ('StaticTrustCache', '6bc49e0dffade1c61401fd3e087636627f1ae7eca26df9b8890b1cb78ffb2963'),
    ('Cryptex1,SystemTrustCache', '613d7972025f35c9b22993032fb4643fc7d9df9253778d6cd0734af9a19dff99'),
    ('Cryptex1,AppTrustCache', 'ec5028bf90a6341a267f37356573a007fdbb9b5a2574eb9eae019715b589523c'),
)


def fetch(component):
    output = subprocess.check_output(['./unixnu', 'ipsw', 'fetch', component], text=True)
    return Path(output.strip().splitlines()[-1]).resolve()


def prepare_trust(work):
    inputs = []
    for component, expected in TRUST_INPUTS:
        path = fetch(component)
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            raise ValueError(f'{component}: unexpected 26C5035r trust cache')
        inputs.append(path)
    subprocess.run([sys.executable, 'scripts/bundle-ipsw-trust.py',
                    work / 'yoga.trustcache', *inputs], check=True)


def cache_index(bundle):
    # The pinned framework packs three exact v2 modules, each containing
    # 24-byte records starting with the 20-byte CodeDirectory hash.
    count, *starts = struct.unpack_from('<4I', bundle)
    if count != 3 or starts[0] != 16:
        raise ValueError('invalid TrustCache module directory')
    result = {}
    for name, start, end in zip(('Static', 'System', 'App'), starts, starts[1:] + [len(bundle)]):
        version, entries = struct.unpack_from('<I16xI', bundle, start)
        if version != 2 or not entries or start + 24 * (1 + entries) != end:
            raise ValueError('invalid TrustCache module ' + name)
        for pos in range(start + 24, end, 24):
            result[bundle[pos:pos + 20].hex()] = name
    return result


def signature_cache(component, index):
    for arch in ('arm64e', 'arm64'):
        info = subprocess.run(['/usr/bin/codesign', '--display', '--verbose=4', '--arch', arch,
                               component], capture_output=True, text=True)
        match = re.search(r'^CDHash=([a-fA-F0-9]{40})$', info.stderr, re.MULTILINE)
        if not info.returncode and match:
            return arch, index.get(match[1].lower())
    return 'unknown', None


def audit_boot_signatures(system, index, stock_hid=None, system_pin=None, stock_pointer=None):
    # Use the framework's read-only attachment. Never follow an absolute
    # image symlink into the host filesystem, or execute guest programs.
    mount = runpy.run_path('scripts/make-macos-data-seed.py')['os_mount']
    paths = ('sbin/launchd', 'sbin/mount', 'usr/lib/dyld',
             'System/Library/Filesystems/apfs.fs/Contents/Resources/apfs_boot_util',
             'System/Library/CoreServices/loginwindow.app/Contents/MacOS/loginwindow',
             'System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/WindowServer')
    with mount(system) as root:
        root = root.resolve()
        for rel in paths:
            component = (root / rel).resolve()
            if not component.is_relative_to(root) or not component.is_file():
                if rel == 'sbin/launchd':
                    raise ValueError('missing launchd on verified OS image')
                print('Yoga signature: not in base image', rel)
                continue
            arch, cache = signature_cache(component, index)
            print('Yoga signature membership:', rel, arch, cache or 'no match')
            result = subprocess.run(['/usr/bin/codesign', '--verify', '--strict',
                                     '--all-architectures', component], capture_output=True, text=True)
            print('Yoga signature:', rel, 'codesign rc', result.returncode, result.stderr.strip()[:256])
            if result.returncode:
                if (rel.endswith('/loginwindow') and
                        'resource envelope is obsolete (custom omit rules)' in result.stderr):
                    # Report both results for this stock OS bundle. Never re-sign
                    # or relax guest policy, even on a host-only strict warning.
                    baseline = subprocess.run(['/usr/bin/codesign', '--verify', '--all-architectures',
                                               component], capture_output=True, text=True)
                    print('Yoga signature: loginwindow standard verification rc', baseline.returncode,
                          baseline.stderr.strip()[:256])
                    legacy = 'resource envelope is obsolete (custom omit rules)'
                    if cache and (not baseline.returncode or legacy in baseline.stderr):
                        print('::warning::loginwindow bundle resource policy unresolved. '
                              'Pinned OS digest and original TrustCache CDHash matched. '
                              'Runtime launch is unverified.')
                        continue
                raise ValueError('signature verification failed for ' + rel)

        if stock_hid or stock_pointer:
            inspect = runpy.run_path(str(Path(__file__).resolve().with_name("inspect-yoga-stock-hid.py")))
            for output, mouse in ((stock_hid,False),(stock_pointer,True)):
                if output:
                    proof = inspect["receipt_for_root"](root,system_pin,legacy_pointer=mouse)
                    output.write_text(json.dumps(proof,indent=2,default=lambda _: "<data>")+"\n")


def yoga_seed_builder():
    """Prepare first-install policy and the paired desktop's disposable RAM Data."""
    source = Path('scripts/make-macos-data-seed.py')
    script = source.read_text()
    helper = """
def yoga_seed_policy(volume, verify, desktop):
    path = volume / 'private/var/db/com.apple.xpc.launchd/disabled.plist'
    # Same first-install layout as sheng 00ba909 BootWatchdogPolicy.c.
    # Leave watchdogd to the OS now that a status provider exists.
    marker = path.with_name('disabled.migrated')
    for parent in path.relative_to(volume).parents:
        if (volume / parent).is_symlink():
            raise SystemExit('Unexpected Data policy directory symlink')
    helpers = {volume / 'private/var/ab': YOGA_ROUTE_SCRIPT,
               volume / 'private/var/diag': YOGA_DIAG_SCRIPT} if desktop else {}
    for item in (path, marker, *helpers):
        if item.is_symlink() or (item.exists() and (not item.is_file() or item.stat().st_nlink != 1)):
            raise SystemExit('Unexpected Data policy target')
    if marker.exists() and marker.stat().st_size:
        raise SystemExit('Unexpected nonempty launchd migration marker')
    policy = plistlib.loads(path.read_bytes()) if path.exists() else {}
    if not isinstance(policy, dict):
        raise SystemExit('Expected a launchd disabled dictionary')
    # Runtime launchctl state disappears on every RAM boot. Select the
    # board before system launchd can publish the stock Mach service.
    board = {'com.apple.BlueTool': True, 'org.unixnu.yoga.bluetool': False,
             'org.unixnu.yoga.bluetool.start': False} if desktop else {}
    if not verify:
        policy.pop('com.apple.watchdogd', None)
        policy.update(board)
        for item, contents in helpers.items():
            write_root(item, contents, 0o755)
        write_root(path, plistlib.dumps(policy, fmt=plistlib.FMT_XML), 0o644)
        if not marker.exists():
            write_root(marker, b'', 0o644)
    for item in (path, marker):
        if not item.is_file():
            raise SystemExit('Missing launchd policy file: ' + item.name)
        info = item.stat()
        if info.st_uid or info.st_gid or info.st_mode & 0o7777 != 0o644 or info.st_nlink != 1:
            raise SystemExit('Wrong launchd policy metadata: ' + item.name)
    actual = plistlib.loads(path.read_bytes())
    if marker.stat().st_size or 'com.apple.watchdogd' in actual or any(
            actual.get(label) is not value for label, value in board.items()):
        raise SystemExit('Development launch policy readback failed')
    for item, contents in helpers.items():
        info = item.stat()
        if info.st_uid or info.st_gid or info.st_mode & 0o7777 != 0o755 or item.read_bytes() != contents:
            raise SystemExit('Desktop helper readback failed: ' + item.name)
    print('Yoga development Data: launch policy and migration marker checked', verify)
"""
    for name in ('route', 'diag'):
        script_bytes = Path(__file__).with_name(f'yoga-{name}.sh').read_text(encoding='utf-8').encode()
        helper = helper.replace(f'YOGA_{name.upper()}_SCRIPT', repr(script_bytes))
    desktop = 'args.user and args.skip_setup and args.auto_login'
    for volume, indent, verify in [('scratch', 12, False), ('mount', 16, True)]:
        anchor = ' ' * indent + f'remove_volume_logs({volume})'
        if script.count(anchor) != 1:
            raise SystemExit('Unexpected seed builder layout')
        script = script.replace(anchor, ' ' * indent + f'yoga_seed_policy({volume}, {verify}, {desktop})\n' + anchor)
    anchor = f'                yoga_seed_policy(mount, True, {desktop})'
    proof = """
                if args.user and args.skip_setup and args.auto_login:
                    name, pwd = args.user.split(':', 1)
                    user = mount / DSLOCAL / 'users' / (name + '.plist')
                    record = plistlib.loads(user.read_bytes())
                    if (record['uid'] != ['501'] or record['name'] != [name] or
                        not (mount / 'private/var/db/.AppleSetupDone').is_file() or
                        not (mount / 'Users' / name / '.skipbuddy').is_file() or
                        not (mount / SETUP_SKIP).is_file() or
                        plistlib.loads((mount / LOGINWINDOW_PREFS).read_bytes()).get('autoLoginUser') != name or
                        (mount / KCPASSWORD).read_bytes() != kcpassword(pwd)):
                        raise SystemExit('Test Data readback failed')
                    print('Verified UniXNU temporary Data user, home and login configuration')
"""
    if script.count(anchor) != 1:
        raise SystemExit('Expected copied Data verification hook')
    script = script.replace(anchor, anchor + proof)
    anchor = 'def write_root('
    if script.count(anchor) != 1:
        raise SystemExit('Unexpected seed writer layout')
    target = source.with_name('make-yoga-data-seed.py')
    script = script.replace(anchor, helper + '\n' + anchor)
    compile(script, str(target), 'exec')
    target.write_text(script)
    return str(target)


NATIVE_LINK_REF = "refs/heads/feat/yoga83ed-tlmm-dpu-smmu"


def driver_link_scope(env):
    if env.get("YOGA_NATIVE_LINK_ONLY") != "true":
        return False
    if (env.get("GITHUB_REF") != NATIVE_LINK_REF or env.get("GITHUB_ACTIONS") != "true" or
            env.get("GITHUB_EVENT_NAME") != "workflow_dispatch" or
            env.get("YOGA_KEYBOARD_OWNED_LINK") != "true" or env.get("YOGA_KEYBOARD_SOURCE_AUDIT") != "true" or
            env.get("YOGA_VERIFY_STOCK_HID") != "1" or not re.fullmatch(r"[0-9a-f]{40}", env.get("GITHUB_SHA", "")) or
            env["GITHUB_SHA"] == "0"*40):
        raise ValueError("Expected a paired manual driver-only build")
    return True


def stock_hid_scan_scope(env):
    inspect_hid = env.get("YOGA_VERIFY_STOCK_HID") == "1"
    inspect_pointer = env.get("YOGA_VERIFY_STOCK_LEGACY_POINTER") == "1"
    ref = env.get("GITHUB_REF") if env.get("GITHUB_ACTIONS") == "true" else None
    pointer_lane = ref == "refs/heads/lab/yoga-shared-legacy-pointer"
    if inspect_pointer and not pointer_lane:
        raise ValueError("stock pointer evidence is only generated in the isolated pointer CI branch")
    if inspect_hid and ref not in ("refs/heads/lab/yoga-native-keyboard-source", NATIVE_LINK_REF) and not (pointer_lane and inspect_pointer):
        raise ValueError("stock HID evidence is only generated in an isolated HID CI branch")
    return inspect_hid, inspect_pointer


def collect_pointer_stock_only(work):
    """Fetch only the exact OS component. Never build kernels, policy or Data here."""
    inspect_hid, inspect_pointer = stock_hid_scan_scope(os.environ)
    if not inspect_pointer:
        raise ValueError("stock-only pointer scan requires the isolated CI pointer flag")
    sys.path.insert(0, str(Path.cwd() / 'scripts'))
    from unixnu.ipsw import decrypt_aea

    image=fetch("OS")
    if image.suffix==".aea":
        image=decrypt_aea(image)
    core=Path.cwd()
    system_pin=tomllib.loads((core/"profiles/os/macos-27.3-26C5035r/profile.toml").read_text())["root"]["os_image_sha256"]
    with image.open("rb") as stream:
        actual=hashlib.file_digest(stream,"sha256").hexdigest()
    if actual!=system_pin:
        raise ValueError("OS: IPSW image digest differs from the pinned Yoga profile")

    inspect=runpy.run_path(str(Path(__file__).resolve().with_name("inspect-yoga-stock-hid.py")))
    work.mkdir(exist_ok=False,parents=True)
    with inspect["read_only_os_mount"](image) as root:
        receipt=inspect["receipt_for_root"](root.resolve(),system_pin,legacy_pointer=True)
        (work/"yoga-stock-legacy-pointer.json").write_text(json.dumps(receipt,indent=2,default=lambda _: "<data>")+"\n")
        if inspect_hid:
            receipt=inspect["receipt_for_root"](root.resolve(),system_pin)
            (work/"yoga-stock-hid.json").write_text(json.dumps(receipt,indent=2,default=lambda _: "<data>")+"\n")


def main(tree, work, *, policies_only=False):
    if driver_link_scope(os.environ) and not policies_only:
        raise ValueError("A driver-only build cannot create Data")
    inspect_hid, inspect_pointer = stock_hid_scan_scope(os.environ)
    sys.path.insert(0, str(Path.cwd() / 'scripts'))
    from unixnu.ipsw import decrypt_aea

    with Path('profiles/os/macos-27.3-26C5035r/profile.toml').open('rb') as profile:
        pins = tomllib.load(profile)['root']
    prepare_trust(work)
    windows = []
    for name, component in (('OS', 'OS'), ('SystemOS', 'Cryptex1,SystemOS'), ('App', 'Cryptex1,AppOS')):
        image = fetch(component)
        if image.suffix == '.aea':
            image = decrypt_aea(image)
        with image.open('rb') as data:
            sha256 = hashlib.file_digest(data, 'sha256').hexdigest()
        key = name.lower()
        if sha256 != pins[f'{key}_image_sha256']:
            raise ValueError(f'{name}: IPSW image digest differs from the pinned Yoga profile')
        windows += ['--window', f'{name}={image}:{pins[f"{key}_volume_uuid"]}']
        if name == 'OS':
            system = image

    audit_boot_signatures(system, cache_index((work / 'yoga.trustcache').read_bytes()),
                          work/"yoga-stock-hid.json" if inspect_hid else None,pins["os_image_sha256"],
                          work/"yoga-stock-legacy-pointer.json" if inspect_pointer else None)
    policies = work / 'yoga-root-policies'
    subprocess.run([sys.executable, str(tree / 'scripts/make-root-policies.py'), '--tree', str(tree),
                    '--output', str(policies), *windows], check=True)
    for name in ('OS', 'SystemOS', 'App'):
        manifest = tree / f'build/verified-root-{name}/manifest.bin'
        shutil.copyfile(manifest, policies / name / manifest.name)

    if not policies_only:
        cmd = ['sudo', '-n', sys.executable, yoga_seed_builder(), str(system),
               str(work / 'yoga-data.dbr'), '--gib', '64',
               '--volume-uuid', 'D6B9737F-DDF2-4D54-B58C-0C465914AA11']
        account = None
        if os.environ.get('GITHUB_REF') == NATIVE_LINK_REF:
            if os.environ.get('GITHUB_ACTIONS') != 'true' or not inspect_hid:
                raise SystemExit('Test login requires paired Actions build')
            # Disposable RAM Data only. Use the pinned upstream account API.
            cmd.extend(['--skip-setup', '--user-stdin', '--auto-login'])
            # Public test default for the throwaway desktop, never a personal
            # credential. Keep it off the command line and out of build logs.
            account = json.dumps(dict(name='yogatest', password='666666')).encode()
        subprocess.run(cmd, input=account, check=True)


if __name__ == '__main__':
    argv=sys.argv[1:]
    if len(argv)==2 and argv[0]=="--stock-pointer-only":
        collect_pointer_stock_only(Path(argv[1]).resolve())
    elif len(argv)==3 and argv[0]=="--driver-link-inputs":
        if not driver_link_scope(os.environ):
            raise SystemExit("Driver inputs require the exact isolated build")
        main(*(Path(path).resolve() for path in argv[1:]),policies_only=True)
    elif len(argv)==3 and argv[0]=="--policies-only":
        stock_hid_scan_scope({**os.environ,"YOGA_VERIFY_STOCK_LEGACY_POINTER":"1"})
        main(*(Path(path).resolve() for path in argv[1:]),policies_only=True)
    elif len(argv)==2:
        main(*(Path(path).resolve() for path in argv))
    else:
        raise SystemExit("usage: prepare-usb-root-ci.py [--policies-only] <tree> <work> | --stock-pointer-only <new-work>")
