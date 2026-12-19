#!/usr/bin/env python3
"""Exercise UniXNU's real FDT converter and board flags, without creating an ESP."""
from pathlib import Path
from runpy import run_path
import argparse
import struct
import subprocess
import sys
import tempfile
import tomllib

DEVICE = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("unixnu", type=Path, help="pinned UniXNU framework checkout")
    args = ap.parse_args()
    sys.path.insert(0, str(args.unixnu.resolve() / "scripts"))
    from unixnu import devicetree

    overlay = run_path(str(DEVICE / "tools/prepare-yoga-qup0-resource-adt.py"))
    parser = overlay["parse"]
    tools = run_path(str(DEVICE / "tools/pack-stage1-esp.py"))
    board = tomllib.loads((DEVICE / "board.toml").read_text())
    dts = DEVICE / "dts/yoga_slim7x.dts"
    with tempfile.TemporaryDirectory() as folder:
        dtb = Path(folder) / "yoga.dtb"
        subprocess.run(["dtc", "-q", "-I", "dts", "-O", "dtb", "-i", str(dts.parent),
                        "-o", str(dtb), str(dts)], check=True)
        # Test-only synthetic identifier. The generated ADT stays in memory.
        initial = devicetree.generate(dtb, board, unique_chip_id="1", root_policies=True,
                                      data=True, trust=True, addon=True)
    paired = overlay["plan"](initial, relative_pointer=True, mdss=True, native_irq=True)
    basic = overlay["plan"](initial)
    for blob in (initial, basic, paired):
        tools["check_trust_mapping"](blob, expect_addon=True)
    original = parser(initial).child(b"arm-io")
    bus = parser(paired).child(b"arm-io")
    keyboard = bus.child(b"yoga-kbd-qup0").props
    display = bus.child(b"yoga-mdss").props
    if (bus.props["ranges"].data != original.props["ranges"].data or
            len(bus.props["ranges"].data) != 24 or
            any(key in props for props in (keyboard, display) for key in ("reg", "ranges")) or
            struct.unpack("<6I", keyboard["yoga-keyboard-irq-domain"].data) != (2, 67, 8, 208, 88, 563) or
            struct.unpack("<3I", keyboard["yoga-keyboard-pdc-owner"].data) != (88, 2, 24) or
            struct.unpack("<3I", keyboard["yoga-legacy-pointer-hid"].data) != (0x2c, 0x20, 3) or
            struct.unpack("<5I", display["dpu-topology"].data) != (1, 3, 5, 0, 1) or
            struct.unpack("<2I", display["mdss-stream"].data) != (0x1c00, 2)):
        raise SystemExit("generated board overlay does not match Yoga 83ED")
    base = tools["compose_kernel_args"](board["payload"], True, tools["KEYBOARD_LAB_PROFILE"])
    flags = tools["paired_args"](base,native=True)
    if not {"outside-bs=0","outside-splash-tail=0","yoga-usb-root=1","ytp=1"}.issubset(flags.split()):
        raise SystemExit("required USB or display pool arguments were lost")
    for conflict in ("outside-bs=1", "outside-unused-pil=1", "outside-splash-tail=1"):
        try:
            tools["paired_args"](base+" "+conflict,native=True)
        except ValueError:
            continue
        raise SystemExit("conflicting outside RAM selector accepted")
    worst = tools["checked_boot_args"](flags, tools["MAX_USB_RAM_SUFFIX"])
    print(f"PASS real FDT to ADT {len(initial)} -> {len(paired)} bytes, GPIO67, DP3, "
          f"unchanged ranges and trust slots, arguments with maximum suffix {len(worst)}/1023")


if __name__ == "__main__":
    main()
