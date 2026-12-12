#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the real worker, mapping lifetime and log writer with mock IOKit and USB."""
import os
from pathlib import Path
import runpy
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
usb = root / "package/yoga-usb"
read_log = runpy.run_path(str(root / "tools/read-yoga-boot-log.py"))["read_log"]
with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    for name in ("IOKit/IOReturn.h", "IOKit/IODeviceMemory.h", "IOKit/IOLib.h",
                 "IOKit/IOBufferMemoryDescriptor.h", "IOKit/IOService.h",
                 "IOKit/IODeviceTreeSupport.h", "kern/thread.h", "kern/task.h",
                 "pexpert/pexpert.h", "libkern/c++/OSData.h", "libkern/c++/OSIterator.h",
                 "libkern/c++/OSDictionary.h"):
        (work / name).parent.mkdir(parents=True, exist_ok=True)
        (work / name).touch()
    source = (usb / "YogaUsbTransport.cpp").read_text()
    start = source.index("    uint64_t ticks;", source.index("uint64_t xhci_now_us(void)"))
    source = source[:start] + "    return 1;\n" + source[source.index("\n}", start):]
    start = source.index('extern "C" void yoga_clock_sample(void)')
    (work / "transport.cpp").write_text(source[:start] + source[source.index("void yogaSampleReport()", start):])
    test = work / "test"
    log = work / "snapshot.bin"
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Werror",
                    "-I", str(work), "-I", str(usb), str(root / "tests/yoga-worker.cpp"),
                    "-o", str(test)], check=True)
    output = subprocess.check_output([str(test), str(log)], timeout=15)
    assert b"Yoga sampler: report=46 complete" in output
    data = bytearray(log.read_bytes())
    seq, panic, text = read_log(data)
    assert (seq, panic) == (130, 1) and b"Yoga first panic: host sample" in text
    data[515 * 4096] ^= 1
    assert read_log(data)[:2] == (129, 0)
    print("PASS: 61 samples, queued saves, bounded panic retry, write failure and CRC recovery")
