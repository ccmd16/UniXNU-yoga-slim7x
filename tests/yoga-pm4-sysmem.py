#!/usr/bin/env python3
"""Host-only regression. Pass a pristine NativeMetal checkout at NATIVEMETAL_PIN."""
from pathlib import Path
import os
import runpy
import shutil
import subprocess
import sys
import tempfile

builder = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'tools/build-yoga-gpu-addon-ci.py'))
if len(sys.argv) != 2:
    raise SystemExit(f"usage: {sys.argv[0]} <NativeMetal {builder['NATIVEMETAL_PIN']['commit']}>")
source = Path(sys.argv[1]).resolve()

# Extend the upstream PM4 fixture in a scratch copy. No GPU, Apple SDK or target I/O.
with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    for sub in ('cpp/pm4-a740', 'cpp/air-to-nir/include', 'schema/include'):
        shutil.copytree(source/sub, root/sub)
    for path in ('cpp/air-to-nir/src/air_to_nir_cabi.cpp', 'cpp/air-to-nir/src/ir3_pipeline.cpp',
                 'schema/rust/src/resource.rs',
                 'rust/native-metal-v2-ffi/src/lib.rs', 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm'):
        (root/path).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source/path, root/path)
    builder['patch_nativemetal_for_x185'](root)
    pm = root/'cpp/pm4-a740'
    src = (pm/'tests/pm4_a740_test.cpp').read_text()
    name = 'test_sysmem_fbfetch_single_layer_ubwc_array_pitch()'
    start = src.index('void '+name)
    case = src[start:src.index('\n}', start)+2]
    for anchor in ('cmds.push_back(dr);', 'as_gen, nullptr, &res', 'nm_pm4_a740_result_free(&res);'):
        if case.count(anchor) != 1:
            raise SystemExit(f'Unexpected NativeMetal PM4 fixture near {anchor}')
    case = case.replace(name, 'check_barrier(uint32_t chip, bool fetch)')
    case = case.replace('cmds.push_back(dr);', '''
        NmPm4EmitConfig cfg{32768,128,128,16,chip,0};
        NmCommandRecord bar{};
        bar.opcode = NM_CMD_BARRIER;
        bar.flags = NM_CMD_FLAG_IN_UNSPLITTABLE_PASS | NM_CMD_FLAG_REQUIRES_CACHE_FLUSH |
                    NM_CMD_FLAG_REQUIRES_CACHE_INVALIDATE;
        bar.pass_id = 1;
        bar.inline_args[0] = fetch ? 1 : 0;
        cmds.push_back(dr);
        cmds.push_back(bar);
        cmds.push_back(dr);''')
    case = case.replace('as_gen, nullptr, &res', 'as_gen, &cfg, &res')
    case = case.replace('nm_pm4_a740_result_free(&res);', '''
        assert(res.segment_count == 1 && res.bo_ref_count == 3 && !res.reloc_count);
        // Check upstream's dirty-domain FastSync and its full conservative path.
        constexpr unsigned writes = 256, idle = 257;
        std::vector<unsigned> events, want{CCU_CLEAN_COLOR};
        if (std::getenv("NATIVE_METAL_DISABLE_FAST_SYNC")) {
            if (!fetch) want.push_back(CCU_CLEAN_DEPTH);
            want.push_back(CCU_RESOLVE_CLEAN);
            if (chip == NM_ADRENO750_CHIP_ID) want.push_back(CACHE_CLEAN);
            else if (!fetch) want.push_back(CACHE_FLUSH7);
            want.insert(want.end(), {writes, idle, CCU_INVALIDATE_COLOR});
            if (!fetch) want.push_back(CCU_INVALIDATE_DEPTH);
            want.insert(want.end(), {CACHE_INVALIDATE7, idle});
        } else if (std::getenv("NATIVE_METAL_SPLIT_ALL_BARRIERS") ||
                   (!fetch && chip == NM_ADRENO750_CHIP_ID)) {
            // v455: A750 splits a clean+invalidate of the same CCU domain.
            // The fetch-only path here invalidates UCHE, a different domain.
            // Preserve the dirty-domain decisions but fence clean before invalidate.
            want.insert(want.end(), {writes, idle});
            if (!fetch) want.insert(want.end(), {CCU_INVALIDATE_COLOR, CCU_INVALIDATE_DEPTH});
            want.insert(want.end(), {CACHE_INVALIDATE7, idle});
        } else {
            if (!fetch) want.insert(want.end(), {CCU_INVALIDATE_COLOR, CCU_INVALIDATE_DEPTH});
            want.insert(want.end(), {CACHE_INVALIDATE7, writes, idle});
        }
        unsigned draws = 0;
        for (unsigned i = 0; i < res.word_count;) {
            const unsigned header = res.words[i++], type = header >> 28;
            const unsigned count = header & (type == 4 ? 0x7f : 0x7fff);
            assert(count <= res.word_count - i);
            if (type == 7) {
                const unsigned op = (header >> 16) & 0x7f;
                if (op == CP_DRAW_INDX_OFFSET) ++draws;
                if (draws == 1 && op == CP_EVENT_WRITE7 && count) events.push_back(res.words[i]&255);
                if (draws == 1 && op == CP_WAIT_MEM_WRITES) events.push_back(writes);
                if (draws == 1 && op == CP_WAIT_FOR_IDLE) events.push_back(idle);
            }
            i += count;
        }
        if (events != want) {
            std::fprintf(stderr, "chip=%#x fetch=%d observed:", chip, int(fetch));
            for (auto ev:events) std::fprintf(stderr, " %u", ev);
            std::fprintf(stderr, " expected:");
            for (auto ev:want) std::fprintf(stderr, " %u", ev);
            std::fputc(10, stderr);
        }
        assert(draws == 2 && events == want);
        nm_pm4_a740_result_free(&res);''')
    # The Yoga desktop uses a linear b3a8 primary plane. Reuse the draw and
    # pipeline fixture independently of the upstream compressed array case.
    linear = (case[:case.index('    const uint32_t W =')] + '''
    const uint32_t W = 2944, H = 1840;
    const uint32_t bpp = alpha ? 1u : 4u;
    const uint16_t fmt = alpha ? NM_FMT_R8_UNORM : NM_FMT_BGR10A2_UNORM;
    const uint32_t linear_pitch = W * H * bpp;
''' + case[case.index('    // 2. End to end:'):])
    linear = linear.replace('check_barrier(', 'check_b3a8(bool alpha, ').replace('NM_FMT_BGRA8_UNORM', 'fmt')
    linear = linear.replace('u.total_bo_bytes', 'linear_pitch').replace('u.pixel_pitch', 'W * bpp')
    linear = linear.replace('NM_LAYOUT_UBWC_4', 'NM_LAYOUT_LINEAR')
    linear = linear.replace('        assert(draws == 2 && events == want);', '''
        assert(draws == 2 && events == want);
        const std::vector<uint32_t> words(res.words,res.words + res.word_count);
        uint32_t value = 0;
        // Check the actual render-backend packets, not just the requested PSO.
        const auto expectedInfo = RB_MRT_BUF_INFO(
            A7XX, 0, .color_format = (alpha ? FMT6_8_UNORM : FMT6_10_10_10_2_UNORM_DEST),
            .color_tile_mode = TILE6_LINEAR, .color_swap = (alpha ? WZYX : WXYZ),
            .losslesscompen = false);
        const auto expectedPitch = A6XX_RB_MRT_PITCH(0, .rb_mrt_pitch = W * bpp);
        assert(::last_reg_value(words, expectedInfo.reg, &value) && value == expectedInfo.value);
        assert(::last_reg_value(words, expectedPitch.reg, &value) && value == expectedPitch.value);
''')
    assert 'const auto expectedInfo' in linear
    # Re-run the real upstream end-to-end feedback, null descriptor and
    # continuation tests with the X1-85 ID. Keep the A740/A750 suite intact.
    begin = src.index('    // Unit test: sysmem_fast_chain_ triggers')
    end = src.index('    std::printf("PASS: pm4_a740_test', begin)
    composition = src[begin:end]
    for old, new in (
        ('{NM_ADRENO740_CHIP_ID, NM_ADRENO750_CHIP_ID}', '{NM_ADRENO_X185_CHIP_ID}'),
        ('lim.emit_ib1_preamble = false;\n            nm::pm4::SegmentedBatch sb{};',
         'lim.emit_ib1_preamble = false;\n            lim.chip_id = NM_ADRENO_X185_CHIP_ID;\n'
         '            nm::pm4::SegmentedBatch sb{};'),
        ('lim.chip_id = NM_ADRENO740_CHIP_ID;', 'lim.chip_id = NM_ADRENO_X185_CHIP_ID;'),
        ('PASS: NM-1 A740 ', 'PASS: NM-1 X1-85 '),
    ):
        if composition.count(old) != 1:
            raise SystemExit(f'Unexpected NativeMetal composition fixture near {old}')
        composition = composition.replace(old, new)
    # Reuse the upstream PM4 decoder and pass builder. Inspect actual packets
    # after a layered pass, a full single-layer begin, then a fast-chain begin.
    at = src.index('        auto find_reg_in_slice = ')
    clip_fixture = src[at:src.index('        const uint32_t gras_sc_reg = ', at)]
    check = root/'check.cpp'
    check.write_text('#define main upstream_main\n#include "pm4_a740_test.cpp"\n'
                     + '#undef main\n' + case + '\n' + linear
                     + '\nvoid check_composition() {\n' + composition + '\n}\n'
                     + 'static void check_clip(uint32_t chip) {\n' + clip_fixture + r'''
    nm::pm4::IbLimits lim{};
    lim.emit_ib1_preamble=false;
    lim.chip_id=chip;
    nm::pm4::IbWriter w(lim);
    assert(w.ensure_budget(8192u,0u,0u,NM_IB_SEG_CONTAINS_RENDER_PASS)==NM_EMIT_OK);
    const unsigned layers[]={2,1,1,0};
    unsigned begin[4],end[4];
    for (unsigned i=0;i<4;++i) {
        auto rp=make_1mrt_rp(0x1B0000000ULL,false,NM_LOAD_ACTION_LOAD,layers[i]);
        rp.colors[0].size_bytes*=i==0?2:1;
        begin[i]=w.word_count();
        assert(nm::pm4::emit_sysmem_render_pass_begin_mrt(w,rp,nullptr,0u,false)==NM_EMIT_OK);
        end[i]=w.word_count();
        assert(nm::pm4::emit_sysmem_render_pass_end(w)==NM_EMIT_OK);
    }
    assert(end[2]-begin[2]<end[1]-begin[1]); // fast-chain exercised
    nm::pm4::SegmentedBatch sb{};
    assert(w.finish(sb)==NM_EMIT_OK);
    for (unsigned i=0;i<4;++i) {
        const auto clip=GRAS_CL_ARRAY_SIZE(A7XX,.gras_cl_array_size=(i==0?1u:0u));
        uint32_t seen=~0u;
        assert(find_reg_in_slice(sb.words,begin[i],end[i],clip.reg,&seen)==1);
        assert(seen==clip.value);
    }
}

// Upstream test_mesa_tu6_emit_flushes_barrier_and_gmem_epilogue_order
// selects expectations by DISABLE_FAST_SYNC only. Independently decode
// the producer's forced-split mode, including the X1-85, without editing
// that assertion or changing any runtime defaults.
static void check_epilogue(uint32_t chip) {
    nm::pm4::IbLimits lim{};
    lim.emit_ib1_preamble=false;
    lim.chip_id=chip;
    nm::pm4::IbWriter w(lim);
    assert(w.ensure_budget(128u, 0u, 0u, NM_IB_SEG_CONTAINS_RENDER_PASS) == NM_EMIT_OK);
    assert(nm::pm4::emit_gmem_pass_epilogue(w) == NM_EMIT_OK);
    nm::pm4::SegmentedBatch batch{};
    assert(w.finish(batch)==NM_EMIT_OK);
    const bool a750 = chip == NM_ADRENO750_CHIP_ID;
    const bool split = a750 || std::getenv("NATIVE_METAL_DISABLE_FAST_SYNC") ||
                       std::getenv("NATIVE_METAL_SPLIT_ALL_BARRIERS");
    constexpr unsigned writes=256, idle=257;
    std::vector<unsigned> actual, expected{
        CCU_CLEAN_COLOR, CCU_CLEAN_DEPTH, CCU_RESOLVE_CLEAN,
        static_cast<unsigned>(a750 ? CACHE_CLEAN : CACHE_FLUSH7)
    };
    if (split) expected.insert(expected.end(), {writes, idle});
    expected.insert(expected.end(), {CCU_INVALIDATE_COLOR, CCU_INVALIDATE_DEPTH, CACHE_INVALIDATE7});
    if (!split) expected.push_back(writes);
    expected.push_back(idle);
    for (size_t i=0; i<batch.words.size();) {
        auto header=batch.words[i++];
        auto type=header>>28;
        assert(type==4 || type==7);
        auto count=header & (type==4 ? 0x7fu : 0x7fffu);
        assert(count<=batch.words.size()-i);
        auto op=(header>>16)&0x7fu;
        if (type==7 && op==CP_EVENT_WRITE7 && count) {
            auto ev=batch.words[i]&255;
            if (ev==CCU_CLEAN_COLOR || ev==CCU_CLEAN_DEPTH || ev==CCU_RESOLVE_CLEAN ||
                ev==CCU_INVALIDATE_COLOR || ev==CCU_INVALIDATE_DEPTH ||
                ev==CACHE_CLEAN || ev==CACHE_FLUSH7 || ev==CACHE_INVALIDATE7)
                actual.push_back(ev);
        } else if (type==7 && op==CP_WAIT_MEM_WRITES) actual.push_back(writes);
        else if (type==7 && op==CP_WAIT_FOR_IDLE) actual.push_back(idle);
        i+=count;
    }
    assert(actual==expected);
}
int main(int argc, char **argv) {
    check_composition();
    for (auto chip : {NM_ADRENO_X185_CHIP_ID, NM_ADRENO740_CHIP_ID, NM_ADRENO750_CHIP_ID}) {
        check_clip(chip);
        check_epilogue(chip);
        for (bool fetch : {false, true}) {
            check_barrier(chip, fetch);
            check_b3a8(false, chip, fetch);
            check_b3a8(true, chip, fetch);
        }
    }
    if (argc==2 && !std::strcmp(argv[1], "--yoga-only")) return 0;
    return upstream_main(argc, argv);
}
''')
    cxx = [os.environ.get('CXX', 'clang++'), '-std=c++20', '-O2', '-Wall', '-Wextra',
           '-Wno-missing-field-initializers', '-Ischema/include', '-Icpp/air-to-nir/include',
           '-Icpp/pm4-a740/include', '-Icpp/pm4-a740/third_party/mesa-registers/generated']
    if os.environ.get('SANITIZE'):
        cxx += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    sources = [pm/path for path in builder['PM4_SOURCES']]
    subprocess.run([*cxx, '-DNDEBUG', '-Werror', '-c', *sources], cwd=root, check=True)
    subprocess.run([*cxx, '-Icpp/pm4-a740/tests', check, *root.glob('*.o'), '-pthread',
                    '-o', 'check'], cwd=root, check=True)
    env = {k:v for k,v in os.environ.items() if not k.startswith('NATIVE_METAL_')}
    run = ([os.environ['YOGA_QEMU']] if os.environ.get('YOGA_QEMU') else []) + [root/'check']
    for controls in ({}, {'NATIVE_METAL_DISABLE_FAST_SYNC':'1'}):
        subprocess.run(run, cwd=root, env={**env, **controls}, check=True)
    # Experimental split is deliberately separate. The original upstream
    # suite fails its one-WFI assertion in that mode at the current pin.
    subprocess.run([*run,'--yoga-only'], cwd=root,
                   env={**env, 'NATIVE_METAL_SPLIT_ALL_BARRIERS':'1'}, check=True)
    print('PASS: 54 Yoga SYSMEM and 9 GMEM cases on X1-85/A740/A750 across default, legacy and split')
    print('PASS: SYSMEM GRAS_CL_ARRAY_SIZE layered, single, fast-chain and implicit single')
    print('PASS: upstream PM4 default and legacy. Forced split is Yoga-only (upstream single-WFI check).')
