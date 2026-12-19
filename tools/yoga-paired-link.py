# SPDX-License-Identifier: MIT
"""Prove the two board classes against the retained arm64e HID bases."""
import json
from pathlib import Path
from runpy import run_path
from struct import unpack_from
import subprocess

HERE = Path(__file__).parent
link = run_path(str(HERE / "qualify-yoga-hid-inert-link.py"))
abi, mach, need = link["ABI"], link["MACH"], link["REQUIRE"]
kernel, hid = link["KERNEL"], link["HID"]
sha = link["SHA"]
reserved = "__ZN15OSMetaClassBase25_RESERVEDOSMetaClassBase3Ev"
dispatch = "__ZN15OSMetaClassBase8DispatchE5IORPC"
keyboard = "__ZTV18YogaNativeKeyboard"
pointer = "__ZTV22YogaNativeEventPointer"
event = "__ZTV17IOHIDEventService"
device = "__ZTV11IOHIDDevice"


def symbols(data, owner, names):
    return link["macho_names"](data, mach["select"](data, owner), names)


def words(data, owner, name, count):
    address = symbols(data, owner, {name})[name][0] + 16
    for cmd, raw in mach["commands"](data, mach["select"](data, owner)):
        if cmd != 25:
            continue
        start, _, pos, size = unpack_from("<QQQQ", raw, 24)
        if start <= address and address + 8*count <= start + size:
            return unpack_from(f"<{count}Q", data, pos + address - start)
    raise ValueError("missing table: " + name)


def check_dispatch(data, owner, name):
    # Format 8 uses the collection base and a 30-bit byte offset.
    value = words(data, owner, name, 17)[16]
    target = symbols(data, kernel, {dispatch})[dispatch]
    origin = next(unpack_from("<Q", raw, 24)[0]
                  for cmd, raw in mach["commands"](data, 0)
                  if cmd == 25 and raw[8:24].rstrip(b"\0") == b"__TEXT")
    need(target[1] == b"__TEXT_EXEC" and (value & 0x8007ffffc0000000) == 0x80018ee200000000
         and origin + (value & 0x3fffffff) == target[0],
         f"{name} slot 16 lacks the authenticated native Dispatch target: {value:#x}, base={origin:#x}")
    return value


def adapt(source, dest, tool, name, count, init):
    original = source.read_bytes()
    link["check_no_mod_init"](original, True)
    slots = abi["slots"](original, count, table=name)
    need(slots[16] == (reserved, 0x8ee2) and sum(s == reserved for s, _ in slots) == 1,
         "unexpected reserved-slot layout")
    sections, syms = abi["layout"](original)
    indices = [i for i, row in enumerate(syms) if row == (reserved, 1, 0, 0)]
    need(len(indices) == 1, "expected a unique undefined reserved method")
    targets = [i for i, row in enumerate(syms) if row == (dispatch, 1, 0, 0)]
    need(len(targets) == 1, "missing existing native Dispatch import")
    # The metaclass uses the same reserved method. Only the instance table
    # inherits the retained HID interface. Keep the metaclass unchanged.
    [(section, address)] = [(sec, va) for sym,k,sec,va in syms if sym == name and k & 14 == 14]
    start, _, _, rel, n = sections[section-1]
    slot = address - start + 16 + 16*8
    [offset] = [r for r in range(rel, rel+8*n, 8) if unpack_from("<i", original,r)[0] == slot]
    info = unpack_from("<I", original, offset+4)[0]
    need(info == (0xbe000000 | indices[0]), "expected authenticated external method reference")
    # Resolve the board object's single relocation before the native linker.
    # Keep the original authentication data and every other reference.
    from struct import pack_into
    prepared = bytearray(original)
    pack_into("<I", prepared, offset+4, (info & 0xff000000) | targets[0])
    slots[16] = (dispatch, 0x8ee2)
    need(abi["slots"](prepared, count, table=name) == slots, "unexpected relocation change")
    temp = dest.with_suffix(".input.o")
    temp.write_bytes(prepared)
    subprocess.run([str(tool), "--remove-section=__DATA,__mod_init_func",
                    "--globalize-symbol="+init, str(temp), str(dest)], check=True)
    cooked = dest.read_bytes()
    link["check_no_mod_init"](cooked, False)
    need(abi["slots"](cooked, count, table=name) == slots, "unexpected virtual slot change")
    return slots


SURFACE = b"com.apple.iokit.IOSurface"
PLANE = {"__ZNK9IOSurface"+str(len(n))+n+("Ev" if n=="getBaseOffset" else "Ej")
         for n in ("getBaseOffset","getPlaneOffset","getPlaneBytesPerRow",
                   "getPlaneWidth","getPlaneHeight","getPlaneBytesPerElement")}


def plane_targets(data):
    table = symbols(data, SURFACE, PLANE)
    need(table.keys()==PLANE and all(row[1]==b"__TEXT_EXEC" for row in table.values()),
         "missing IOSurface getters in the retained profile")
    return {n:hex(row[0]) for n,row in table.items()}


def prepare(data, audit, plan):
    plan["plane_bindings"] = plane_targets(data)
    pa = audit / "event"
    report = json.loads((pa / "report.json").read_text())
    for base in (event, device):
        check_dispatch(data, hid, base)
    names = {n for n in report["pointer_imports"] if "17IOHIDEventService" in n}
    stock = symbols(data, hid, names)
    need(len(names) == 60 and names == stock.keys() and
         all((v[1] == b"__TEXT_EXEC") == link["code_target"](n) for n, v in stock.items()),
         "unexpected EventService binding set")
    need(not (names & plan["bindings"].keys()), "duplicate HID binding")
    plan["event_bindings"] = {n: hex(v[0]) for n, v in stock.items()}
    plan["event_receipt"] = sha((pa / "report.json").read_bytes())
    print("Verified both stock Dispatch entries and 60 EventService symbols")


