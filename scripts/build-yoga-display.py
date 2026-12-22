#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Reuse the pinned sheng display ABI recipe and build only the Yoga backend."""
import json
import os
from pathlib import Path
import sys

tree = Path(__file__).resolve().parents[1]
device = Path(os.environ['UNIXNU_DEVICE']).resolve()
ref = Path(os.environ['YOGA_DISPLAY_REFERENCE']).resolve() / 'scripts'
builder = ref / 'build-gop-legacy-display-27.py'
abi_path = ref / 'legacy-display-26C5035r.json'
probe = device / 'package/yoga-usb/YogaDisplay.cpp'
if json.loads(abi_path.read_text())['kernelcache_sha256'] != 'd1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9':
    raise SystemExit('Wrong 26C5035r display fixture')
# Keep the public GopFramebuffer build and fixed ABI bindings. The rest of
# this board-specific script builds unrelated peripherals for SM8550.
fixture = json.loads(abi_path.read_text())
recipe = builder.read_text()
if ('queuedAfter(' not in recipe or fixture['methods'].get('finfoSupportIOSharedQueue') != 461
        or '_native_legacy_relbufinfo_notify_dispatch' not in fixture['bindings']):
    raise SystemExit('Display queue ABI mismatch')
recipe = recipe[:recipe.index('# The keystore state service')]
for old, new in [
    ("Path(__file__).resolve().with_name(f'legacy-display-{BUILD}.json')", "yoga_abi"),
    ("ROOT / 'kits/sheng/LegacyDisplayProbe.cpp'", "yoga_probe"),
]:
    if recipe.count(old) != 1:
        raise SystemExit('Unexpected display recipe ' + old)
    recipe = recipe.replace(old, new)
# Build a private copy. The pinned source uses allocClassWithName on
# IODisplay, abstract in the open IOGraphicsFamily. Keep a working native
# implementation if present and fall back only when allocation returned nil.
gop = tree / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
driver = tree / 'scripts/build-arm-driver.py'
stage = tree / 'build/yoga-display'
stage.mkdir(parents=True, exist_ok=True)
staged = stage / gop.name
compiler = stage / driver.name

def once(source, old, new):
    if source.count(old) != 1:
        raise SystemExit('Unexpected Yoga display source: ' + old)
    return source.replace(old, new)

# Use the same typed display adapter and materialized upstream source in
# host regression and the native archive. Keep the existing profile gates.
import runpy
display_scripts = device / "scripts"
display_adapter = runpy.run_path(str(display_scripts / "yoga_display_source.py"))
materialize = display_adapter["materialize"]
paired = os.environ.get("GITHUB_REF") == "refs/heads/feat/yoga83ed-tlmm-dpu-smmu"
staged.write_text(materialize(gop.read_text(), retire=paired,
                              provider=paired and os.environ.get("YOGA_OWNED_QUP0_BUILD") == "1"))
script = once(driver.read_text(), 'from kernel_target import',
              f'sys.path.insert(0, {str(driver.parent)!r})\nfrom kernel_target import')
script = once(script, 'ROOT = Path(__file__).resolve().parents[1]', f'ROOT = Path({str(tree)!r})')
script = once(script, "source = ROOT / 'drivers' / directory / filename", f'source = Path({str(staged)!r})')
script = once(script, "command += ['-I', str(out)]",
              f"command += ['-I', str(out), '-I', {str(gop.parent)!r}, '-I', {str(probe.parent)!r}]")
compiler.write_text(script)
recipe = once(recipe, "ROOT / 'scripts/build-arm-driver.py'", 'yoga_driver')
recipe = once(recipe, "(OUT / 'OriginalLegacyFramebufferABI.h').write_text(header)",
              "(OUT / 'OriginalLegacyFramebufferABI.h').write_text(brightness_header(header, abi))")
