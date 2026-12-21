#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline Yoga timing handoff check. Requires checked-out GopFramebuffer and sqlsec sources."""
import argparse
from hashlib import sha256
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "package/yoga-dpu"


def checked(path, expected):
    content = path.read_bytes().replace(b"\r\n", b"\n")
    if sha256(content).hexdigest() != expected:
        raise SystemExit(f"{path} differs from pinned upstream source")
    return content.decode("utf-8")


def run(*args):
    subprocess.run(args, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gop", type=Path, help="UniXNU/GopFramebuffer checkout")
    parser.add_argument("display", type=Path, help="sqlsec tools/stage1-kc/native-display")
    parser.add_argument("--qemu", action="store_true", help="also run static AArch64 Linux test on qemu-aarch64")
    parser.add_argument("--link", action="store_true", help="also link the standalone arm64e hook with ld64.lld")
    args = parser.parse_args()
    gop = checked(args.gop / "NativeLegacyDisplay.cpp",
                  "59b4473102808d2ccf8e946d35e813e251f94c0de42fba6de97859c4b9641643")
    checked(args.display / "X1EDpuTiming.h",
            "16720f68ae025b7060e7c782ac59be77ac1858c1ef3568990c7810a94a466a7a")
    declaration = 'extern "C" __attribute__((weak)) unsigned native_legacy_refresh_hz(void) {'
    begin = gop.index(declaration)
    hook = gop[begin:gop.index("\n}", begin) + 2]
    board = (ROOT / "package/yoga-usb/YogaDisplay.cpp").read_text()
    begin = board.index("unsigned native_legacy_refresh_hz(void) {")
    override = board[begin:board.index("\n}", begin) + 2]
    if not (board.index("PE_current_console(&v)") < board.index("yoga::dpu::bindGop(")
            < board.index("display->start(nub)")):
        raise SystemExit("Expected validated GOP handoff before display startup")
    nm = shutil.which("llvm-nm") or shutil.which("llvm-nm-18")
    if not nm:
        raise SystemExit("llvm-nm required to check the standalone Mach-O object")
    with tempfile.TemporaryDirectory(prefix="yoga-dpu-") as temp:
        work = Path(temp)
        # Test declaration only. Full Darwin kernel compilation still needs XNU headers.
        (work / "pexpert").mkdir()
        (work / "pexpert/pexpert.h").write_text(
            'extern "C" int PE_parse_boot_argn(const char *, void *, int);\n')
        weak = work / "gop-hook.cpp"
        weak.write_text("#include <pexpert/pexpert.h>\n" + hook + "\n")
        flags = ["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1",
                 "-I", work, "-I", PACKAGE, "-I", args.display]
        host = [*flags, "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        test = ROOT / "tests/yoga-dpu-timing.cpp"
        src = work / "board-hook.cpp"
        src.write_text('#include "YogaPanelClock.h"\n#include <pexpert/pexpert.h>\n'
                       'extern "C" ' + override + '''
bool bind(unsigned w, unsigned h, unsigned stride, unsigned depth, unsigned rotate) {
    return yoga::dpu::bindGop(w,h,stride,depth,rotate);
}
yoga::dpu::Measurement sample(yoga::dpu::Owner const &owner) {
    return yoga::dpu::sampleForStart(owner);
}
''')
        app = work / "test"
        run(*host, "-DUPSTREAM_ALONE", weak, test, "-o", app)
        run(app)
        run(*host, weak, test, src, "-o", app)
        run(app)
        if args.qemu:
            run(*flags, "--target=aarch64-linux-gnu", "-static",
                weak, test, src, "-o", app)
            run("qemu-aarch64", app)
            print("QEMU user-mode AArch64 Linux replay passed")
        # Verify strong symbol and imports independently of the host link.
        obj = work / "handoff.o"
        darwin = [*flags, "-target", "arm64e-apple-ios26.0", "-ffreestanding", "-nostdinc++",
                  "-fno-exceptions", "-fno-rtti", "-c"]
        run(*darwin, src, "-o", obj)
        symbols = subprocess.check_output([nm, obj], text=True)
        imports = {line.split()[-1] for line in symbols.splitlines() if " U " in line}
        if " T _native_legacy_refresh_hz" not in symbols or imports != {"_PE_parse_boot_argn"}:
            raise SystemExit("Unexpected arm64e symbols\n" + symbols)
        print("arm64e freestanding object verified, single external PE_parse_boot_argn")
        if args.link:
            ld = shutil.which("ld64.lld") or shutil.which("ld64.lld-18")
            if not ld:
                raise SystemExit("ld64.lld required for --link")
            stub = work / "boot.cpp"
            assert re.findall(r'"vsync=(\d+)"', (ROOT/'board.toml').read_text()) == ['90']
            stub.write_text('#include <pexpert/pexpert.h>\n'
                            'extern "C" int PE_parse_boot_argn(const char *s,void *out,int n){'
                            'if(n==4 && !s[5]){*static_cast<unsigned *>(out)=90;return 1;}return 0;}\n')
            weak_obj, boot_obj = work / "upstream.o", work / "boot.o"
            run(*darwin, weak, "-o", weak_obj)
            run(*darwin, stub, "-o", boot_obj)
            # Include the callback and slot 301 from the materialized paired
            # adapter. Only the SDK timer, family and timebase are simulated.
            stage = runpy.run_path(str(ROOT/'scripts/yoga_display_source.py'))['materialize']
            staged = stage(gop, retire=True, provider=True)
            begin = staged.index('    bool getRefreshAttributes(uint64_t *words,bool fixed) override {')
            attributes = staged[begin:staged.index('\n    }', begin)+6]
            begin = staged.index('void yoga::dpu::hamoa::followPanelRate(')
            callback = staged[begin:staged.index('\n}', begin)+2]
            adapter = work/'refresh.cpp'
            adapter.write_text('''#include "YogaHamoaMdss.h"
#include <pexpert/pexpert.h>
extern "C" unsigned native_legacy_refresh_hz();
class IOService {};
struct IOMobileFramebufferLegacy : IOService {
    virtual bool getRefreshAttributes(uint64_t *,bool) {return true;}
};
struct NativeLegacyDisplay : IOMobileFramebufferLegacy {
    bool primary=true, bootMapping=true, yogaStopping=false, yogaPaused=false, vsyncArmed=true;
    uint64_t vsyncInterval=0,vsyncPllAnchor=0,measuredPeriod=0,lastConfirmedLatchAbs=0;
    unsigned vsyncHz=60;
    struct Timer {void cancelTimeout(){}} timer,*vsyncTimer=&timer;
    struct Est {void reset(){}} periodEst;
    NativeLegacyDisplay *getWorkLoop(){return this;}
    bool inGate(){return true;}
    void armVsync(){vsyncArmed=true;}
    void nanoseconds_to_absolutetime(uint64_t n,uint64_t *v){*v=n;}
    void native_legacy_vsync_observed(unsigned,unsigned){}
    bool native_legacy_set_refresh_properties(void *){return true;}
#include "../yoga-display/YogaMeasuredVsync.inc"
''' + attributes + '\n};\n' + callback + '''
extern "C" bool checkAttributes(NativeLegacyDisplay *display,uint64_t *words) {
    return display->NativeLegacyDisplay::getRefreshAttributes(words,false);
}
#ifdef YOGA_HOST_RATE
int main(){
    NativeLegacyDisplay display;
    uint64_t words[4]{};
    if(!checkAttributes(&display,words) || words[0]!=(1ull<<32)/90 ||
       words[1]!=11111111 || words[2]!=words[0] || words[3]!=words[1]) return 1;
    yoga::dpu::hamoa::followPanelRate(&display,90103);
    return !checkAttributes(&display,words) || words[0]!=(1ull<<32)/90 ||
           words[2]!=words[0] || words[1]!=display.vsyncInterval || words[3]!=words[1] ||
           display.vsyncInterval!=11111111 || display.vsyncHz!=90;
}
#endif
''')
            run(*host, '-DYOGA_HOST_RATE', adapter, src, stub, '-o', app)
            run(app)
            adapter_obj = work/'refresh.o'
            run(*darwin, '-fapple-kext', adapter, '-o', adapter_obj)
            linked, layout = work / "hook.dylib", work / "hook.map"
            run(ld, "-arch", "arm64e", "-platform_version", "ios", "26.0", "26.0",
                "-dylib", "-undefined", "error", "-map", layout, "-o", linked, weak_obj, obj, boot_obj, adapter_obj)
            table = layout.read_text().split("# Dead Stripped Symbols:")[0].splitlines()
            selected = [line for line in table if line.rstrip().endswith(" _native_legacy_refresh_hz")]
            board_ids = [re.search(r"\[\s*(\d+)\]", line).group(1) for line in table
                         if line.rstrip().endswith(str(obj))]
            if (len(selected) != 1 or len(board_ids) != 1 or
                    not re.search(r"\[\s*" + board_ids[0] + r"\]", selected[0])):
                raise SystemExit("Check board hook resolution in link map\n" + "\n".join(table))
            print("Standalone strong board hook selected by Mach-O linker")


if __name__ == "__main__":
    main()
