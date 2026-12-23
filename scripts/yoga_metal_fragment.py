# SPDX-License-Identifier: MIT
"""X1-85 fragment lowering and WindowServer render pipeline diagnostics."""
from pathlib import Path


def once(path, old, new):
    text = path.read_text(encoding="utf-8")
    if text.count(new) == 1:
        return
    if text.count(old) != 1:
        raise ValueError(f"Review NativeMetal input {path.name}: {old}")
    path.write_text(text.replace(old, new), encoding="utf-8")


def patch_round(air: Path):
    """MSL Table 6.4 distinguishes round (ties away) from rint (ties even)."""
    hdr = air / "include/air_to_nir/air_to_nir.hpp"
    abi = hdr.with_name("air_to_nir_cabi.h")
    lower = air / "src/air_to_nir.cpp"
    ir = air / "src/ir3_pipeline.cpp"
    head = "    bool uses_simdgroup_matrix = false;"
    once(hdr, head, "    bool yoga_round_away = false;\n" + head)
    head = '        if ((starts_with(op, "air.rint.") || starts_with(op, "air.round.") ||'
    once(lower, head, '''        if ((starts_with(op, "air.round.") || starts_with(op, "llvm.round.")) &&
            a0() && entry_.stage == AirStage::Fragment && compiler_ && compiler_->dev_id &&
            static_cast<uint32_t>(compiler_->dev_id->chip_id) == NM_AIR_CHIP_ADRENO_X185 &&
            (a0()->bit_size == 16 || a0()->bit_size == 32)) {
            // Metal round is not rint. At pixel centers, nearest-even
            // duplicates alternate rows. Adding 0.5 before floor is also
            // wrong near 0.5 and above the mantissa's integer boundary.
            const auto ctrl = b_.fp_math_ctrl;
            b_.fp_math_ctrl = nir_fp_no_fast_math;
            nir_def *x = a0();
            const unsigned bits = x->bit_size;
            nir_def *mag = nir_fabs(&b_, x);
            nir_def *whole = nir_ffloor(&b_, mag);
            nir_def *up = nir_fge(&b_, nir_fsub(&b_, mag, whole), nir_imm_floatN_t(&b_, 0.5, bits));
            nir_def *rounded = nir_bcsel(&b_, up, nir_fadd(&b_, whole, nir_imm_floatN_t(&b_, 1.0, bits)), whole);
            nir_def *mask = nir_imm_intN_t(&b_, UINT64_C(1) << (bits - 1), bits);
            out.ssa = nir_ior(&b_, rounded, nir_iand(&b_, x, mask));
            b_.fp_math_ctrl = ctrl;
            meta_.yoga_round_away = true;
            return true;
        }
''' + head)
    # This slot is compute-only upstream. patch_yoga_imageblock explicitly
    # guards the compute consumer by stage. The FS observer checks it too.
    head = "    NM_AIR_REFL_CS_WGS_IDIV        = 1u << 27,"
    once(abi, head, "    NM_AIR_REFL_YOGA_FS_ROUND       = 1u << 27,\n" + head)
    head = "    if (res.meta.uses_simdgroup_matrix) refl.flags |= NM_AIR_REFL_USES_SIMDGROUP_MATRIX;"
    once(ir, head, head + """
    if (entry.stage == AirStage::Fragment && chip_id == NM_AIR_CHIP_ADRENO_X185 && res.meta.yoga_round_away)
        refl.flags |= NM_AIR_REFL_YOGA_FS_ROUND;""")


