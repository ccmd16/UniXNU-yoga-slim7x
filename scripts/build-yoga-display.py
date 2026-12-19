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

# Apply the four display-only hunks from UniXNU/GopFramebuffer
# 33e1ccbdc01a468db634ec8f6241743b627ede19 to a private copy.
# The pinned ABI and Yoga CPU-copy completion contract remain unchanged.
source_text = gop.read_text()
if os.environ.get("GITHUB_REF") == "refs/heads/codex/yoga-83ed-input-lifecycle":
    import subprocess
    import tempfile
    with tempfile.TemporaryDirectory() as scratch:
        local = Path(scratch) / gop.name
        local.write_text(source_text)
        subprocess.run(["git", "apply", "--no-index", str(device / "scripts/gop-retire.patch")],
                       cwd=scratch, check=True)
        source_text = local.read_text()
body = once(source_text, 'IOService *display=OSDynamicCast(IOService,object);', """
        bool fallback=false;
        if(!object && (loaded==kOSReturnSuccess || loaded==kOSKextReturnStartStopError)) {
            fallback=true;
            object=OSMetaClass::allocClassWithName("AppleDisplay");
        }
        IOService *display=OSDynamicCast(IOService,object);
        if(display && !display->metaCast("IODisplay")) display=nullptr;""")
# X1E firmware scanout is a pixel buffer. Keep the original map on a
# different layout or an unavailable WC mapping. The existing code checks
# the resulting physical address and extent before it can be used.
body = once(body, 'IOMemoryMap *mapping=provider->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);',
            """IOMemoryMap *mapping=nullptr;
        if(yoga::yogaGopRaster(video.v_baseAddr,video.v_rowBytes,video.v_width,video.v_height))
            mapping=provider->mapDeviceMemoryWithIndex(0,kIOMapWriteCombineCache);
        const bool yogaWc=(mapping!=nullptr);
        if(!mapping)mapping=provider->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);""")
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
# macOS 27.3 WindowServer selects 2-plane RGB10A8_2P_XR10 ('b3a8', 0x62336138)
# for the 2944x1840 OLED panel even with BGR10A2/XR10 capabilities withheld.
# Read the packed colour plane via the retained IOSurface interface.
# This ABI also exposes a global row pitch that may belong to the alpha plane.
body = once(body,
            'static inline bool nativeHalf(uint32_t format,uint32_t planes) {return format==0x52476841 && !planes;}\n'
            'static inline bool nativeScanoutFormat(uint32_t format,uint32_t planes) {return nativeBgra(format,planes) || nativeHalf(format,planes);}',
            """static inline bool nativeHalf(uint32_t format,uint32_t planes) {return format==0x52476841 && !planes;}
static inline bool nativeXr10(uint32_t format,uint32_t planes) {return format==0x62336138 && planes==2;}
static inline uint64_t nativeSourcePitch(OSObject *s,uint32_t fmt,uint32_t planes,yoga::ColourPlane &p) {
    if(!nativeXr10(fmt,planes))return native_legacy_surface_stride(s);
    p=yoga::queryColour(s);
    const bool ok=p.valid(native_legacy_surface_width(s),native_legacy_surface_height(s),
                          native_legacy_surface_allocation(s));
    yoga_colour_observed(p.base,p.offset,p.stride,p.element,ok);
    return ok?p.stride:0;
}
static inline bool nativeScanoutFormat(uint32_t format,uint32_t planes) {return nativeBgra(format,planes) || nativeHalf(format,planes) || nativeXr10(format,planes);}
""")
body = once(body,
            '                    const uint32_t format=native_legacy_surface_format(surface),planes=native_legacy_surface_planes(surface);\n'
            '                    if(native_legacy_surface_width(surface)>=width && native_legacy_surface_height(surface)>=height &&\n'
            '                       nativeScanoutFormat(format,planes) &&\n'
            '                       memory && memory->metaCast("IOMemoryDescriptor") &&\n'
            '                       native_legacy_surface_bounds(width,height,native_legacy_surface_stride(surface),\n'
            '                           native_legacy_surface_allocation(surface),memory->getLength())) {',
            '                    const uint32_t format=native_legacy_surface_format(surface),planes=native_legacy_surface_planes(surface);\n'
            '                    yoga::ColourPlane candidatePlane{};\n'
            '                    const uint64_t effStride=nativeSourcePitch(surface,format,planes,candidatePlane);\n'
            '                    if(native_legacy_surface_width(surface)>=width && native_legacy_surface_height(surface)>=height &&\n'
            '                       nativeScanoutFormat(format,planes) &&\n'
            '                       memory && memory->metaCast("IOMemoryDescriptor") &&\n'
            '                       native_legacy_surface_bounds(width,height,effStride,\n'
            '                           native_legacy_surface_allocation(surface),memory->getLength())) {')
