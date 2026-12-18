#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
import zlib

reader = Path(__file__).resolve().parents[1] / "tools/read-yoga-boot-log.py"
m = runpy.run_path(str(reader))
rows = lambda x: list(m["xr10_rows"](x))
a = b"[1000000us] Yoga writer: xr10_copies=10 xr10_changed=4 xr10_map_ticks=0 xr10_flush_ticks=10 xr10_total_ticks=2"
b = b"[3000000us] Yoga writer: xr10_copies=14 xr10_changed=6 xr10_map_ticks=20 xr10_flush_ticks=90 xr10_total_ticks=42"
def series(*lines):
    return b"\n".join(lines) + b"\n"
pair = series(a, b)
assert rows(pair) == [(1_000_000, 3_000_000, (4, 2, 20, 80, 40))]
reject = [
    series(a, b"[74 bytes omitted]", b),
    series(a, b"Darwin Kernel Version foo", b),
    series(a, b"[2000000us] Yoga writer: no_data=1", b),
    series(b, a), series(a, b.replace(b"=14", b"=8")), series(a, b.replace(b"=6 ", b"=13 ")),
    series(a, b.replace(b"=14", b"=10").replace(b"=6 ", b"=4 ")),
    series(a, b+b" xr10_copies=14"), series(a,b.replace(b"=14",b"=18446744073709551616"))]
assert all(not rows(payload) for payload in reject)
idle = series(a, a.replace(b"1000000us", b"2000000us"))
assert "map_ms=n/a" in m["format_xr10"](*rows(idle)[0], 1000)
assert not list(m["xr10_rows"](pair, 1_000_001))
with tempfile.TemporaryDirectory() as t:
    block, slot = m["BLOCK"], m["SLOT"]
    data = bytearray(block+2*slot)
    data[:8] = b"YOGALOG1"
    struct.pack_into("<I", data, 24, len(data)//block)
    for i in range(2):
        off = block+i*slot
        struct.pack_into("<8sQQIIII", data, off, b"YOGASNP1", 1+i, len(pair), len(pair),
                         zlib.crc32(pair) ^ i, 0, 0)
        data[off+block:off+block+len(pair)] = pair
    target = Path(t)/"fake.bin"
    target.write_bytes(data)
    invoke = lambda *args: subprocess.run([sys.executable, str(reader), str(target), *args],
                                          capture_output=True)
    plain = invoke()
    assert plain.returncode == 0 and plain.stdout == pair and b"Snapshot 1," in plain.stderr
    out = invoke("--xr10", "--counter-hz", "1000")
    assert out.returncode == 0 and b"Snapshot 1," in out.stderr
    assert b"copies/s=2.00 changed/s=1.00 map_ms=5.0 flush_ms=20.0 copy_ms=10.0 sum_ms=35.0" in out.stdout
    assert invoke("--xr10", "--since-us", "1000001").returncode == 1
    assert invoke("--counter-hz", "0").returncode == 2
    data[block+block] ^= 1
    target.write_bytes(data)
    assert b"No committed XNU logs" in invoke("--xr10").stderr
print("PASS: CRC-gated XR10 cadences, adjacent sample safety, phase timing and idle intervals")
