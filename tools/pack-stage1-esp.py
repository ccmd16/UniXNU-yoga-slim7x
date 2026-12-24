#!/usr/bin/env python3
"""Assemble a Stage 1 FAT32 ESP bundle (UniXNU.efi, DarwinBoot.efi, kernel.macho, ADT, unixnu.toml)."""
import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tomllib
import zipfile
from pathlib import Path

# Exact, unchanged Static + System + App bundle from the 26C5035r Erase identity.
TRUST_SHA256 = '002db2e6ee9000c891bad43247bfa9c55ad6d3b2ee62e6c0b9e1965e78926da6'


def verify_trust_bundle(blob, allow_owner_module=False):
    """Verify either the exact 3-module 26C5035r bundle or 3 unchanged original modules + 1 owner module."""
    if hashlib.sha256(blob).hexdigest() == TRUST_SHA256:
        return 'original3'
    if not allow_owner_module:
        raise ValueError('Wrong, reordered or incomplete 26C5035r trust cache bundle')
    count = struct.unpack_from('<I', blob, 0)[0]
    if count != 4:
        raise ValueError(f'Expected 4 TrustCache modules (3 original + 1 owner), got {count}')
    starts = list(struct.unpack_from('<4I', blob, 4))
    modules = [blob[starts[i]:(starts[i + 1] if i + 1 < count else len(blob))] for i in range(count)]
    # Reconstruct the 3-module header + first 3 modules and confirm byte-for-byte identity with TRUST_SHA256.
    cursor = 16
    orig_starts = []
    for mod in modules[:3]:
        orig_starts.append(cursor)
        cursor += len(mod)
    rebuilt_orig = struct.pack('<4I', 3, *orig_starts) + b''.join(modules[:3])
    if hashlib.sha256(rebuilt_orig).hexdigest() != TRUST_SHA256:
        raise ValueError('First 3 TrustCache modules differ from the unchanged 26C5035r bundle')
    # Validate module 3 (owner module) against DarwinBoot ValidTrustCaches rules.
    owner = modules[3]
    if len(owner) < 24 or struct.unpack_from('<I', owner, 0)[0] != 2:
        raise ValueError('Invalid owner TrustCache module header')
    entries = struct.unpack_from('<I', owner, 20)[0]
    if not entries or len(owner) != 24 + entries * 24:
        raise ValueError('Invalid owner TrustCache module size')
    for i in range(entries):
        at = 24 + i * 24
        if not 1 <= owner[at + 20] <= 4 or (i and owner[at - 24:at - 4] >= owner[at:at + 20]):
            raise ValueError('Invalid or unsorted CDHashes in owner TrustCache module')
    return 'original3+owner1'


def check_trust_mapping(blob, expect_addon=False):
    """Require empty /chosen/memory-map TrustCache (and optional GpuAddon) slots."""
    slots = []
    windows = []
    addon_slots = []
    gpu = []
    defaults = []

    def visit(pos, path):
        props, children = struct.unpack_from('<II', blob, pos)
        pos += 8
        attrs = {}
        for _ in range(props):
            name, length = struct.unpack_from('<32sI', blob, pos)
            pos += 36
            name = name.rstrip(b'\0')
            length &= 0xffffff
            if name in attrs or length > len(blob) - pos:
                raise ValueError('Duplicate or truncated ADT property')
            attrs[name] = blob[pos:pos + length]
            pos += (length + 3) & ~3
        path += (attrs[b'name'].rstrip(b'\0'),)
        if path == (b'device-tree', b'chosen'):
            windows.append(tuple(attrs.get(k) for k in (
                b'darwinboot-memory-size', b'darwinboot-memory-excluded',
                b'darwinboot-memory-outside', b'darwinboot-loader-inputs')))
        if path == (b'device-tree', b'chosen', b'yoga-gpu'):
            gpu.append(tuple(attrs.get(k) for k in (b'chip-id', b'gpucc-base', b'gpucc-size')))
        if path == (b'device-tree', b'defaults'):
            defaults.append(tuple(attrs.get(k) for k in (b'kern.maxvnodes', b'sleep-disabled', b'vmm-present')))
        if b'TrustCache' in attrs:
            slots.append((path, attrs[b'TrustCache']))
        if b'GpuAddon' in attrs:
            addon_slots.append((path, attrs[b'GpuAddon']))
        for _ in range(children):
            pos = visit(pos, path)
        return pos

    if visit(0, ()) != len(blob) or slots != [((b'device-tree', b'chosen', b'memory-map'), bytes(16))]:
        raise ValueError('Expected one empty /chosen/memory-map/TrustCache slot')
    # Match the 4 KiB startup table pool and the live-map handoff. Only
    # DarwinBoot can populate these slots from the final firmware map.
    if windows != [(struct.pack('<Q', 8 << 30), bytes(64 * 16), bytes(64 * 16), bytes(64))]:
        raise ValueError('Expected 8 GiB Yoga span and empty DarwinBoot memory tables')
    if expect_addon and addon_slots != [((b'device-tree', b'chosen', b'memory-map'), bytes(16))]:
        raise ValueError('Expected one empty /chosen/memory-map/GpuAddon slot')
    expected = tuple(struct.pack('<I', v) for v in (0x43050c01, 0x03d90000, 0xa000))
    if gpu != [expected]:
        raise ValueError('Missing or unexpected Yoga GPU chip ID or GPUCC range')
    expected_defaults = tuple(struct.pack('<I', v) for v in (99328, 1, 1))
    if defaults != [expected_defaults]:
        raise ValueError('Missing or unexpected /defaults vnode, sleep or vmm properties')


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

