# SPDX-License-Identifier: MIT
"""X1-85 texel math and successful planner-barrier observations."""

from pathlib import Path


def once(path, old, new):
    s = path.read_text()
    if s.count(new) == 1:
        return
    if s.count(old) != 1:
        raise ValueError(f'Unexpected NativeMetal input in {path.name}: {old}')
    path.write_text(s.replace(old, new, 1))


def patch_emitter_telemetry(path: Path):
    # Only the existing planner barrier path. Record the observed hint after
    # finish succeeds; never emit a command or change a draw/pass decision.
    head = 'std::atomic<uint64_t> g_pm4_gmem_emitted{0};'
    once(path, head, 'std::atomic<bool> g_yoga_heap_alias{false};\n' + head)
    head = '    uint64_t batch_gmem_emitted = 0ULL;'
    once(path, head, '    bool yoga_heap_alias = false;\n' + head)
    head = '                BarrierOriginScope origin(writer, NmBarrierOrigin::Planner);'
    once(path, head, head + '''
                // A same-domain color dependency between heap images is
                // exactly where the old plan could take the WFI-only path.
                if (limits.chip_id == NM_ADRENO_X185_CHIP_ID && !writer.in_pass() &&
                    (cmd.inline_args[2] & 9u) == 9u &&
                    cmd.inline_args[0] == NM_STAGE_COLOR_OUTPUT &&
                    cmd.inline_args[1] == NM_STAGE_COLOR_OUTPUT &&
                    (cmd.flags & NM_CMD_FLAG_REQUIRES_CACHE_FLUSH) &&
                    (cmd.flags & NM_CMD_FLAG_REQUIRES_CACHE_INVALIDATE)) {
                    yoga_heap_alias = true;
                }''')
    head = '        if (batch_gmem_emitted > 0ULL) {'
    once(path, head, '''        if (yoga_heap_alias) g_yoga_heap_alias.store(true, std::memory_order_relaxed);
''' + head)
    head = 'void nm_pm4_a740_get_pass_emit_stats(NmPm4PassEmitStats *out_stats) {'
    once(path, head, '''bool yoga_pm4_heap_alias_seen(void) {
    return nm::pm4::g_yoga_heap_alias.load(std::memory_order_relaxed);
}

''' + head)


def patch_txf(nm: Path):
    air = nm / 'cpp/air-to-nir'
    header = air / 'include/air_to_nir/air_to_nir_cabi.h'
    src = air / 'src/ir3_pipeline.cpp'
    head = '    NM_AIR_REFL_YOGA_SLICE         = 1u << 29,'
    once(header, head, '    NM_AIR_REFL_YOGA_TXF           = 1u << 30,\n' + head)
    head = 'void opt_txf_floor_half_and_guarded_inc_select(nir_shader *nir) {'
    once(src, head, '''// Rounding to float32 can carry a fractional offset into the next
// integer texel. Keep fadd for those cases, including the fallback clone.
// For legal nonnegative 2D texel indices, offsets through 0.5 are safe.
static bool yoga_keep_txf_add(float offset, uint32_t chip) {
    return chip == NM_AIR_CHIP_ADRENO_X185 && offset > 0.5f && offset < 1.0f;
}

void opt_txf_floor_half_and_guarded_inc_select(nir_shader *nir, uint32_t yoga_chip, bool &yoga_txf) {''')
    head = '''                            nir_instr_as_alu(oi)->op == nir_op_ffloor) {
                            floor_src = other;'''
    once(src, head, '''                            nir_instr_as_alu(oi)->op == nir_op_ffloor) {
                            if (yoga_keep_txf_add(c, yoga_chip)) {
                                yoga_txf = true;
                                return false;
                            }
                            floor_src = other;''')
    once(src, '    bool yoga_slice = false;', '    bool yoga_txf = false;\n    bool yoga_slice = false;')
    # The alternative unroll variant can be discarded after compilation.
    # Publish only the selected shader's flag in the AIR cache.
    head = '            ir3_finalize_nir(compiler, &fb_ir3_opts, fb_nir);'
    once(src, head, '            bool yoga_fb_txf = false;\n' + head)
    for var, flag in (('nir', 'yoga_txf'), ('fb_nir', 'yoga_fb_txf')):
        call = 'opt_txf_floor_half_and_guarded_inc_select(' + var
        once(src, call + ');', call + ', chip_id, ' + flag + ');')
    branch = '                if (fb_better) {'
    head = branch + '''
                    if (s_log_licm) {
                        std::fprintf(stderr,
                                     "[NM-AIR] LSR-UNROLL-FALLBACK'''
    once(src, head, head.replace(branch, branch + '\n                    yoga_txf = yoga_fb_txf;'))
    head = '    if (yoga_slice) refl.flags |= NM_AIR_REFL_YOGA_SLICE;'
    once(src, head, '    if (yoga_txf) refl.flags |= NM_AIR_REFL_YOGA_TXF;\n' + head)
