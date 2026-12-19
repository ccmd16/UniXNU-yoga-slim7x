#!/usr/bin/env python3
"""Exercise the Yoga window on the locked UniXNU patch, and on the built XNU tree."""
import argparse
import os
from pathlib import Path
import re
import runpy
import struct
import subprocess
import sys
import tempfile
import tomllib

HERE = Path(__file__).resolve().parents[1]
PATCH = HERE / "patches/xnu/yoga-8g-bootstrap.patch"
GIB = 1 << 30


def check_adt(framework, board):
    sys.path.insert(0, str(framework / "scripts"))
    from unixnu.devicetree import node
    check = runpy.run_path(str(HERE / "tools/pack-stage1-esp.py"))["check_trust_mapping"]
    options = board["payload"]["adt"]
    assert "window-auto=0" in board["payload"]["kernel_args"]
    assert "memory-outside=0" not in board["payload"]["kernel_args"]
    assert options["loader_inputs"] is True
    slots = {
        "darwinboot-memory-size": struct.pack("<Q", int(options["owned_memory_size"], 0)),
        "darwinboot-memory-outside": bytes(16 * options["owned_memory_outside_ranges"]),
        "darwinboot-memory-excluded": bytes(16 * options["owned_memory_excluded_ranges"]),
        "darwinboot-loader-inputs": bytes(64),
    }

    def u32_node(name, props):
        return node(name, [(k, struct.pack("<I", v)) for k, v in props.items()])

    def build(properties):
        gpu = u32_node("yoga-gpu", board["adt"]["chosen"]["yoga-gpu"]["u32"])
        mapping = node("memory-map", [("TrustCache", bytes(16))])
        chosen = node("chosen", properties.items(), [gpu, mapping])
        defaults = u32_node("defaults", board["adt"]["defaults"]["u32"])
        return node("device-tree", children=[chosen, defaults])

    check(build(slots))
    bad = [{"darwinboot-memory-size": struct.pack("<Q", size * GIB)} for size in (0, 6, 16)]
    for key, value in slots.items():
        bad.extend(({key: value[:-1]}, {key: bytes([255]) + value[1:]}))
    for case in bad:
        try:
            check(build(slots | case))
        except ValueError as exc:
            if "Yoga span" not in str(exc):
                raise
        else:
            raise AssertionError(f"Invalid memory handoff accepted: {case.keys()}")


def adoption_source(framework, board, scratch):
    profile = framework / "profiles/os" / board["board"]["os_profile"] / "patches"
    arch = framework / "profiles/arch/arm64e/patches/xnu/series"
    assert "native-4k-bootstrap-capacity.patch" in arch.read_text()
    series = (profile / "xnu/series").read_text()
    assert "window-outside-memory-adoption.patch" in series and "macos-target-kernel.patch" in series
    assert PATCH.name in (PATCH.parent / "series").read_text().splitlines()
    assert board["kernel"]["patch_series"][-2:] == ["os:patches/xnu/series", "device:patches/xnu/series"]
    # Pre-build: apply this board's delta to the real upstream added functions.
    upstream = (profile / "xnu-12377/window-outside-memory-adoption.patch").read_text()
    hunk = upstream[upstream.index("+/* One (base, size) pair"):].split("\n@@", 1)[0]
    path = scratch / "osfmk/arm64/arm_vm_init.c"
    path.parent.mkdir(parents=True)
    path.write_bytes("".join(line[1:] for line in hunk.splitlines(True) if line.startswith("+")).encode())
    subprocess.run(["git", "apply", "--no-index", "--include=osfmk/arm64/arm_vm_init.c"],
                   cwd=scratch, input=PATCH.read_text().encode(), check=True)
    return functions(path)


def functions(path):
    source = path.read_text()
    start = source.index("static bool\narm_vm_outside_pair(")
    end = source.index("/* The runs of memory outside the span", start)
    return source[start:end]


def check_built(tree, expected):
    xnu = tree / ".cache/xnu-work/osfmk"
    assert functions(xnu / "arm64/arm_vm_init.c") == expected
    allocator = (xnu / "arm/pmap/pmap_data.c").read_text()
    assert "(mem_size + outside_bytes)" in allocator
    assert allocator.index("arm_vm_excluded_bytes(pmap_struct_start, avail_start)") < allocator.index(
        "memset((char *)phystokv(pmap_struct_start)")
    assert "Yoga RAM after adoption:" in (xnu / "arm64/machine_routines.c").read_text()
    assert "compressor_pool_max_size = 6ULL << 30;" in (xnu / "vm/vm_compressor.c").read_text()
    assert "#define BOOTSTRAP_TABLE_SIZE (ARM_PGBYTES * 20)" in (xnu / "arm/pmap/pmap.h").read_text()
    start = (xnu / "arm64/start.s").read_text()
    assert "b.hs Lbootstrap_tables_exhausted" in start and "BOOTSTRAP_TABLE_BYTES / ARM_PGBYTES" in start
    # Verify the compiled configuration too; edited headers alone are insufficient.
    pattern = r"(?m)^\s*#\s*define\s+BOOTSTRAP_TABLE_BYTES(?:_NUM)?\s+[#$]?(0x[\da-fA-F]+|\d+)\b"
    generated = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
    values = {int(n, 0) for path in generated.rglob("assym.s") for n in re.findall(pattern, path.read_text())}
    if values != {20 * 4096}:
        raise ValueError(f"Unverified native bootstrap size in {generated}: {values}")
    print("PASS built Yoga tree and generated 81920-byte bootstrap pool")


