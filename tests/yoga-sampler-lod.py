#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the staged NativeMetal 7b8620cb deferred sampler methods on host Objective-C++."""
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ADAPTER = runpy.run_path(str(ROOT / "scripts/yoga_sampler_lod.py"))
SOURCE, PATCH = ADAPTER["SOURCE"], ADAPTER["patch"]
START = ADAPTER["DEFERRED"]
METHOD = re.compile(r"^- \(void\)set(?:Vertex|Fragment)SamplerStates?:[^{};]*?lodMinClamp[^{};]*?\{.*?^\}",
                    re.MULTILINE | re.DOTALL)


def bindings(section):
    methods = METHOD.findall(section)
    assert len(methods) == 6
    return "\n".join(methods)


def fixture(root, scratch):
    source = (root / SOURCE).read_text()
    before, rest = source.split(START)
    old, tail = rest.split("\n@end", 1)
    assert old.count("(void)lodMinClamp") == 6
    normal = bindings(before.split("@implementation NMV2RenderCommandEncoder\n")[1].split("\n@end")[0])
    assert normal.count("nm_v2_sampler_with_lod(") == 6
    assert "static constexpr uint32_t kNMV2MaxSamplerSlots = 16;" in before
    path = scratch / SOURCE
    path.parent.mkdir(parents=True)
    path.write_text(source)
    PATCH(scratch)
    staged = path.read_text()
    PATCH(scratch)
    assert staged == path.read_text()
    head, rest = staged.split(START)
    new, after = rest.split("\n@end", 1)
    assert head == before + ADAPTER["OBSERVER"] and after == tail
    assert METHOD.sub("", new) == METHOD.sub("", old)
    assert "(void)lodMinClamp" not in new
    # Unexpected or partially staged input must fail before a single write.
    for broken in (source.replace("(void)lodMinClamp;", "(void)unknown;"),
                   staged.replace(ADAPTER["OBSERVER"], "")):
        path.write_text(broken)
        try:
            PATCH(scratch)
        except ValueError:
            assert path.read_text() == broken
        else:
            raise AssertionError("accepted changed NativeMetal source")
    return normal, bindings(new)


# The ordinary overloads and the six deferred methods are extracted above.
# Model only sampler packing, slot storage and the queue. Compile the actual
# ARC blocks for arm64e. On GNU libobjc use C++ value captures for the queue
# because libobjc does not provide Apple's Blocks runtime.
HEADER = r'''
#include <stdint.h>
#include <stddef.h>
#ifdef HOST_TEST
#include <cassert>
#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>
extern "C" Class objc_getClass(const char *);
extern "C" id class_createInstance(Class,size_t);
extern "C" id object_dispose(id);
#else
extern "C" int memcmp(const void *,const void *,size_t);
#endif
#undef __nonnull
#define __nonnull _Nonnull
#define __nullable _Nullable
#define nil ((id)0)
using NSUInteger=unsigned long;
struct NSRange {NSUInteger location,length;};
static constexpr uint32_t kNMV2MaxSamplerSlots = 16;
__attribute__((objc_root_class))
@interface Root { @public __unsafe_unretained Class isa; }
@end
@implementation Root
@end
@protocol MTLSamplerState
@end
@interface NMV2SamplerState : Root <MTLSamplerState> {
@public
    uint32_t _a740Descriptor[16];
}
@end
@implementation NMV2SamplerState
@end
static NMV2SamplerState *nm_v2_as_sampler(id s){return (NMV2SamplerState *)s;}
struct Slots {
    __unsafe_unretained NMV2SamplerState *vertexSamplers[16], *fragmentSamplers[16];
};
@interface NMV2RenderCommandEncoder : Root {
@public
    Slots *_slots;
    bool _ended;
}
- (void)setVertexSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i;
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i;
@end
@interface NMV2DeferredRenderCommandEncoder : Root { @public bool _ended; }
@end
#ifdef HOST_TEST
using Op = std::function<void(NMV2RenderCommandEncoder *)>;
static std::vector<Op> pending;
static NMV2SamplerState *cloneState;
static unsigned packed;
static id<MTLSamplerState> nm_v2_sampler_with_lod(id<MTLSamplerState> s,float lo,float hi,const float *bias){
    if(!s)return nil;
    ++packed;
    // Deliberately quantize, so two different inputs can pack identically.
    auto *source=nm_v2_as_sampler(s);
    memcpy(cloneState->_a740Descriptor,source->_a740Descriptor,64);
    cloneState->_a740Descriptor[0]=uint32_t(256*lo);
    cloneState->_a740Descriptor[1]=uint32_t(256*hi);
    if(bias) cloneState->_a740Descriptor[2]=uint32_t(int32_t(256 * *bias));
    return cloneState;
}
struct Event {bool vertex;NSUInteger index;unsigned id,min,max,bias;};
static std::vector<Event> events;
static void bind(bool vertex, Slots *slots, bool ended, id<MTLSamplerState> s, NSUInteger i){
    if(ended || !slots || i>=16)return;
    auto *state=nm_v2_as_sampler(s);
    (vertex?slots->vertexSamplers:slots->fragmentSamplers)[i]=state;
    auto *d=state?state->_a740Descriptor:nullptr;
    events.push_back({vertex,i,d?d[3]:0u,d?d[0]:0u,d?d[1]:0u,d?d[2]:0u});
}
#else
id<MTLSamplerState> nm_v2_sampler_with_lod(id<MTLSamplerState>,float,float,const float *);
void bind(bool,Slots *,bool,id<MTLSamplerState>,NSUInteger);
#endif
@implementation NMV2RenderCommandEncoder
- (void)setVertexSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {bind(true,_slots,_ended,s,i);}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {bind(false,_slots,_ended,s,i);}
'''

