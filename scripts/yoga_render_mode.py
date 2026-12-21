"""Select X1-85 render passes in the staged NativeMetal 24d15979 emitter."""

from pathlib import Path


# sqlsec/Snapdragon-Hackintosh f3b09b64 NativeMetal-x1e-v59.patch, mode >= 4.
# Reuse the pinned emitter's fallback checks (including nonzero backing for
# every active attachment). Do not import its later barrier or cache changes.
_GUARD = '''                        const bool a740_prefer_sysmem_1x =
                            ((limits.chip_id == NM_ADRENO740_CHIP_ID || limits.chip_id == NM_ADRENO_X185_CHIP_ID)) &&
                            a740_prefer_sysmem_1x_active(limits.lrz_tracker != nullptr);
                        if (!preferGmem1x &&
                            (rp.sample_count ? rp.sample_count : 1u) == 1u &&
                            !raster_order_feedback &&
                            can_fallback_to_sysmem(rp)) {
                            const bool is_a750_chip = (limits.chip_id == NM_ADRENO750_CHIP_ID);
                            const bool has_fb_fetch = facts.fb_mask || facts.fb_barriers;
                            const bool has_scissor_cmd = facts.scissor;
                            const uint32_t early_draw_count = facts.draws;
'''
_OLD = _GUARD + '                            if (!has_fb_fetch) {'
_NEW = _GUARD + '''                            // X1-85: skip GMEM scratch recording for backed 1x passes.
                            // Layered framebuffer fetch cannot use the SYSMEM descriptor path.
                            if (limits.chip_id == NM_ADRENO_X185_CHIP_ID && rp.reserved <= 1u) {
                                rp.render_mode = NM_RENDER_MODE_SYSMEM;
                            } else if (!has_fb_fetch) {'''


def patch_emitter(path: Path) -> None:
    text = path.read_text()
    if text.count(_GUARD) != 1:
        raise SystemExit(f'Expected one X1-85 SYSMEM guard in {path}')
    if _NEW in text:
        return
    if _OLD not in text:
        raise SystemExit(f'Unexpected X1-85 SYSMEM branch in {path}')
    path.write_text(text.replace(_OLD, _NEW, 1))
