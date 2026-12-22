# SPDX-License-Identifier: MIT
"""Opt-in X1-85 compositor routes for NativeMetal 7b8620cb.

The X1E mode 9 workload in sqlsec c0d3d987 prefers direct single-sample
passes including clipped draws. NativeMetal already tracks CCU/UCHE, chains
MRT state, defers end barriers, pools 48 MiB textures and tracks 64x32
scissor hazards. Keep those implementations and all explicit dependencies.
"""
from pathlib import Path


def once(path, source, updated):
    text = path.read_text()
    if text.count(updated) == 1:
        return
    if text.count(source) != 1:
        raise ValueError(f"unexpected {path.name} near {source[:60]}")
    path.write_text(text.replace(source, updated))


def patch(nm):
    pm = nm / 'cpp/pm4-a740/src/emitter.cpp'
    objc = nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm'
    anchor = 'std::atomic<bool> g_yoga_heap_alias{false};'
    once(pm, anchor, '''// Only the X1-85 compositor opts in. Other processes, replay and test
// clients continue using the normal per-pass GPU cost model.
std::atomic<bool> g_x185_compositor{false};
std::atomic<bool> g_x185_direct_pass{false};
''' + anchor)
    anchor = '    bool yoga_heap_alias = false;'
    once(pm, anchor, '''    const bool direct_composite = limits.chip_id == NM_ADRENO_X185_CHIP_ID &&
                                  g_x185_compositor.load(std::memory_order_relaxed);
    bool used_compositor_route = false;
''' + anchor)
    # This runs inside the original fallback guard (format, pitch, attachment
    # backing, MSAA, raster-order mode and explicit GMEM preference checked).
    anchor = '''                            const uint32_t early_draw_count = facts.draws;
                            if (!has_fb_fetch) {'''
    once(pm, anchor, '''                            const uint32_t early_draw_count = facts.draws;
                            // Avoid recording a GMEM scratch IB and replaying each UI
                            // draw per tile. Keep the original FB descriptor and hazard
                            // setup below, including the first-read pre-barrier.
                            if (direct_composite && rp.reserved <= 1u && rp.color_count &&
                                !resolve_mask && !sep_stencil_ptr &&
                                (!rp.has_depth_stencil || rp.depth_stencil.va != 0ULL) &&
                                (early_draw_count || !rp.has_depth_stencil)) {
                                rp.render_mode = NM_RENDER_MODE_SYSMEM;
                                used_compositor_route = true;
                            } else if (!has_fb_fetch) {''')
    anchor = '        if (batch_sysmem_emitted > 0ULL) {'
    once(pm, anchor, '''        if (used_compositor_route && batch_sysmem_emitted)
            g_x185_direct_pass.store(true, std::memory_order_relaxed);
''' + anchor)
    anchor = 'bool yoga_pm4_heap_alias_seen(void) {'
    once(pm, anchor, '''void nm_pm4_enable_x185_compositor(void) {
    nm::pm4::g_x185_compositor.store(true, std::memory_order_relaxed);
}

bool nm_pm4_x185_direct_pass_seen(void) {
    return nm::pm4::g_x185_direct_pass.load(std::memory_order_relaxed);
}

''' + anchor)
    anchor = '    nm_v2_device_get_info(_dev, &_devInfo);'
    once(objc, anchor, anchor + '''
    if (TARGET_OS_OSX && _devInfo.chip_id == NM_ADRENO_X185_CHIP_ID && nm_v2_is_window_server_proc())
        nm_pm4_enable_x185_compositor();''')
    anchor = '    NMV2Lock _ioSurfaceTimerUnfairLock;'
    once(objc, anchor, '''    uint32_t _yogaClearStatus[10];
    id<MTLRenderPipelineState> _yogaClearPipeline[10];
''' + anchor)
    helper = Path(__file__).resolve().parents[1] / 'package/yoga-metal/YogaCompositorClear.inc'
    anchor = '@implementation NMV2CommandBuffer\n'
    once(objc, anchor, helper.read_text() + '\n' + anchor)
    # Keep bookkeeping and resource access construction on the original
    # descriptor. Change the physical load action only after a PSO is ready.
    anchor = '    const int32_t rc = (hasVisDesc || hasSepStencil)'
    once(objc, anchor, '''    id<MTLRenderPipelineState> yogaClear = nil;
    float yogaColor[4] = {};
    bool yogaZero = false;
    if (TARGET_OS_OSX && _deviceState && _deviceState->_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID &&
        nm_v2_is_window_server_proc() && !hasVisDesc && !hasSepStencil && !resolveMask &&
        !ssResolveCount && !rp.has_depth_stencil && rp.sample_count == 1 && renderArrayLen <= 1 &&
        rp.color_count == 1 && colorTextures[0] && rp.colors[0].load_action == NM_LOAD_ACTION_CLEAR &&
        rp.colors[0].store_action == NM_STORE_ACTION_STORE && passApiSampleCount <= 1 &&
        colorTextures[0]->_desc.storageMode != MTLStorageModeMemoryless) {
        const auto color = desc.colorAttachments[0].clearColor;
        yogaColor[0] = (float)color.red; yogaColor[1] = (float)color.green;
        yogaColor[2] = (float)color.blue; yogaColor[3] = (float)color.alpha;
        yogaZero = !(yogaColor[0] || yogaColor[1] || yogaColor[2] || yogaColor[3]);
        yogaClear = yogaClearPipeline(_deviceState, (id<MTLDevice>)_device,
                                     colorTextures[0]->_desc.pixelFormat, yogaZero);
        if (yogaClear) rp.colors[0].load_action = NM_LOAD_ACTION_DONT_CARE;
    }
''' + anchor)
    anchor = '    _diagLastRpLay = (enc->_colorAttachments[0]) ? enc->_colorAttachments[0]->_layout : 0u;'
    once(objc, anchor, anchor + '''
    if (yogaClear) {
        [enc setRenderPipelineState:yogaClear];
        if (!yogaZero) [enc setFragmentBytes:yogaColor length:sizeof(yogaColor) atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        // Invalidate internal bindings but preserve the draw's dirty rectangle.
        // A subsequent framebuffer read must see the entire clear.
        if (!yogaZero) [enc setFragmentBytes:nullptr length:0 atIndex:0];
        enc->_pipeline = nil;
        enc->_pipelineStateDirty = YES;
        enc->_lastVsBindlessPso = nil;
        enc->_lastFsBindlessPso = nil;
        enc->_hasEmittedVsBindless = NO;
        enc->_hasEmittedFsBindless = NO;
        enc->_vsBindlessDirty = YES;
        enc->_fsBindlessDirty = YES;
        if (enc->_hasDrawnInPass) yoga_ws_once(_deviceState->_acceleratorPort, 36u);
    }''')
