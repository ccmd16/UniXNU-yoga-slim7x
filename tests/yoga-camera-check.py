"""Compile the memory-only Yoga frame adapter with reviewed sqlsec source."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "package/yoga-camera"
DONOR = "b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6"
PINS = {
    "stage1-kc/native-camera/X1ECameraABI.h": "7f8129c8be1be3bb212b17ccfa3e4e779eefee7779c5608def6ad7d0edcbcd84",
    "stage1-kc/native-camera/X1ECameraHw.h": "6f3dbb639136c80207ffd629c3f41c4d12523a5e6f99b59be84bf1467679bf20",
    "stage5-camera/x1e_isp.h": "c3f2521a85efd60acf56a0dd32b26f1ebd699b897277fe498805e61284e16fa4",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("donor", type=Path, help="local sqlsec/Snapdragon-Hackintosh at " + DONOR)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="yoga-camera-") as folder:
        temp = Path(folder)
        for name, expected in PINS.items():
            contents = (args.donor / "tools" / name).read_bytes()
            if hashlib.sha256(contents).hexdigest() != expected:
                raise SystemExit(f"unreviewed {name}, expected upstream {DONOR} with LF line endings")
            (temp / Path(name).name).write_bytes(contents)
        flags = ["-O2", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                 "-fno-sanitize-recover=all", "-I", str(temp), "-I", str(SOURCE)]
        obj, exe = temp / "frame.o", temp / "check"
        subprocess.run(["clang", "-std=c11", *flags, "-c", SOURCE / "YogaFrontFrame.c",
                        "-o", obj], check=True)
        subprocess.run(["clang++", "-std=c++17", *flags, ROOT / "tests/yoga-camera-frame.cpp",
                        obj, "-o", exe], check=True)
        subprocess.run([exe], check=True, timeout=60)


if __name__ == "__main__":
    main()
