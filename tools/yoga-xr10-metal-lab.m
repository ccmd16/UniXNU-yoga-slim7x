// SPDX-License-Identifier: MIT
// Explicit opt-in macOS userspace GPU experiment. No raw device addresses,
// production display hooks, or boot/set-up automation.
#ifdef YOGA_METAL_HOST_SYNTAX_ONLY
#include "metal-api-shape.h" // Cross-compiler declaration harness; do not link/run.
#else
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#endif

enum { width = 512, height = 256, rowBytes = width * 4, bytes = rowBytes * height };
static NSString *const shader = @
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "kernel void xr10_sdr(device const uint* source [[buffer(0)]],\n"
    "                     device uint* bgra [[buffer(1)]],\n"
    "                     uint i [[thread_position_in_grid]]) {\n"
    "  uint p = source[i];\n"
    "  uint b = (p & 1023u) >> 2;\n"
    "  uint g = ((p >> 10) & 1023u) >> 2;\n"
    "  uint r = ((p >> 20) & 1023u) >> 2;\n"
    "  bgra[i] = 0xff000000u | (r << 16) | (g << 8) | b;\n"
    "}\n";

static int failure(const char *at, NSError *error) {
    printf("FAIL %s: %s\n", at, error ? [[error description] UTF8String] : "(no error detail)");
    return 1;
}
static void turnRunLoop(double seconds) {
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}
static int complete(id<MTLCommandBuffer> command, BOOL windowed, const char *label) {
    if (!command) return failure(label, nil);
    const uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    [command commit];
    for (;;) {
        const MTLCommandBufferStatus status = [command status];
        const uint64_t elapsed = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start;
        if (status == MTLCommandBufferStatusCompleted) {
            printf("%s: completed, submit-to-completion observation %.3f ms\n",
                   label, (double)elapsed / 1000000.0);
            return 0;
        }
        if (status == MTLCommandBufferStatusError) return failure(label, [command error]);
        if (elapsed > 4000000000ull) {
            printf("TIMEOUT %s: no buffer reuse or second submission\n", label);
            fflush(stdout);
            // In particular don't fall back and overwrite a buffer possibly
            // still owned by an in-flight command. Let process teardown own it.
            _Exit(124);
        }
        if (windowed) turnRunLoop(0.001);
        else [NSThread sleepForTimeInterval:0.001];
    }
}
static id<MTLDevice> chooseDevice(BOOL allowOther) {
    for (id<MTLDevice> device in MTLCopyAllDevices()) {
        NSString *name = [device name];
        if ([name containsString:@"NativeMetal"] || [name containsString:@"Adreno"]) return device;
    }
    return allowOther ? MTLCreateSystemDefaultDevice() : nil;
}
static uint32_t testPixel(unsigned x, unsigned y) {
    // Two bright ramps and a third spatially independent channel. Vary
    // unused top bits to ensure the old SDR path does not read packed alpha.
    return (((x ^ y) & 3u) << 30) | ((x * 2u) << 20) |
           ((y * 4u) << 10) | ((x * 11u + y * 19u) & 1023u);
}
static uint32_t reference(uint32_t p) {
    return 0xff000000u | ((p >> 2) & 255u) | ((p >> 4) & 0xff00u) | ((p >> 6) & 0xff0000u);
}
static int run(BOOL allowOther, BOOL present) {
    id<MTLDevice> device = chooseDevice(allowOther);
    if (!device) return failure("no named Adreno/NativeMetal MTLDevice (no CPU fallback; --allow-other-gpu for control only)", nil);
    printf("Metal device: %s registry=0x%llx\n", [[device name] UTF8String],
           (unsigned long long)[device registryID]);

    NSError *error = nil;
    id<MTLLibrary> library = [device newLibraryWithSource:shader options:nil error:&error];
    if (!library) return failure("compile XR10 integer compute shader", error);
    id<MTLFunction> function = [library newFunctionWithName:@"xr10_sdr"];
    if (!function) return failure("find XR10 integer compute shader", nil);
    id<MTLComputePipelineState> pipeline = [device newComputePipelineStateWithFunction:function error:&error];
    if (!pipeline || [pipeline maxTotalThreadsPerThreadgroup] < 32) return failure("create XR10 compute pipeline", error);
    id<MTLCommandQueue> queue = [device newCommandQueue];
    id<MTLBuffer> input = [device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    id<MTLBuffer> output = [device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    uint32_t *in = [input contents];
    if (!queue || !in || [output length] != bytes || input == output) return failure("allocate independent Metal buffers", nil);
    for (unsigned y=0;y<height;++y)
        for (unsigned x=0;x<width;++x) in[y*width+x]=testPixel(x,y);

    id<MTLCommandBuffer> compute = [queue commandBuffer];
    id<MTLComputeCommandEncoder> enc = [compute computeCommandEncoder];
    if (!enc) return failure("obtain compute encoder", nil);
    [enc setComputePipelineState:pipeline];
    [enc setBuffer:input offset:0 atIndex:0];
    [enc setBuffer:output offset:0 atIndex:1];
    [enc dispatchThreadgroups:MTLSizeMake(width*height/32,1,1)
        threadsPerThreadgroup:MTLSizeMake(32,1,1)];
    [enc endEncoding];
    if (complete(compute, NO, "XR10 compute")) return 1;
    const uint32_t *out = [output contents];
    if (!out || in == out) return failure("read distinct completed Metal buffer", nil);
    for (unsigned y=0;y<height;++y) {
        for (unsigned x=0;x<width;++x) {
            const uint32_t expected = reference(testPixel(x,y));
            const uint32_t observed = out[y*width+x];
            if (expected != observed) {
                printf("FAIL parity x=%u y=%u expected=%08x got=%08x\n",x,y,expected,observed);
                return 1;
            }
        }
    }
    printf("PASS %u GPU output pixels agree with CPU SDR reference\n",(unsigned)(width*height));
    if (!present) return 0;

    NSApplication *app = [NSApplication sharedApplication];
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];
    [app finishLaunching];
    NSRect bounds = NSMakeRect(0,0,width,height);
    NSWindow *window = [[NSWindow alloc] initWithContentRect:bounds
        styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable
        backing:NSBackingStoreBuffered defer:NO];
    NSView *view = [[NSView alloc] initWithFrame:bounds];
    CAMetalLayer *layer = [CAMetalLayer layer];
    if (!window || !view || !layer) return failure("create private app window", nil);
    layer.device = device;
    layer.framebufferOnly = NO; // Metal blit destination.
    layer.allowsNextDrawableTimeout = YES;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    [view setLayer:layer];
    [view setWantsLayer:YES];
    [window setContentView:view];
    layer.drawableSize = CGSizeMake(width,height);
    [window setTitle:@"Yoga XR10 lab"];
    [window center];
    [window orderFrontRegardless];
    turnRunLoop(0.05);

    id<CAMetalDrawable> drawable = [layer nextDrawable];
    id<MTLTexture> target = [drawable texture];
    if (!target || target.width != width || target.height != height ||
        target.pixelFormat != MTLPixelFormatBGRA8Unorm) return failure("unexpected BGRA drawable", nil);
    id<MTLCommandBuffer> display = [queue commandBuffer];
    id<MTLBlitCommandEncoder> blit = [display blitCommandEncoder];
    if (!blit) return failure("obtain presentation blit encoder", nil);
    [blit copyFromBuffer:output sourceOffset:0 sourceBytesPerRow:rowBytes sourceBytesPerImage:bytes
              sourceSize:MTLSizeMake(width,height,1) toTexture:target destinationSlice:0
        destinationLevel:0 destinationOrigin:MTLOriginMake(0,0,0)];
    [blit endEncoding];
    [display presentDrawable:drawable];
    if (complete(display, YES, "BGRA drawable blit+present")) return 1;
    puts("PASS app drawable command completed; visible output and scanout timing require visual confirmation");
    turnRunLoop(3);
    [window orderOut:nil];
    return 0;
}
int main(int argc, const char **argv) {
    @autoreleasepool {
        BOOL optIn = NO, allowOther = NO, present = NO;
        for (int i=1;i<argc;++i) {
            if (strcmp(argv[i],"--run")==0) optIn=YES;
            else if (strcmp(argv[i],"--present")==0) present=YES;
            else if (strcmp(argv[i],"--allow-other-gpu")==0) allowOther=YES;
            else { puts("Usage: yoga-xr10-metal-lab --run [--present] [--allow-other-gpu]"); return 2; }
        }
        if (!optIn) { puts("GPU lab is off: specify --run after reaching a usable macOS desktop"); return 2; }
        // An OS-delivered watchdog also bounds a stuck shader compiler or API
        // call in this userspace process. It does not reset the GPU or OS.
        alarm(30);
        return run(allowOther, present);
    }
}
