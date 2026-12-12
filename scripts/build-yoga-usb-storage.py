#!/usr/bin/env python3
"""Build the upstream verified storage runtime with the Yoga USB transport."""
import os
from pathlib import Path
import re
import shutil
import sys


TREE = Path(__file__).resolve().parents[1]
DEVICE = Path(os.environ['UNIXNU_DEVICE'])
REFERENCE = Path(os.environ['YOGA_STORAGE_REFERENCE'])
OUTPUT = TREE / 'build/yoga-usb-sources'
POLICY_LIMIT = 144 * 1024 * 1024


def replace(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f'Expected one upstream source anchor {old!r}')
    return source.replace(old, new, 1)


def body(source, signature, implementation):
    # These definitions start and end at column zero in the pinned component.
    pattern = rf'(?m)^({re.escape(signature)}[^\n]*\n)\{{\n.*?^\}}$'
    result, count = re.subn(pattern, lambda m: m[1] + '{\n' + implementation + '\n}',
                            source, flags=re.S)
    if count != 1:
        raise ValueError(f'Expected one upstream definition of {signature}')
    return result


def adapt_diagnostics(native):
    # Keep failures visible without turning an optional diagnostic into a panic.
    # Only the publisher formats the shared registry buffer, never a read worker.
    native = replace(native, '  panic ("%s", gRootDiagnosticText);',
                     r'  IOLog ("Yoga root: %s\n", gRootDiagnosticText);')
    native = replace(native, '  char label[32] = {};', '''  char label[32] = {};
  uint32_t yogaReadSeen = 0;
  uint32_t yogaReadError = 0;''')
    native = replace(native, '    rootDiagnosticFailure ("root window read failed");',
                     r'''    native_ufs_root_failure = "root window read failed";
    __atomic_store_n (&yogaReadError, static_cast<uint32_t> (result), __ATOMIC_RELAXED);
  }
  if (gRootDiagnosticEnabled && !__atomic_exchange_n (&yogaReadSeen, 1u, __ATOMIC_RELAXED)) {
    IOLog ("Yoga root: %s first completion sector=%llu count=%llu done=%llu status=0x%x\n",
           windowLabel (), static_cast<unsigned long long> (block), static_cast<unsigned long long> (count),
           static_cast<unsigned long long> (done), static_cast<unsigned> (result));''')
    native = replace(native, '  const char *windowLabel () const { return label; }',
                     '''  const char *windowLabel () const { return label; }
  uint32_t lastReadError () const { return __atomic_load_n (&yogaReadError, __ATOMIC_RELAXED); }''')
    native = replace(native, 'static bool mediaWithUuidExists (const char *uuid, NativeUfsBlock *window)',
                     'static bool mediaWithUuidExists (const char *uuid, NativeUfsBlock *window, unsigned &candidates)')
    native = replace(native, '        if (!media) break;', '''        if (!media) break;
        ++candidates;''')
    native = replace(native, '        ready = mediaWithUuidExists (uuid, device);',
                     r'''        unsigned candidates = 0;
        ready = mediaWithUuidExists (uuid, device, candidates);
        if (gRootDiagnosticEnabled && (ready || tick % 50 == 0)) {
          IOLog ("Yoga root: window=%u %s tick=%u uuid_matches=%u ancestor=%u published=%u "
                 "total_requests=%llu bytes=%llu verified=%llu failures=%llu integrity=%u last_read_error=0x%x\n",
                 index, device->windowLabel (), tick, candidates, ready ? 1u : 0u,
                 static_cast<unsigned> (native_ufs_blocks_published),
                 static_cast<unsigned long long> (__atomic_load_n (&gWindowRequests, __ATOMIC_RELAXED)),
                 static_cast<unsigned long long> (__atomic_load_n (&gWindowBytes, __ATOMIC_RELAXED)),
                 static_cast<unsigned long long> (__atomic_load_n (&native_ufs_verified_blocks, __ATOMIC_RELAXED)),
                 static_cast<unsigned long long> (__atomic_load_n (&native_ufs_block_failures, __ATOMIC_RELAXED)),
                 __atomic_load_n (&native_ufs_integrity_failures, __ATOMIC_RELAXED), device->lastReadError ());
        }''')
    # Properties may be replaced while IOKit matching progresses.
    native = replace(native, '''    OSString *id = OSDynamicCast (OSString, entry->getProperty ("UUID"));
    OSString *bsd = OSDynamicCast (OSString, entry->getProperty (kIOBSDNameKey));''',
                     '''    OSObject *idValue = entry->copyProperty ("UUID");
    OSObject *bsdValue = entry->copyProperty (kIOBSDNameKey);
    OSString *id = OSDynamicCast (OSString, idValue);
    OSString *bsd = OSDynamicCast (OSString, bsdValue);
    IORegistryEntry *parent = entry->copyParentEntry (gIOServicePlane);''')
    native = replace(native, r'uuid=%.36s\n",', r'uuid=%.36s parent=%.32s\n",')
    native = replace(native, '                      id ? id->getCStringNoCopy () : "-");',
                     '''                      id ? id->getCStringNoCopy () : "-",
                      parent ? parent->getMetaClass ()->getClassName () : "-");
    OSSafeReleaseNULL (parent);
    OSSafeReleaseNULL (bsdValue);
    OSSafeReleaseNULL (idValue);''')
    return native