$part = Get-Partition -DriveLetter $DriveLetter -ErrorAction SilentlyContinue
if (-not $part) {
    $vol = (mountvol "${DriveLetter}:\" /L 2>$null | Out-String).Trim()
    if ($vol) {
        $part = Get-Partition | Where-Object { $_.AccessPaths -contains $vol } | Select-Object -First 1
    }
}
if (-not $part) {
    throw "Cannot resolve partition for drive ${DriveLetter}:"
}
$disk = Get-Disk -Number $part.DiskNumber
$volume = Get-Volume -DriveLetter $DriveLetter
if ($disk.BusType -ne 'USB' -or $disk.IsBoot -or $disk.IsSystem -or
    $part.IsBoot -or $part.IsSystem -or $volume.FileSystem -ne 'FAT32' -or
    $part.GptType -ne '{c12a7328-f81f-11d2-ba4b-00a0c93ec93b}') {
    throw "Target ${DriveLetter}: must be a FAT32 EFI System Partition on an external USB drive."
}

$targetRoot = "${DriveLetter}:\"
Write-Host "Deploying Yoga Slim 7x Stage 1 ESP to $targetRoot (Disk $($part.DiskNumber): $($disk.FriendlyName), Bus=$($disk.BusType))..."
$sourceRoot = (Resolve-Path -LiteralPath $SourceEsp).ProviderPath.TrimEnd('\')
foreach ($source in Get-ChildItem -LiteralPath (Join-Path $sourceRoot 'EFI') -Recurse -File) {
    $relative = $source.FullName.Substring($sourceRoot.Length + 1)
    $target = Join-Path $targetRoot $relative
    $null = New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force
    Copy-Item -LiteralPath $source.FullName -Destination $target -Force
    if ((Get-FileHash -LiteralPath $source.FullName).Hash -ne (Get-FileHash -LiteralPath $target).Hash) {
        throw "Readback hash mismatch for $relative"
    }
    Write-Host "Verified $relative"
}
Write-Host "Safely eject ${DriveLetter}: after verifying the bundle manifest."
'''


LAB_PROFILE_FLAGS = ("yoga-hid-lab-prereqs=1", "fb-xr10-raw-shadow=1")
KEYBOARD_LAB_FLAG = "ykb=1"
KEYBOARD_LAB_PROFILE = "native-keyboard-ram"
LAB_COMPACT = {
    "fb-xr10-diff", "fb-xr10-raw-shadow", "yoga-cx-probe",
    "yoga-gpu-bringup", "yoga-gpu-live", "yoga-hid-lab-prereqs", "yoga-hid-probe",
    "yoga-usb-census", "yoga-usb-ss0-probe",
}
DARWINBOOT_ARG_BYTES = 1023
MAX_USB_RAM_SUFFIX = (
    " yoga-usb-root-lba=4294967295 yoga-usb-root-sectors=4294967295"
    " yoga-usb-log-lba=4294967295 yoga-usb-log-id=" + "f"*32 +
    " yoga-zap-lba=4294967295 yoga-zap-bytes=16384"
)


def checked_boot_args(args, suffix=""):
    complete=args+suffix
    if not complete or any(not 32 <= ord(ch) <= 126 for ch in complete):
        raise ValueError("DarwinBoot requires a nonempty printable ASCII command line")
    if len(complete)>DARWINBOOT_ARG_BYTES:
        raise ValueError(f"DarwinBoot supports {DARWINBOOT_ARG_BYTES} argument bytes; "
                         f"selected arguments plus reserved USB suffix occupy {len(complete)}")
    return complete

def paired_args(args, *, native=False, live_cdc=False):
    tokens = args.split()
    keys = [t.lstrip("-").split("=", 1)[0] for t in tokens]
    if (tokens.count("fb-xr10-diff=1") != 1 or "fb-xr10-raw-shadow" in keys
            or "ytp" in keys or any(keys.count(k) > 1 for k in LAB_COMPACT)):
        raise ValueError("paired display requires a single XR10 diff profile")
    # Reuse only previously checked numeric shorthand for the USB suffix budget.
    compact = [t[:-2] if t.endswith("=1") and t[:-2] in LAB_COMPACT else t for t in tokens]
    if native:
        # Only conventional RAM may feed the optional physical scanout pool.
        # Keep the storage controller and HID path; omit the unrelated,
        # read-only alternate-port census and probe to fit DarwinBoot limits.
        if any(k in keys for k in ("outside-bs", "outside-splash-tail", "outside-unused-pil")):
            raise ValueError("outside memory selectors must be supplied by the board profile")
        compact = [v for v in compact if v not in ("yoga-usb-ss0-probe", "yoga-usb-census")]
        compact.extend(("outside-bs=0", "outside-splash-tail=0"))
    if live_cdc:
        # YogaPlatform.h returns from yoga_gpu_live_bringup() before the
        # legacy CX probe. Reclaim only that unreachable pair of switches.
        # Keep the full USB geometry reserve and every storage/ownership gate.
        required = ("yoga-gpu-live", "yoga-gpu-bringup", "yoga-cx-probe", "yoga-usb-cdc=1",
                    "ykb=1", "native-source-storage=1", "yoga-usb-root=1")
        conflicts = {"yoga-early-usb-debug", "ycq", "yoga-usb-ss1-probe", "yoga-data-lba", "yoga-data-id"}
        if (not native or conflicts.intersection(keys) or any(
                compact.count(t) != 1 or keys.count(t.partition("=")[0]) != 1 for t in required)):
            raise ValueError("live CDC requires a unique paired native RAM profile and dedicated SS1")
        compact = [v for v in compact if v not in ("yoga-cx-probe", "yoga-gpu-bringup")]
        compact.extend(("yoga-early-usb-debug=1", "ycq=1"))
    result = " ".join(compact + ["ytp=1", "fb-xr10-raw-shadow=1"])
    checked_boot_args(result, MAX_USB_RAM_SUFFIX)
    return result


def compose_kernel_args(payload, usb_root, profile):
    values = [str(x) for x in payload.get("kernel_args",
              ["-v", "serial=3", "vc-text=1", "timebase-hz=19200000", "debug=0x14e"])]
    tokens = " ".join(values).split()
    keys = [t.lstrip("-").split("=", 1)[0] for t in tokens]
    if any(t.split("=", 1)[0] in keys for t in (*LAB_PROFILE_FLAGS,KEYBOARD_LAB_FLAG,"ytp=1")):
        raise ValueError("new experimental switches must be selected via the lab profile")
    if profile == "input-display-2424":
        mandatory = {"yoga-hid-probe=1", "fb-xr10-diff=1"}
        if not usb_root or not mandatory.issubset(tokens) or any(
               keys.count(t.split("=", 1)[0]) != 1 for t in mandatory):
            raise ValueError("input-display profile requires unique checked Yoga USB root HID/XR10 defaults")
        if any(k in keys for k in ("yoga-early-usb-debug", "yoga-usb-ss1-probe",
                                   "fb-xr10-full-flush", "yoga-data-lba", "yoga-data-id")):
            raise ValueError("conflicting arguments on the input-display profile")
        if any(keys.count(name) > 1 for name in LAB_COMPACT):
            raise ValueError("ambiguous duplicate numeric flag in the compact lab profile")
        values.extend(LAB_PROFILE_FLAGS)
        # These nine consumers were checked against the pinned XNU parser.
        values=[t[:-2] if t.endswith("=1") and t[:-2] in LAB_COMPACT else t for t in values]
    elif profile == KEYBOARD_LAB_PROFILE:
        if not usb_root or any(k in keys for k in ("yoga-data-lba", "yoga-data-id")):
            raise ValueError("native keyboard lab requires ordinary USB root with RAM COW")
        values.append(KEYBOARD_LAB_FLAG)
    elif profile != "default":
        raise ValueError("unrecognized lab profile")
    if usb_root:
        values.extend(("native-source-storage=1", "yoga-usb-root=1"))
    args=" ".join(values)
    # The concrete installer separately checks the actual RAM or Data suffix.
    checked_boot_args(args, MAX_USB_RAM_SUFFIX if usb_root else "")
    return args



def desktop_policy(board, receipt):
    """Match the 83ED test desktop LocalPolicy only for the paired RAM boot."""
    if not (receipt and receipt["paired"] and receipt["native"] and receipt["persistence"] == "ram-only"):
        return board
    # ARM csr_bootstrap takes authenticated-root from the existing lp-sip1.
    # The only extra permission vs the 26C5035r OS profile is unrestricted
    # filesystem access for this boot. Test launchd separately on hardware.
    from unixnu.profiles import merge
    return merge(board, {"adt": {"chosen": {"asmb": {"u64": {"lp-sip0": 0x2}}}}})


def native_driver_receipt(linked):
    """Never select the board overlay from partial or unrelated driver evidence."""
    if "native_driver_entries" not in linked and "gpio67_imports" not in linked:
        return False
    irq = {"_armcpu_yoga_gpio67_" + op for op in ("claim", "owned", "rearm", "quiesce", "release")}
    drivers = irq | {"_yoga_safe_mmio_rd32", "_yoga_safe_mmio_wr32", "_yoga_kbd_snapshot",
                     "_yoga_cdc_start", "_yoga_live_status", "_qdwc3_poll", "_qdwc3_write",
                     "_yoga_key_irq_snapshot", "_yoga_key_tlmm_snapshot", "_yoga_key_latency_snapshot", "_yoga_key_detail", "_yoga_key_recheck_snapshot", "_yoga_key_arm_snapshot",
                     "_yoga_qup0_bootstrap", "_yoga_mdss_status",
                     "_yoga_mdss_reserved_slots", "_native_legacy_display_late_probe",
                     "_yoga_halting","_yoga_halt_event","_yoga_backlight_properties",
                     "_yoga_battery_start","_yoga_battery_status","_yoga_ss0_start","_yoga_ss0_sample",
                     "_yoga_battery_raw","_yoga_ss0_detail",
                          "_yoga_ui_event","_yoga_wifi_ui","_yoga_wifi_path","_yoga_wifi_link","_yoga_wifi_access","_yoga_wifi_errors","_yoga_wifi_country","_yoga_wifi_requests","_yoga_wifi_iouc","_yoga_wifi_menu","_yoga_wifi_notify",
                          "_yoga_bt_launch","_yoga_bt_xpc","_yoga_gpu_ws","_yoga_gpu_ab","_yoga_diag_status","_yoga_gpu_flow","_yoga_bt_host","_yoga_wifi_detail","_yoga_bt_detail","_yoga_cpu_snapshot","_yoga_wifi_start","_yoga_wifi_sample","_yoga_bluetooth_start","_yoga_bluetooth_sample",
                          "_yoga_wireless_import","_yoga_wireless_blob","_yoga_backlight_gated","_yoga_backlight_swap","_yoga_backlight_service",
                     "_yoga_mouse_open","_yoga_mouse_emit","_yoga_mouse_close"}
    if (linked.get("paired_dispatch_verified") is not True or
            linked.get("gpio67_imports") != sorted(irq) or
            linked.get("native_driver_entries") != sorted(drivers)):
        raise ValueError("missing linked GPIO67, CDC or native MDSS implementation")
    return True


def keyboard_lab_receipt(args,usb_root):
    if args.boot_profile != KEYBOARD_LAB_PROFILE:
        if args.kbd_stock_receipt or args.kbd_link_receipt:
            raise ValueError("the normal package may not request the physical keyboard resource")
        return None
    if not usb_root or not args.kbd_stock_receipt or not args.kbd_link_receipt:
        raise ValueError("keyboard lab requires exact verified System and link receipts")
    receipt = json.loads(args.kbd_stock_receipt.read_text())
    profile = args.unixnu_root / "profiles/os/macos-27.3-26C5035r/profile.toml"
    exact_os = tomllib.loads(profile.read_text())["root"]["os_image_sha256"]
    bundles = [b for b in receipt["bundles"].values() if b]
    subjects = {"com.apple.iokit.IOHIDEventDriver", "com.apple.AppleUserHIDDrivers"}
    candidates = sorted({b["id"] for b in bundles if b["id"] in subjects and any(
        p["kind"] == "generic-keyboard-candidate" and
        p["selectors"].get("IOClass") in ("IOHIDEventDriver","AppleUserHIDEventService","IOUserHIDEventService")
        for p in b["personalities"])})
    if receipt["os_image_sha256"] != exact_os or not candidates:
        raise ValueError("the exact verified OS did not establish a stock compatible keyboard matcher")
    linked = json.loads(args.kbd_link_receipt.read_text())
    with args.kernel.open("rb") as kernel:
        actual_sha = hashlib.file_digest(kernel,"sha256").hexdigest()
    if linked["stage"] != "owned-provider-linked" or linked["fileset_sha256"] != actual_sha or \
       linked["virtual_slots"] != 334 or linked["original_relocated_methods"] != 75 or \
       linked["automatic_initializer"] is not False or linked["hardware_active"] is not False:
        raise ValueError("native keyboard owner is not link-qualified for this kernel")
    paired = linked.get("paired_dispatch_verified") is True
    if paired and linked.get("plane_getters") != 6:
        raise ValueError("missing IOSurface plane link proof")
    if paired and (linked.get("event_led_slot") != 285 or linked.get("event_parent_setter_verified") is not True):
        raise SystemExit("Missing linked paired LED slot proof")
    if paired and (linked.get("event_slots"),linked.get("paired_callbacks"),linked.get("event_branches"),linked.get("event_keyboard_callbacks")) != (326,6,57,3):
        raise ValueError("incomplete paired event receipt")
    native = native_driver_receipt(linked)
    return {"paired": paired, "native": native, "stock_system_image_sha256":exact_os,"matching_candidates":candidates,
            "original_fileset_sha256":actual_sha,"runtime_qualified":False,
            "persistence":"ram-only","no_endpoint_power_or_reset":True}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu-root', required=True, type=Path)
    parser.add_argument('--device-root', required=True, type=Path)
    parser.add_argument('--unixnu-efi', required=True, type=Path)
    parser.add_argument('--darwinboot-efi', required=True, type=Path)
    parser.add_argument('--kernel', required=True, type=Path)
    parser.add_argument('--root-policies', type=Path)
    parser.add_argument('--data-seed', type=Path)
    parser.add_argument('--trust-cache', type=Path)
    parser.add_argument('--gpu-addon', type=Path)
    parser.add_argument('--output-dir', required=True, type=Path)
    parser.add_argument('--unique-chip-id', default='0x1122334455667788')
    parser.add_argument('--boot-profile', choices=('default','input-display-2424',KEYBOARD_LAB_PROFILE), default='default')
    parser.add_argument('--kbd-stock-receipt', type=Path, help='digest-verified stock HID selectors from the exact System mount')
    parser.add_argument('--kbd-link-receipt', type=Path, help='receipt for this exact native keyboard fileset')
    parser.add_argument('--live-cdc', action='store_true',
                        help='enable SS1 console and bounded status queries on the verified native RAM profile')
    args = parser.parse_args()
    usb_root = args.root_policies is not None
    if usb_root != (args.data_seed is not None) or usb_root != (args.trust_cache is not None):
        parser.error('--root-policies, --data-seed and --trust-cache must be supplied together')
    if args.gpu_addon is not None and not usb_root:
        parser.error('--gpu-addon requires USB root inputs')
    trust_mode = None
    if usb_root:
        trust = args.trust_cache.read_bytes()
        try:
            trust_mode = verify_trust_bundle(trust, allow_owner_module=args.gpu_addon is not None)
        except ValueError as exc:
            parser.error(str(exc))
        if args.gpu_addon is not None:
            addon_head = args.gpu_addon.read_bytes()[:24]
            if len(addon_head) < 24 or addon_head[:8] != b'NGPUADD2' or struct.unpack_from('<Q', addon_head, 16)[0] != args.gpu_addon.stat().st_size:
                parser.error('USB root --gpu-addon requires a valid NGPUADD2 archive')
        with args.kernel.open('rb') as kernel, args.root_policies.open('rb') as policies, args.data_seed.open('rb') as seed:
            mach_magic, cpu, _, kind = struct.unpack('<4I', kernel.read(16))
            if (mach_magic, cpu, kind) != (0xfeedfacf, 0x100000c, 12):
                parser.error('USB root requires the prelinked arm64 fileset')
            if struct.unpack('<8sQQQ', policies.read(32)) != (b'VROOTB01', 1, 3, args.root_policies.stat().st_size):
                parser.error('USB root requires a complete three-volume policy bundle')
            if seed.read(8) != b'DBRDISK1':
                parser.error('USB root requires a packed Data seed')

    unixnu_root = args.unixnu_root.resolve()
    device_root = args.device_root.resolve()
    status_json = subprocess.check_output(
        [sys.executable, str(unixnu_root / 'unixnu'), 'status', '-D', str(device_root), '--json'],
        text=True,
    )
    board_config = json.loads(status_json)['board']

    payload_cfg = board_config.get('payload', {})
    try:
        kernel_args = compose_kernel_args(payload_cfg, usb_root, args.boot_profile)
        keyboard_lab = keyboard_lab_receipt(args, usb_root)
        if keyboard_lab and keyboard_lab.get("paired"):
            kernel_args = paired_args(kernel_args,native=keyboard_lab["native"],live_cdc=args.live_cdc)
            checked_boot_args(kernel_args, MAX_USB_RAM_SUFFIX)
        elif args.live_cdc:
            raise ValueError("live CDC requires a verified paired link")
    except ValueError as exc:
        parser.error(str(exc))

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

    sys.path.insert(0, str(unixnu_root / 'scripts'))
    from unixnu import devicetree  # noqa: E402

    board_config = desktop_policy(board_config, keyboard_lab)
    adt_bytes = devicetree.generate(dtb_path, board_config, unique_chip_id=args.unique_chip_id,
                                   root_policies=usb_root, data=usb_root, trust=usb_root,
                                   addon=args.gpu_addon is not None)

    if keyboard_lab is not None:
        from runpy import run_path
        overlay = args.device_root / "tools/prepare-yoga-qup0-resource-adt.py"
        paired = keyboard_lab.get("paired", False)
        adt_bytes = run_path(str(overlay))["plan"](adt_bytes, relative_pointer=paired, mdss=keyboard_lab["native"], native_irq=keyboard_lab["native"])

    shutil.copy2(args.unixnu_efi, boot_dir / 'BOOTAA64.EFI')
    shutil.copy2(args.darwinboot_efi, payloads_dir / 'DarwinBoot.efi')

    if usb_root:
        check_trust_mapping(adt_bytes, expect_addon=args.gpu_addon is not None)
        (payloads_dir / 'kernel.macho.trustcache').write_bytes(trust)
        print(f'TrustCache ({trust_mode}): {len(trust)} bytes, SHA256={hashlib.sha256(trust).hexdigest()}, ADT slot checked')
        shutil.copy2(args.root_policies, payloads_dir / 'kernel.macho.vroot')
        shutil.copy2(args.data_seed, payloads_dir / 'scratch-data.img')
        if args.gpu_addon is not None:
            shutil.copy2(args.gpu_addon, payloads_dir / 'kernel.macho.gpuaddon')
            print(f'GPU addon: {args.gpu_addon.stat().st_size} bytes, GpuAddon ADT slot checked')
    early_reset_args = f'yoga-early-reset=1 {kernel_args}'
    if not usb_root:
        checked_boot_args(early_reset_args)
    early_reset_kernel = 'kernel.early-reset.macho'
    reset_after = '_PE_init_platform'
    reset_delay = 4
    probe_script = unixnu_root / 'scripts/patch-xnu-entry-probe.py'
    font_root = device_root / 'tools/uefi-font'
    font = font_root / 'Silicon/Silicium/SiliciumPkg/Library/FrameBufferSerialPortLib/Font.h'
    if not font.is_file():
        raise SystemExit(f'Missing panic-screen font: {font}')
    probe_env = dict(os.environ, UNIXNU_UEFI=str(font_root))
    seal_script = unixnu_root / 'scripts/seal-source-crypto-kernel.py'
    seal_env = dict(
        os.environ,
        UNIXNU_XNU_ARCH='arm64e',
        UNIXNU_IOS_VERSION=str(board_config.get('os', {}).get('ios_version', '27.0')),
    )
    variants = (
        ('kernel.macho', kernel_args, ['--panic-screen', '--no-reset']),
        (early_reset_kernel, early_reset_args, ['--reset-after', reset_after, '--reset-delay', str(reset_delay)]),
    ) if not usb_root else (('kernel.macho', kernel_args, []),)
    for name, boot_args, probe_args in variants:
        kernel_dst = payloads_dir / name
        shutil.copy2(args.kernel, kernel_dst)
        (payloads_dir / f'{name}.adt').write_bytes(adt_bytes)
        if probe_args:
            subprocess.run(
                [sys.executable, str(probe_script), str(kernel_dst), *probe_args],
                env=probe_env,
                cwd=unixnu_root,
                check=True,
            )
        subprocess.run(
            [sys.executable, str(seal_script), str(kernel_dst), '--kernel-args', boot_args],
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
        + ('initrd = "Payloads/scratch-data.img"\n' if usb_root else '') +
        f'args = {json.dumps(kernel_args)}\n'
        '[[entry]]\n'
        'id = "reset"\n'
        'title = "Restart"\n'
        'type = "action"\n'
        'action = "reset"\n'
    )
    (esp_dir / 'EFI/UniXNU/unixnu.toml').write_text(unixnu_toml)
    if usb_root:
        shutil.copy2(device_root / 'tools/deploy-usb-root.ps1', out_dir / 'deploy-usb.ps1')
    else:
        (out_dir / 'deploy-usb.ps1').write_text(DEPLOY_PS1)

    font_notice = out_dir / 'FONT-NOTICE.txt'
    notice = font.read_text(encoding='utf-8').split('**/', 1)[0].removeprefix('/**')
    font_notice.write_text(notice.strip('\n') + '\n', encoding='utf-8')
    files = sorted(p for p in [out_dir / 'deploy-usb.ps1', font_notice, *esp_dir.rglob('*')] if p.is_file())
    hashes = {}
    for path in files:
        with path.open('rb') as stream:
            hashes[path.relative_to(out_dir).as_posix()] = hashlib.file_digest(stream, 'sha256').hexdigest()
    manifest = {
        'boot_args': kernel_args,
        'boot_profile': args.boot_profile,
        'local_policy': board_config['adt']['chosen'].get('asmb', {}),
        'usb_root_extent_required': usb_root,
        'unique_chip_id': args.unique_chip_id,
        'files': {p.relative_to(out_dir).as_posix(): p.stat().st_size for p in files},
        'sha256': hashes,
    }
    if keyboard_lab is not None:
        manifest['native_keyboard_lab'] = keyboard_lab
    if not usb_root:
        manifest['early_reset'] = {'after': reset_after, 'delay_seconds': reset_delay, 'boot_args': early_reset_args}
    manifest_path = out_dir / 'manifest.json'
    manifest_path.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')

    artifact = 'yoga-slim7x-usb-root-esp' if usb_root else 'yoga-slim7x-stage1-esp'
    zip_path = out_dir / f'{artifact}.zip'
    with zipfile.ZipFile(zip_path, 'w', compression=zipfile.ZIP_DEFLATED) as zf:
        for path in [manifest_path, *files]:
            zf.write(path, path.relative_to(out_dir).as_posix())

    with zipfile.ZipFile(zip_path) as zf:
        for name, expected in hashes.items():
            with zf.open(name) as stream:
                actual = hashlib.file_digest(stream, 'sha256').hexdigest()
            if actual != expected:
                raise SystemExit(f'ESP archive hash mismatch: {name}')
        if zf.read('manifest.json') != manifest_path.read_bytes():
            raise SystemExit('ESP archive manifest mismatch')
    print(f'Verified {len(files)} files in {zip_path.name} ({zip_path.stat().st_size} bytes)')
    print(json.dumps(manifest, indent=2))


if __name__ == '__main__':
    main()
