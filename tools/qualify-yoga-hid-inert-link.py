#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build qualification for a dormant Yoga publisher; no launch or hardware activation."""
import argparse
from hashlib import sha1
import json
import os
from pathlib import Path
import re
from runpy import run_path
from struct import iter_unpack, unpack_from

DEVICE = Path(__file__).resolve().parents[1]
TERM = Path(__file__).parent
ABI = run_path(str(TERM / "check-yoga-hid-slot-abi.py"))
MACH = run_path(str(TERM / "check-yoga-legacy-input-link.py"))
HID = b"com.apple.iokit.IOHIDFamily"
KERNEL = b"com.apple.kernel"
FAMILY = "11IOHIDDevice"
REGISTRAR = "_OSKextRegisterBoardClasses"
CLASS = "18YogaNativeKeyboard"
ENTRY = {"_yoga_native_keyboard_start", "_yoga_native_keyboard_deliver",
         "_yoga_native_keyboard_stop", REGISTRAR, ABI["TABLE"]}
LATE = "__GLOBAL__sub_I_YogaNativeKeyboard.cpp"
OWNED_ENTRY = {"_yoga_qup0_bootstrap","_yoga_qup0_attach_keyboard_owner","_yoga_kbd_snapshot",
               "_armcpu_yoga_kbd_irq_domain","_armcpu_yoga_kbd_irq_reserve",
               "_armcpu_yoga_kbd_irq_owned","_armcpu_yoga_kbd_irq_release",
               "_armcpu_yoga_gpio67_claim","_armcpu_yoga_gpio67_owned",
               "_armcpu_yoga_gpio67_rearm","_armcpu_yoga_gpio67_quiesce","_armcpu_yoga_gpio67_release",
               "_yoga_keyboard_worker_start","_yoga_input_prepare","_yoga_snap_probe_one"}
OWN = {0, 1, 7, 190, 191, 275, 277, 284}
PATCH_BLOB = "48ca709e0d4ee10c3cc411f727a794d5ee4829ea"
REQUIRE = ABI["require"]
SHA = ABI["digest"]


def patch_bytes(path):
    raw = path.read_bytes()
    REQUIRE(sha1(f"blob {len(raw)}\0".encode() + raw).hexdigest() == PATCH_BLOB,
            "unreviewed board class registrar patch")
    return raw


def json_write(path, value):
    temporary = path.with_suffix(".tmp")
    temporary.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n")
    temporary.replace(path)


def macho_names(data, offset, names, *, strong=False):
    tables, sections = [], []
    for kind, cmd in MACH["commands"](data, offset):
        if kind == 2:
            tables.append(unpack_from("<4I", cmd, 8))
        if kind == 0x19:
            n = unpack_from("<I", cmd, 64)[0]
            REQUIRE(72 + 80*n <= len(cmd), "short segment")
            segment = cmd[8:24].rstrip(b"\0")
            for i in range(n):
                name, owner, va, length = unpack_from("<16s16sQQ", cmd, 72+80*i)
                REQUIRE(owner.rstrip(b"\0") == segment, "section outside its named segment")
                sections.append((segment, name.rstrip(b"\0"), va, length))
    REQUIRE(len(tables) == 1, "exactly one symbol table required")
    sym, count, strings, size = tables[0]
    REQUIRE(sym + 16*count <= len(data) and strings+size <= len(data), "incomplete symbols")
    st = data[strings:strings+size]
    wanted = {s.encode(): s for s in names}
    found = {}
    for pos, typ, sec, desc, address in iter_unpack("<IBBHQ", data[sym:sym+16*count]):
        if typ & 0xef != 0x0f or not 0 < sec <= len(sections) or not 0 < pos < len(st):
            continue
        key = st[pos:st.index(0, pos)]
        name = wanted.get(key)
        if name is None:
            continue
        if strong:
            REQUIRE(not (desc&0x80), f"weak driver entry: {name}")
        segment, section, begin, length = sections[sec-1]
        REQUIRE(begin <= address < begin+length, f"invalid definition: {name}")
        found.setdefault(name, set()).add((address, segment, section))
    REQUIRE(all(len(values) == 1 for values in found.values()), "ambiguous named definitions")
    return {name: next(iter(values)) for name, values in found.items()}


def read_fileset(path):
    data = path.read_bytes()
    record = json.loads(path.with_suffix(".json").read_text())
    REQUIRE(record["format"] == "MH_FILESET" and unpack_from("<I", data, 12)[0] == 12 and
            record["candidate_sha256"] == SHA(data) and
            record["inputs"]["kernelcache_sha256"] == ABI["ORIGINAL_KC"] and
            not record["missing"], "fileset provenance or original mapping mismatch")
    return data, record


def code_target(name):
    return not (name.endswith("10gMetaClassE") or name.startswith("__ZTV"))


