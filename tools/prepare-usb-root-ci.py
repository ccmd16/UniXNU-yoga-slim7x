#!/usr/bin/env python3
"""Prepare verified policy inputs from the pinned IPSW on the macOS runner."""
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
import tomllib


def main(tree, work):
    sys.path.insert(0, str(Path.cwd() / 'scripts'))
    from unixnu.ipsw import decrypt_aea

    with Path('profiles/os/macos-27.3-26C5035r/profile.toml').open('rb') as profile:
        pins = tomllib.load(profile)['root']
    windows = []
    for name, component in (('OS', 'OS'), ('SystemOS', 'Cryptex1,SystemOS'), ('App', 'Cryptex1,AppOS')):
        fetched = subprocess.check_output(['./unixnu', 'ipsw', 'fetch', component], text=True)
        image = Path(fetched.strip().splitlines()[-1]).resolve()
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
