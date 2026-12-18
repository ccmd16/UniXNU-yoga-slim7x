#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Select explicit upstream ABI evidence; never infer from the machine or a nearby OS."""
import hashlib
import json
from pathlib import Path
import re
import tomllib

ROOT=Path(__file__).resolve().parents[1]
PROFILE_RE=r"macos-[0-9]+\.[0-9]+-[0-9]{2}[A-Z][A-Za-z0-9]+"
HASH_RE=r"[0-9a-f]{64}"

def select(name,architecture,receipt):
    if not re.fullmatch(PROFILE_RE,name):
        raise ValueError("malformed or unsupported upstream ABI profile")
    fn=ROOT/"configs/hid-abi"/(name+".toml")
    if not fn.is_file():
        raise ValueError("unsupported upstream ABI: need a newly reviewed, matching profile before compile")
    profile=tomllib.loads(fn.read_text())
    if (profile["name"]!=name or profile["architecture"]!=architecture
        or architecture!="arm64e" or profile["scope"]!="retained-fileset-compile-only"):
        raise ValueError("wrong upstream profile architecture or evidence scope")
    if not re.fullmatch(HASH_RE,profile["slot_evidence_sha256"]) or (
            hashlib.sha256(receipt).hexdigest()!=profile["slot_evidence_sha256"]):
        raise ValueError("slot evidence differs from the selected upstream ABI")
    report=json.loads(receipt)
    event=report["event_service"]
    n=profile["authenticated_slots"]
    slots=profile["dispatch_slots"]
    controls=profile.get("inheritance_controls")
    if (not isinstance(controls,list) or not controls or
        not all(type(i) is int and 0<=i<n for i in controls) or
        len(set(controls))!=len(controls)):
        raise ValueError("invalid inheritance controls")
    rows=event["slot_metadata"]
    if (report["sealed_kernel_sha256"]!=profile["sealed_sha256"] or
        report["runtime_qualified"] is not False or report["link_qualified"] is not False or
        report["known_control_matching_discriminators"]!=profile["control_slots"] or
        event["authenticated_slot_count"]!=n or event["trailing_zero_word_indices"]!=[n] or len(rows)!=n or
        not all(row["index"]==i and 0<=row["discriminator"]<=65535 for i,row in enumerate(rows)) or
        not 0<profile["original_event_service_instance_size"]<=4096 or
        set(slots)!={"relative","wheel"} or not all(0<=slot<n for slot in slots.values()) or
        slots["relative"]==slots["wheel"]):
        raise ValueError("selected metadata does not prove this retained ABI layout")
    return profile, rows
