#!/usr/bin/env python3
"""Exercise the Yoga window on the locked UniXNU patch, and on the built XNU tree."""
import argparse
from hashlib import sha256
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


def replay_vm_init(framework, board, raw, scratch, expected):
    """Optional offline replay against an unmodified open-source arm_vm_init.c."""
    target = "osfmk/arm64/arm_vm_init.c"
    roots = {"arch": framework / "profiles/arch/arm64e", "device": HERE,
             "os": framework / "profiles/os" / board["board"]["os_profile"]}
    profile = tomllib.loads((roots["os"] / "profile.toml").read_text())
    pin = "ac9718fb1af618d5ce8678d0dc6e8a58f252216f"
    assert profile["os"]["xnu_revision"] == pin
    source = raw.read_bytes()
    if sha256(source).hexdigest() != "9e17da181e72144d27df4ce256988226bfef0e41c0744fc9ef6466f0844c2a32":
        raise ValueError(f"Expected pristine XNU {pin} {target}")
    tree = scratch / "from-pinned-boot-source"
    final = tree / target
    final.parent.mkdir(parents=True)
    final.write_bytes(source)
    applied = []
    for record in board["kernel"]["patch_series"]:
        scope, name = record.split(":", 1)
        manifest = roots[scope] / name
        for line in manifest.read_text().splitlines():
            entry = line.partition("#")[0].strip()
            if not entry:
                continue
            key, sep, rel = entry.partition(":")
            patch = roots[key] / rel if sep else manifest.parent / entry
            delta = patch.read_text()
            if f"+++ b/{target}" not in delta:
                continue
            subprocess.run(["git", "apply", "--no-index", f"--include={target}"], cwd=tree,
                           input=delta.encode(), check=True)
            applied.append(patch.name)
    assert applied.count(PATCH.name) == 1 and functions(final) == expected
    print(f"PASS pinned arm_vm_init.c ({pin[:8]}), {len(applied)} patches through {applied[-1]}")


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
#define SECURITY_READ_ONLY_LATE(type) type
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MAX(a,b) ((a)>(b)?(a):(b))
typedef uint64_t pmap_paddr_t;
typedef struct {
    uint64_t physBase, memSize;
    struct {uint64_t v_baseAddr,v_display,v_rowBytes,v_width,v_height,v_depth;} Video;
    char CommandLine[1024];
} boot_args;
static struct {void *bootArgs;} PE_state;
static boot_args boot;
static struct { uint64_t base,end; } arm_vm_outside_table[ARM_VM_OUTSIDE_RANGES];
static uint64_t arm_vm_outside_base, arm_vm_outside_end;
static unsigned arm_vm_outside_count;
static uint64_t gDramBase=2*GIB, gDramSize=64*GIB, gPhysBase=HEAD;
static uint64_t outside[64][2], kept[64][2], excluded[64][2], inputs[2][4];
static unsigned length=sizeof(outside), enabled=1;
static unsigned input_size=sizeof(inputs), excluded_size=sizeof(excluded);
static const char *mdss="lenovo,yoga-slim7x-mdss";
#define kSuccess 1
typedef int DTEntry;
#define PE_parse_boot_argn(name,address,size) (*(address)=enabled)
static int SecureDTLookupEntry(void *node,const char *path, DTEntry *out) {
    assert(!node);
    if (!strcmp(path,"/chosen")) *out=1;
    else {
        assert(!strcmp(path,"/arm-io/yoga-mdss"));
        if (!mdss) return 0;
        *out=2;
    }
    return kSuccess;
}
static int SecureDTGetProperty(DTEntry node, const char *name, const void **data, unsigned *size) {
    if (node==2) {
        assert(!strcmp(name,"compatible"));
        *data=mdss; *size=strlen(mdss)+1;
        return kSuccess;
    }
    assert(node==1);
    if (!strcmp(name,"darwinboot-loader-inputs")) {
        if (!input_size) return 0;
        *data=inputs; *size=input_size;
    } else if (!strcmp(name,"darwinboot-memory-excluded")) {
        if (!excluded_size) return 0;
        *data=excluded; *size=excluded_size;
    } else if (!strcmp(name, "darwinboot-memory-outside")) {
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
    // Model a fresh boot, before the kernel write-protects late constants.
    memset(yoga_mdss_slots,0,sizeof(yoga_mdss_slots));
    memset(yoga_wlan_range,0,sizeof(yoga_wlan_range));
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
#define SLOT 21667840ULL
#define LOW 0x91400000ULL
#define EXACT "outside-bs=0 outside-splash-tail=0"
static void expect_slots(uint64_t a,uint64_t b,uint64_t c) {
    uint64_t output[3] = {1,2,3};
    assert(!yoga_mdss_reserved_slots(NULL,SLOT));
    assert(!yoga_mdss_reserved_slots(output,SLOT+4096));
    assert(!output[0] && !output[1] && !output[2]);
    memset(output,0xff,sizeof(output));
    assert(yoga_mdss_reserved_slots(output,SLOT)==!!a);
    assert(output[0]==a && output[1]==b && output[2]==c);
    if (a) {
        assert(!(4095u & (a|b|c)) && a>=2*GIB && c+SLOT<=4*GIB);
        assert(a+SLOT<=b && b+SLOT<=c);
        for (unsigned i=0;i<3;i++) {
            for (unsigned j=0;j<arm_vm_outside_count;j++)
                assert(output[i]+SLOT<=arm_vm_outside_table[j].base);
        }
        memset(output,0,sizeof(output));
        assert(yoga_mdss_reserved_slots(output,SLOT));
        assert(output[0]==a && output[1]==b && output[2]==c);
    }
}
static void same_high(void) {
    select_runs(1);
    assert(arm_vm_outside_base==HIGH && arm_vm_outside_end==0xdefe00000ULL);
    assert(arm_vm_outside_table[0].base==HIGH && arm_vm_outside_table[0].end==arm_vm_outside_end);
}
static void refused(void) {
    same_high();
    expect_slots(0,0,0);
    assert(!yoga_wlan_range[0]);
}
static void mdss_cases(void) {
    memset(outside,0,sizeof(outside));
    memset(kept,0,sizeof(kept));
    outside[0][0]=2*GIB; outside[0][1]=2*GIB;
    outside[1][0]=HIGH; outside[1][1]=HEAD-HIGH;
    boot=(boot_args){HEAD,8*GIB,{0xC0000000,0,11776,2944,1840,32},EXACT};
    PE_state.bootArgs=&boot;
    same_high();
    expect_slots(LOW,LOW+SLOT,LOW+2*SLOT);
    uint64_t pa=0, span=0;
    assert(yoga_wifi_reserved(&pa,&span) && span==(128ULL<<20) && !(pa&(span-1)));
    assert(pa>=LOW+3*SLOT && pa+span<=0xd8000000ULL && pa>=0xc0000000ULL+SLOT);
    kept[0][0]=pa; kept[0][1]=span;
    same_high();
    assert(yoga_wifi_reserved(&pa,&span) && pa!=kept[0][0]);
    excluded[0][0]=0x98000000ULL; excluded[0][1]=0x68000000ULL;
    same_high();
    assert(yoga_wifi_reserved(&pa,&span) && pa+span<=excluded[0][0] && pa>=LOW+3*SLOT);
    excluded[0][0]=LOW+3*SLOT; excluded[0][1]=2*GIB-3*SLOT;
    same_high();
    expect_slots(LOW,LOW+SLOT,LOW+2*SLOT);
    assert(!yoga_wifi_reserved(&pa,&span));
    memset(kept,0,sizeof(kept)); memset(excluded,0,sizeof(excluded));
    // Neither an old image nor permissive or ambiguous reclaim controls qualify.
    const char *bad[] = {"", "outside-bs=0", "outside-splash-tail=0",
        "outside-bs=00 outside-splash-tail=0","outside-bs=0 outside-splash-tail",
        "-outside-bs=0 outside-splash-tail=0", EXACT " outside-unused-pil=1",
        EXACT " outside-unused-pil", EXACT " outside-bs=1", EXACT " outside-bs=0",
        "outside-splash-tail=1 " EXACT, EXACT " outside-unused-pil=00"};
    for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);i++) {
        strcpy(boot.CommandLine,bad[i]);
        refused();
    }
    memset(boot.CommandLine,' ',sizeof(boot.CommandLine));
    memcpy(boot.CommandLine,EXACT,sizeof(EXACT)-1);
    refused();
    strcpy(boot.CommandLine,"-v\toutside-unused-pil=0  " EXACT " serial=0");
    same_high();expect_slots(LOW,LOW+SLOT,LOW+2*SLOT);
    mdss=NULL;refused();
    mdss="another-board";refused();
    mdss="lenovo,yoga-slim7x-mdss";
    boot.memSize=6*GIB;refused();boot.memSize=8*GIB;
    boot.physBase--;refused();boot.physBase=HEAD;
    boot.Video.v_width=1920;refused();boot.Video.v_width=2944;
    boot.Video.v_baseAddr=UINT64_MAX-4095;refused();
    boot.Video.v_baseAddr=LOW;
    input_size=0;refused();input_size=63;refused();input_size=64;
    excluded_size=0;refused();excluded_size=1023;refused();excluded_size=sizeof(excluded);
    // Real loader format: base, size, type/state and usable. Even the
    // optional reclaimed payload disk must remain outside display slots.
    inputs[0][0]=LOW+SLOT; inputs[0][1]=SLOT; inputs[0][2]=19ULL<<32;
    inputs[0][3]=SLOT;
    inputs[1][0]=LOW+2*SLOT+1; inputs[1][1]=1; inputs[1][2]=3ULL<<32;
    excluded[0][0]=LOW+2*SLOT+4095; excluded[0][1]=5;
    kept[0][0]=LOW+2*SLOT+8192;kept[0][1]=5;
    const uint64_t safe=LOW+2*SLOT+3*4096;
    same_high();expect_slots(safe,safe+SLOT,safe+2*SLOT);
    inputs[1][2]=0;refused();
    inputs[1][2]=3ULL<<32; inputs[1][0]=UINT64_MAX;refused();
    memset(inputs,0,sizeof(inputs));
    excluded[0][0]=UINT64_MAX;refused();
    memset(excluded,0,sizeof(excluded));memset(kept,0,sizeof(kept));
    boot.Video.v_baseAddr=0xC0000000;
    // Never concatenate fragments, enter firmware carveouts, borrow
    // pages from a low-bank VM adoption or publish a partial reservation.
    outside[0][0]=0xd8000000; outside[0][1]=0x10000000;
    same_high();expect_slots(0xe3700000,0xe3700000+SLOT,0xe3700000+2*SLOT);
    outside[0][0]=LOW;outside[0][1]=0x03df0000;
    refused();
    outside[0][1]=0x03e00000;
    same_high();expect_slots(LOW,LOW+SLOT,LOW+2*SLOT);
    outside[0][0]++;refused();outside[0][0]=LOW;
    outside[0][1]=0x01500000;
    outside[3][0]=HIGH;outside[3][1]=HEAD-HIGH;
    outside[1][0]=0xc4000000;outside[1][1]=0x01500000;
    outside[2][0]=0xf0000000;outside[2][1]=0x01400000;
    refused();
    outside[2][1]=0x01500000;
    same_high();expect_slots(LOW,0xc4000000,0xf0000000);
    outside[3][1]=0;select_runs(3);expect_slots(0,0,0);
    outside[3][1]=HEAD-HIGH;
    outside[2][0]=outside[1][0];select_runs(0);expect_slots(0,0,0);
    PE_state.bootArgs=NULL;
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
    mdss_cases();
}
"""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("framework", type=Path)
    parser.add_argument("--tree", type=Path)
    parser.add_argument("--arm-vm-init", type=Path, help="Optional pristine xnu-12377.121.6 arm_vm_init.c")
    args = parser.parse_args()
    board = tomllib.loads((HERE / "board.toml").read_text())
    check_sizes()
    check_adt(args.framework, board)
    with tempfile.TemporaryDirectory() as temp:
        scratch = Path(temp)
        adoption = adoption_source(args.framework, board, scratch)
        if args.arm_vm_init:
            replay_vm_init(args.framework, board, args.arm_vm_init, scratch, adoption)
        if args.tree:
            check_built(args.tree, adoption)
        (scratch / "adoption.c").write_text(STUBS + adoption + CASES)
        binary = scratch / ("adoption.exe" if os.name == "nt" else "adoption")
        flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] if os.getenv("SANITIZE") else []
        subprocess.run([os.getenv("CC", "clang"), "-std=c11", "-O2", "-Wall", "-Werror",
                        *flags, "adoption.c", "-o", str(binary)], cwd=scratch, check=True)
        subprocess.run([str(binary)], check=True)
    print("PASS 8 GiB handoff, outside adoption, reserved pages, fallback, malformed tables and 4096 alignments")
    print("PASS Yoga display DMA32: three disjoint slots, no high bank change, lease and range refusals")


if __name__ == "__main__":
    main()
