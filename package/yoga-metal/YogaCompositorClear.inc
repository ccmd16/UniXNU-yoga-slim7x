// SPDX-License-Identifier: MIT
// NativeMetal V2 device-scoped clear pipelines. Shader compilation never holds
// the encoder lock or delays a first frame. Use the normal load action while
// a pipeline is warming up, after a compiler error, or for unsupported views.
static id<MTLRenderPipelineState> yogaClearPipeline(
    NMV2DeviceState *state, id<MTLDevice> device, MTLPixelFormat format, bool zero) {
    unsigned slot;
    switch (format) {
        case MTLPixelFormatBGRA8Unorm:      slot = 0; break;
        case MTLPixelFormatBGRA8Unorm_sRGB: slot = 1; break;
        case MTLPixelFormatRGBA8Unorm:      slot = 2; break;
        case MTLPixelFormatRGBA8Unorm_sRGB: slot = 3; break;
        case MTLPixelFormatRGBA16Float:     slot = 4; break;
        default: return nil;
    }
    if (!zero) slot += 5;
    const auto ready = __atomic_load_n(&state->_yogaClearStatus[slot], __ATOMIC_ACQUIRE);
    if (ready == 2u) return state->_yogaClearPipeline[slot];
    uint32_t idle = 0;
    if (ready || !__atomic_compare_exchange_n(&state->_yogaClearStatus[slot], &idle,
                                             1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return nil;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        @autoreleasepool {
            NSString *source = @"#include <metal_stdlib>\n"
                "using namespace metal;\n"
                "vertex float4 clearVertex(uint i [[vertex_id]]) {\n"
                "    return float4(float2(i & 1u, i >> 1u) * 4.0f - 1.0f, 0.0f, 1.0f);\n"
                "}\n"
                "fragment float4 clearTransparent() { return float4(0.0f); }\n"
                "fragment float4 clearSolid(constant float4 &rgba [[buffer(0)]]) { return rgba; }\n";
            NSError *error = nil;
            id<MTLLibrary> library = [device newLibraryWithSource:source options:nil error:&error];
            id<MTLFunction> vs = [library newFunctionWithName:@"clearVertex"];
            id<MTLFunction> fs = [library newFunctionWithName:(zero ? @"clearTransparent" : @"clearSolid")];
            id<MTLRenderPipelineState> pipeline = nil;
            if (vs && fs) {
                MTLRenderPipelineDescriptor *desc = [[MTLRenderPipelineDescriptor alloc] init];
                desc.vertexFunction = vs;
                desc.fragmentFunction = fs;
                desc.colorAttachments[0].pixelFormat = format;
                desc.colorAttachments[0].blendingEnabled = NO;
                desc.colorAttachments[0].writeMask = MTLColorWriteMaskAll;
                pipeline = [device newRenderPipelineStateWithDescriptor:desc error:&error];
            }
            NMV2RenderPipelineState *pso = pipeline ? nm_v2_as_render_pso(pipeline) : nil;
            const bool ok = pso && pso->_vsRes.token_id && pso->_fsRes.token_id;
            if (ok) state->_yogaClearPipeline[slot] = pipeline;
            else nm_v2_oslog_err("X1-85 clear PSO unavailable slot=%u code=%ld", slot, (long)error.code);
            __atomic_store_n(&state->_yogaClearStatus[slot], ok ? 2u : 3u, __ATOMIC_RELEASE);
        }
    });
    return nil;
}