body = once(body,
            '        uint64_t sourceStride=native_legacy_surface_stride(surface);',
            '        yoga::ColourPlane colour{};\n'
            '        uint64_t sourceStride=nativeSourcePitch(surface,native_legacy_surface_format(surface),native_legacy_surface_planes(surface),colour);')
body = once(body,
            '        const bool half=nativeHalf(format,planes);',
            '        const bool half=nativeHalf(format,planes);\n'
            '        const bool xr10=nativeXr10(format,planes);')
body = once(body, 'void *shadow=nullptr;uint64_t shadowBytes=0;bool shadowValid=false;',
            'void *shadow=nullptr;uint64_t shadowBytes=0;bool shadowValid=false;\n'
            '    yoga::Xr10ShadowLayout xr10ShadowLayout{};bool xr10RawEnabled=false,xr10Dense=false;\n'
            '    unsigned shadowGeneration=0;')
body = once(body, '        startVsync();startDirect();return true;',
            '        unsigned raw=0;PE_parse_boot_argn("fb-xr10-raw-shadow",&raw,sizeof(raw));\n'
            '        xr10RawEnabled=(raw==1);\n'
            """        startVsync();startDirect();
        // The GOP consumer also waits on Adreno. Keep the existing
        // retry timer even if completion notifications are unavailable.
        if(!directOn && !fenceTimer && (&native_adreno_fences || &native_adreno_fences_detail)) {
            if(auto *wl=getWorkLoop()) {
                fenceTimer=IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::fenceFired);
                if(fenceTimer && wl->addEventSource(fenceTimer)!=kIOReturnSuccess) {
                    OSSafeReleaseNULL(fenceTimer);
                }
            }
        }
        if(primary && bootMapping && !directOn && fenceTimer && !fenceWakeSource &&
           &native_adreno_arm_display_watch && &native_adreno_disarm_display_watch &&
           &native_adreno_register_display_wake) {
            if(auto *loop=getWorkLoop()) {
                unsigned enabled=1;
                PE_parse_boot_argn("gop-fence-irq",&enabled,sizeof(enabled));
                if(enabled) {
                    fenceWakeSource=IOInterruptEventSource::interruptEventSource(this,&NativeLegacyDisplay::fenceWakeFired);
                    if(fenceWakeSource) {
                        if(loop->addEventSource(fenceWakeSource)==kIOReturnSuccess) {
                            fenceWakeSource->enable();
                            native_adreno_register_display_wake(&NativeLegacyDisplay::fenceWakeCallback,this);
                            gopFenceIrq=true;
                            yoga_gop_wake(0);
                        } else OSSafeReleaseNULL(fenceWakeSource);
                    }
                }
            }
        }
        return true;""")
# Reuse the pinned Adreno740 global target, callback and synchronous unregister.
# No physical page inference. A signal only schedules another gpuWrote check.
# On missed signals limit the fallback delay to 1ms, not the direct path's
# 12ms latch interval. A cancelled watch may have queued an earlier interrupt.
body = once(body, '            fenceTimer->setTimeoutUS(12000);',
            """            if(!directOn)yoga_gop_wake(1);
            fenceTimer->setTimeoutUS(directOn?12000:1000);""")
