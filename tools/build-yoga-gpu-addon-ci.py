#!/usr/bin/env python3
"""Build macOS 27.3 Turnip + Rust metal2vulkan + NativeAdrenoMetal.bundle + NGPUADD2 gpuaddon + 4-module TrustCache."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zlib

# Exact, unchanged Static + System + App 3-module TrustCache bundle from 26C5035r Erase identity.
BASE_TRUST_SHA256 = '002db2e6ee9000c891bad43247bfa9c55ad6d3b2ee62e6c0b9e1965e78926da6'


def run(*cmd, **kwargs):
    print('+', ' '.join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], check=True, **kwargs)


def checkout(path: Path, pin: dict) -> bool:
    if not path.exists():
        path.mkdir(parents=True, exist_ok=True)
        run('git', 'init', '-q', path)
        run('git', '-C', path, 'fetch', '--depth=1', pin.get('mirror', pin['repository']), pin['commit'])
        run('git', '-C', path, 'checkout', '--detach', 'FETCH_HEAD')
        return True
    rev = subprocess.check_output(['git', '-C', str(path), 'rev-parse', 'HEAD'], text=True).strip()
    if rev != pin['commit']:
        raise SystemExit(f'{path}: revision {rev} differs from pin {pin["commit"]}')
    return False


def verified_cdhash(path: Path) -> str:
    run('codesign', '--verify', '--strict', path)
    detail = subprocess.run(['codesign', '--display', '--verbose=4', str(path)],
                            check=True, capture_output=True, text=True).stderr
    if not re.search(r'^Page size=4096$', detail, re.M):
        raise SystemExit(f'{path}: expected 4 KiB code-signing page size')
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit(f'{path}: missing CDHash')
    return match[1]


def extract_addon_cdhashes(addon_path: Path) -> list[str]:
    data = addon_path.read_bytes()
    if len(data) < 24 or data[:8] != b'NGPUADD2' or struct.unpack_from('<Q', data, 16)[0] != len(data):
        raise SystemExit('Invalid NGPUADD2 GPU addon header')
    count = struct.unpack_from('<I', data, 8)[0]
    at = 24
    executables = []
    with tempfile.TemporaryDirectory(prefix='yoga-addon-verify-') as td:
        work = Path(td)
        for _ in range(count):
            name_len, mode, size, packed = struct.unpack_from('<IIQQ', data, at)
            at += 24
            name = data[at:at + name_len - 1].decode()
            if not 1 < name_len <= 160 or name.startswith('/') or '..' in Path(name).parts:
                raise SystemExit(f'Invalid addon entry path: {name!r}')
            at += (name_len + 7) & ~7
            body = zlib.decompress(data[at:at + packed])
            at += (packed + 7) & ~7
            if len(body) != size:
                raise SystemExit(f'Invalid decompressed size for {name}')
            out = work / name
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_bytes(body)
            out.chmod(mode & 0o777)
            if body[:4] in (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe'):
                executables.append((name, out))
        if at != len(data) or not executables:
            raise SystemExit('Invalid NGPUADD2 length or no Mach-O executables found')
        hashes = []
        for name, exe in executables:
            cdhash = verified_cdhash(exe)
            print(f'Addon Mach-O verified: {name} CDHash={cdhash}', flush=True)
            hashes.append(cdhash)
    return sorted(set(hashes))


def verify_trust_bundle(data: bytes, expected_modules: int) -> None:
    """Mirror DarwinBoot ValidTrustCaches structural validation."""
    count = struct.unpack_from('<I', data, 0)[0]
    if count != expected_modules or not 0 < count <= 128:
        raise SystemExit(f'Unexpected TrustCache module count: {count} (expected {expected_modules})')
    starts = list(struct.unpack_from(f'<{count}I', data, 4))
    for index, start in enumerate(starts):
        end = starts[index + 1] if index + 1 < count else len(data)
        if start < 4 + 4 * count or (start & 3) or end > len(data) or end - start < 24:
            raise SystemExit(f'Invalid TrustCache module {index} bounds')
        if struct.unpack_from('<I', data, start)[0] != 2:
            raise SystemExit(f'Invalid TrustCache module {index} version')
        entries = struct.unpack_from('<I', data, start + 20)[0]
        if end - start != 24 + entries * 24:
            raise SystemExit(f'Invalid TrustCache module {index} entry count {entries}')
        for entry in range(entries):
            at = start + 24 + entry * 24
            if not 1 <= data[at + 20] <= 4:
                raise SystemExit(f'Invalid hash type in module {index} entry {entry}')
            if entry and data[at - 24:at - 4] >= data[at:at + 20]:
                raise SystemExit(f'Unsorted CDHashes in module {index} entry {entry}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', required=True, type=Path, help='Resolved UniXNU tree directory')
    parser.add_argument('--base-trust', required=True, type=Path, help='Verified 3-module 26C5035r trustcache')
    parser.add_argument('--gpu-addon', required=True, type=Path, help='Output NGPUADD2 gpuaddon path')
    parser.add_argument('--out-trust', required=True, type=Path, help='Output 4-module extended trustcache path')
    args = parser.parse_args()

    tree = args.tree.resolve()
    base_trust_bytes = args.base_trust.read_bytes()
    if hashlib.sha256(base_trust_bytes).hexdigest() != BASE_TRUST_SHA256:
        raise SystemExit('Base 26C5035r TrustCache digest mismatch')

    sys.path.insert(0, str(tree / 'scripts'))
    from mesa_patch_identity import validate_recorded_patches

    translator = json.loads((tree / 'scripts/data/gpu-metal-vulkan-inputs.json').read_text())['translator']
    checkout(tree / '.cache/gpu-reference/metal2vulkan', translator)
    run(sys.executable, tree / 'scripts/build-adreno-metal-bridge.py', '--target', 'macos27', '--manifest-only')

    pins = json.loads((tree / 'scripts/data/adreno-compiler-inputs.json').read_text())
    mesa = tree / '.cache/mesa-work'
    fresh = checkout(mesa, pins['mesa'])
    if fresh:
        for patch in pins['patches']:
            run('git', '-C', mesa, 'apply', tree / patch)
    validate_recorded_patches(tree, mesa, pins)

    venv = tree / '.cache/mesa-venv'
    if not (venv / 'bin/python').is_file():
        run(sys.executable, '-m', 'venv', venv)
    run(venv / 'bin/python', '-m', 'pip', 'install', '-q', '-r', tree / 'scripts/requirements-adreno-compiler.txt')

    run(sys.executable, tree / 'scripts/build-turnip-darwin.py', '--target', 'macos27')
    # Upstream UniXNU#361: current Rust/LLVM emits outlined tail calls via x19-x28 (e.g. br x23).
    pac_rewrite = tree / 'scripts/rust-pac-rewrite.py'
    pac_text = pac_rewrite.read_text()
    old_rule = "if 'OUTLINED_FUNCTION_' in sym_name and 0 <= tracked <= 17:"
    new_rule = "if 'OUTLINED_FUNCTION_' in sym_name and 0 <= tracked <= 28:"
    if old_rule in pac_text:
        pac_rewrite.write_text(pac_text.replace(old_rule, new_rule, 1))
        print('Applied upstream UniXNU#361 outlined tail-call x0-x28 fix to rust-pac-rewrite.py', flush=True)
    run(sys.executable, tree / 'scripts/test-rust-pac-rewrite.py')
    # Surface the exact metal2vulkan floor refusal detail (after "contract: ") in 64-byte kernel diag buffer.
    plugin_mm = tree / 'drivers/AdrenoMetal/NativeAdrenoMetalPlugin.mm'
    plugin_text = plugin_mm.read_text()
    old_diag = 'snprintf(text, sizeof text, "PUB no device: %.40s", nmb_last_error());'
    new_diag = ('const char *err = nmb_last_error(); '
                'const char *detail = err ? strstr(err, "contract: ") : nullptr; '
                'snprintf(text, sizeof text, "PUB:%.58s", detail ? detail + 10 : (err ? err : ""));')
    if old_diag in plugin_text:
        plugin_mm.write_text(plugin_text.replace(old_diag, new_diag, 1))
        print('Patched NativeAdrenoMetalPlugin.mm PUB no device diag to show floor detail', flush=True)
    run(sys.executable, tree / 'scripts/build-adreno-metal-plugin.py',
        '--target', 'macos27', '--no-replay', '--reuse-bridge')

    plugin_dir = tree / 'build/adreno-metal-plugin-macos27'
    args.gpu_addon.parent.mkdir(parents=True, exist_ok=True)
    args.gpu_addon.unlink(missing_ok=True)
    run(sys.executable, tree / 'scripts/make-gpu-addon.py',
        '--publish', '--no-daemon', '--prefix', 'GPUBundles', str(args.gpu_addon),
        env=dict(os.environ, ADRENO_PLUGIN_DIR=str(plugin_dir)))

    hashes = extract_addon_cdhashes(args.gpu_addon)
    args.out_trust.parent.mkdir(parents=True, exist_ok=True)
    run(sys.executable, tree / 'scripts/trust-append-module.py',
        str(args.base_trust), str(args.out_trust), *hashes)
    extended = args.out_trust.read_bytes()
    verify_trust_bundle(extended, expected_modules=4)
    print(f'Yoga GPU addon ready: {args.gpu_addon.stat().st_size} bytes, '
          f'extended trustcache: {len(extended)} bytes ({len(hashes)} owner CDHashes), '
          f'SHA256={hashlib.sha256(extended).hexdigest()}', flush=True)


if __name__ == '__main__':
    main()
