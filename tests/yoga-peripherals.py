#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build/run the real peripheral readers and wire parsers as a host test."""
import os
from pathlib import Path
import subprocess
import tempfile

source = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp) / "yoga-peripherals"
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-I", str(source / "package/yoga-usb"),
                    str(source / "tests/yoga-peripherals.cpp"), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=20)
