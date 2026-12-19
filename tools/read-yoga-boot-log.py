#!/usr/bin/env python3
"""Extract the newest verified XNU console snapshot from the Yoga USB log file."""
import argparse
import json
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


def wash_rows(payload, since_us=0):
    """Only adjacent, same-generation XR10 shadow observations. Never emit pixels."""
    last = None
    for line in payload.splitlines():
        if b"bytes omitted]" in line or b"Darwin Kernel Version " in line:
            last = None
        if b"Yoga writer:" not in line:
            continue
        match = re.match(rb"^\[([0-9]{1,20})us\] Yoga writer: ", line)
        generation = re.search(rb" fb_gen=(\d{1,10})(?= |$)", line)
        wash = re.search(rb" fb_wash=(\d{1,10}(?:/\d{1,10}){4})(?= |$)", line)
        if (not match or not generation or not wash or
                line.count(b" fb_gen=") != 1 or line.count(b" fb_wash=") != 1):
            last = None
            continue
        stamp, gen = int(match[1]), int(generation[1])
        values = tuple(map(int, wash[1].split(b"/")))
        samples, top, body, joint, returns = values
        if (stamp >= 1 << 64 or max(gen, *values) >= 1 << 32 or
                not returns <= joint <= min(top, body) or max(top, body) > samples):
            last = None
            continue
        if last and since_us <= last[0] < stamp and gen == last[1]:
            delta = tuple(b-a for a, b in zip(last[2], values))
            # A rise may have occurred before this window. A return does
            # not require a matching rise in the same heartbeat interval.
            if min(delta) >= 0 and max(delta) <= delta[0] and delta[0]:
                yield last[0], stamp, delta
        last = stamp, gen, values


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


_STAMP = re.compile(rb"^\[([0-9]{1,20})us\] ")
_MATCH = re.compile(rb"Yoga storage proof: match role=(OS|SystemOS|App) "
                    rb"seen=([0-9]{1,10}) ancestor=([01]) integrity=([01])")
_PUBLISHED = re.compile(rb"NativeUfs: published (OS|SystemOS|App)")
_FIRST = re.compile(rb"Yoga storage proof: first role=(OS|SystemOS|App) result=([01]) complete=([01])")


def boot_evidence(payload):
    """Summarize allowlisted records. A transport match is not a mounted volume.

    Never expose free text or hardware, storage or account identifiers.
    The writer's CRC checks integrity, not attestation or build identity.
    """
    def empty():
        return {name: {"block_published": None, "media_published": None,
                       "window_association": None, "first_read": None}
                for name in ("OS", "SystemOS", "App")}

    roles, timestamp, mount = empty(), None, None
    mount_attempt = False
    for line in payload.splitlines(keepends=True):
        if not line.endswith(b"\n"):
            continue  # A dropped or incomplete last line is never evidence.
        line = line.rstrip(b"\r\n")
        m = _STAMP.match(line)
        tick = int(m[1]) if m else None
        if m:
            line = line[m.end():]
        if (b"bytes omitted]" in line or line.startswith(b"Darwin Kernel Version ") or
                (tick is not None and timestamp is not None and tick < timestamp)):
            roles, timestamp, mount = empty(), None, None
            mount_attempt = False
        if tick is not None:
            timestamp = tick
        m = _PUBLISHED.fullmatch(line)
        if m:
            roles[m[1].decode("ascii")]["block_published"] = True
            continue
        m = _MATCH.fullmatch(line)
        if m:
            role = roles[m[1].decode("ascii")]
            seen, owner, bad = map(int,m.groups()[1:])
            if seen > 64:
                continue
            # A block service's start and matched IOMedia are different stages.
            if owner and seen:
                role["media_published"] = True
            if bad or seen > 1 or (owner and not seen):
                role["window_association"] = "conflict"
            elif seen and owner and role["window_association"] is None:
                # Existing search stops on the first known ancestor. Never claim
                # globally unique UUIDs from a successful prefix of that search.
                role["window_association"] = "reported_matching_ancestor"
            continue
        m = _FIRST.fullmatch(line)
        if m:
            role = roles[m[1].decode("ascii")]
            if role["first_read"] is not None:
                role["first_read"] = "conflict"
            else:
                role["first_read"] = "complete" if (m[2],m[3]) == (b"0",b"1") else "failed_or_short"
            continue

        # Apple public XNU bsd_init.c emits this breadcrumb only after the
        # successful vfs_mountroot return. It still does not identify Data.
        if line == b"bsd_init: vfs_mountroot":
            mount_attempt, mount = True, None
        elif re.fullmatch(rb"cannot mount root, errno = [0-9]{1,10}",line):
            mount_attempt, mount = False, "kernel_reported_mount_failure"
        elif line == b"bsd_init: calling VFS_ROOT" and mount_attempt:
            mount_attempt, mount = False, "kernel_reached_vfs_root_after_mount"

    return {"roles":roles, "stock_root_mount":mount, "selected_data_mount":None,
            "launchd_started":None, "setup_assistant":None,
            "note":"Null means unknown. Transport observations do not establish Apple policy or GUI progress."}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--previous', action='store_true', help='older verified slot, possibly the same boot')
    output = parser.add_mutually_exclusive_group()
    output.add_argument('--boot-evidence', action='store_true',
                        help='emit a bounded read-only storage and kernel observation summary')
    output.add_argument('--xr10', action='store_true',
                        help='show XR10 interval averages, not panel FPS; default is the raw snapshot')
    output.add_argument('--fb-wash', action='store_true',
                        help='show translucent brightening counts from the XR10 shadow')
    parser.add_argument('--since-us', type=int, help='only pair samples at or beyond this boot timestamp')
    parser.add_argument('--counter-hz', type=int, help='physical timer tick rate for XR10 (default: Yoga 19200000)')
    args = parser.parse_args()
    if args.since_us is not None and not (args.xr10 or args.fb_wash):
        parser.error('--since-us requires --xr10 or --fb-wash')
    if not args.xr10 and args.counter_hz is not None:
        parser.error('--counter-hz requires --xr10')
    if args.since_us is not None and not 0 <= args.since_us < 1 << 64:
        parser.error('--since-us must be a nonnegative 64-bit timestamp')
    if args.counter_hz is not None and not 0 < args.counter_hz < 1 << 64:
        parser.error('--counter-hz must be a positive 64-bit frequency')
    try:
        seq, panic, payload = read_log(args.log.read_bytes(), args.previous)
    except (OSError, ValueError) as error:
        parser.exit(1, f'{error}\n')
    print(f'Snapshot {seq}, panic={panic}', file=sys.stderr)
    if args.boot_evidence:
        print(json.dumps({"snapshot":seq,"panic":bool(panic),**boot_evidence(payload)},indent=2))
        return
    if args.fb_wash:
        rows = list(wash_rows(payload, args.since_us or 0))
        if not rows:
            parser.exit(1, 'No comparable XR10 wash samples in this range.\n')
        print("XR10 shadow only. Joint returns in 150..850 ms are candidates, not panel measurements.")
        for start, end, (n, top, body, joint, returns) in rows:
            print(f"{start/1e6:.3f}..{end/1e6:.3f}s samples={n} top={top} body={body} "
                  f"joint={joint} returns={returns}")
        return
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
