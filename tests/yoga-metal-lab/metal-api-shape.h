// SPDX-License-Identifier: MIT
// Minimal declaration shape for freestanding arm64e compile only. This is
// neither an Apple SDK nor an assertion of runtime/link ABI compatibility.
#pragma once
#include <stdint.h>
typedef signed char BOOL;
typedef unsigned long NSUInteger;
#define YES ((BOOL)1)
#define NO ((BOOL)0)
#define nil ((id)0)
@protocol NSFastEnumeration
- (NSUInteger)countByEnumeratingWithState:(void*)state objects:(id*)buffer count:(NSUInteger)len;
@end
@interface NSObject
+ (instancetype)alloc;
- (instancetype)init;
@end
@interface NSString : NSObject
- (const char*)UTF8String;
- (BOOL)containsString:(NSString*)substring;
@end
@interface NSArray<__covariant T>:NSObject <NSFastEnumeration>
@end
@interface NSError : NSObject
- (NSString*)description;
@end
@interface NSDate : NSObject
+ (instancetype)dateWithTimeIntervalSinceNow:(double)seconds;
@end
@interface NSRunLoop : NSObject
+ (instancetype)currentRunLoop;
- (void)runUntilDate:(NSDate*)until;
@end
@interface NSThread : NSObject
+ (void)sleepForTimeInterval:(double)seconds;
@end
typedef struct { NSUInteger width,height,depth; } MTLSize;
typedef struct { NSUInteger x,y,z; } MTLOrigin;
static inline MTLSize MTLSizeMake(NSUInteger w,NSUInteger h,NSUInteger d){return(MTLSize){w,h,d};}
static inline MTLOrigin MTLOriginMake(NSUInteger x,NSUInteger y,NSUInteger z){return(MTLOrigin){x,y,z};}
typedef NSUInteger MTLCommandBufferStatus;
enum {MTLCommandBufferStatusCompleted=4, MTLCommandBufferStatusError=5};
enum {MTLResourceStorageModeShared=0, MTLPixelFormatBGRA8Unorm=80};
@protocol MTLBuffer
- (void*)contents;
@property(readonly) NSUInteger length;
@end
@protocol MTLTexture
@property(readonly) NSUInteger width,height,pixelFormat;
@end
@protocol MTLFunction @end
@protocol MTLLibrary
- (id<MTLFunction>)newFunctionWithName:(NSString*)name;
@end
@protocol MTLComputePipelineState
- (NSUInteger)maxTotalThreadsPerThreadgroup;
@end
@protocol MTLComputeCommandEncoder
- (void)setComputePipelineState:(id<MTLComputePipelineState>)state;
- (void)setBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index;
- (void)dispatchThreadgroups:(MTLSize)groups threadsPerThreadgroup:(MTLSize)threads;
- (void)endEncoding;
@end
@protocol CAMetalDrawable
- (id<MTLTexture>)texture;
@end
@protocol MTLBlitCommandEncoder
- (void)copyFromBuffer:(id<MTLBuffer>)buffer sourceOffset:(NSUInteger)offset
    sourceBytesPerRow:(NSUInteger)bytesPerRow sourceBytesPerImage:(NSUInteger)bytesPerImage
    sourceSize:(MTLSize)size toTexture:(id<MTLTexture>)texture destinationSlice:(NSUInteger)slice
    destinationLevel:(NSUInteger)level destinationOrigin:(MTLOrigin)origin;
- (void)endEncoding;
@end
@protocol MTLCommandBuffer
- (void)commit;
- (MTLCommandBufferStatus)status;
- (NSError*)error;
- (id<MTLComputeCommandEncoder>)computeCommandEncoder;
- (id<MTLBlitCommandEncoder>)blitCommandEncoder;
- (void)presentDrawable:(id<CAMetalDrawable>)drawable;
@end
@protocol MTLCommandQueue
- (id<MTLCommandBuffer>)commandBuffer;
@end
@protocol MTLDevice
- (NSString*)name;
- (uint64_t)registryID;
- (id<MTLLibrary>)newLibraryWithSource:(NSString*)source options:(id)opt error:(NSError**)error;
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)fn error:(NSError**)error;
- (id<MTLCommandQueue>)newCommandQueue;
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(NSUInteger)options;
@end
id<MTLDevice> MTLCreateSystemDefaultDevice(void);
NSArray<id<MTLDevice>>* MTLCopyAllDevices(void);
typedef struct {double width,height;} CGSize;
typedef struct {double x,y;} CGPoint;
typedef struct {CGPoint origin;CGSize size;} NSRect;
static inline CGSize CGSizeMake(double w,double h) {return (CGSize){w,h};}
static inline NSRect NSMakeRect(double x,double y,double w,double h) {return (NSRect){{x,y},{w,h}};}
@interface CAMetalLayer : NSObject
+ (instancetype)layer;
@property(strong) id<MTLDevice> device;
@property BOOL framebufferOnly,allowsNextDrawableTimeout;
@property NSUInteger pixelFormat;
@property CGSize drawableSize;
- (id<CAMetalDrawable>)nextDrawable;
@end
enum { NSApplicationActivationPolicyRegular=0, NSWindowStyleMaskTitled=1,
       NSWindowStyleMaskClosable=2, NSBackingStoreBuffered=2 };
@interface NSApplication : NSObject
+ (instancetype)sharedApplication;
- (BOOL)setActivationPolicy:(NSUInteger)policy;
- (void)finishLaunching;
@end
@interface NSView : NSObject
- (instancetype)initWithFrame:(NSRect)rect;
- (void)setWantsLayer:(BOOL)wants;
- (void)setLayer:(CAMetalLayer*)layer;
@end
@interface NSWindow : NSObject
- (instancetype)initWithContentRect:(NSRect)rect styleMask:(NSUInteger)mask backing:(NSUInteger)backing defer:(BOOL)defer;
- (void)setContentView:(NSView*)view;
- (void)setTitle:(NSString*)title;
- (void)center;
- (void)orderFrontRegardless;
- (void)orderOut:(id)sender;
@end
int printf(const char*,...) __attribute__((format(printf,1,2)));
int puts(const char*);
typedef struct stream FILE;
extern FILE *stdout;
int fflush(FILE*);
int strcmp(const char*,const char*);
_Noreturn void _Exit(int);
unsigned alarm(unsigned);
uint64_t clock_gettime_nsec_np(int);
enum { CLOCK_UPTIME_RAW=8 };
