#!/usr/bin/env python3
"""Assemble a Stage 1 FAT32 ESP bundle (UniXNU.efi, DarwinBoot.efi, kernel.macho, ADT, unixnu.toml)."""
import argparse
import json
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

DEPLOY_PS1 = r'''param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[A-Za-z]$')]
    [string]$DriveLetter,
    [string]$SourceEsp = (Join-Path $PSScriptRoot 'esp')
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path -Path (Join-Path $SourceEsp 'EFI\BOOT\BOOTAA64.EFI'))) {
    throw "Missing EFI\BOOT\BOOTAA64.EFI under $SourceEsp"
}

$part = Get-Partition -DriveLetter $DriveLetter -ErrorAction Stop
$disk = Get-Disk -Number $part.DiskNumber -ErrorAction Stop
if ($part.DiskNumber -eq 0 -or $disk.IsBoot -or $disk.IsSystem) {
    throw "Refusing to write to internal/system Disk $($part.DiskNumber) ($($disk.FriendlyName)). Target the external USB drive."
}

$targetRoot = "${DriveLetter}:\"
$efiTarget = Join-Path $targetRoot 'EFI'
Write-Host "Deploying Yoga Slim 7x Stage 1 ESP to $targetRoot (Disk $($part.DiskNumber): $($disk.FriendlyName), Bus=$($disk.BusType))..."
if (Test-Path $efiTarget) {
    Remove-Item -Path $efiTarget -Recurse -Force
}
Copy-Item -Path (Join-Path $SourceEsp 'EFI') -Destination $targetRoot -Recurse -Force
Get-ChildItem -Path $efiTarget -Recurse -File | Format-Table FullName, Length -AutoSize
Write-Host "Done. Safely eject ${DriveLetter}: and boot Yoga Slim 7x from USB (Fn+F12 / Novo menu)."
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu-root', required=True, type=Path)
    parser.add_argument('--device-root', required=True, type=Path)
    parser.add_argument('--unixnu-efi', required=True, type=Path)
    parser.add_argument('--darwinboot-efi', required=True, type=Path)
    parser.add_argument('--kernel', required=True, type=Path)
    parser.add_argument('--output-dir', required=True, type=Path)
    parser.add_argument('--unique-chip-id', default='0x1122334455667788')
    args = parser.parse_args()

    unixnu_root = args.unixnu_root.resolve()
    device_root = args.device_root.resolve()
    out_dir = args.output_dir.resolve()
    esp_dir = out_dir / 'esp'
    if esp_dir.exists():
        shutil.rmtree(esp_dir)

    boot_dir = esp_dir / 'EFI/BOOT'
    payloads_dir = esp_dir / 'EFI/UniXNU/Payloads'
    boot_dir.mkdir(parents=True, exist_ok=True)
    payloads_dir.mkdir(parents=True, exist_ok=True)

    dts_path = device_root / 'dts/yoga_slim7x.dts'
    dtb_path = out_dir / 'yoga_slim7x.dtb'
    subprocess.run(
        ['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-i', str(dts_path.parent), '-o', str(dtb_path), str(dts_path)],
        check=True,
    )

    status_json = subprocess.check_output(
        [sys.executable, str(unixnu_root / 'unixnu'), 'status', '-D', str(device_root), '--json'],
        text=True,
    )
    board_config = json.loads(status_json)['board']

    sys.path.insert(0, str(unixnu_root / 'scripts'))
    from unixnu import devicetree  # noqa: E402

    adt_bytes = devicetree.generate(dtb_path.read_bytes(), board_config, unique_chip_id=args.unique_chip_id)
    (payloads_dir / 'kernel.macho.adt').write_bytes(adt_bytes)

    shutil.copy2(args.unixnu_efi, boot_dir / 'BOOTAA64.EFI')
    shutil.copy2(args.darwinboot_efi, payloads_dir / 'DarwinBoot.efi')
    kernel_dst = payloads_dir / 'kernel.macho'
    shutil.copy2(args.kernel, kernel_dst)

    payload_cfg = board_config.get('payload', {})
    kernel_args = ' '.join(str(x) for x in payload_cfg.get('kernel_args', ['-v', 'serial=3', 'vc-text=1', 'timebase-hz=19200000', 'debug=0x14e']))
    seal_script = unixnu_root / 'scripts/seal-source-crypto-kernel.py'
    if seal_script.is_file():
        seal_env = dict(
            os.environ,
            UNIXNU_XNU_ARCH='arm64e',
            UNIXNU_IOS_VERSION=str(board_config.get('os', {}).get('ios_version', '27.0')),
        )
        subprocess.run(
            [sys.executable, str(seal_script), str(kernel_dst), '--kernel-args', kernel_args],
            env=seal_env,
            check=True,
        )
    title = payload_cfg.get('title', 'UniXNU macOS 27.3 (Yoga Slim 7x)')
    unixnu_toml = (
        'version = 1\n'
        '[boot]\n'
        'timeout = 3\n'
        'default = "xnu"\n'
        '[kits]\n'
        'autoload = false\n'
        '[[driver]]\n'
        'path = "Payloads/DarwinBoot.efi"\n'
        '[[entry]]\n'
        'id = "xnu"\n'
        f'title = {json.dumps(title)}\n'
        'type = "xnu"\n'
        'path = "Payloads/kernel.macho"\n'
        f'args = {json.dumps(kernel_args)}\n'
        '[[entry]]\n'
        'id = "reset"\n'
        'title = "Restart"\n'
        'type = "action"\n'
        'action = "reset"\n'
        '[[entry]]\n'
        'id = "shutdown"\n'
        'title = "Power off"\n'
        'type = "action"\n'
        'action = "shutdown"\n'
    )
    (esp_dir / 'EFI/UniXNU/unixnu.toml').write_text(unixnu_toml)
    (out_dir / 'deploy-usb.ps1').write_text(DEPLOY_PS1)

    zip_path = out_dir / 'yoga-slim7x-stage1-esp.zip'
    with zipfile.ZipFile(zip_path, 'w', compression=zipfile.ZIP_DEFLATED) as zf:
        for file_path in sorted([out_dir / 'deploy-usb.ps1', *esp_dir.rglob('*')]):
            if file_path.is_file():
                zf.write(file_path, file_path.relative_to(out_dir))

    manifest = {
        'boot_args': kernel_args,
        'unique_chip_id': args.unique_chip_id,
        'files': {
            str(p.relative_to(out_dir)): p.stat().st_size
            for p in sorted(out_dir.rglob('*'))
            if p.is_file() and p != zip_path
        },
        'zip_bytes': zip_path.stat().st_size,
    }
    (out_dir / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps(manifest, indent=2))


if __name__ == '__main__':
    main()