body = once(body, '        if(!fenceFor && !stagedRequest && !transferred)return;',
            """        if(!directOn) {
            if(!fenceFor || (fromIrq && !fenceWatchArmed))return;
            if(fenceWatchArmed)yoga_gop_wake(fromIrq?2:3);
        }
        if(!fenceFor && !stagedRequest && !transferred)return;""")
body = once(body, '        if(&native_adreno_register_display_wake)native_adreno_register_display_wake(nullptr,nullptr);',
            '        if(fenceWakeSource && &native_adreno_register_display_wake)native_adreno_register_display_wake(nullptr,nullptr);')
body = once(body, '        const bool xr10=nativeXr10(format,planes);',
            '        const bool xr10=nativeXr10(format,planes);\n'
            """        if(!xr10)xr10ShadowLayout.forOrdinary(shadowValid);
        if(xr10) {
            const bool globalFence=&native_adreno_fences || &native_adreno_fences_detail;
            const bool first=fenceFor!=request;
            const auto decision=yoga::xr10GopFence(globalFence || &native_adreno_surface_fence,
                globalFence,fenceTimer!=nullptr,[&]{return gpuWrote(request);});
            if(decision==yoga::Xr10FenceDecision::NoRetry) {
                yoga_xr10_fence(0);
                native_legacy_transfer_observed(kIOReturnNotReady,request,0);
                return;
            }
            if(decision==yoga::Xr10FenceDecision::Waiting) {
                if(first)yoga_xr10_fence(1);
                transferred=true;
                return;
            }
            if(decision==yoga::Xr10FenceDecision::Ready)yoga_xr10_fence(2);
        }""")
# #89 measured the row conversion but omitted the source mapping and cache
# maintenance that precede each copy. Preserve the ordering and cover every read.
mapping = '        IOMemoryMap *source=memory->map(kIOMapAnywhere|kIOMapReadOnly|kIOMapCopybackCache);'
flush = '        flush_dcache64((addr64_t)source->getVirtualAddress(),(unsigned)source->getLength(),false);'
body = once(body, mapping, '        const uint64_t mapStart=xr10?yogaXrTicks():0;\n' + mapping +
            '\n        const uint64_t mapEnd=xr10?yogaXrTicks():0;')
body = once(body, flush, """        const uint64_t mappedBytes=source->getLength();
        const uintptr_t mapVA=source->getVirtualAddress();
        if(xr10 && (!sourceStride || !colour.mapped(mapVA,mappedBytes,allocation))) {
            shadowValid=false;
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
        }
        const uint64_t skip=xr10 ? colour.base+colour.offset : 0;
        const uintptr_t baseVA=mapVA+skip;
        uint64_t flushBytes=mappedBytes;
        if(xr10) {
            unsigned fullFlush=0;
            PE_parse_boot_argn("fb-xr10-full-flush",&fullFlush,sizeof(fullFlush));
            if(!fullFlush && !skip) flushBytes=yoga::xr10FlushBytes(mapVA,
                mappedBytes,allocation,sourceStride,width,height);
        }
        const uint64_t flushStart=xr10?yogaXrTicks():0;
        // Only the validated, tightly packed colour plane can take this path.
        // Keep the mapping retained through the join and preserve full-flush diagnostics.
        if(flushBytes==mappedBytes || !yoga_flush_stripes(baseVA,flushBytes,
            [](uintptr_t a,unsigned n) {flush_dcache64((addr64_t)a,n,false);}))
            flush_dcache64((addr64_t)mapVA,(unsigned)flushBytes,false);
        const uint64_t flushEnd=xr10?yogaXrTicks():0;""")