def patch(nm: Path):
    air = nm / "cpp/air-to-nir"
    hdr = air / "include/air_to_nir/air_to_nir.hpp"
    abi = hdr.with_name("air_to_nir_cabi.h")
    src = air / "src"
    ir = src / "ir3_pipeline.cpp"
    # Observe the upstream choice without forcing a derivative mode.
    head = "    bool uses_simdgroup_matrix = false;"
    once(hdr, head, head + "\n    bool yoga_used_fine_fs = false;")
    head = "            const bool fine = s_force_fine_deriv && (entry_.stage == AirStage::Fragment);"
    once(src / "air_to_nir.cpp", head, head + "\n            if (fine) meta_.yoga_used_fine_fs = true;")
    # Reflection is serialized as uint32_t. Keep the last bit private to
    # the compiler and observer. Never copy it into the hardware FS flags.
    head = "    NM_AIR_REFL_YOGA_TXF           = 1u << 30,"
    once(abi, head, "    NM_AIR_REFL_YOGA_FINE_FS       = 1u << 31,\n" + head)
    head = "    if (yoga_txf) refl.flags |= NM_AIR_REFL_YOGA_TXF;"
    once(ir, head, "    if (chip_id == NM_AIR_CHIP_ADRENO_X185 && res.meta.yoga_used_fine_fs) refl.flags |= NM_AIR_REFL_YOGA_FINE_FS;\n" + head)
    patch_round(air)

    # Only the winner publishes a pipeline. Inspect its actual packed FS
    # descriptors after the cache lock is released. AIR address 0 represents
    # both zero and border. Do not infer zero from the address alone.
    objc = nm / "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm"
    tail = """    }
    return nm_v2_publish_pipeline(st, cacheKey, pso);
}

- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:"""
    once(objc, tail, tail.replace("    return nm_v2_publish_pipeline(st, cacheKey, pso);", """    id yogaPublished = nm_v2_publish_pipeline(st, cacheKey, pso);
#if TARGET_OS_OSX && NM_V2_HAS_AIR_COMPILER
    if (pso && yogaPublished == pso && st && fsFn && !synthesizedEmptyDepthFs &&
        st->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID) {
        const char *prog = getprogname();
        if (prog && strcmp(prog, "WindowServer") == 0) {
            const auto port = st->_acceleratorPort;
            if (fsFn->_hasAirCompiled && (fsFn->_airCompiled.reflection.flags & NM_AIR_REFL_YOGA_FINE_FS))
                yoga_ws_once(port, 27u);
            if (fsFn->_hasAirCompiled && fsFn->_airCompiled.reflection.stage == NM_AIR_STAGE_FRAGMENT &&
                (fsFn->_airCompiled.reflection.flags & NM_AIR_REFL_YOGA_FS_ROUND))
                yoga_ws_once(port, 38u);
            for (uint32_t i = 0; i < pso->_fsInlineSamplerCount; ++i) {
                const auto *w = pso->_fsInlineSamplers[i].dwords;
                // A6XX_TEX_SAMP_0 WRAP_S/T, SAMP_2 FASTBORDERCOLOR.
                if ((((w[0] >> 5) & 7u) == 3u || ((w[0] >> 8) & 7u) == 3u) && (w[2] & 0x10u))
                    yoga_ws_once(port, (w[2] & 0xcu) ? 29u : 28u);
                // MIP_NONE sets bit 6. The packer clips max to 15.996
                // before 4.8 truncation, so its unbounded maximum is 4094.
                if (!(w[1] & 0x40u) && ((w[1] >> 20) || ((w[1] >> 8) & 0xfffu) < 4094u))
                    yoga_ws_once(port, 30u);
            }
            if (blendEnable && colorWriteMask && rgbOp == NM_BLEND_OP_ADD && alphaOp == NM_BLEND_OP_ADD &&
                srcRgb == NM_BLEND_ONE && srcAlpha == NM_BLEND_ONE &&
                dstRgb == NM_BLEND_ONE_MINUS_SRC_ALPHA && dstAlpha == NM_BLEND_ONE_MINUS_SRC_ALPHA)
                yoga_ws_once(port, 31u);
        }
    }
#endif
    return yogaPublished;"""))

    # Sample bound S/T descriptors on real BGR10A2 draws. No extra NIR
    # flags, geometry classification or change to the arithmetic in apps.
    anchor = "    NMV2Function *_fragmentFunction;"
    once(objc, anchor, anchor + "\n    bool _yogaBgrTarget;")
    anchor = "    pso->_fragmentFunction = fsFn;"
    once(objc, anchor, anchor + """
#if TARGET_OS_OSX && NM_V2_HAS_AIR_COMPILER
    pso->_yogaBgrTarget = st && st->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID &&
        fsFn && !synthesizedEmptyDepthFs && fsFn->_hasAirCompiled &&
        fsFn->_airCompiled.reflection.stage == NM_AIR_STAGE_FRAGMENT &&
        mrt0Fmt == NM_FMT_BGR10A2_UNORM &&
        nm_v2_is_window_server_proc();
#endif""")
    anchor = """        _cmdBuf->_hasGpuCommands = YES;
    }
    if (emittedFbBarrier) {"""
    once(objc, anchor, """        _cmdBuf->_hasGpuCommands = YES;
        if (drawTail && _pipeline->_yogaBgrTarget && _cmdBuf->_deviceState &&
            (pipelineJustChanged || preparedFsBindless)) {
            const auto port = _cmdBuf->_deviceState->_acceleratorPort;
            yoga_ws_once(port, 57u);
            auto observeAxes = [port](const uint32_t *w) {
                const unsigned s = (w[0] >> 5) & 7u;
                const unsigned t = (w[0] >> 8) & 7u;
                const bool transparent = (w[2] & 0x1cu) == 0x10u;
                if (s == 1u && t == 3u) yoga_ws_once(port, 40u);
                if (s == 3u && t == 1u) yoga_ws_once(port, 41u);
                if (s == 3u && t == 3u && transparent) yoga_ws_once(port, 42u);
                if (s == 1u && t == 1u) yoga_ws_once(port, 43u);
                if ((s == 3u || t == 3u) && !transparent) yoga_ws_once(port, 44u);
            };
            for (uint32_t i = 0; i < _pipeline->_fsInlineSamplerCount; ++i)
                observeAxes(_pipeline->_fsInlineSamplers[i].dwords);
            for (unsigned mask = (_fsSampMask & fsReflSampMask); mask; mask &= mask - 1u) {
                auto *smp = _slots->fragmentSamplers[__builtin_ctz(mask)];
                if (smp) observeAxes(smp->_a740Descriptor);
            }
        }
    }
    if (emittedFbBarrier) {""")