def derive(fixture, obj, witness, receipt, baseline, record, *, legacy_pointer=False):
    class_name=ABI["POINTER_CLASS"] if legacy_pointer else CLASS
    table=ABI["POINTER_TABLE"] if legacy_pointer else ABI["TABLE"]
    descriptor=ABI["POINTER_DESCRIPTOR"] if legacy_pointer else ABI["DESCRIPTOR"]
    nonstock=ENTRY if not legacy_pointer else ENTRY | {table, "_yoga_native_pointer_start",
                                                      "_yoga_native_pointer_deliver",
                                                      "_yoga_native_pointer_stop"}
    REQUIRE(receipt.get("endpoint","keyboard")==("legacy-pointer" if legacy_pointer else "keyboard"),
            "wrong publisher endpoint")
    REQUIRE(receipt.get("architecture") == "arm64e-apple-ios27.0"
            and receipt.get("profile") == "macos-27.3-26C5035r"
            and receipt.get("compile_pass") is True
            and receipt.get("typed_slot_audit", {}).get("status") == "passed"
            and receipt.get("isolated_registrar", {}).get("status") == "passed"
            and receipt["object_sha256"] == SHA(obj)
            and receipt["size_witness_sha256"] == SHA(witness), "unverified audit inputs")
    actual = ABI["slots"](obj, len(fixture["slots"]),table=table)
    ABI["compare"](actual, fixture, ABI["witness_size"](witness),descriptor=descriptor)
    _, symbols = ABI["layout"](obj)
    imports = {n for n, typ, _, value in symbols if typ == 1 and value == 0}
    REQUIRE(imports == set(receipt["undefined_imports"]) and REGISTRAR in imports
            and all(re.fullmatch(r"_[a-zA-Z0-9_]+", n) for n in imports), "unreviewed imports")
    family = {n for n in imports if FAMILY in n}
    stock = macho_names(baseline, MACH["select"](baseline, HID), imports)
    root = macho_names(baseline, MACH["select"](baseline, KERNEL), imports | nonstock)
    REQUIRE(set(stock) == family and set(root) == imports - family - {REGISTRAR},
            "extra, missing or ambiguous native/HID definitions")
    targets = {name: info[0] for name, info in stock.items()}
    REQUIRE(all((info[1] == b"__TEXT_EXEC") == code_target(n) for n, info in stock.items()),
            "a stock definition is not the expected method or class data")
    slide = int(fixture["collection_slide"], 16)
    REQUIRE(int(record["collection_slide"], 16) == slide and
            set(fixture["bindings"]) <= family and
            all(targets[n] == int(va,16)+slide for n,va in fixture["bindings"].items()),
            "the four original ABI anchors no longer have their recorded slide")
    own, family_count = set(), 0
    for i, ((name, _), (target, _)) in enumerate(zip(actual, fixture["slots"])):
        if class_name in name:
            own.add(i)
        elif name in stock:
            family_count += 1
            REQUIRE(targets[name] == int(target,16)+slide, f"wrong original slot target: {i}")
        else:
            REQUIRE(i < fixture["base_slots"] and name in root,
                    f"slot {i} is neither verified native IOService nor original IOHIDDevice")
    REQUIRE(own == OWN and family_count == 73 and len(targets) == 77,
            "unexpected audited override or stock import counts")
    return {
        "object_sha256": SHA(obj),
        "original_sha256": ABI["ORIGINAL_KC"], "baseline_sha256": record["candidate_sha256"],
        "bindings": {name: hex(va) for name, va in sorted(targets.items())},
        "slots": len(actual), "native_imports": len(root),
        "stock_slots": family_count, "owned_slots": len(own),
        "unbound_registrar": 1, "automatic_initializer": False, "runtime_enabled": False,
    }


def check_no_mod_init(obj, expect_init):
    magic, _, _, kind = unpack_from("<4I", obj)
    REQUIRE(magic == 0xfeedfacf and kind == 1, "expected a relocatable object")
    init = []
    for command, raw in MACH["commands"](obj, 0):
        if command != 0x19:
            continue
        for i in range(unpack_from("<I", raw, 64)[0]):
            off = 72+80*i
            name, owner = unpack_from("<16s16s", raw, off)
            flags = unpack_from("<I", raw, off+64)[0]
            if name.rstrip(b"\0") in {b"__mod_init_func", b"__init_offsets"} or flags & 0xff in {9, 0x16}:
                init.append((name.rstrip(b"\0"), owner.rstrip(b"\0")))
    expected = [(b"__mod_init_func",b"__DATA")] if expect_init else []
    REQUIRE(init == expected, "unexpected automatic keyboard initializer placement")