body = once(body,
            '        if(half) {\n'
            '            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}',
            """        if(xr10) {
            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            unsigned diff=0;
            PE_parse_boot_argn("fb-xr10-diff",&diff,sizeof(diff));
            if(diff==1 && !shadow && length<=(64ull<<20)) {
                shadow=IOMallocAligned((vm_size_t)length,16384);
                if(shadow){shadowBytes=length;shadowValid=false;}
            }
            const bool canShadow=(diff==1 && shadow && shadowBytes>=length);
            const bool useRaw=(xr10RawEnabled && canShadow && width==2944 && height==1840);
            const yoga::Xr10ShadowLayout layout{width,height,sourceStride,video.v_rowBytes};
            const unsigned generation=yoga_scanout_generation();
            const bool priorValid=xr10ShadowLayout.usable(canShadow && shadowValid &&
                generation==shadowGeneration,useRaw,layout);
            const uint64_t copyStart=yogaXrTicks();
            const auto applyCopy=[&](auto copy) { return copy(
                reinterpret_cast<volatile uint32_t *>(bootMapping->getVirtualAddress()),
                bootMapping->getLength(),video.v_rowBytes,
                reinterpret_cast<const uint32_t *>(baseVA),
                mappedBytes-skip,sourceStride,width,height,
                canShadow?static_cast<uint32_t *>(shadow):nullptr,priorValid); };
            // The whole colour plane must still be flushed and compared for
            // cursor-only damage. Reuse the joined pool for that scan too.
            const bool parallel=useRaw && flushBytes<mappedBytes &&
                video.v_rowBytes==2944*4 && sourceStride==2944*4;
            const bool dense=parallel && (!priorValid || xr10Dense || yoga::xr10LooksDense(
                reinterpret_cast<const uint32_t *>(baseVA),static_cast<const uint32_t *>(shadow)));
            const uint64_t stored=parallel?applyCopy([&](auto... a) {
                return dense?yoga::copyDenseXr10<true>(a...,yoga_copy_stripes):
                    yoga::copyDenseXr10<false>(a...,yoga_copy_stripes);
            }):useRaw?applyCopy(yoga::copyXr10RawShadow):applyCopy(yoga::copyXr10Rows);
            if(stored==UINT64_MAX) {
                shadowValid=false;
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            // Compare visible bits after the join. Never log pixels.
            int band=-1;
            const bool stable=!useRaw || yoga::xr10SamplesMatch(
                reinterpret_cast<const volatile uint32_t *>(baseVA),sourceStride,
                static_cast<const uint32_t *>(shadow),&band);
            if(!stable) yoga_xr10_unstable();
            yoga_xr10_copy_observed(yogaXrTicks()-copyStart,stored,mapEnd-mapStart,flushEnd-flushStart,
                                    mappedBytes-flushBytes,useRaw);
            xr10ShadowLayout=useRaw?layout:yoga::Xr10ShadowLayout{};
            xr10Dense=useRaw && stored>2944ull*1840;
            shadowGeneration=generation;
            shadowValid=canShadow && stable && generation==yoga_scanout_generation();
            yoga_xr10_presented(traceGpuComplete?lastFenceWaitUs:0,sinceValidated(request),
                                priorValid && shadowValid?band:-1,
                                useRaw && priorValid && shadowValid?static_cast<const uint32_t *>(shadow):nullptr);
            OSSafeReleaseNULL(source);transferred=true;countFormat(9);
            obsPath(5);
            native_legacy_transfer_observed(kIOReturnSuccess,request,length);
            finishTransfer(request,false,mach_absolute_time());
            return;
        }
        if(half) {
            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}""")
# The direct and GPU-copy paths have no XR10 compositor format.
body = once(body, 'if(directOn && !half && !gpuBypass && !latchRequest) {',
            'if(directOn && !half && !xr10 && !gpuBypass && !latchRequest) {')
body = once(body, 'if(!gpuBypass && native_legacy_gpu_offer(this,memory,sourceStride,width,height,',
            'if(!gpuBypass && !xr10 && native_legacy_gpu_offer(this,memory,sourceStride,width,height,')