# The inherited property handler used to be collected automatically from
# the unmodified virtual slot. The Yoga override still forwards other keys.
# Recover its parent binding from that same compiler-selected, verified slot.
recipe = once(recipe, "        owned.append(i)\n", """        owned.append(i)
        if i in (284, 397):
            tail = {284: '11swap_submitEP12IOMFBSwapRecP12IOUserClientPj',
                    397: '20set_brightness_gatedEi'}[i]
            require(name == '__ZN19NativeLegacyDisplay' + tail, 'Yoga brightness prototype mismatch')
            parent = '__ZN25IOMobileFramebufferLegacy' + tail
            require(i not in pure and slots[i][0] in family and parent not in bindings,
                    'Unexpected parent brightness binding')
            bindings[parent] = slots[i][0] + slide
        if name == '__ZN19NativeLegacyDisplay13setPropertiesEP8OSObject':
            parent = '__ZN25IOMobileFramebufferLegacy13setPropertiesEP8OSObject'
            require(i < BASE and i not in pure and slots[i][0], 'invalid parent property handler')
            require(parent not in bindings, 'review pre-bound property handler')
            bindings[parent] = slots[i][0] + slide
""")
sys.path.insert(0, str(tree / 'scripts'))
ctx = dict(__file__=str(tree / 'scripts/build-yoga-display.py'), yoga_abi=abi_path, yoga_probe=probe, yoga_driver=compiler)
ctx['brightness_header'] = display_adapter['brightness_header']
exec(compile(recipe, str(builder), 'exec'), ctx)
out = ctx['OUT']
run = ctx['run']
require = ctx['require']
require({284, 397} <= set(ctx['owned']), 'Missing Yoga brightness overrides')
compile_cpp = ctx['compile_cpp']
macho = ctx['macho']
BASE = ctx['BASE']
slide = ctx['slide']
TRIPLE = ctx['TRIPLE']
sdk = ctx['sdk']
llvm = ctx['llvm']

import struct
import subprocess


def object_symbols(data, *, required_imports=()):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    required = set(required_imports)
    verified = set()
    for i in range(count):
        ix, kind, section, desc, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        name = data[strings + ix:data.index(b'\0', strings + ix)].decode()
        if name in required:
            # N_UNDF|N_EXT, neither common nor N_WEAK_REF.
            require(kind == 1 and section == 0 and va == 0 and not (desc & 0x40) and name not in verified,
                    'Expected a unique strong presenter import ' + name)
            verified.add(name)
        found.append((name, va, kind))
    require(required == verified, 'Presenter missing GPU producer imports ' + str(sorted(required - verified)))
    return found


if paired and os.environ.get('YOGA_OWNED_QUP0_BUILD') == '1':
    object_symbols(ctx['late'].read_bytes(),
                   required_imports=('_yoga_adreno_capture', '_yoga_adreno_retirement',
                                     '_yoga_gpu_live_is_active'))
    print('PASS NativeLegacyDisplay.late.o imports the Adreno service and two strong producer queries')


def object_vtable(data, found, name, count):
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', data, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (found[bits & 0xffffff][0],
                                                       struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0])
    return [entries.get(va + 16 + i * 8) for i in range(count)]


def emit_collection_bindings(out_dir, prefix, used, bindings_map):
    text, addresses = '.text\n.p2align 2\n', ''
    for name in sorted(used):
        va = bindings_map[name]
        if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
            addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (out_dir / f'{prefix}-bindings.S').write_text(text)
    (out_dir / f'{prefix}-addresses.S').write_text(addresses)
    objs = []
    for stem in (f'{prefix}-bindings', f'{prefix}-addresses'):
        o = out_dir / f'{stem}.o'
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', out_dir / f'{stem}.S', '-o', o])
        objs.append(o)
    return objs


extra_objects = []
extra_sources = []

# SoftwareAES (IOAESAccelerator) for macOS 26C5035r: unblocks AppleImage4 on /defaults.
aes_out = out / 'software-aes'
aes_out.mkdir(parents=True, exist_ok=True)
aes_abi_path = ref / 'software-aes-26C5035r.json'
aes_abi = json.loads(aes_abi_path.read_text())
require(aes_abi['kernelcache_sha256'] == ctx['abi']['kernelcache_sha256'], 'AES fixture of the same collection')
require(int(aes_abi['instance_size'], 16) == 0x120, 'IOAESAccelerator instance size of OriginalAESABI.h')
aes_src = tree / 'drivers/SoftwareAES/NativeAES.cpp'
aes_probe = device / 'package/yoga-usb/YogaSoftwareAes.cpp'
compile_cpp(aes_src, aes_out / 'NativeAES.o', ('-DNATIVE_AES_DARWIN26=1',))
aes_raw = (aes_out / 'NativeAES.o').read_bytes()
aes_found = object_symbols(aes_raw)
aes_slots = [(int(t, 16), int(d, 16)) for t, d in aes_abi['slots']]
aes_pure = int(aes_abi['pure_target'], 16)
aes_bindings = {n: int(v, 16) + slide for n, v in aes_abi['bindings'].items()}
aes_vt = '__ZTV9NativeAES'
aes_family = ('19IOCryptoAccelerator', '16IOAESAccelerator')
aes_entries = object_vtable(aes_raw, aes_found, aes_vt, len(aes_slots) + 1)
require(all(aes_entries[:len(aes_slots)]) and not aes_entries[len(aes_slots)],
        f'{aes_vt}: exactly the {len(aes_slots)} IOAESAccelerator entries')
