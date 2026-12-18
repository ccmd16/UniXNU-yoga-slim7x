#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
from pathlib import Path
from runpy import run_path

reader=run_path(str(Path(__file__).resolve().parents[1]/"tools/read-yoga-boot-log.py"))
evidence=reader["boot_evidence"]
base=b"""[1us] NativeUfs: published SystemOS
[2us] Yoga storage proof: match role=SystemOS seen=0 ancestor=0 integrity=0
[3us] Yoga storage proof: first role=SystemOS result=0 complete=1
[4us] Yoga storage proof: match role=SystemOS seen=1 ancestor=1 integrity=0
[5us] Yoga storage proof: first role=App result=0 complete=0
[6us] bsd_init: vfs_mountroot
[7us] bsd_init: calling VFS_ROOT
"""
s=evidence(base)
assert s["roles"]["SystemOS"]==dict(block_published=True,media_published=True,
        window_association="reported_matching_ancestor",first_read="complete")
assert s["roles"]["App"]["first_read"]=="failed_or_short"
assert s["roles"]["App"]["media_published"] is None
assert s["roles"]["OS"]["window_association"] is None
assert s["stock_root_mount"]=="kernel_reached_vfs_root_after_mount"
assert all(s[k] is None for k in ("selected_data_mount","launchd_started","setup_assistant"))
more=b"[8us] Yoga storage proof: match role=SystemOS seen=2 ancestor=1 integrity=0\n"
assert evidence(base+more)["roles"]["SystemOS"]["window_association"]=="conflict"
more=b"[8us] Yoga storage proof: match role=SystemOS seen=1 ancestor=1 integrity=1\n"
assert evidence(base+more)["roles"]["SystemOS"]["window_association"]=="conflict"
assert evidence(base+b"[8us] Yoga storage proof: first role=SystemOS result=0 complete=1\n")["roles"]["SystemOS"]["first_read"]=="conflict"
assert evidence(b"[1us] bsd_init: vfs_mountroot\n[2us] cannot mount root, errno = 22\n[3us] bsd_init: calling VFS_ROOT\n")["stock_root_mount"]=="kernel_reported_mount_failure"
for boundary in (b"[0us] Yoga writer: new tick\n", b"[99 bytes omitted]\n",
                 b"[8us] Darwin Kernel Version 26.0\n"):
    assert evidence(base+boundary+b"[9us] bsd_init: calling VFS_ROOT\n")["stock_root_mount"] is None
    assert evidence(base+boundary)["roles"]["SystemOS"]["first_read"] is None
assert evidence(b"launchd user private-message\nsetup assistant appeared\n")["launchd_started"] is None
assert evidence(b"[2us] NativeUfs: published OS")["roles"]["OS"]["media_published"] is None
assert evidence(b"[2us] NativeUfs: published OS xxx\n")["roles"]["OS"]["block_published"] is None
bare=evidence(b"[2us] NativeUfs: published OS\n")["roles"]["OS"]
assert bare["block_published"] is True and bare["media_published"] is None
matched=evidence(b"[3us] Yoga storage proof: match role=OS seen=1 ancestor=1 integrity=0\n")["roles"]["OS"]
assert matched["block_published"] is None and matched["media_published"] is True
print("PASS storage publication, first read, bounded matching, stock mount and unknown userspace")