body = once(body,
            'primary=false;OSSafeReleaseNULL(bootMapping);IOMobileFramebufferLegacy::free();',
            'primary=false;OSSafeReleaseNULL(bootMapping);\n'
            '        if(shadow) {IOFreeAligned(shadow,shadowBytes);shadow=nullptr;shadowBytes=0;}\n'
            '        IOMobileFramebufferLegacy::free();')
body = once(body,
            'OSSafeReleaseNULL(bootMapping);bootMapping=mapping;mapping=nullptr;primary=video.v_display==1;',
            'OSSafeReleaseNULL(bootMapping);bootMapping=mapping;mapping=nullptr;primary=video.v_display==1;\n'
            '                yoga_gop_mapped(yogaWc);shadowValid=false;')
body = r'''#include "YogaXr10Scanout.h"
#include "YogaColourPlane.h"
extern "C" void yoga_colour_observed(uint64_t,uint64_t,uint64_t,uint64_t,bool);
extern "C" bool yoga_flush_stripes(uintptr_t,uint64_t,void (*)(uintptr_t,unsigned));
extern "C" bool yoga_copy_stripes(uintptr_t,uint64_t,void (*)(void *,unsigned),void *);
extern "C" unsigned yoga_scanout_generation();
extern "C" void yoga_gop_mapped(bool);
extern "C" void yoga_xr10_unstable();
extern "C" void yoga_xr10_fence(unsigned);
extern "C" void yoga_gop_wake(unsigned);
extern "C" void yoga_xr10_presented(unsigned,uint64_t,int,const uint32_t *);
extern "C" void yoga_xr10_copy_observed(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, bool);
static inline uint64_t yogaXrTicks() {
    uint64_t ticks;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(ticks)::"memory");
    return ticks;
}
''' + body
if os.environ.get('YOGA_OWNED_QUP0_BUILD') == '1' and os.environ.get('GITHUB_REF') == 'refs/heads/codex/yoga-83ed-input-lifecycle':
    body = '#define YOGA_IOSURFACE_PROVIDER 1\n' + body
staged.write_text(body)
script = once(driver.read_text(), 'from kernel_target import',
              f'sys.path.insert(0, {str(driver.parent)!r})\nfrom kernel_target import')
script = once(script, 'ROOT = Path(__file__).resolve().parents[1]', f'ROOT = Path({str(tree)!r})')
script = once(script, "source = ROOT / 'drivers' / directory / filename", f'source = Path({str(staged)!r})')
script = once(script, "command += ['-I', str(out)]",
              f"command += ['-I', str(out), '-I', {str(gop.parent)!r}, '-I', {str(probe.parent)!r}]")
compiler.write_text(script)
recipe = once(recipe, "ROOT / 'scripts/build-arm-driver.py'", 'yoga_driver')
sys.path.insert(0, str(tree / 'scripts'))
ctx = dict(__file__=str(tree / 'scripts/build-yoga-display.py'), yoga_abi=abi_path, yoga_probe=probe, yoga_driver=compiler)
exec(compile(recipe, str(builder), 'exec'), ctx)
out = ctx['OUT']
run = ctx['run']
require = ctx['require']
compile_cpp = ctx['compile_cpp']
macho = ctx['macho']
BASE = ctx['BASE']
slide = ctx['slide']
TRIPLE = ctx['TRIPLE']
sdk = ctx['sdk']
llvm = ctx['llvm']

import struct
import subprocess


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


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

# Minimal en0 IOEthernetController for macOS 26C5035r: supplies MAC for IOTimeSyncFamily / clocksyncd / WindowServer.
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
compile_cpp(eth_src, eth_out / 'YogaEthernet.o',
            ('-I', str(eth_out / 'include'),
             '-idirafter', f'{macsdk}/System/Library/Frameworks/Kernel.framework/Headers',
             f'-DYOGA_ETHERNET_CONTROLLER_SIZE={eth_abi["instance_size"]}'))
