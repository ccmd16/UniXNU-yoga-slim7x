#!/usr/bin/env python3
"""Patch DarwinBoot so stock ARM64 UEFI handoff at EL2 drops cleanly to EL1h before XNU entry."""
import argparse
import subprocess
from pathlib import Path

DARWINBOOT_C_OLD = """  if ((Request->KextCount != 0) || (Request->DeviceTree != NULL) || (Request->DeviceTreeSize != 0) ||
      (DarwinCurrentEl () != 4)) {
    Print (L"DARWINBOOT: unsupported inputs or exception level; firmware retained\\n");"""

DARWINBOOT_C_NEW = """  if ((Request->KextCount != 0) || (Request->DeviceTree != NULL) || (Request->DeviceTreeSize != 0) ||
      ((DarwinCurrentEl () != 4) && (DarwinCurrentEl () != 8))) {
    Print (L"DARWINBOOT: unsupported inputs or exception level EL%u; firmware retained\\n",
           (UINT32)(DarwinCurrentEl () >> 2));"""

ENTRY_S_OLD = """  ic iallu
  dsb sy
  isb
  mrs x4, sctlr_el1
  bic x4, x4, #1
  bic x4, x4, #4
  bic x4, x4, #0x1000
  msr sctlr_el1, x4
  isb
  tlbi vmalle1
  dsb sy
  isb
  br x1"""

ENTRY_S_NEW = """  ic iallu
  dsb sy
  isb
  mrs x4, CurrentEL
  cmp x4, #8
  b.ne 5f
  mrs x4, sctlr_el2
  bic x4, x4, #1
  bic x4, x4, #4
  bic x4, x4, #0x1000
  msr sctlr_el2, x4
  isb
  tlbi alle2
  dsb sy
  isb
  mov x4, #(1 << 31)
  msr hcr_el2, x4
  msr hstr_el2, xzr
  mrs x4, cnthctl_el2
  orr x4, x4, #3
  msr cnthctl_el2, x4
  msr cntvoff_el2, xzr
  mov x4, #0x33ff
  msr cptr_el2, x4
  mrs x4, midr_el1
  msr vpidr_el2, x4
  mrs x4, mpidr_el1
  msr vmpidr_el2, x4
  mrs x4, id_aa64pfr0_el1
  ubfx x4, x4, #24, #4
  cbz x4, 6f
  mrs x4, s3_4_c12_c9_5
  orr x4, x4, #0xf
  msr s3_4_c12_c9_5, x4
  isb
6:
  mrs x4, sctlr_el1
  bic x4, x4, #1
  bic x4, x4, #4
  bic x4, x4, #0x1000
  bic x4, x4, #0x80000
  msr sctlr_el1, x4
  isb
  tlbi vmalle1
  dsb sy
  isb
  mov x4, sp
  msr sp_el1, x4
  msr elr_el2, x1
  mov x4, #0x3c5
  msr spsr_el2, x4
  eret
5:
  mrs x4, sctlr_el1
  bic x4, x4, #1
  bic x4, x4, #4
  bic x4, x4, #0x1000
  msr sctlr_el1, x4
  isb
  tlbi vmalle1
  dsb sy
  isb
  br x1"""


def replace_once(path: Path, old: str, new: str):
    text = path.read_text()
    count = text.count(old)
    if count != 1:
        raise SystemExit(f'{path}: expected 1 match for patch block, found {count}')
    path.write_text(text.replace(old, new, 1))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--driver-dir', required=True, type=Path)
    args = parser.parse_args()

    driver_dir = args.driver_dir.resolve()
    if (driver_dir / '.git').exists():
        subprocess.run(['git', '-C', str(driver_dir), 'checkout', '--', '.'], check=True)

    replace_once(driver_dir / 'DarwinBootPkg/Driver/DarwinBoot.c', DARWINBOOT_C_OLD, DARWINBOOT_C_NEW)
    replace_once(driver_dir / 'DarwinBootPkg/Driver/Entry.S', ENTRY_S_OLD, ENTRY_S_NEW)
    print(f'Patched DarwinBoot in {driver_dir} for EL2/EL1 handoff')


if __name__ == '__main__':
    main()