def adapt_transport():
    upstream = TREE / 'drivers/ShengUfs'
    OUTPUT.mkdir(parents=True, exist_ok=True)
    for path in upstream.glob('*.h'):
        shutil.copyfile(path, OUTPUT / path.name)
    native = (upstream / 'NativeUfs.cpp').read_text()
    native = '#include "YogaUsbTransport.h"\n' + native
    native = body(native, 'static bool hostBringUp (', '  return yogaUsbStart (why);')
    native = body(native, 'static unsigned storeMode (', '  return 0;')
    native = body(native, 'bool NativeUfs::start (', '''  unsigned enabled = 0;
  if (!PE_parse_boot_argn ("yoga-usb-root", &enabled, sizeof (enabled)) || enabled != 1 ||
      !OSDynamicCast (IOPlatformExpertDevice, provider)) return false;
  unsigned diagnostic = 0;
  PE_parse_boot_argn ("native-ufs-diagnostics", &diagnostic, sizeof (diagnostic));
  gRootDiagnosticEnabled = diagnostic == 1;
  // startRoot owns the single IOService::start call and its failure unwind.
  return startRoot (provider);''')
    native = adapt_diagnostics(native)
    (OUTPUT / 'NativeUfs.cpp').write_text(native)

    commands = (upstream / 'RootCommands.h').read_text()
    commands = body(commands, 'static IOReturn hostRead4k (', '  return yogaUsbRead4k (lun, lba, blocks, dst);')
    commands = body(commands, 'static IOReturn hostWrite4k (', '  return kIOReturnNotWritable;')
    (OUTPUT / 'RootCommands.h').write_text(commands)

    layout = (upstream / 'RootLayout.h').read_text()
    start = layout.index('  gRootDiagnostic.stage = "GPT header";')
    end = layout.index('  gRootDiagnostic.first = layout->userdataFirst;', start)
    layout = layout[:start] + '''  bzero (layout, sizeof (*layout));
  if (!yogaUsbRootRange (&layout->userdataFirst, &layout->userdataLast, why)) return false;
''' + layout[end:]
    (OUTPUT / 'RootLayout.h').write_text(layout)


def adapt_ram_block(native):
    native = replace(native, '#include "SparseDisk.h"',
                     '#include "SparseDisk.h"\n#include "YogaDataOverlay.h"\n#include "YogaDataJournal.h"')
    native = replace(native, '  bool isBig = false;', '  bool isBig = false;\n  YogaDataOverlay yogaData;\n  YogaDataJournal journal;')
    native = replace(native, '  memcpy(native_ram_block_seed_sha256,seedHash,32);',
                     '''  if (isBig && !journal.open(big, yogaData, seedHash)) {
    printf("Yoga Data: journal rejected at block %u\\n", journal.cursor);
    return false;
  }
  if (isBig) printf("Yoga Data: journal enabled=%u next=%u\\n", (unsigned)journal.enabled, journal.cursor);
  memcpy(native_ram_block_seed_sha256,seedHash,32);''')
    start = native.index('  if(isBig && !direct) {')
    end = native.index('  if(sparse.pages||isBig){', start)
    if 'return kIOReturnNotReady;' not in native[start:end]:
        raise ValueError('Unexpected packed seed write policy')
    native = native[:start] + '''  bool firstWrite = false;
  if (isBig && !direct) {
    const bool write = buffer->getDirection() == kIODirectionOut;
    actual = journal.transfer(big, yogaData, seedHash, buffer, write, block * 512, bytes, noMemory);
    firstWrite = write && actual == bytes && !yogaData.reported;
    if (firstWrite) yogaData.reported = true;
    __atomic_fetch_add(write ? &native_ram_block_writes : &native_ram_block_reads, 1, __ATOMIC_RELAXED);
    native_ram_block_resident_bytes = big.resident + yogaData.resident;
  } else ''' + native[end:].lstrip()
    native = replace(native, '  completion->action(completion->target, completion->parameter, status, actual);',
                     '''  if (firstWrite) printf("Yoga Data: first write completed, durable=%u %llu bytes\\n", (unsigned)journal.enabled, (unsigned long long)actual);
  if (status) printf("Yoga Data: block=%llu actual=%llu/%llu status=0x%x\\n",
                     (unsigned long long)block, (unsigned long long)actual, (unsigned long long)bytes, (unsigned)status);
  completion->action(completion->target, completion->parameter, status, actual);''')
    return replace(native, 'void NativeRamBlock::free()\n{', 'void NativeRamBlock::free()\n{\n  journal.clear();\n  yogaData.clear();')


