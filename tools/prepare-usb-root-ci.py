#!/usr/bin/env python3
"""Prepare verified policy inputs from the pinned IPSW on the macOS runner."""
import hashlib
from pathlib import Path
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


def main(tree, work):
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

    policies = work / 'yoga-root-policies'
    subprocess.run([sys.executable, str(tree / 'scripts/make-root-policies.py'), '--tree', str(tree),
                    '--output', str(policies), *windows], check=True)
    for name in ('OS', 'SystemOS', 'App'):
        manifest = tree / f'build/verified-root-{name}/manifest.bin'
        shutil.copyfile(manifest, policies / name / manifest.name)

    subprocess.run(['sudo', sys.executable, 'scripts/make-macos-data-seed.py', str(system),
                    str(work / 'yoga-data.dbr'), '--gib', '64',
                    '--volume-uuid', 'D6B9737F-DDF2-4D54-B58C-0C465914AA11'], check=True)


if __name__ == '__main__':
    main(*(Path(path).resolve() for path in sys.argv[1:]))