def objects(folder, plan, tool):
    pa = folder / "event"
    raw = (pa / "report.json").read_bytes()
    need(sha(raw) == plan["event_receipt"], "event report changed")
    report = json.loads(raw)
    src = pa / "YogaNativeEventPointer.o"
    need(sha(src.read_bytes()) == report["object_sha256"], "pointer object changed")
    key = folder / "YogaNativeKeyboard.o"
    k_out = folder / "YogaNativeKeyboard.late.o"
    p_out = pa / "YogaNativeEventPointer.paired.o"
    adapt(key, k_out, tool, keyboard, 334, link["LATE"])
    adapt(src, p_out, tool, pointer, 326, report["pointer_registration"]["symbol"])
    units = report["owned_provider_compile"]["objects"].copy()
    twin = pa / "owned-input/YogaNativeKeyboard.o"
    need(sha(twin.read_bytes()) == units.pop(twin.name) and
         abi["slots"](twin.read_bytes(),334) == abi["slots"](key.read_bytes(),334)
         and set(report["keyboard_imports"]) == set(json.loads((folder/"report.json").read_text())["undefined_imports"]),
         "keyboard interface changed between audits")
    return k_out, p_out, pa / "owned-input", units


def verify(data, record, audit, plan):
    targets = plane_targets(data)
    plane = [b for b in record["native_original_branches"] if b["symbol"] in PLANE]
    need(targets==plan["plane_bindings"] and len(plane)==len(PLANE) and
         {b["symbol"]:b["target"] for b in plane if b["owner"]==SURFACE.decode()}==targets,
         "unexpected final IOSurface getter branches")
    print("Verified six retained IOSurface plane getters")
    pa = audit / "event"
    report = json.loads((pa / "report.json").read_text())
    stock = symbols(data, hid, plan["event_bindings"])
    need({n: hex(v[0]) for n,v in stock.items()} == plan["event_bindings"], "event targets moved")
    branches = {b["symbol"]: b["target"] for b in record["native_original_branches"]
                if b["owner"] == hid.decode()}
    for n, va in plan["event_bindings"].items():
        if link["code_target"](n):
            need(branches.get(n) == va, f"wrong retained event branch {n}")
    keys={"_yoga_event_keyboard_"+op for op in ("start","deliver","stop")}
    need(report.get("event_keyboard_callbacks")==sorted(keys) and
         symbols(data,kernel,keys).keys()==keys, "missing event keyboard callbacks")
    led="_yoga_take_pending_leds"
    method="__ZN22YogaNativeEventPointer15setElementValueEjjj"
    stock_led="__ZN17IOHIDEventService15setElementValueEjjj"
    led_targets=symbols(data,kernel,{led,method})
    need(report.get("event_led_callback")==led and led in report["owner_imports"]
         and set(led_targets)=={led,method} and all(v[1]==b"__TEXT_EXEC" for v in led_targets.values())
         and stock_led in plan["event_bindings"], "LED callbacks or base fallback missing")
    callbacks = {n for row in report["paired_callbacks"].values() for n in row.values()}
    need(len(callbacks) == 6 and symbols(data,kernel,callbacks).keys() == callbacks, "missing paired callbacks")
    origin = next(unpack_from("<Q", raw, 24)[0] for cmd, raw in mach["commands"](data, 0)
                  if cmd == 25 and raw[8:24].rstrip(b"\0") == b"__TEXT")
    for name, base, count, obj in (
        (keyboard, device, 334, audit/"YogaNativeKeyboard.late.o"),
        (pointer, event, 326, pa/"YogaNativeEventPointer.paired.o")):
        check_dispatch(data, kernel, name)
        check_dispatch(data, hid, base)
        native = words(data,kernel,name,count)
        parent = words(data,hid,base,count)
        slots = abi["slots"](obj.read_bytes(),count,table=name)
        if name==pointer:
            need(slots[285]==(method,0xe604) and
                 (native[285]&0x3fffffff)+origin==led_targets[method][0] and
                 (parent[285]&0x3fffffff)+origin==int(plan["event_bindings"][stock_led],16),
                 "wrong paired LED implementation or parent target")
        methods = {n for n,_ in slots if name[5:] not in n}
        targets = symbols(data,kernel,methods)
        # Format 8 chain deltas depend on the table location.
        for i, ((n, div), child, inherited) in enumerate(zip(slots,native,parent)):
            need((child & 0x8007ffffc0000000) == (0x8001000000000000 | (div << 32))
                 and (child ^ inherited) & 0x8007ffffc0000000 == 0, f"{name} auth {i}")
            if n not in methods:
                continue
            if n in branches:
                expected = int(branches[n],16)
                need(n in targets and targets[n][1] == b"__TEXT_EXEC", f"missing bridge {n}")
                need((child & 0x3fffffff) + origin == targets[n][0], f"bad bridge {i}")
                need((inherited & 0x3fffffff) + origin == expected, f"wrong stock slot {i}")
            else:
                need((child ^ inherited) & 0x3fffffff == 0, f"{name} inherited {i}: {n}")
        print(f"Verified {name}: {count} slots, including native Dispatch at 16")
    return dict(paired_dispatch_verified=True, paired_callbacks=6, event_keyboard_callbacks=3, event_slots=326,
                event_led_slot=285, event_branches=58, plane_getters=len(PLANE), runtime_qualified=False)