QUEUE = r'''
@implementation NMV2DeferredRenderCommandEncoder
#ifdef HOST_TEST
- (void)_push:(const Op &)op {if(!_ended)pending.push_back(op);}
#else
- (void)_push:(void (^)(NMV2RenderCommandEncoder *))op {
    extern void copyBlock(void (^)(NMV2RenderCommandEncoder *));
    if(!_ended)copyBlock(op);
}
#endif
'''

MAIN = r'''
static void replay(NMV2RenderCommandEncoder *target){
    for(auto &op:pending)op(target);
    pending.clear();
}
int main(){
    auto *d=(NMV2DeferredRenderCommandEncoder *)class_createInstance(objc_getClass("NMV2DeferredRenderCommandEncoder"),0);
    auto *e=(NMV2RenderCommandEncoder *)class_createInstance(objc_getClass("NMV2RenderCommandEncoder"),0);
    auto sampler=[](){return (NMV2SamplerState *)class_createInstance(objc_getClass("NMV2SamplerState"),0);};
    auto *a=sampler(),*b=sampler();
    cloneState=sampler();
    Slots slots{};e->_slots=&slots;
    a->_a740Descriptor[3]=1;a->_a740Descriptor[1]=256;a->_a740Descriptor[2]=48;
    b->_a740Descriptor[3]=2;b->_a740Descriptor[2]=32;
    [d setVertexSamplerState:a lodMinClamp:0.0001f lodMaxClamp:1 atIndex:2];
    [d setFragmentSamplerState:nil lodMinClamp:2 lodMaxClamp:3 atIndex:8];
    replay(e);
    assert(events.size()==2 && !yoga_deferred_lod_seen());
    assert(events[0].bias==48 && !events[1].id);
    events.clear();packed=0;
    [d setVertexSamplerState:a lodMinClamp:1 lodMaxClamp:2 lodBias:-0.5f atIndex:1];
    [d setFragmentSamplerState:b lodMinClamp:2 lodMaxClamp:4 atIndex:5];
    [d setFragmentSamplerState:a lodMinClamp:1 lodMaxClamp:2 lodBias:0.25f atIndex:0];
    {
        id<MTLSamplerState> batch[]={b,nil,a};
        float lo[]={2,3,4},hi[]={4,6,8};
        [d setVertexSamplerStates:batch lodMinClamps:lo lodMaxClamps:hi withRange:(NSRange{13,~0ul})];
        [d setFragmentSamplerStates:batch lodMinClamps:lo lodMaxClamps:hi withRange:(NSRange{15,2})];
        [d setFragmentSamplerStates:batch lodMinClamps:lo lodMaxClamps:hi withRange:(NSRange{~0ul,2})];
        [d setFragmentSamplerStates:batch lodMinClamps:lo lodMaxClamps:hi withRange:(NSRange{1,0})];
        for(unsigned i=0;i<3;i++){batch[i]=nil;lo[i]=hi[i]=9;}
    }
    [d setVertexSamplerState:b lodMinClamp:1 lodMaxClamp:2 atIndex:16];
    d->_ended=true;
    [d setVertexSamplerState:b lodMinClamp:1 lodMaxClamp:2 atIndex:15];
    assert(!packed && events.empty() && pending.size()==7 && !yoga_deferred_lod_seen());
    replay(e);
    assert(packed==6 && events.size()==7 && yoga_deferred_lod_seen());
    Event expected[]={{true,1,1,256,512,unsigned(-128)},{false,5,2,512,1024,32},
        {false,0,1,256,512,64},{true,13,2,512,1024,32},{true,14,0,0,0,0},
        {true,15,1,1024,2048,48},{false,15,2,512,1024,32}};
    for(unsigned i=0;i<7;i++){
        const auto &x=events[i],&y=expected[i];
        assert(x.vertex==y.vertex && x.index==y.index && x.id==y.id && x.min==y.min && x.max==y.max && x.bias==y.bias);
    }
    assert(a->_a740Descriptor[1]==256 && a->_a740Descriptor[2]==48 && b->_a740Descriptor[2]==32);
    object_dispose(d);object_dispose(e);object_dispose(a);object_dispose(b);object_dispose(cloneState);
    puts("PASS 6 deferred LOD selectors, replay order, array lifetime, bias, nil, slot bounds and effective-change marker");
}
'''


def main():
    with tempfile.TemporaryDirectory(prefix="yoga-lod-") as directory:
        tmp = Path(directory)
        normal, methods = fixture(Path(sys.argv[1]), tmp)
        source = HEADER + normal + "\n@end\n" + ADAPTER["OBSERVER"] + QUEUE + methods + "\n@end\n"
        mm = tmp / "Replay.mm"
        mm.write_text(source)
        opts = ["clang++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-nullability-completeness"]
        subprocess.run([*opts, "-target", "arm64e-apple-macos27.0", "-fobjc-arc", "-fblocks",
                        "-ffreestanding", "-c", mm, "-o", tmp/"Replay.o"], check=True)
        mm.write_text(source.replace("^(NMV2RenderCommandEncoder *e)", " [=](NMV2RenderCommandEncoder *e)") + MAIN)
        subprocess.run([*opts, "-DHOST_TEST", "-O2", mm, "-lobjc", "-o", tmp/"test"], check=True)
        subprocess.run([tmp/"test"], check=True)


if __name__ == "__main__":
    main()
