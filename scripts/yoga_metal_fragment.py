# SPDX-License-Identifier: MIT
"""X1-85 fragment derivatives and WindowServer render pipeline diagnostics."""
from pathlib import Path


def once(path, old, new):
    text = path.read_text(encoding="utf-8")
    if text.count(new) == 1:
        return
    if text.count(old) != 1:
        raise ValueError(f"Review NativeMetal input {path.name}: {old}")
    path.write_text(text.replace(old, new), encoding="utf-8")


def patch(nm: Path):
    air = nm / "cpp/air-to-nir"
    hdr = air / "include/air_to_nir/air_to_nir.hpp"
    abi = hdr.with_name("air_to_nir_cabi.h")
    src = air / "src"
    ir = src / "ir3_pipeline.cpp"
    # Per compilation. Leave process-wide environment switches for A740/A750
    # intact even when different devices compile in the same address space.
    head = "    uint32_t mtlb_function_count = 0; // Functions in the caller's MTLB (diagnostics only)"
    once(hdr, head, head + "\n    bool yoga_fine_fs = false;")
    head = "    bool uses_simdgroup_matrix = false;"
    once(hdr, head, head + "\n    bool yoga_used_fine_fs = false;")
    head = "    nm::air::LoweringOptions lopts;"
    once(src / "air_to_nir_cabi.cpp", head, head + """
    lopts.yoga_fine_fs = compiler->chip_id == NM_AIR_CHIP_ADRENO_X185;""")
    once(src / "air_to_nir.cpp",
         "            const bool fine = s_force_fine_deriv && (entry_.stage == AirStage::Fragment);",
         """            const bool fine = (s_force_fine_deriv || opts_.yoga_fine_fs) &&
                              (entry_.stage == AirStage::Fragment);
            if (fine && opts_.yoga_fine_fs) meta_.yoga_used_fine_fs = true;""")
    head = "bool lower_fs_deriv_to_shfl_xor(nir_shader *nir, uint32_t chip_id) {"
    once(ir, head, head + """
    if (chip_id == NM_AIR_CHIP_ADRENO_X185) return false;""")
    # Reflection is serialized as uint32_t. Keep the last bit private to
    # the compiler and observer. Never copy it into the hardware FS flags.
    head = "    NM_AIR_REFL_YOGA_TXF           = 1u << 30,"
    once(abi, head, "    NM_AIR_REFL_YOGA_FINE_FS       = 1u << 31,\n" + head)
    head = "    if (yoga_txf) refl.flags |= NM_AIR_REFL_YOGA_TXF;"
    once(ir, head, "    if (res.meta.yoga_used_fine_fs) refl.flags |= NM_AIR_REFL_YOGA_FINE_FS;\n" + head)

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
