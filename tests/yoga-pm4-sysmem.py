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
    for path in ('cpp/air-to-nir/src/air_to_nir_cabi.cpp', 'schema/rust/src/resource.rs',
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
        assert(draws == 2 && events == want);
        nm_pm4_a740_result_free(&res);''')
    # The Yoga desktop uses a linear b3a8 primary plane. Reuse the draw and
    # pipeline fixture independently of the upstream compressed array case.
    linear = (case[:case.index('    const uint32_t W =')] + '''
    const uint32_t W = 2944, H = 1840;
    const uint32_t linear_pitch = W * H * 4;
''' + case[case.index('    // 2. End to end:'):])
    linear = linear.replace('check_barrier(', 'check_b3a8(').replace('NM_FMT_BGRA8_UNORM', 'NM_FMT_BGR10A2_UNORM')
    linear = linear.replace('u.total_bo_bytes', 'linear_pitch').replace('u.pixel_pitch', 'W * 4')
    linear = linear.replace('NM_LAYOUT_UBWC_4', 'NM_LAYOUT_LINEAR')
    check = root/'check.cpp'
    check.write_text('#define main upstream_main\n#include "pm4_a740_test.cpp"\n'
                     + '#undef main\n' + case + '\n' + linear + '''
int main(int argc, char **argv) {
    for (auto chip : {NM_ADRENO_X185_CHIP_ID, NM_ADRENO740_CHIP_ID, NM_ADRENO750_CHIP_ID})
        for (bool fetch : {false, true}) {
            check_barrier(chip, fetch);
            check_b3a8(chip, fetch);
        }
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
    for controls in ({}, {'NATIVE_METAL_DISABLE_FAST_SYNC':'1'}):
        subprocess.run([root/'check'], cwd=root, env={**env, **controls}, check=True)
    print('PASS: 24 X1-85/A740/A750 SYSMEM cases, compressed BGRA8 and linear BGR10A2, both PM4 modes')