def check_sizes():
    # 4 KiB mappings, two roots, arbitrary identity and virtual alignment.
    page, twig = 4096, 2 << 20
    main, outside = 8 * GIB, 24 * GIB
    for bias in (0, page, twig - page, GIB - page):
        count = (main + bias + GIB - 1) // GIB
        assert 2 + count * 2 <= 20
    # Bound shared metadata using the pinned pp_attr_t and 64-bit PV head.
    entries = (main + outside) // page
    bitmap = outside // page // 8
    assert entries * (8 + 2) + bitmap < main // 64
    low_limit = 0xffffffe000000000 + 4 * GIB
    under_static = (0xfffffff007004000 & -GIB) - 4 * GIB
    assert under_static - outside >= low_limit


STUBS = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define GIB (1ULL << 30)
#define HIGH 0x880000000ULL
#define HEAD 0xdefe04000ULL
#define ARM_TT_TWIG_OFFMASK 0x1fffff
#define PAGE_MASK 4095
#define ARM_VM_OUTSIDE_RANGES 64
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MAX(a,b) ((a)>(b)?(a):(b))
typedef uint64_t pmap_paddr_t;
static struct { uint64_t base,end; } arm_vm_outside_table[ARM_VM_OUTSIDE_RANGES];
static uint64_t arm_vm_outside_base, arm_vm_outside_end;
static unsigned arm_vm_outside_count;
static uint64_t gDramBase=2*GIB, gDramSize=64*GIB, gPhysBase=HEAD;
static uint64_t outside[64][2], kept[64][2];
static unsigned length=sizeof(outside), enabled=1;
#define kSuccess 0
typedef int DTEntry;
#define PE_parse_boot_argn(name,address,size) (*(address)=enabled)
#define SecureDTLookupEntry(node,path,out) (*(out)=0)
#define SecureDTGetProperty(node,name,data,size) property(name,data,size)
static int property(const char *name, const void **data, unsigned *size) {
    if (!strcmp(name, "darwinboot-memory-outside")) {
        *data=outside; *size=length;
    } else {
        assert(!strcmp(name, "darwinboot-memory-outside-kept"));
        *data=kept; *size=sizeof(kept);
    }
    return kSuccess;
}
"""

CASES = r"""
static void select_runs(unsigned count) {
    arm_vm_outside_count=0;
    arm_vm_outside_base=arm_vm_outside_end=0;
    arm_vm_outside_init();
    assert(arm_vm_outside_count==count);
    assert(arm_vm_outside_end-arm_vm_outside_base<=24*GIB);
    for (unsigned i=0; i<count; i++) {
        assert(arm_vm_outside_table[i].base>=arm_vm_outside_base);
        assert(arm_vm_outside_table[i].end<=arm_vm_outside_end);
    }
}
int main(void) {
    select_runs(0);
    outside[0][0]=2*GIB; outside[0][1]=GIB;
    outside[1][0]=HIGH; outside[1][1]=HEAD-HIGH;
    outside[2][0]=HEAD+8*GIB; outside[2][1]=4096;
    select_runs(1);
    assert(arm_vm_outside_base==HIGH && arm_vm_outside_end==0xdefe00000ULL);
    assert(arm_vm_outside_table[0].end==arm_vm_outside_end);
    kept[0][0]=HIGH+4097; kept[0][1]=3;
    select_runs(2);
    assert(arm_vm_outside_table[0].end==HIGH+4096 && arm_vm_outside_table[1].base==HIGH+8192);
    kept[0][0]=UINT64_MAX; select_runs(0);
    kept[0][1]=0;
    outside[2][0]=HIGH+4096; select_runs(0);
    outside[2][0]=UINT64_MAX; select_runs(0);
    outside[2][1]=0;
    length--; select_runs(0); length=sizeof(outside)+16; select_runs(0); length=sizeof(outside);
    enabled=0; select_runs(0); enabled=1;
    gPhysBase=HIGH+16384; select_runs(1);
    assert(arm_vm_outside_base==2*GIB && arm_vm_outside_end==3*GIB);
    gPhysBase=HIGH+24*GIB; outside[1][1]=24*GIB; select_runs(1);
    assert(arm_vm_outside_end-arm_vm_outside_base==24*GIB);
    gPhysBase+=0x200000; outside[1][1]+=0x200000; select_runs(0);
    gPhysBase=HEAD;
    for(unsigned i=0;i<4096;i++) {
        outside[1][0]=HIGH+i;
        outside[1][1]=HEAD-HIGH-i;
        select_runs(1);
        assert(arm_vm_outside_table[0].base==HIGH+(i?4096:0));
    }
}
"""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("framework", type=Path)
    parser.add_argument("--tree", type=Path)
    args = parser.parse_args()
    board = tomllib.loads((HERE / "board.toml").read_text())
    check_sizes()
    check_adt(args.framework, board)
    with tempfile.TemporaryDirectory() as temp:
        scratch = Path(temp)
        adoption = adoption_source(args.framework, board, scratch)
        if args.tree:
            check_built(args.tree, adoption)
        (scratch / "adoption.c").write_text(STUBS + adoption + CASES)
        binary = scratch / ("adoption.exe" if os.name == "nt" else "adoption")
        flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] if os.getenv("SANITIZE") else []
        subprocess.run([os.getenv("CC", "clang"), "-std=c11", "-O2", "-Wall", "-Werror",
                        *flags, "adoption.c", "-o", str(binary)], cwd=scratch, check=True)
        subprocess.run([str(binary)], check=True)
    print("PASS 8 GiB handoff, outside adoption, reserved pages, fallback, malformed tables and 4096 alignments")


if __name__ == "__main__":
    main()
