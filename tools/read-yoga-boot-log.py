#!/usr/bin/env python3
"""Extract the newest verified XNU console snapshot from the Yoga USB log file."""
import argparse
from pathlib import Path
import re
import struct
import sys
import zlib


BLOCK = 4096
CAPACITY = 2 * 1024 * 1024
SLOT = BLOCK + CAPACITY


def read_log(raw, previous=False):
    if (len(raw) != BLOCK + 2 * SLOT or raw[:8] != b'YOGALOG1' or
            struct.unpack_from('<I', raw, 24)[0] != len(raw) // BLOCK):
        raise ValueError('Invalid Yoga USB log container')
    snapshots = []
    for offset in (BLOCK, BLOCK + SLOT):
        magic, seq, total, size, crc, panic, reserved = struct.unpack_from('<8sQQIIII', raw, offset)
        if (magic != b'YOGASNP1' or seq == 0 or not 0 < size <= CAPACITY or
                size != min(total, CAPACITY) or panic not in (0, 1) or reserved != 0):
            continue
        payload = raw[offset + BLOCK:offset + BLOCK + size]
        if zlib.crc32(payload) == crc:
            snapshots.append((seq, total, panic, payload))
    if not snapshots:
        raise ValueError('No committed XNU logs in this container')
    snapshots.sort(key=lambda snap: snap[0], reverse=True)
    if previous and (len(snapshots)<2 or snapshots[0][0]==snapshots[1][0]):
        raise ValueError('No distinct older verified snapshot')
    seq, total, panic, payload = snapshots[int(previous)]
    if total > len(payload):
        middle = CAPACITY // 2
        omitted = f'\n[{total - len(payload)} bytes omitted]\n'.encode()
        payload = payload[:middle] + omitted + payload[middle:]
    return seq, panic, payload.replace(b'\0', b'')


# Keep the raw snapshot unchanged by default. "total" means cumulative COPY
# ticks in the v1 boot writer; it does not include mapping or cache maintenance.
_XR10 = (b"xr10_copies", b"xr10_changed", b"xr10_map_ticks",
         b"xr10_flush_ticks", b"xr10_total_ticks")


def xr10_rows(payload, since_us=0):
    """Pair complete samples only within one consecutive monotonic segment."""
    last = None
    for line in payload.splitlines():
        if b"bytes omitted]" in line or b"Darwin Kernel Version " in line:
            last = None
        match = re.match(rb"^\[([0-9]{1,20})us\] Yoga writer: ", line)
        if not match:
            continue
        samples = [re.findall(rb"(?:^| )" + key + rb"=([0-9]{1,20})(?= |$)", line)
                   for key in _XR10]
        if any(len(v) != 1 for v in samples):
            last = None
            continue
        point = (int(match[1]), *(int(v[0]) for v in samples))
        if max(point) >= 1 << 64 or point[2] > point[1]:
            last = None
            continue
        if last and last[0] >= since_us:
            start, end = last[0], point[0]
            delta = tuple(b-a for a, b in zip(last[1:], point[1:]))
            # Counters are sampled independently and may straddle a callback.
            # Never turn an inconsistent or idle observation into a speed.
            if end > start and min(delta) >= 0 and delta[1] <= delta[0] and (
                    delta[0] or not any(delta)):
                yield start, end, delta
        last = point


def format_xr10(start, end, delta, counter_hz):
    copies, changed, mapping, flush, copying = delta
    seconds = (end - start) / 1_000_000
    timing = ([str(round(t*1000/(copies*counter_hz), 3))
               for t in (mapping, flush, copying, mapping+flush+copying)]
              if copies else ["n/a"] * 4)
    return (f"{start/1e6:.3f}..{end/1e6:.3f}s copies={copies} changed={changed} "
            f"copies/s={copies/seconds:.2f} changed/s={changed/seconds:.2f} "
            + " ".join(f"{name}={v}" for name, v in zip(
                ("map_ms", "flush_ms", "copy_ms", "sum_ms"), timing)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--previous', action='store_true', help='older verified slot, possibly the same boot')
    parser.add_argument('--xr10', action='store_true',
                        help='show XR10 interval averages, not panel FPS; default is the raw snapshot')
    parser.add_argument('--since-us', type=int, help='only pair samples at or beyond this boot timestamp')
    parser.add_argument('--counter-hz', type=int, help='physical timer tick rate for XR10 (default: Yoga 19200000)')
    args = parser.parse_args()
    if not args.xr10 and (args.since_us is not None or args.counter_hz is not None):
        parser.error('--since-us and --counter-hz require --xr10')
    if args.since_us is not None and not 0 <= args.since_us < 1 << 64:
        parser.error('--since-us must be a nonnegative 64-bit timestamp')
    if args.counter_hz is not None and not 0 < args.counter_hz < 1 << 64:
        parser.error('--counter-hz must be a positive 64-bit frequency')
    try:
        seq, panic, payload = read_log(args.log.read_bytes(), args.previous)
    except (OSError, ValueError) as error:
        parser.exit(1, f'{error}\n')
    print(f'Snapshot {seq}, panic={panic}', file=sys.stderr)
    if not args.xr10:
        sys.stdout.buffer.write(payload)
        return
    hz = args.counter_hz or 19_200_000
    rows = list(xr10_rows(payload, args.since_us or 0))
    if not rows:
        parser.exit(1, 'No comparable complete XR10 sample pairs in this range.\n')
    print(f"Changed copies are not panel FPS. Timing at {hz} Hz, ms per completed copy; "
          "sum = map + flush + copy (including store barrier).")
    for start, end, delta in rows:
        print(format_xr10(start, end, delta, hz))


if __name__ == '__main__':
    main()
