# SPDX-License-Identifier: MIT
"""Keep half-vector fragment distances finite on X1-85 before IR3 lowering."""
from pathlib import Path


NORM = """// A half2 length can be finite even though dot(p,p) overflows at 256 px
// or becomes subnormal below 1/128. Gen2 flushes half subnormals.
// Keep the original half inputs and root result. Only the dot and sqrt/rsq
// are computed in float. Leave other uses of the original dot unchanged.
static bool widen_half_vector_norm(nir_builder *b, nir_alu_instr *root, void *split) {
    if ((root->op != nir_op_fsqrt && root->op != nir_op_frsq) ||
        root->def.bit_size != 16u || root->def.num_components != 1u ||
        nir_alu_instr_is_exact(root)) return false;

    // AIR can expand length into sqrt(x*x + y*y) or sqrt(fma(x,x,y*y)).
    // Widen only proven self-products and preserve all source swizzles.
    // Other uses of these arithmetic nodes retain their original precision.
    auto alu = [](nir_def *src) -> nir_alu_instr * {
        if (!src || src->bit_size != 16u) return nullptr;
        nir_instr *ins = nir_def_instr(src);
        if (!ins || ins->type != nir_instr_type_alu) return nullptr;
        auto *op = nir_instr_as_alu(ins);
        return nir_alu_instr_is_exact(op) ? nullptr : op;
    };
    auto square = [](nir_alu_instr *op, unsigned i) {
        return i < op->def.num_components &&
               op->src[0].src.ssa == op->src[1].src.ssa &&
               op->src[0].swizzle[i] == op->src[1].swizzle[i];
    };
    auto *dot = alu(root->src[0].src.ssa);
    if (!dot) return false;
    nir_def *v = nullptr;
    if (dot->op == nir_op_fadd || dot->op == nir_op_ffma) {
        const unsigned lane = root->src[0].swizzle[0];
        if (lane >= dot->def.num_components) return false;
        const bool fused = dot->op == nir_op_ffma;
        auto *a = fused ? dot : alu(dot->src[0].src.ssa);
        const auto &tail = dot->src[fused ? 2 : 1];
        auto *c = alu(tail.src.ssa);
        const unsigned ix = fused ? lane : dot->src[0].swizzle[lane];
        const unsigned iy = tail.swizzle[lane];
        if (!a || (!fused && a->op != nir_op_fmul) || !square(a, ix) ||
            !c || c->op != nir_op_fmul || !square(c, iy)) return false;
        b->cursor = nir_before_instr(&root->instr);
        nir_def *x = nir_channel(b, a->src[0].src.ssa, a->src[0].swizzle[ix]);
        nir_def *y = nir_channel(b, c->src[0].src.ssa, c->src[0].swizzle[iy]);
        v = nir_vec2(b, x, y);
        if (split) *static_cast<bool *>(split) = true;
    } else {
        unsigned n;
        switch (dot->op) {
            case nir_op_fdot2: n = 2; break;
            case nir_op_fdot3: n = 3; break;
            case nir_op_fdot4: n = 4; break;
            default: return false;
        }
        if (dot->src[0].src.ssa != dot->src[1].src.ssa) return false;
        for (unsigned i = 0; i < n; ++i) {
            if (dot->src[0].swizzle[i] != dot->src[1].swizzle[i]) return false;
        }
        b->cursor = nir_before_instr(&root->instr);
        v = nir_mov_alu(b, dot->src[0], n);
    }
    v = nir_f2f32(b, v);
    nir_def *s = nir_fdot(b, v, v);
    nir_def *r = root->op == nir_op_fsqrt ? nir_fsqrt(b, s) : nir_frsq(b, s);
    nir_def_replace(&root->def, nir_f2f16(b, r));
    return true;
}

"""


def patch(nm: Path) -> None:
    air = nm / "cpp/air-to-nir"
    src = air / "src/ir3_pipeline.cpp"
    header = air / "include/air_to_nir/air_to_nir_cabi.h"
    # Bit 29 is stage-specific. It never enters hardware flags. Keep the
    # imageblock (compute) tag distinct at the two consumption sites.
    text = header.read_text()
    tag = ("    NM_AIR_REFL_YOGA_FS_NORM       = 1u << 29,\n"
           "    NM_AIR_REFL_YOGA_FS_SPLIT_NORM = 1u << 27,")
    marker = "    NM_AIR_REFL_CS_WGS_IDIV        = 1u << 27,"
    if tag not in text:
        if text.count(marker) != 1:
            raise ValueError("Review AIR reflection flag assignments")
        header.write_text(text.replace(marker, tag + "\n" + marker))

    text = src.read_text()
    original = text
    # Run before algebraic simplification scalarizes the dot and before
    # cloning alternate loop/unroll variants.
    head = "// v325: Fold duplicate EFU pairs"
    ready = "    std::string budget_err;"
    flags = "    const bool has_kill = v->has_kill || res.meta.uses_discard;"
    changes = [
        (head, NORM + head),
        (ready, """    const bool native_frag_sqrt = chip_id == NM_AIR_CHIP_ADRENO_X185 &&
                                  nir->info.stage == MESA_SHADER_FRAGMENT;
    bool split_norm = false;
    const bool wide_norm = native_frag_sqrt && nir_shader_alu_pass(
        nir, widen_half_vector_norm, nir_metadata_control_flow, &split_norm);
""" + ready),
        (flags, """    if (wide_norm) refl.flags |= NM_AIR_REFL_YOGA_FS_NORM;
    if (split_norm) refl.flags |= NM_AIR_REFL_YOGA_FS_SPLIT_NORM;
""" + flags),
    ]
    # Mesa IR3 can issue SQRT directly. Preserve it on both paths. The
    # x*rsq(x) contraction in v325 turns sqrt(+Inf) into Inf*0 even with
    # the positive/zero guard, and maps negative or NaN inputs to zero.
    for var in ("nir", "fb_nir"):
        call = f"fold_sqrt_with_rsq({var});"
        changes.append((call, "if (!native_frag_sqrt) " + call))
    for before, after in changes:
        if text.count(after) == 1:
            continue
        if text.count(before) != 1:
            raise ValueError(f"Review IR3 geometric lowering near {before}")
        text = text.replace(before, after)
    if text != original:
        src.write_text(text)
