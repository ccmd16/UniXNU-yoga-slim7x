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
    from unixnu import devicetree, profiles

    overlay = run_path(str(DEVICE / "tools/prepare-yoga-qup0-resource-adt.py"))
    parser = overlay["parse"]
    tools = run_path(str(DEVICE / "tools/pack-stage1-esp.py"))
    board = tomllib.loads((DEVICE / "board.toml").read_text())
    os_profile = args.unixnu / 'profiles/os' / board['board']['os_profile'] / 'profile.toml'
    merged = profiles.merge(tomllib.loads(os_profile.read_text()), board)
    policy = tools["desktop_policy"]
    receipt = dict(paired=True, native=True, persistence="ram-only")
    for other in (None, dict(receipt, paired=False), dict(receipt, native=False),
                  dict(receipt, persistence="disk")):
        assert policy(merged, other) is merged
    desktop = policy(merged, receipt)
    assert merged["adt"]["chosen"]["asmb"]["u64"]["lp-sip0"] == 0
    dts = DEVICE / "dts/yoga_slim7x.dts"
    with tempfile.TemporaryDirectory() as folder:
        dtb = Path(folder) / "yoga.dtb"
        subprocess.run(["dtc", "-q", "-I", "dts", "-O", "dtb", "-i", str(dts.parent),
                        "-o", str(dtb), str(dts)], check=True)
        # Test-only synthetic identifier. The generated ADT stays in memory.
        initial = devicetree.generate(dtb, board, unique_chip_id="1", root_policies=True,
                                      data=True, trust=True, addon=True)
        def generate(config):
            return devicetree.generate(dtb, config, unique_chip_id="1", root_policies=True,
                                       data=True, trust=True, addon=True)
        stock, lab = generate(merged), generate(desktop)
        # Generate normally, then ignore only the independent per-boot entropy
        # when comparing the two in-memory images.
        def without_seed(blob):
            seed = parser(blob).child(b"chosen").props["random-seed"].data
            assert len(seed) == 256 and blob.count(seed) == 1
            return blob.replace(seed, bytes(len(seed)))
        assert len(stock) == len(lab)
        assert sum(a != b for a, b in zip(without_seed(stock), without_seed(lab))) == 1
        boot = overlay["plan"](lab, relative_pointer=True, mdss=True, native_irq=True)
        for image, mask in ((stock, 0), (lab, 2), (boot, 2)):
            asmb = parser(image).child(b"chosen").child(b"asmb").props
            assert asmb["lp-sip0"].data == struct.pack("<Q", mask)
            assert asmb["lp-sip1"].data == struct.pack("<I", 1)
            tools["check_trust_mapping"](image, expect_addon=True)
    paired = overlay["plan"](initial, relative_pointer=True, mdss=True, native_irq=True)
    basic = overlay["plan"](initial)
    # The VM reservation and display PM checks run before the first flip.
    # Checking synthetic driver nodes alone misses a missing loader handoff.
    handoff = {"darwinboot-memory-size": 8, "darwinboot-memory-outside": 1024,
               "darwinboot-memory-excluded": 1024, "darwinboot-loader-inputs": 64}
    baseline = parser(initial).child(b"chosen").props
    for blob in (initial, basic, paired):
        tools["check_trust_mapping"](blob, expect_addon=True)
        root = parser(blob)
        chosen = root.child(b"chosen").props
        for key, length in handoff.items():
            if len(chosen[key].data) != length or chosen[key].data != baseline[key].data:
                raise SystemExit(f"incorrect or modified /chosen/{key} handoff")
        if root.child(b"defaults").props["sleep-disabled"].data != struct.pack("<I", 1):
            raise SystemExit("display requires the Yoga no-sleep policy")
    original = parser(initial).child(b"arm-io")
    bus = parser(paired).child(b"arm-io")
    keyboard = bus.child(b"yoga-kbd-qup0").props
    display = bus.child(b"yoga-mdss").props
    mouse = bus.child(b"y-ss0-mouse").props
    assert mouse["ss0-sid"].data == struct.pack("<I",0x1420)
    assert mouse["ss0-dma"].data == struct.pack("<4I",0x15000000,0x1420,0x40000000,256*1024)
    assert mouse["ss0-windows"].data == struct.pack("<6Q",0xa600000,32768,0xa60c000,4096,0x139000,4096)
    for blob, expected in ((initial, []), (basic, []), (paired, [b"yoga-mdss\0"])):
        owners = [n.props["name"].data for n in overlay["entries"](parser(blob))
                  if {"mdss-vsync", "mdss-edp-aux"}.intersection(n.props)]
        if owners != expected:
            raise SystemExit("AUX or VSYNC grant outside the CB4 provider")
    if (bus.props["ranges"].data != original.props["ranges"].data or
            len(bus.props["ranges"].data) != 24 or
            any(key in props for props in (keyboard, display) for key in ("reg", "ranges")) or
            struct.unpack("<4I", keyboard["yoga-keyboard-irq-domain"].data) != (3, 67, 8, 208) or
            any("pdc" in k for k in keyboard) or
            struct.unpack("<3I", keyboard["yoga-legacy-pointer-hid"].data) != (0x2c, 0x20, 3) or
            struct.unpack("<5I", display["dpu-topology"].data) != (1, 3, 5, 0, 1) or
            display["compatible"].data != b"lenovo,yoga-slim7x-mdss\0" or
            struct.unpack("<6Q", display["yoga-mdss-mmio"].data) != (
                0xae01000, 0x8f000, 0xaea0000, 0x200, 0xaea0400, 0xc00) or
            struct.unpack("<4Q", display["mdss-clock-ro"].data) != (0xaf08000, 0x2000, 0x127000, 0x1000) or
            struct.unpack("<2Q", display["mdss-smmu-cb4"].data) != (0x15084000, 4096) or
            display["mdss-edp-aux"].data != struct.pack("<4Q", 0xaea0020, 4, 0xaea0230, 0xc) or
            display["mdss-vsync"].data != struct.pack("<4I", 115, 23, 0xae00000, 0x1000) or
            struct.unpack("<2I", display["mdss-stream"].data) != (0x1c00, 2)):
        raise SystemExit("generated board overlay does not match Yoga 83ED")
    base = tools["compose_kernel_args"](board["payload"], True, tools["KEYBOARD_LAB_PROFILE"])
    flags = tools["paired_args"](base,native=True)
    for conflict in ("outside-bs=1", "outside-unused-pil=1", "outside-splash-tail=1"):
        try:
            tools["paired_args"](base+" "+conflict,native=True)
        except ValueError:
            continue
        raise SystemExit("conflicting outside RAM selector accepted")
    worst = tools["checked_boot_args"](flags, tools["MAX_USB_RAM_SUFFIX"])
    for flag in ("outside-bs=0", "outside-splash-tail=0", "yoga-usb-root=1", "ykb=1", "ytp=1",
                 "fb-xr10-diff", "fb-xr10-raw-shadow=1"):
        key = flag.split("=", 1)[0]
        if [x for x in worst.split() if x.lstrip("-").split("=", 1)[0] == key] != [flag]:
            raise SystemExit(f"lost, overridden or duplicate driver setting: {flag}")
    print(f"PASS real FDT to ADT {len(initial)} -> {len(paired)} bytes, GPIO67, DP3, AUX, VSYNC, "
          f"unchanged ranges and trust slots, arguments with maximum suffix {len(worst)}/1023")


if __name__ == "__main__":
    main()