eth_raw = (eth_out / 'YogaEthernet.o').read_bytes()
eth_found = object_symbols(eth_raw)
eth_pure = int(eth_abi['pure_target'], 16)
eth_bindings = {n: int(v, 16) + slide for n, v in eth_abi['bindings'].items()}
eth_family = tuple(f'{len(c)}{c}' for c in (
    'IONetworkController', 'IOEthernetController', 'IONetworkMedium',
    'IONetworkInterface', 'IOEthernetInterface', 'IOOutputQueue'))
eth_used = {n for n, _, k in eth_found if k == 1 and any(c in n for c in eth_family)}
eth_slots = [(int(t, 16), int(d, 16)) for t, d in eth_abi['slots']]
eth_vt = '__ZTV12YogaEthernet'
eth_own = ('__ZN12YogaEthernet', '__ZNK12YogaEthernet')
eth_entries = object_vtable(eth_raw, eth_found, eth_vt, len(eth_slots) + 1)
require(all(eth_entries[:len(eth_slots)]) and not eth_entries[len(eth_slots)],
        f'{eth_vt}: exactly the {len(eth_slots)} IOEthernetController entries')
override_slot = {}
for i, (name, word) in enumerate(eth_entries[:len(eth_slots)]):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == eth_slots[i][1],
            f'{eth_vt} slot {i} ({name}) signed with the original diversity {eth_slots[i][1]:#x}')
    if name.startswith(eth_own):
        override_slot[name[len(eth_own[0]) if name.startswith(eth_own[0]) else len(eth_own[1]):]] = i
    elif any(c in name for c in eth_family):
        require(eth_slots[i][0] != eth_pure, f'{eth_vt} slot {i}: the abstract original slot is implemented')
        require(eth_bindings.setdefault(name, eth_slots[i][0] + slide) == eth_slots[i][0] + slide,
                f'{eth_vt} slot {i} ({name}) is the original entry')
    else:
        require(i < BASE, f'{eth_vt} slot {i} ({name}) is a kernel method within the IOService slots')
for name in sorted(eth_used - set(eth_bindings)):
    tail = next((name[len(q):] for q in ('__ZN20IOEthernetController', '__ZNK20IOEthernetController')
                 if name.startswith(q)), None)
    if tail in override_slot:
        eth_bindings[name] = eth_slots[override_slot[tail]][0] + slide
eth_used.update(e[0] for e in eth_entries[:len(eth_slots)] if not e[0].startswith(eth_own) and any(c in e[0] for c in eth_family))
for name in sorted(eth_used - set(eth_bindings)):
    require(False, f'{name}: bound to the collection')
eth_bind_objs = emit_collection_bindings(eth_out, 'eth', eth_used, eth_bindings)
eth_late = eth_out / 'YogaEthernet.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_YogaEthernet.cpp', eth_out / 'YogaEthernet.o', eth_late])
extra_objects += [eth_late, *eth_bind_objs]
extra_sources += [eth_abi_path, eth_src]
print(f'Yoga Ethernet: {len(eth_used)} original bindings, {eth_vt} matches {len(eth_slots)} diversities')


# Disposable isolated-build witness only: link the exact qualified publisher
# without its constructor-section entry, IOKit registration or a board caller.
keyboard_audit = os.environ.get('YOGA_INERT_KEYBOARD_AUDIT')
if keyboard_audit:
    require(os.environ.get('GITHUB_ACTIONS') == 'true' and
            os.environ.get('GITHUB_REF') in ('refs/heads/lab/yoga-native-keyboard-source', 'refs/heads/codex/yoga-83ed-input-lifecycle'),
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
    paired = os.environ.get('GITHUB_REF') == 'refs/heads/codex/yoga-83ed-input-lifecycle'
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
           device / 'package/yoga-dpu/YogaPanelClock.h',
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
