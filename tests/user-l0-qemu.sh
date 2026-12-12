#!/usr/bin/env bash
# Bare EL1 translation check. No guest disks, Apple payloads or external devices.
set -euo pipefail
dir=$(mktemp -d)
trap 'rm -f "$dir"/{walk.S,walk.elf}; rmdir "$dir"' EXIT
cat > "$dir/walk.S" <<'ASM'
.text
.global _start
_start:
    mrs x0, CurrentEL
    cmp x0, #4
    b.ne fail
    adr x1, user
    adr x2, kernel
    // Identity-map the code, and map a high kernel block in TTBR1.
    ldr x0, =0x40000401
    str x0, [x1, #8]
    str x0, [x2, #(((0xfffffff007004000 >> 30) & MASK) * 8)]
    // The two test addresses differ only in VA bit 38.
    ldr x0, =0x80000441
    str x0, [x1, #(212 * 8)]
    adr x3, middle
    orr x3, x3, #3
    str x3, [x1, #(468 * 8)]
    adr x3, middle
    adr x4, leaf
    orr x4, x4, #3
    str x4, [x3, #(80 * 8)]
    adr x4, leaf
    ldr x0, =0x41000443
    str x0, [x4]
    ldr x0, =0xc0000441
    str x0, [x1, #(511 * 8)]
    adr x5, root
    orr x6, x1, #3
    str x6, [x5]
    dsb sy
    msr ttbr0_el1, x1
    msr ttbr1_el1, x2
    mov x0, #0xff
    msr mair_el1, x0
    ldr x0, =(0x2b5003500 | (SZ << 16) | SZ)
    msr tcr_el1, x0
    isb
    tlbi vmalle1
    dsb sy
    isb
    mrs x0, sctlr_el1
    orr x0, x0, #1
    msr sctlr_el1, x0
    isb

    // Execute on the high kernel alias, as after arm_vm_physmap_init.
    adr x7, high
    and x7,x7,#0x3fffffff
    ldr x8, =0xfffffff000000000
    orr x7,x7,x8
    br x7
high:
    adr x6, empty
    and x6,x6,#0x3fffffff
    orr x6,x6,#0x40000000
    msr ttbr0_el1,x6
    isb
    mrs x6,tcr_el1
    bic x6,x6,#63
    orr x6,x6,#1
    orr x6,x6,#16
    dsb ish
    msr tcr_el1,x6
    isb
    tlbi vmalle1
    dsb ish
    isb
    msr ttbr0_el1,x5
    isb
.macro translate va, expected, op=s1e0r
    ldr x0, =\va
    at \op, x0
    isb
    mrs x1, par_el1
.if \expected == 0
    tbz x1, #0, fail
.else
    tbnz x1, #0, fail
    and x1, x1, #0xfffffffff000
    ldr x2, =\expected
    cmp x1, x2
    b.ne fail
.endif
.endm
    translate 0xfffffff007004000, 0x47004000, s1e1r
    translate 0x350a000000, 0x8a000000
    translate 0, 0
    translate 0x8000000000, 0
    translate 0xf50a000000, 0
    translate 0x4981f67b4bd8, 0
    translate 0x750a000000, 0x41000000
    translate 0x7ffffff000, 0xfffff000
    mov x2, #0
    b done
fail:
    mov x2, #1
done:
    adr x1, result
    str x2, [x1, #8]
    mov x0, #0x20
    hlt #0xf000
    b .
.balign 16
result: .quad 0x20026, 0
.ltorg
.balign 4096
user:   .zero 4096
kernel: .zero 4096
middle: .zero 4096
leaf:   .zero 4096
root:   .zero 4096
empty:  .zero 4096
ASM
for sz in 25; do
    clang --target=aarch64-none-elf -nostdlib -fuse-ld=lld -Wl,-Ttext=0x40080000 \
        -DSZ="$sz" -DMASK="$(( (1 << (34-sz)) - 1 ))" "$dir/walk.S" -o "$dir/walk.elf"
    timeout 10 "${QEMU:-qemu-system-aarch64}" -machine virt,virtualization=off \
        -cpu cortex-a710 -accel tcg -m 128M -display none -nodefaults -nic none \
        -semihosting-config enable=on,target=native -kernel "$dir/walk.elf"
    echo "EL1 T0SZ=17 T1SZ=$sz 4K TTBR0/TTBR1 translation checks passed"
done
