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
    assert (seq, panic) == (146, 1) and b"Yoga first panic: host sample" in text
    data[515 * 4096] ^= 1
    seq, panic, text = read_log(data)
    assert (seq, panic) == (145, 0)
    assert b"Yoga writer: tick=94 report=46 phase=11" in text
    assert b"xr10_copies=42 xr10_first_us=100 xr10_last_copy_ticks=192 xr10_last_stored=4" in text
    assert b"Yoga writer: tick=240 report=46 phase=11 aks_paced=23 missed=0 prev_save_us=0" in text
    for tick, stage in [(90,0), (94,1), (112,2), (240,3)]:
        row = next(x for x in text.splitlines() if f"Yoga writer: tick={tick} ".encode() in x)
        assert f"critical_pid={173 if stage else 0} critical_stage={stage}".encode() in row
    print("PASS: independent writer during stalled report 46, 61 samples, panic retry and CRC recovery")
