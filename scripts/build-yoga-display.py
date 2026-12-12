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

body = once(gop.read_text(), 'IOService *display=OSDynamicCast(IOService,object);', """
        bool fallback=false;
        if(!object && (loaded==kOSReturnSuccess || loaded==kOSKextReturnStartStopError)) {
            fallback=true;
            object=OSMetaClass::allocClassWithName("AppleDisplay");
        }
        IOService *display=OSDynamicCast(IOService,object);
        if(display && !display->metaCast("IODisplay")) display=nullptr;""")
body = once(body, 'if(display && edid && display->init()) {', r"""
        const bool initialized=display && edid && edid->getLength()==256 && display->init();
        IOLog("Yoga panel: fallback=%u allocated=%u display=%u edid=%u init=%u\n",
              unsigned(fallback),unsigned(object!=nullptr),unsigned(display!=nullptr),
              edid?unsigned(edid->getLength()):0u,unsigned(initialized));
        if(initialized) {""")
# Metadata only. IODisplay::start expects an IOFramebuffer connection,
# which the mobile family does not supply. Do not start a second scanout.
body = once(body, 'attached=display->attach(self);', """
            OSObject *uuid=self->getProperty("IOMFBUUID");
            if(uuid)display->setProperty("IOMFBUUID",uuid);
            attached=display->attach(self);""")
staged.write_text(body)
script = once(driver.read_text(), 'from kernel_target import',
              f'sys.path.insert(0, {str(driver.parent)!r})\nfrom kernel_target import')
script = once(script, 'ROOT = Path(__file__).resolve().parents[1]', f'ROOT = Path({str(tree)!r})')
script = once(script, "source = ROOT / 'drivers' / directory / filename", f'source = Path({str(staged)!r})')
script = once(script, "command += ['-I', str(out)]",
              f"command += ['-I', str(out), '-I', {str(gop.parent)!r}]")
compiler.write_text(script)
recipe = once(recipe, "ROOT / 'scripts/build-arm-driver.py'", 'yoga_driver')
sys.path.insert(0, str(tree / 'scripts'))
ctx = dict(__file__=str(tree / 'scripts/build-yoga-display.py'), yoga_abi=abi_path, yoga_probe=probe, yoga_driver=compiler)
exec(compile(recipe, str(builder), 'exec'), ctx)
out = ctx['OUT']
archive = out / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
ctx['run'](['xcrun', 'ar', 'rcs', archive, ctx['late'], out / 'original-bindings.o',
            out / 'original-addresses.o', out / 'LegacyDisplayProbe.o', out / 'LegacyDisplaySupport27.o'])
sources = [builder, abi_path, probe, driver, compiler, staged, Path(__file__).resolve(), *sorted((tree / 'drivers/GopFramebuffer').glob('*.h')),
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
