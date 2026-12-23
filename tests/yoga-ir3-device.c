// SPDX-License-Identifier: MIT
// Compare the two forms of the X1-85 identifier using Mesa's own data.
#include "ir3_compiler.h"
#include "ir3_nir.h"
#include "freedreno_dev_info.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Only the address is installed by the initializer. This test runs no NIR.
unsigned ir3_nir_max_offset_shift(nir_intrinsic_instr *intr, const void *data)
{
   (void)intr;
   (void)data;
   abort();
}

int main(void)
{
   const struct fd_dev_id id[] = {{.chip_id = 0x43050c01}, {.chip_id = UINT64_C(0xffff43050c01)}};
   const struct fd_dev_info *info = fd_dev_info_raw(&id[0]);
   if (!info || info != fd_dev_info_raw(&id[1]) ||
       info != fd_dev_info_raw_by_name("Adreno X1-85")) return 1;

   struct ir3_compiler_options opts = {
      .disable_cache = true, .push_ubo_with_preamble = true,
      .bindless_fb_read_descriptor = -1, .bindless_fb_read_slot = -1,
      .storage_16bit = info->props.storage_16bit, .storage_8bit = false,
      .uche_trap_base = UINT64_C(0x0001fffffffff000)
   };
   struct ir3_compiler *a = ir3_compiler_create(NULL, &id[0], info, &opts);
   struct ir3_compiler *b = ir3_compiler_create(NULL, &id[1], info, &opts);
   if (!a || !b || a->dev_id != id || b->dev_id != id + 1) return 2;
   // Exclude only the borrowed identifier pointer. The input objects have
   // different addresses and high fuse bits. The device info is shared.
   b->dev_id = a->dev_id;
   if (memcmp(a, b, sizeof(*a))) return 3;
   printf("PASS Mesa %s same fd_dev_info bytes=%zu, IR3 bytes=%zu except id pointer, "
          "gen=%u slots=%u/%u/%u const=%u/%u early=%d alias_rt=%d scalar=%d\n",
          fd_dev_name(id), sizeof(*info), sizeof(*a), a->gen,
          a->delay_slots.alu_to_alu, a->delay_slots.non_alu, a->delay_slots.cat3_src2_read,
          a->max_const_geom, a->max_const_frag, info->props.has_early_preamble,
          info->props.has_alias_rt, info->props.has_scalar_alu);
   ralloc_free(a);
   ralloc_free(b);
}
