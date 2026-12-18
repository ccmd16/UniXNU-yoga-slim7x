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
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
LAB = ROOT / "package/yoga-input-lab"
USB = ROOT / "package/yoga-usb"
HID = "e31e90a24c27ad6cbe981650d12a1a4124065b03"
DONOR = "a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8"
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


def check_objects(targets, work):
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


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--apple-hid", type=Path, required=True, help="local pinned public IOHIDFamily checkout")
    cli.add_argument("--donor", type=Path, required=True, help="local pinned public Snapintosh checkout")
    cli.add_argument("--objects", action="store_true", help="also check temporary relocatable objects")
    args = cli.parse_args()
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
        if args.objects:
            try:
                check_objects(targets, Path(temp))
            except (ValueError, OSError, subprocess.SubprocessError) as e:
                print("FAIL isolated Apple SDK object check:", e, flush=True)
                return 1
        print("No boot image or uploaded artifact generated.", flush=True)
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