def adapt_runtime():
    runtime = (REFERENCE / 'package/SourceStorage.cpp').read_text()
    start = runtime.index('// Starts the log writer')
    end = runtime.index('static const OSMetaClass *storageParent;', start)
    runtime = runtime[:start] + runtime[end:]
    runtime = runtime[:runtime.index('    // The UFS log area exists from here on')] + '}\n'
    runtime = runtime.replace('"SourceStorage: UFS ', '"SourceStorage: Yoga USB ')
    (OUTPUT / 'SourceStorage.cpp').write_text(runtime)

    policy = (REFERENCE / 'package/SourceRootPolicies.cpp').read_text()
    # This profile's 17 GiB of APFS windows require slightly over 128 MiB of
    # signed hashes. The signature, key, UUID and block checks are unchanged.
    policy = replace(policy, '128ULL * 1024 * 1024', f'{POLICY_LIMIT}ULL')
    (OUTPUT / 'SourceRootPolicies.cpp').write_text(policy)


def main():
    adapt_transport()
    ram = (TREE / 'drivers/RamBlock/NativeRamBlock.cpp').read_text()
    (OUTPUT / 'NativeRamBlock.cpp').write_text(adapt_ram_block(ram))
    adapt_runtime()
    reference_builder = TREE / 'scripts/build-sheng-source-storage.py'
    script = reference_builder.read_text()
    script = replace(script, "    boot_log_defaults = out / 'BootLogDefaults.c'\n"
                             "    boot_log_defaults.write_text(weak_defaults(device_source('BootLog.c')))\n", '')
    first = script.index('    sources = [base,')
    last = script.index('    if args.check_inputs:', first)
    script = script[:first] + '''    yoga = device / 'package/yoga-usb'
    cdc = device / 'package/yoga-cdc'
    adapted = tree / 'build/yoga-usb-sources'
    reference = Path(os.environ['YOGA_STORAGE_REFERENCE']) / 'package'
    includes += ['-I', str(yoga), '-I', str(ROOT / 'drivers/RamBlock')]
    sources = [base, adapted / 'NativeUfs.cpp', adapted / 'NativeRamBlock.cpp',
               adapted / 'SourceStorage.cpp', adapted / 'SourceRootPolicies.cpp',
               reference / 'SourceRootBinding.cpp', yoga / 'YogaUsbTransport.cpp', yoga / 'YogaBootLog.cpp',
               cdc / 'YogaUsbConsole.cpp', cdc / 'qcom-dwc3.c',
               yoga / 'xhci.c', yoga / 'usb_msc.c', ROOT / 'kits/VerifiedRoot/src/verified_root.c',
               ROOT / 'kits/VerifiedRoot/adapters/xnu_crypto.c', anchor]
    latency = None
''' + script[last:]
    script = replace(script, '        if source == base:\n',
                     "        if source in (base, adapted / 'NativeUfs.cpp'):\n")
    script = replace(script, "    (out / 'root-policies.bin').write_bytes(bundle)",
                     f"    if len(bundle) > {POLICY_LIMIT}:\n"
                     "        parser.error('Signed bundle exceeds the Yoga handoff limit')\n"
                     "    (out / 'root-policies.bin').write_bytes(bundle)")
    sys.argv = [str(reference_builder), '--device', str(DEVICE), '--policy-dir', os.environ['YOGA_ROOT_POLICIES']]
    exec(compile(script, str(reference_builder), 'exec'),
         {'__name__': '__main__', '__file__': str(reference_builder)})


if __name__ == '__main__':
    main()