aes_own = ('__ZN9NativeAES', '__ZNK9NativeAES')
for i, (name, word) in enumerate(aes_entries[:len(aes_slots)]):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == aes_slots[i][1],
            f'{aes_vt} slot {i} ({name}) signed with the original diversity {aes_slots[i][1]:#x}')
    if name.startswith(aes_own):
        continue
    if any(c in name for c in aes_family):
        require(aes_slots[i][0] != aes_pure, f'{aes_vt} slot {i}: the abstract original slot is implemented')
        require(aes_bindings.setdefault(name, aes_slots[i][0] + slide) == aes_slots[i][0] + slide,
                f'{aes_vt} slot {i} ({name}) is the original entry')
    else:
        require(i < BASE, f'{aes_vt} slot {i} ({name}) is a kernel method within the IOService slots')
aes_used = {n for n, _, k in aes_found if k == 1 and any(c in n for c in aes_family)}
require(not (aes_used - set(aes_bindings)), f'AES imports bound to the collection: {sorted(aes_used - set(aes_bindings))}')
aes_used |= {e[0] for e in aes_entries[:len(aes_slots)] if not e[0].startswith(aes_own) and any(c in e[0] for c in aes_family)}
aes_bind_objs = emit_collection_bindings(aes_out, 'aes', aes_used, aes_bindings)
aes_late = aes_out / 'NativeAES.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_NativeAES.cpp', aes_out / 'NativeAES.o', aes_late])
compile_cpp(aes_probe, aes_out / 'YogaSoftwareAes.o', ())
extra_objects += [aes_late, *aes_bind_objs, aes_out / 'YogaSoftwareAes.o']
extra_sources += [aes_abi_path, aes_src, tree / 'drivers/SoftwareAES/OriginalAESABI.h', aes_probe]
print(f'Yoga SoftwareAES: {len(aes_used)} original bindings, {aes_vt} matches {len(aes_slots)} diversities')

# Always supply built-in en0 for IOTimeSync. On the pinned Wi-Fi build the
# same controller also accepts the WCN7850 data and Apple80211 callbacks.
eth_out = out / 'ethernet'
eth_out.mkdir(parents=True, exist_ok=True)
eth_abi_path = ref / 'net-ether-26C5035r.json'
eth_abi = json.loads(eth_abi_path.read_text())
require(eth_abi['kernelcache_sha256'] == ctx['abi']['kernelcache_sha256'], 'Ethernet fixture of the same collection')
macsdk = run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
ionet = tree / '.cache/IONetworkingFamily-188'
if not (ionet / 'IONetworkController.h').is_file():
    subprocess.run(['git', 'clone', '-q', '--depth', '1', '--branch', 'IONetworkingFamily-188',
                    'https://github.com/apple-oss-distributions/IONetworkingFamily.git', str(ionet)], check=True)
ionet_include = eth_out / 'include/IOKit'
ionet_include.mkdir(parents=True, exist_ok=True)
if not (ionet_include / 'network').exists():
    (ionet_include / 'network').symlink_to(ionet)
eth_src = device / 'package/yoga-usb/YogaEthernet.cpp'
sql_root = os.environ.get('YOGA_SQLSEC_ROOT')
eth_extra = ()
if sql_root:
    adapter = device / 'package/yoga-wifi/ethernet.py'
    wifi = runpy.run_path(str(adapter))
    wifi['verify_fixture'](eth_abi)
    include = eth_out / 'include/YogaWifiEthernet.inc'
    template, ops = wifi['generate'](Path(sql_root).resolve(), include)
    extra_sources += [adapter, template, ops, include]
    eth_extra = ('-DYOGA_EN0_WIFI=1', f'-DYOGA_ETHERNET_INTERFACE_SIZE={eth_abi["interface_instance_size"]}',
                 '-I', str(ops.parent))
compile_cpp(eth_src, eth_out / 'YogaEthernet.o',
            ('-I', str(eth_out / 'include'),
             '-idirafter', f'{macsdk}/System/Library/Frameworks/Kernel.framework/Headers',
             f'-DYOGA_ETHERNET_CONTROLLER_SIZE={eth_abi["instance_size"]}', *eth_extra))
