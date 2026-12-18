#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run AppleClang syntax and optional disposable object checks.

Uses only Xcode's installed SDK and public header sources. No network, linker,
boot image, object upload, driver execution, kernel ABI check or UniXNU build.
"""
import argparse
import hashlib
from pathlib import Path
import platform
from runpy import run_path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
LAB = ROOT / "package/yoga-input-lab"
USB = ROOT / "package/yoga-usb"
HID = "e31e90a24c27ad6cbe981650d12a1a4124065b03"
DONOR = "a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8"
PUBLIC_FIXTURE_REF = "632d260efe314b07a481d260367b4d4984a2c4b2"
PROFILE = "macos-27.3-26C5035r"
EVENT_SHA = "9f9e51072c66a315f68438872303fa8cf851fedb96988db0216324008390f620"
KERNEL_HEADERS = "System/Library/Frameworks/Kernel.framework/Versions/A/Headers"
HID_TYPES = ("geni-i2c.h", "hid-rdesc.h", "i2c-hid.h", "hid-keyboard.h", "hid-pointer.h")
SDK_REQUIRED = {
    "YogaNativeKeyboard": ("HIDDriverKit/IOHIDDevice.h", "IOKit/IOBufferMemoryDescriptor.h"),
    "YogaNativeEventPointer": ("HIDDriverKit/IOHIDEventService.h", "IOKit/IOService.h"),
    "YogaQup0KeyboardOwner": ("IOKit/IOCommandGate.h", "IOKit/IOPlatformExpert.h", "pexpert/pexpert.h"),
    "YogaDisplay": ("IOKit/IOPlatformExpert.h", "kern/thread.h", "machine/machine_routines.h"),
    "YogaBootLog": ("IOKit/IOLib.h", "kern/thread.h", "pexpert/pexpert.h"),
}


def capture(args):
    return subprocess.check_output(args, timeout=25, text=True).strip()


def verify_git(repo, commit):
    if capture(["git", "-C", str(repo), "rev-parse", "HEAD"]) != commit:
        raise SystemExit("Unexpected public header source revision; refusing unpinned inputs.")


def blob(repo, commit, name):
    return subprocess.check_output(["git", "-C", str(repo), "show", f"{commit}:{name}"], timeout=20)


def public_headers(hid, donor, dst):
    verify_git(hid, HID)
    verify_git(donor, DONOR)

    for src, out in (("IOHIDFamily", "IOKit/hid"), ("IOHIDSystem/IOKit/hidsystem", "IOKit/hidsystem")):
        root = dst / out
        root.mkdir(parents=True, exist_ok=False)
        names = capture(["git", "-C", str(hid), "ls-tree", "-r", "--name-only", HID, "--", src])
        for name in names.splitlines():
            filename = name.removeprefix(src + "/")
            if "/" not in filename and filename.endswith(".h"):
                (root / filename).write_bytes(blob(hid, HID, name))
    event = dst / "IOKit/hidevent"
    event.mkdir()
    for filename in ("IOHIDEventService.h", "IOHIDUtility.h"):
        data = blob(hid, HID, "IOHIDFamily/" + filename)
        if filename == "IOHIDEventService.h" and hashlib.sha256(data).hexdigest() != EVENT_SHA:
            raise SystemExit("Pinned Apple EventService declaration hash mismatch.")
        (event / filename).write_bytes(data)

    for filename in HID_TYPES:
        source = "Snapintosh/drivers/snap-i2c-hid/src/" + filename
        data = blob(donor, DONOR, source)
        (dst / filename).write_bytes(data)


def syntax(command, source, sdk_root=None, timeout=45):
    label = str(source.relative_to(ROOT)) if source.is_relative_to(ROOT) else source.name
    required = SDK_REQUIRED.get(source.stem, ()) if sdk_root else ()
    missing = [name for name in required if not (sdk_root / name).is_file()]
    if missing:
        print("BLOCKED", label + ": missing installed Kernel SDK " + ", ".join(missing), flush=True)
        return False
    try:
        result = subprocess.run([*command, str(source)], cwd=ROOT, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        print("FAIL", label + ": compiler timed out", flush=True)
        return False
    print("PASS" if not result.returncode else "FAIL", label, flush=True)
    if result.stdout:
        print(result.stdout[:10000], end="" if result.stdout.endswith("\n") else "\n", flush=True)
    return result.returncode == 0


def check_macho(data):
    # Native 64-bit Mach-O relocatable, actual arm64e CPU subtype, macOS 27.
    if len(data)<32:
        raise ValueError("truncated Mach-O header")
    magic,cpu,subtype,kind,n,size,_,_=struct.unpack_from("<8I",data)
    if (magic,cpu,subtype & 0x00ffffff,kind)!=(0xfeedfacf,0x0100000c,2,1):
        raise ValueError("expected arm64e Mach-O MH_OBJECT, never an executable")
    offset=32
    end=offset+size
    if end>len(data):
        raise ValueError("truncated Mach-O load commands")
    versions=[]
    for _ in range(n):
        if offset+8>end:
            raise ValueError("truncated load-command header")
        kind,count=struct.unpack_from("<2I",data,offset)
        if count<8 or count%8 or offset+count>end:
            raise ValueError("invalid load-command bounds")
        if kind==0x32:  # LC_BUILD_VERSION
            if count<24:
                raise ValueError("truncated build-version command")
            lib,minimum,_,_=struct.unpack_from("<4I",data,offset+8)
            versions.append((lib,minimum))
        offset+=count
    if offset!=end or versions!=[(1,27<<16)]:
        raise ValueError("expected exactly one macOS 27.0 deployment target")


def check_objects(targets, work, *, relocatable=False):
    defs,imports={},{}
    for command,source,_ in targets:
        name=source.stem
        output=work/(name+".o")
        assert command.count("-fsyntax-only")==1
        args=[a for a in command if a!="-fsyntax-only"]
        compiled=subprocess.run([*args,"-c",str(source),"-o",str(output)],cwd=ROOT,timeout=60)
        if compiled.returncode:
            raise ValueError(f"object compilation failed: {source.name}")
        check_macho(output.read_bytes())
        defs[name]=set(capture(["xcrun","nm","-g","-U","-j",str(output)]).splitlines())
        imports[name]=set(capture(["xcrun","nm","-u","-j",str(output)]).splitlines())
        print(f"PASS {name}: macOS arm64e relocatable, {len(defs[name])} defined globals, "
              f"{len(imports[name])} unresolved imports (not a link)", flush=True)

    edges=[
        ("YogaKeyboardWorker","YogaOwnedInputSession","_yoga_input_poll_marker"),
        ("YogaQup0KeyboardOwner","YogaKeyboardWorker","_yoga_keyboard_worker_poll_marker"),
    ]
    for op in ("start","deliver","stop"):
        for publisher,stem in (("YogaNativeKeyboard","yoga_native_keyboard_"),
                               ("YogaNativeEventPointer","yoga_event_keyboard_"),
                               ("YogaNativeEventPointer","yoga_event_pointer_")):
            suffix=stem+op
            owner=imports["YogaQup0KeyboardOwner"]
            if stem=="yoga_event_pointer_":
                # Mach-O extra leading underscore, then Itanium ABI symbol.
                matched=[s for s in owner if s.startswith(f"__Z{len(suffix)}{suffix}")]
                if len(matched)!=1:
                    raise ValueError(f"expected a single exact C++ callback identity for {suffix}")
                symbol=matched[0]
            else:
                symbol="_"+suffix
            edges.append(("YogaQup0KeyboardOwner",publisher,symbol))

    for src,dst,symbol in edges:
        providers=[obj for obj,names in defs.items() if symbol in names]
        if symbol not in imports[src] or providers!=[dst]:
            raise ValueError(f"missing or ambiguous ordinary source edge {src} -> {dst}: {symbol}")
    print(f"PASS {len(edges)} explicit C/C++ source-object references; "
          "private platform imports and inherited ABI not verified", flush=True)
    if relocatable:
        # Only the three project-owned C translation units, no SDK libraries,
        # platform definitions, stubs, executable linkage, or constructor edits.
        names=("YogaOwnedInputSession","YogaKeyboardWorker","YogaPointerWorker")
        owned_defs=set.union(*(defs[n] for n in names))
        owned_requires=set.union(*(imports[n] for n in names))
        expected=owned_requires-owned_defs
        if not expected or "_yoga_input_poll_marker" not in owned_requires & owned_defs:
            raise ValueError("the object set does not carry a real internal edge and unresolved platform imports")
        linked=work/"YogaOwnedWorkerRelocatable.o"
        sdk=capture(["xcrun","--sdk","macosx","--show-sdk-version"])
        subprocess.run(["xcrun","ld","-r","-arch","arm64e","-platform_version","macos",
                        "27.0",sdk,"-o",str(linked),*(str(work/(n+".o")) for n in names)],
                       cwd=ROOT,timeout=60,check=True)
        check_macho(linked.read_bytes())
        got=set(capture(["xcrun","nm","-u","-j",str(linked)]).splitlines())
        if got!=expected:
            raise ValueError("relocatable link did not preserve exactly the expected unresolved imports")
        print(f"PASS Apple ld -r: {len(owned_requires & owned_defs)} owned references resolved; "
              f"{len(got)} external imports still unresolved; MH_OBJECT, never a kext/image",flush=True)


def check_hid_static(targets, work, upstream):
    """Compare authentic compiler objects to read-only, provenance-bound fixtures.
    This is not the exact UniXNU compile recipe, import closure or a final link.
    """
    verify_git(upstream, PUBLIC_FIXTURE_REF)
    abi=run_path(str(ROOT/"tools/check-yoga-hid-slot-abi.py"))
    event=run_path(str(ROOT/"tools/check-yoga-event-pointer-object.py"))
    stock=abi["load_fixture"](blob(upstream,PUBLIC_FIXTURE_REF,"scripts/hid-device-26C5035r.json"))
    retained=(ROOT/"tests/fixtures/yoga-eventservice-104-slots.json").read_bytes()
    audits=(
        ("YogaNativeKeyboard", "IOHIDDevice", "#include <IOKit/hid/IOHIDDevice.h>", len(stock["slots"])),
        ("YogaNativeEventPointer","IOHIDEventService",'#include "YogaEventServiceDeclarations.h"', 326),
    )
    for header in ("IOHIDDevice.h","IOHIDEventService.h"):
        # Generated compiler inputs are attributed without exposing their bytes.
        sdk=Path(capture(["xcrun","--sdk","macosx","--show-sdk-path"]))
        path=sdk/KERNEL_HEADERS/"HIDDriverKit"/header
        if not path.is_file():
            raise ValueError("required generated SDK header absent: "+header)
        print(f"Apple generated {header} SHA256 {abi['digest'](path.read_bytes())}",flush=True)
    print(f"Fixture stock {abi['HID_FIXTURE_BLOB']}; retained {abi['digest'](retained)}; "
          "real Apple arm64e iOS target, no exact XNU compilation database",flush=True)
    errors=[]
    for name,base,header,n in audits:
        flags,source,_=next(t for t in targets if t[1].stem==name)
        # Compile with a real iOS target; never relabel or edit Mach-O headers.
        cmd=[a for a in flags if a!="-fsyntax-only"]
        at=cmd.index("-target")+1
        cmd[at]="arm64e-apple-ios27.0"
        # Apple's public XNU makedefs/MakeInc.def declares CFLAGS_KERNEL=-mkernel
        # and CXXFLAGS_KERNEL=-fapple-kext; use the stock ABI mode, not custom
        # discriminators, generated-layout substitutions, or an inferred recipe.
        # The selected UniXNU profile runs macOS userspace on an iOS-platform
        # kernel. Its public build-xnu-4k-baseline.sh sets this definition to
        # select the actual padded macOS kext vtables; do not fake the triple.
        cmd.extend(("-mkernel","-fapple-kext","-DXNU_TARGET_OS_OSX"))
        out=work/(name+"-ios.o")
        witness=work/(name+"-witness.cpp")
        witness.write_text(header+'\n#pragma clang diagnostic ignored "-Wdeprecated-declarations"\n'
                           +'extern "C" const unsigned long long YogaHidBaseSizeWitness=sizeof('+base+');\n')
        size=work/(name+"-witness.o")
        try:
            for src,dst in ((source,out),(witness,size)):
                subprocess.run([*cmd,"-I",str(LAB),"-c",str(src),"-o",str(dst)],
                               cwd=ROOT,timeout=60,check=True)
            actual,proof=out.read_bytes(),size.read_bytes()
            observed=abi["witness_size"](proof)
            print(f"{name}: observed base size {observed}, object SHA256 {abi['digest'](actual)}, "
                  f"size witness {abi['digest'](proof)}",flush=True)
            if base=="IOHIDDevice":
                record=abi["compare"](abi["slots"](actual,n),stock,observed)
                print(f"PASS stock IOHIDDevice static size={record['instance_size']}; "
                      f"authenticated slots={record['slots']}; descriptor slot={record['descriptor_slot']}",flush=True)
            else:
                record=event["verify"](actual,proof,retained,PROFILE)
                print(f"PASS retained #104 EventService static size={record['base_instance_size']}; "
                      f"authenticated slots={record['authenticated_slots']}; "
                      "original inherited targets remain unverified",flush=True)
        except (OSError,ValueError,IndexError,KeyError,struct.error,subprocess.SubprocessError) as exc:
            errors.append(name)
            print(f"FAIL {name} ABI comparison: {exc}",flush=True)
    if errors:
        raise ValueError("static ABI evidence rejected for " + ", ".join(errors))


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--apple-hid", type=Path, required=True, help="local pinned public IOHIDFamily checkout")
    cli.add_argument("--donor", type=Path, required=True, help="local pinned public Snapintosh checkout")
    cli.add_argument("--objects", action="store_true", help="also check temporary relocatable objects")
    cli.add_argument("--owned-relocatable", action="store_true", help="link the three C workers only via Apple ld -r")
    cli.add_argument("--hid-static", type=Path, help="pinned public ABI fixture checkout for a separate iOS-target audit")
    args = cli.parse_args()
    if args.owned_relocatable and not args.objects:
        cli.error("--owned-relocatable requires --objects")
    if platform.system() != "Darwin" or platform.machine() != "arm64":
        cli.error("real arm64 macOS with Xcode 27 required; host stand-ins are not accepted")
    sdk = Path(capture(["xcrun", "--sdk", "macosx", "--show-sdk-path"]))
    sdk_version = capture(["xcrun", "--sdk", "macosx", "--show-sdk-version"])
    if sdk_version.split(".", 1)[0] != "27":
        cli.error("selected macOS SDK is " + sdk_version + "; expected 27.x")
    cc = capture(["xcrun", "--sdk", "macosx", "--find", "clang"])
    compiler = capture([cc, "--version"]).splitlines()[0]
    builtin = Path(capture([cc, "-print-resource-dir"])) / "include"
    if not (builtin / "stdint.h").is_file():
        cli.error("selected AppleClang resource headers are missing")
    if not Path(cc).is_absolute() or not compiler.startswith("Apple clang"):
        cli.error("expected Apple's Clang from the selected Xcode")
    print(f"Source {capture(['git','rev-parse','HEAD'])}; SDK {sdk_version}; {compiler}", flush=True)
    mode="syntax and disposable objects" if args.objects else "syntax only"
    print(f"Scope: {mode}. ABI, link, boot and hardware behavior are not tested.", flush=True)
    common = [cc, "-target", "arm64e-apple-macosx27.0", "-isysroot", str(sdk),
              "-fsyntax-only", "-fno-color-diagnostics", "-ferror-limit=10"]

    with tempfile.TemporaryDirectory(prefix="yoga-83ed-sdk-syntax-") as temp:
        inc = Path(temp) / "include"
        public_headers(args.apple_hid.resolve(), args.donor.resolve(), inc)
        k = sdk / KERNEL_HEADERS
        dc = [*common, "-I", str(inc), "-std=gnu11"]
        cpp = [*common, "-x", "c++", "-std=c++17", "-I", str(USB)]
        kc = [*cpp, "-nostdinc++", "-fno-exceptions", "-fno-rtti",
              "-DKERNEL=1", "-DKERNEL_PRIVATE=1", "-D__APPLE_API_PRIVATE=1",
              "-I", str(inc), "-isystem", str(k)]
        targets = [(dc, LAB / s, None) for s in
                   ("YogaOwnedInputSession.c", "YogaKeyboardWorker.c", "YogaPointerWorker.c")]
        # Public IOHIDDescriptorParser.h opportunistically imports MacTypes.h
        # when a *userspace* SDK header path is visible. The kernel publisher
        # instead gets the unmodified Kernel SDK and AppleClang resource headers.
        # Keep the rejected diagnostic visible if this real header set is incomplete.
        kext_headers = [*kc, "-nostdinc", "-isystem", str(builtin), "-ffreestanding"]
        targets += [(cpp, ROOT / "tests/yoga-xr10.cpp", None),
                    (kext_headers, LAB / "YogaNativeKeyboard.cpp", k),
                    (kc, LAB / "YogaNativeEventPointer.cpp", k),
                    ([*kc, "-DYOGA_RELATIVE_EVENT_TRIAL=1"], LAB / "YogaQup0KeyboardOwner.cpp", k),
                    (kc, USB / "YogaDisplay.cpp", k),
                    (kc, USB / "YogaBootLog.cpp", k)]
        results = [syntax(command, source, kernel) for command, source, kernel in targets]
        print(f"Apple SDK syntax: {sum(results)}/{len(results)}", flush=True)
        if not all(results):
            return 1
        ok=True
        if args.objects:
            try:
                check_objects(targets, Path(temp),relocatable=args.owned_relocatable)
            except (ValueError, OSError, subprocess.SubprocessError) as e:
                print("FAIL isolated Apple SDK object check:", e, flush=True)
                ok=False
        if args.hid_static:
            try:
                check_hid_static(targets,Path(temp),args.hid_static.resolve())
            except (ValueError, OSError, subprocess.SubprocessError) as e:
                print("FAIL isolated Apple SDK HID check:", e, flush=True)
                ok=False
        print("No boot image or uploaded artifact generated.", flush=True)
        return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