def result(plan, data, record, owned=False):
    required = ENTRY | (OWNED_ENTRY if owned else set())
    native = macho_names(data, MACH["select"](data, KERNEL), required)
    stock = macho_names(data, MACH["select"](data, HID), plan["bindings"])
    REQUIRE(set(native) == required and all(
        info[1] == b"__TEXT_EXEC" for n, info in native.items() if n != ABI["TABLE"]),
        "final native kernel lacks the linked class, registrar or lifecycle entries")
    REQUIRE({n: hex(info[0]) for n, info in stock.items()} == plan["bindings"],
            "original IOHIDFamily binding addresses changed during link")
    methods = {n: va for n, va in plan["bindings"].items() if code_target(n)}
    branches = [b for b in record["native_original_branches"] if b["symbol"] in methods]
    REQUIRE(len(branches) == len(methods) and {b["symbol"]: b["target"] for b in branches} == methods
            and all(b["owner"] == HID.decode() for b in branches),
            "the exact original-method branches were not relocated into retained IOHIDFamily")
    return {
        "stage": "owned-provider-linked" if owned else "inert-fileset-linked",
        "supported_profile": "macos-27.3-26C5035r",
        "fileset_sha256": record["candidate_sha256"], "original_sha256": plan["original_sha256"],
        "baseline_sha256": plan["baseline_sha256"], "publisher_sha256": plan["object_sha256"],
        "virtual_slots": plan["slots"], "original_relocated_methods": len(branches),
        "automatic_initializer": False, "hardware_active": False, "boot_package": False,
    }


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("phase", choices=["prepare", "verify"])
    p.add_argument("--audit", type=Path, required=True)
    p.add_argument("--fixture", type=Path, required=True)
    p.add_argument("--fileset", type=Path, required=True)
    p.add_argument("--owned", action="store_true", help="require actual native provider and IRQ symbols")
    a = p.parse_args()
    REQUIRE(os.environ.get("GITHUB_ACTIONS") == "true" and
            os.environ.get("GITHUB_REF") in ("refs/heads/lab/yoga-native-keyboard-source", "refs/heads/codex/yoga-83ed-input-lifecycle", "refs/heads/codex/yoga-83ed-gpio67-mdss"),
            "inert prelink allowed only in isolated CI")
    paired = os.environ.get("GITHUB_REF") in ("refs/heads/codex/yoga-83ed-input-lifecycle", "refs/heads/codex/yoga-83ed-gpio67-mdss")
    if paired:
        pair = run_path(str(TERM / "yoga-paired-link.py"))
    audit = a.audit.resolve()
    plan_path = audit / "binding-plan.json"
    report_path = audit / "link-report.json"
    data, record = read_fileset(a.fileset)
    if a.phase == "prepare":
        REQUIRE(not plan_path.exists(), "binding plan already exists")
        obj = (audit / "YogaNativeKeyboard.o").read_bytes()
        check_no_mod_init(obj, True)
        fixture = ABI["load_fixture"](a.fixture.read_bytes())
        receipt = json.loads((audit / "report.json").read_text())
        plan = derive(fixture, obj, (audit / "YogaHidBaseSizeWitness.o").read_bytes(), receipt, data, record)
        patch = patch_bytes(DEVICE / "package/yoga-input-lab/xnu-board-class-registration.patch")
        REQUIRE(receipt["isolated_registrar"]["exact_patch_sha256"] == SHA(patch), "different compiled registrar")
        series = DEVICE / "patches/xnu/series"
        destination = series.with_name("yoga-native-keyboard-registrar.patch")
        REQUIRE(not destination.exists() and destination.name not in series.read_text(),
                "registrar already appears in the ordinary patch series")
        with destination.open("xb") as handle:
            handle.write(patch)
        with series.open("a") as handle:
            handle.write("\n" + destination.name + "\n")
        if paired:
            pair["prepare"](data, audit, plan)
        json_write(plan_path, plan)
        json_write(report_path, {"stage":"original-targets-qualified","virtual_slots": plan["slots"],
                                 "stock_bindings": len(plan["bindings"]), "hardware_active": False})
        print("PASS compile witness and 77 original-class targets; scratch registrar enabled for inert link")
    else:
        plan = json.loads(plan_path.read_text())
        REQUIRE(SHA((audit / "YogaNativeKeyboard.o").read_bytes()) == plan["object_sha256"],
                "the linked-object plan changed")
        REQUIRE(data and record["candidate_sha256"] != plan["baseline_sha256"], "unchanged baseline is not a link")
        verified = result(plan, data, record, a.owned)
        if paired:
            verified.update(pair["verify"](data, record, audit, plan))
        json_write(report_path, verified)
        print("PASS dormant Yoga keyboard class and registrar linked into an isolated MH_FILESET (not packaged or run)")


if __name__ == "__main__":
    try:
        main()
    except (KeyError, ValueError, IndexError, OSError) as e:
        raise SystemExit(f"Inert keyboard link rejected: {e}")
