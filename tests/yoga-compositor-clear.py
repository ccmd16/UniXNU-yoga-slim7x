#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the staged compositor PSO, ARC captures and fragment-slot restoration."""
import pathlib
import runpy
import subprocess
import sys
import tempfile

repo = pathlib.Path(__file__).resolve().parents[1]
objc = pathlib.Path("objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm")
emitter = pathlib.Path("cpp/pm4-a740/src/emitter.cpp")
nm = pathlib.Path(sys.argv[1])
with tempfile.TemporaryDirectory() as scratch:
    root = pathlib.Path(scratch)
    for src in (objc, emitter):
        (root/src).parent.mkdir(parents=True, exist_ok=True)
        (root/src).write_bytes((nm/src).read_bytes())
    rules = runpy.run_path(str(repo/"scripts/yoga_texture_rules.py"))
    rules["patch_emitter_telemetry"](root/emitter)
    patch = runpy.run_path(str(repo/"scripts/yoga_compositor.py"))["patch"]
    patch(root)
    first = [(root/f).read_bytes() for f in (objc, emitter)]
    rules["patch_emitter_telemetry"](root/emitter)
    patch(root)
    assert first == [(root/f).read_bytes() for f in (objc, emitter)]
    src = (root/objc).read_text()


def cut(begin, end):
    i = src.index(begin)
    return src[i:src.index(end, i)]


# Both overloads are per-device and asynchronous. Check real Objective-C++
# syntax without pretending that the host has Apple's SDK or Metal runtime.
api = """
using uint32_t=unsigned; using BOOL=bool; using MTLPixelFormat=unsigned;
#define nil ((id)0)
#define YES true
#define NO false
enum {MTLPixelFormatBGRA8Unorm, MTLPixelFormatBGRA8Unorm_sRGB, MTLPixelFormatRGBA8Unorm,
      MTLPixelFormatRGBA8Unorm_sRGB, MTLPixelFormatRGBA16Float, MTLColorWriteMaskAll,
      QOS_CLASS_UTILITY, MTLStorageModeMemoryless, MTLPrimitiveTypeTriangle,
      NM_LOAD_ACTION_CLEAR, NM_STORE_ACTION_STORE, NM_LOAD_ACTION_DONT_CARE,
      NM_ADRENO_X185_CHIP_ID=0x43050c01u};
@class NSString;
struct Color {double red,green,blue,alpha;};
@interface NSObject
+(instancetype)alloc;
-(instancetype)init;
@end
@interface NSError : NSObject
@property long code;
@end
@protocol MTLFunction @end
@protocol MTLRenderPipelineState @end
@protocol MTLLibrary
-(id<MTLFunction>)newFunctionWithName:(NSString*)name;
@end
@interface Attachment : NSObject
@property unsigned pixelFormat,writeMask;
@property BOOL blendingEnabled;
@property Color clearColor;
@end
@interface Colors : NSObject
-(Attachment*)objectAtIndexedSubscript:(unsigned long)index;
@end
@interface MTLRenderPipelineDescriptor : NSObject
@property(strong) id<MTLFunction> vertexFunction,fragmentFunction;
@property(readonly) Colors *colorAttachments;
@end
@protocol MTLDevice
-(id<MTLLibrary>)newLibraryWithSource:(NSString*)src options:(id)opts error:(NSError**)err;
-(id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor*)desc error:(NSError**)err;
@end
@interface NMV2RenderPipelineState : NSObject { @public struct {unsigned token_id;} _vsRes,_fsRes; } @end
NMV2RenderPipelineState *nm_v2_as_render_pso(id);
void nm_v2_oslog_err(const char*,...);
void *dispatch_get_global_queue(int,int);
void dispatch_async(void*, void(^)());
bool nm_v2_is_window_server_proc();
void yoga_ws_once(unsigned,unsigned);
@interface NMV2DeviceState : NSObject { @public
    struct {unsigned chip_id;} _devInfo;
    unsigned _acceleratorPort;
""" + cut("    uint32_t _yogaClearStatus", "    NMV2Lock _ioSurfaceTimerUnfairLock") + """
} @end
@interface TexDesc : NSObject
@property unsigned storageMode, pixelFormat;
@end
@interface Tex : NSObject { @public TexDesc *_desc; } @end
@interface Encoder : NSObject { @public
    id _pipeline, _lastVsBindlessPso, _lastFsBindlessPso;
    BOOL _pipelineStateDirty,_hasEmittedVsBindless,_hasEmittedFsBindless;
    BOOL _vsBindlessDirty,_fsBindlessDirty,_hasDrawnInPass;
}
-(void)setRenderPipelineState:(id)state;
-(void)setFragmentBytes:(const void *)src length:(unsigned long)n atIndex:(unsigned long)i;
-(void)drawPrimitives:(int)type vertexStart:(int)start vertexCount:(int)count;
@end
"""
helper = cut("static id<MTLRenderPipelineState> yogaClearPipeline", "@implementation NMV2CommandBuffer")
decide = cut("    id<MTLRenderPipelineState> yogaClear =", "    const int32_t rc = (hasVisDesc || hasSepStencil)")
draw = cut("    if (yogaClear) {", "    return enc;")
code = api + helper + """
void test(NMV2DeviceState *_deviceState, id _device, Tex **colorTextures,
          MTLRenderPipelineDescriptor *desc, Encoder *enc) {
    unsigned hasVisDesc=0,hasSepStencil=0,resolveMask=0,ssResolveCount=0,renderArrayLen=0,passApiSampleCount=1;
    struct { unsigned has_depth_stencil, sample_count, color_count;
        struct {unsigned load_action,store_action;} colors[8]; } rp{};
""" + decide + draw + "}\n"
subprocess.run(["clang++", "-x", "objective-c++", "-std=c++20", "-target", "arm64e-apple-macos27.0",
                "-fobjc-arc", "-fblocks", "-Werror", "-fsyntax-only", "-"], input=code, text=True, check=True)

assert "if (yogaClear) rp.colors[0].load_action" in decide
assert "enc->_fbDirty" not in draw and "_hasDrawnInPass" in draw
assert draw.index("vertexCount:3") < draw.index("setFragmentBytes:nullptr") < draw.index("enc->_pipeline = nil")
assert "float2(i & 1u, i >> 1u) * 4.0f - 1.0f" in helper
# At the four extreme pixel centres the coverage must be strictly inside
# the oversized triangle, including a 2944x1840 surface and odd dimensions.
tri = [(4*(i&1)-1, 4*(i>>1)-1) for i in range(3)]
for width,height in ((1,1),(3,11),(137,31),(2944,1840)):
    for x in (0,width-1):
        for y in (0,height-1):
            u,v = (2*x+1)/width-1,(2*y+1)/height-1
            for (a,b),(c,d) in zip(tri,tri[1:]+tri[:1]):
                assert (c-a)*(v-b) > (d-b)*(u-a)
print("PASS staged X1-85 clear ARC and PSO signatures, fallback, slot reset and triangle coverage")