eth_raw = (eth_out / 'YogaEthernet.o').read_bytes()
eth_found = object_symbols(eth_raw)
eth_pure = int(eth_abi['pure_target'], 16)
eth_bindings = {n: int(v, 16) + slide for n, v in eth_abi['bindings'].items()}
eth_family = tuple(f'{len(c)}{c}' for c in (
    'IONetworkController', 'IOEthernetController', 'IONetworkMedium',
    'IONetworkInterface', 'IOEthernetInterface', 'IOOutputQueue'))
eth_used = {n for n, _, k in eth_found if k == 1 and any(c in n for c in eth_family)}


def ethernet_table(cls, base, key):
    slots = [(int(t, 16), int(d, 16)) for t, d in eth_abi[key]]
    vt = f'__ZTV{len(cls)}{cls}'
    own = (f'__ZN{len(cls)}{cls}', f'__ZNK{len(cls)}{cls}')
    entries = object_vtable(eth_raw, eth_found, vt, len(slots) + 1)
    require(all(entries[:-1]) and not entries[-1], f'{vt}: exactly {len(slots)} {base} entries')
    for i, (name, word) in enumerate(entries[:-1]):
        target, diversity = slots[i]
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == diversity,
                f'{vt} slot {i} ({name}) signed with the original diversity {diversity:#x}')
        if name.startswith(own):
            # A qualified call may import the original overridden method.
            parent = name.replace(f'{len(cls)}{cls}', f'{len(base)}{base}', 1)
            if parent not in eth_used or parent in eth_bindings:
                continue
            name = parent
        elif not any(c in name for c in eth_family):
            require(i < BASE, f'{vt} slot {i} ({name}) is a kernel method within the IOService slots')
            continue
        require(target != eth_pure, f'{vt} slot {i}: unresolved abstract target')
        require(eth_bindings.setdefault(name, target + slide) == target + slide,
                f'{vt} slot {i} ({name}) is the original entry')
        eth_used.add(name)
    print(f'Yoga Ethernet: {vt} matches {len(slots)} {base} entries')


ethernet_table('X1EEthernet' if sql_root else 'YogaEthernet', 'IOEthernetController', 'slots')
if sql_root:
    ethernet_table('X1EWifiInterface', 'IOEthernetInterface', 'interface_slots')
for name in sorted(eth_used - set(eth_bindings)):
    require(False, f'{name}: bound to the collection')
eth_bind_objs = emit_collection_bindings(eth_out, 'eth', eth_used, eth_bindings)
eth_late = eth_out / 'YogaEthernet.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_YogaEthernet.cpp', eth_out / 'YogaEthernet.o', eth_late])
extra_objects += [eth_late, *eth_bind_objs]
extra_sources += [eth_abi_path, eth_src]
print(f'Yoga Ethernet: {len(eth_used)} original bindings')


# Disposable isolated-build witness only: link the exact qualified publisher
# without its constructor-section entry, IOKit registration or a board caller.
keyboard_audit = os.environ.get('YOGA_INERT_KEYBOARD_AUDIT')
if keyboard_audit:
    require(os.environ.get('GITHUB_ACTIONS') == 'true' and
            os.environ.get('GITHUB_REF') in ('refs/heads/lab/yoga-native-keyboard-source', 'refs/heads/feat/yoga83ed-tlmm-dpu-smmu'),
            'keyboard prelink witness only in isolated CI')
    from runpy import run_path
    auditor = device / 'tools/qualify-yoga-hid-inert-link.py'
    hid_plan = run_path(str(auditor))
    folder = Path(keyboard_audit).resolve()
    plan_path = folder / 'binding-plan.json'
    plan = json.loads(plan_path.read_text())
    obj = folder / 'YogaNativeKeyboard.o'
    digest = ctx['sha']
    require(digest(obj) == plan['object_sha256'] and
            plan['original_sha256'] == ctx['abi']['kernelcache_sha256'] and
            len(plan['bindings']) == 77 and plan['runtime_enabled'] is False,
            'inert keyboard plan provenance and original kernelcache')
    hid_plan['check_no_mod_init'](obj.read_bytes(), True)
    late = folder / 'YogaNativeKeyboard.late.o'
    if paired:
        pair_tool = device / 'tools/yoga-paired-link.py'
        late, pointer, owned_dir, native = run_path(str(pair_tool))['objects'](
            folder, plan, llvm / 'llvm-objcopy')
        event = {n: int(v, 16) for n,v in plan['event_bindings'].items()}
        extra_objects += [pointer, *emit_collection_bindings(folder, 'event', event, event)]
        plane = {n: int(v, 16) for n,v in plan['plane_bindings'].items()}
        require(plane.keys() == run_path(str(pair_tool))['PLANE'], 'exact IOSurface provider')
        extra_objects += emit_collection_bindings(folder, 'plane', plane, plane)
        extra_sources += [pair_tool, pointer, folder / 'event/report.json']
    else:
        run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
             '--globalize-symbol=' + hid_plan['LATE'], obj, late])
    hid_plan['check_no_mod_init'](late.read_bytes(), False)
    bindings = {n: int(v, 16) for n, v in plan['bindings'].items()}
    extra_objects += [late, *emit_collection_bindings(folder, 'keyboard', bindings, bindings)]
    if os.environ.get('YOGA_OWNED_QUP0_BUILD') == '1':
        report = json.loads((folder / 'report.json').read_text())
        if not paired:
            native = report['owned_provider_compile']['objects']
            owned_dir = folder / 'owned-input'
        expected = {'YogaQup0KeyboardOwner.o', 'YogaPhysicalInput.o', 'YogaOwnedInputSession.o',
                    'YogaPrecisionTouchpad.o',
                    'YogaSnapI2CProof.o', 'YogaKeyboardWorker.o', 'geni-i2c.o',
                    'hid-rdesc.o', 'i2c-hid.o', 'hid-keyboard.o', 'hid-pointer.o'}
        if paired:
            expected.add('YogaPointerWorker.o')
        require(set(native) == expected, 'exact source-owned Yoga input units')
        for name, expected_sha in sorted(native.items()):
            old = owned_dir / name
            require(digest(old) == expected_sha, 'qualified original ARM64e compiler output ' + name)
            if name == 'YogaQup0KeyboardOwner.o':
                new = owned_dir / 'YogaQup0KeyboardOwner.late.o'
                hid_plan['check_no_mod_init'](old.read_bytes(), True)
                run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
                     '--globalize-symbol=__GLOBAL__sub_I_YogaQup0KeyboardOwner.cpp', old, new])
                hid_plan['check_no_mod_init'](new.read_bytes(), False)
                extra_objects.append(new)
                extra_sources.append(new)
            else:
                extra_objects.append(old)
            extra_sources.append(old)
        print('Included the verified source-owned QUP0 keyboard lifecycle and donor FIFO')
    extra_sources += [obj, late, plan_path, auditor,
                      device / 'tools/check-yoga-hid-slot-abi.py',
                      device / 'tools/check-yoga-legacy-input-link.py',
                      device / 'package/yoga-input-lab/YogaNativeKeyboard.cpp']
    print('Yoga keyboard inert link only: 334 typed slots, no automatic initialization')

archive = out / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
ctx['run'](['xcrun', 'ar', 'rcs', archive, ctx['late'], out / 'original-bindings.o',
            out / 'original-addresses.o', out / 'LegacyDisplayProbe.o', out / 'LegacyDisplaySupport27.o',
            *extra_objects])
sources = [builder, abi_path, probe, probe.with_name('YogaXr10Scanout.h'), probe.with_name('YogaColourPlane.h'),
           device / 'package/yoga-metal/YogaB3A8.h',
           *sorted((device / 'package/yoga-dpu').glob('*.h')),
           display_scripts / 'yoga_display_source.py', display_scripts / 'yoga-display.patch',
           display_scripts / 'yoga-flip.patch', display_scripts / 'yoga-retirement.patch',
           *([display_scripts / 'gop-retire.patch'] if paired else []),
           *sorted((device / 'package/yoga-display').glob('*.h')),
           *sorted((device / 'package/yoga-display').glob('*.inc')),
           driver, compiler, staged, Path(__file__).resolve(), *extra_sources,
           *sorted((tree / 'drivers/GopFramebuffer').glob('*.h')),
           tree / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp']
sha = ctx['sha']
report = dict(source_sha256={str(p): sha(p) for p in sources},
              archive_sha256=sha(archive), kernelcache_sha256=ctx['abi']['kernelcache_sha256'],
              generated_abi_sha256=sha(out / 'OriginalLegacyFramebufferABI.h'),
              compiled_object_sha256=sha(ctx['obj']), bindings={n: hex(v) for n, v in ctx['bindings'].items()},
              virtual_entries=len(ctx['slots']), owned_entries=ctx['owned'], inherited_native_entries=ctx['native'],
              original_bindings='fixed-collection-addresses', original_instructions_modified=False)
(out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
print('Yoga GOP framebuffer archive', sha(archive))
