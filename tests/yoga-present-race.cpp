// SPDX-License-Identifier: MIT
// Built by yoga-present-race.py. Production predicates, Frame and Ring run
// unchanged. Only the interleaving, kernel accounting and controller are fixtures.
#include "../package/yoga-display/YogaProducerEpoch.h"
#include "../package/yoga-display/YogaScanoutRing.h"
#include "../package/yoga-metal/YogaMetalOrder.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace {
using namespace yoga::xr10;
using namespace yoga::scanout;
using yoga::producer::Snapshot;
using yoga::producer::Check;
using yoga::producer::verify;
using yoga::producer::Guard;

using BOOL = bool;
constexpr BOOL YES = true, NO = false;
#include "callback.inc"

struct Route { bool external, runInline, waits; };
Route ordinaryCommit(bool readShadow, bool writeShadow, bool deferred) {
    // Ordinary commit on a WindowServer caller with no hook, event, drawable,
    // segment or earlier enqueued command. The external target is direct.
    using BOOL = bool;
    constexpr bool YES = true;
    struct Access { bool isWrite; struct { unsigned iosurfaceId, fallbackSurfPtr, byteExtent; } range; };
    struct CB {
        struct List { unsigned count; } _curBatchShadowSyncs, _committedShadowWriteRoots,
                                      _curBatchDeferredUboCopies;
        bool _hasShadowAtCommit{}, _waitFlagAtCommit{}, _hasSegmentsAtCommit{}, _inlineSafeWaitsAtCommit{};
    };
    const Access a{true,{7,0,4096}}, directAccesses[]{a};
    CB state{{readShadow},{writeShadow},{deferred}};
    CB *const cb=&state, *const item=cb;
    struct Queue { void *_rtSubmitExecutor; } queue{cb};
    auto *_queue=&queue;
    constexpr bool isWs=true, sWsInlineCommit=false, hasPresentAtCommit=false, hasCapWrite=false;
    constexpr bool wsInExtUpdate=false, _hasGpuCommands=true, isGlQueue=false, sGlAsyncCommit=false;
    constexpr bool inlineCommitEnabled=true, hasDirectShadowOverlap=false;
    constexpr unsigned _diagDispatchCount=0, _diagDrawCount=16, inlineLimit=0;
    bool anyExtIosWrite=false, waits=false;
#include "commit.inc"
}

void checkHandoff() {
    using namespace yoga::metal;
    AdjacentWriter producer{}, other{};
    auto write = [&producer](uint64_t seq, uint64_t fence) {
        assert(!producer.advance(seq,fence,true,true,false,false));
    };
    auto notify = [](AdjacentWriter &q, uint64_t seq) {
        return q.advance(seq,104,true,false,true,true);
    };
    write(1,99);
    assert(!notify(other,2));
    assert(notify(producer,2)==99 && !notify(producer,3));
    write(4,101);
    assert(!notify(producer,6)); // gap
    write(7,102);
    assert(!producer.advance(8,103,false,false,true,true)); // error or custom queue
    assert(!notify(producer,9));
    write(10,0);
    assert(!notify(producer,11)); // no actual GPU fence
    write(12,111);
    assert(!producer.advance(13,112,true,false,true,false)); // not empty
    assert(!producer.advance(14,113,true,true,true,false)); // writer has own handler
    assert(!notify(producer,15));
    write(UINT64_MAX,114);
    assert(!notify(producer,0));
    for (unsigned i=0; i<1024; ++i) {
        // Only a main-thread WS direct+shadow handoff without a dependency
        // on the calling thread participates.
        assert(needsSubmitWait(i&1,i&2,i&4,i&8,i&16,i&32,i&64,i&128,i&256,i&512)
            == (i==(1|4|8|256)));
    }
}

void checkCallbackRoutes() {
    struct Case { const char *program, *preference; unsigned queue; bool waits; unsigned chip=0x43050c01u; };
    constexpr Case cases[] = {
        {"WindowServer", nullptr, 1, true},
        {"WindowServer", nullptr, 2, false},
        {"WindowServer", nullptr, 1, false, 0x43050a01u},
        {"WindowServer", nullptr, 1, false, 0x43051401u},
        {"WindowServer", "1", 1, true},
        {"WindowServer", "0", 1, true},
        {"WindowServer", "0", 2, false},
        {"WindowServer", "0", 0, false},
        {"backboardd", nullptr, 1, true},
        {"backboardd", nullptr, 1, false, 0x43050a01u},
        {"OtherApp", nullptr, 1, true},
        {"OtherApp", "1", 1, false},
    };
    for (const auto &test : cases) {
        yoga::metal::AdjacentWriter handoff{};
        const bool eligible = eligibleCallbackQueue(test.program, test.preference, test.queue, test.chip);
        assert(!handoff.advance(1, 100, eligible, true, false, false));
        assert(handoff.advance(2, 100, eligible, false, true, true) == (test.waits ? 100u : 0u));
    }
}

bool originalPrefix(uint32_t fenceTarget,uint32_t retired,uint32_t hwRetired) {
    const bool known=true,hwKnown=true,fenceCaptured=true,cpuReads=true;
#include "prefix.inc"
    return globalDone;
}

constexpr uint64_t signature=(uint64_t(6)<<32)|19;
constexpr Snapshot base{137,137,3,5,signature};
void checkEpochs() {
    assert(originalPrefix(137,137,137));
    assert(!originalPrefix(137,136,137) && !originalPrefix(137,137,136));
    assert(verify(base,base,false)==Check::Retry); // unavailable snapshot
    auto s=base;
    ++s.issued; // unrelated writer, original prefix is visible
    assert(verify(base,s,true)==Check::Stable);
    --s.visible;
    assert(verify(base,s,true)==Check::Retry);
    s=base;
    ++s.fault;
    assert(verify(base,s,true)==Check::Reset);
    s=base;
    ++s.visible; // corrupt prefix advanced beyond issued
    assert(verify(base,s,true)==Check::Retry);
    s=base;
    ++s.recovery;
    assert(verify(base,s,true)==Check::Reset);
    for(uint64_t gen:{uint64_t(0), uint64_t(6)<<32, uint64_t(19)}) {
        auto unknown=base;
        unknown.generation=gen;
        assert(verify(unknown,unknown,true)==Check::Stable);
        s=unknown;
        ++s.issued;
        assert(verify(unknown,s,true)==Check::Retry);
    }
    for(uint64_t change:{uint64_t(1),uint64_t(1)<<32,signature}) {
        s=base;
        s.generation^=change;
        assert(verify(base,s,true)==Check::Retry);
    }
    auto last=base;
    last.issued=last.visible=UINT32_MAX;
    s=last;
    s.issued=s.visible=1;
    assert(originalPrefix(last.issued,s.visible,s.visible));
    assert(verify(last,s,true)==Check::Stable);
    assert(verify(s,last,true)==Check::Retry);
    last.generation=(uint64_t(6)<<32)|UINT32_MAX;
    s.generation=(uint64_t(7)<<32)|1;
    assert(verify(last,s,true)==Check::Retry);
}

alignas(4096) uint32_t source[pixels], slots[3][pixels], raw[workspace/4];
constexpr uint64_t console=0x80000000;
constexpr unsigned changed=256*800;
constexpr uint32_t white=0xffffffffu, black=0xff000000u;
enum class Change { Write, PostCache, Unrelated, Busy, Reset, None };
enum class Path { Gop, DpuXr, DpuBgra };

struct Interleave {
    Change change;
    unsigned x;
    Snapshot live=base;
    bool known=true;
    unsigned dispatches=0, reads=0;

    static bool sample(void *context,Snapshot &out) {
        auto &writer=*static_cast<Interleave *>(context);
        ++writer.reads;
        if(!writer.known) return false; // IOLockTryLock failure, no output
        out=writer.live;
        return true;
    }

    void inject() {
        if(change==Change::Write || change==Change::PostCache) {
            ++live.issued;
            ++live.generation;
            // Window y=400..1199 crosses the stripe boundary at y=800.
            for(unsigned y=400;y<1200;++y)
                std::fill_n(source+y*width+x,256,0x3fffffffu);
            live.visible=live.issued;
        } else if(change==Change::Unrelated) {
            ++live.issued; // another buffer need not have retired
        } else if(change==Change::Busy) {
            known=false;
        } else if(change==Change::Reset) {
            ++live.recovery;
        }
    }
};
Interleave *active=nullptr;
bool interleave(uintptr_t input,uint64_t bytes,void (*stripe)(void *,unsigned),void *ctx) {
    assert(active && input==uintptr_t(source) && bytes==planeBytes);
    ++active->dispatches;
    for(unsigned i=0;i<stripes;++i) {
        if(i==10 && active->change!=Change::PostCache) active->inject();
        stripe(ctx,i);
    }
    return true;
}

// No I/O. A private slot is returned exactly once. Even if cache maintenance
// already ran, a stale candidate must never reach submit or the on-screen slot.
struct Controller {
    enum class Result { Refused, Pending, Latched };
    unsigned starts=0, ends=0, submitted=0, slot=0;
    bool committed=false;
    static uint64_t epoch() {return 17;}
    static uint32_t bootIova() {return 0x10000000;}
    static uint32_t slotIova(unsigned i) {return 0x20000000u+0x02000000u*i;}
    Result restore(uint64_t) {assert(false); return Result::Refused;}
    Result latch(uint64_t,uint32_t) {assert(false); return Result::Refused;}
    Result submit(uint64_t e,uint32_t addr,unsigned stride) {
        assert(starts==ends && committed && e==epoch() && addr==slotIova(slot) && stride==pitch);
        ++submitted;
        return Result::Pending;
    }
    Backing backing() {
        Backing b{};
        b.consolePa=console;
        b.owner=this;
        for(unsigned i=0;i<3;i++) b.slots[i]={slots[i],slotIova(i),planeBytes};
        b.begin=[](void *ctx,uint64_t e,unsigned slot) {
            auto &c=*static_cast<Controller *>(ctx);
            assert(c.starts==c.ends && e==epoch());
            ++c.starts;
            c.slot=slot;
            return true;
        };
        b.end=[](void *ctx,uint64_t e,unsigned slot,bool ok) {
            auto &c=*static_cast<Controller *>(ctx);
            assert(c.starts==c.ends+1 && e==epoch() && slot==c.slot);
            ++c.ends;
            c.committed=ok;
            if(active->change==Change::PostCache) {
                assert(ok);
                active->inject();
            }
            return true;
        };
        return b;
    }
};

void replay(Path path,Change event,unsigned x,bool guarded) {
    std::fill_n(source,pixels,0u);
    std::fill_n(slots[0],pixels,black);
    std::fill_n(raw,pixels,0u);
    Controller controller;
    Ring<Controller> ring;
    assert(ring.install(controller,controller.backing()));
    Interleave writer{event,x};
    active=&writer;
    auto attempt=[&](bool prior) {
        const auto target=writer.live;
        assert(originalPrefix(target.issued,target.visible,target.visible));
        Guard producer{target,&writer,guarded ? Interleave::sample : nullptr};
        auto current=[&] {return producer.validate();};
        auto rejected=[&] {
            if(guarded && x==0) {
                assert(producer.result==(event==Change::Reset ? Check::Reset : Check::Retry));
                const auto reads=writer.reads;
                assert(!current() && writer.reads==reads); // do not poll a failed capture
            }
            return false;
        };
        if(path==Path::Gop) {
            Frame frame{source,planeBytes,slots[0],planeBytes,raw,workspace};
            uint64_t stored=0;
            int band=-1;
            const auto result=frame.present(prior,interleave,current,stored,band);
            assert(result!=Frame::Result::Invalid);
            if(result==Frame::Result::Stale) {
                assert(!stored && std::count(slots[0],slots[0]+pixels,black)==pixels);
                return rejected();
            }
            return true;
        }
        Input input=path==Path::DpuBgra ? Input::Bgra : Input::Xr10;
        const auto step=ring.queue(console,source,planeBytes,interleave,current,input);
        assert(controller.starts==controller.ends && controller.starts==writer.dispatches);
        if(step==Step::Blocked) {
            assert(controller.committed==(event==Change::PostCache));
            assert(!controller.submitted && ring.isFirmware());
            return rejected();
        }
        assert(step==Step::Submitted && controller.submitted==1 && controller.committed);
        return true;
    };
    const bool shown=attempt(true);
    assert(writer.dispatches==1);
    const auto count=[] {return std::count(slots[0],slots[0]+pixels,white);};
    if(event==Change::Unrelated) {
        assert(shown && count()==0);
    } else if(!guarded && x==0) {
        assert(event==Change::Write && shown && count()==changed/2);
        assert(originalPrefix(base.issued,writer.live.visible,writer.live.visible));
    } else {
        assert(!shown);
        if(guarded && event!=Change::Reset) {
            // One later timer turn only. No busy loop and no reuse of
            // the rejected raw shadow as a valid delta reference.
            writer.change=Change::None;
            writer.known=true;
            assert(attempt(false) && writer.dispatches==2);
            assert(count()==((event==Change::Write || event==Change::PostCache) ? changed : 0u));
        }
    }
    active=nullptr;
}
} // namespace

int main() {
    const auto plain=ordinaryCommit(false,false,false);
    assert(plain.external && plain.runInline && plain.waits);
    for(auto mixed:{ordinaryCommit(false,false,true),ordinaryCommit(true,false,false),
                    ordinaryCommit(false,true,false)})
        assert(mixed.external && !mixed.runInline && mixed.waits);
    checkHandoff();
    checkCallbackRoutes();
    checkEpochs();
    for(auto path:{Path::Gop,Path::DpuXr,Path::DpuBgra}) {
        for(unsigned x:{0u,256u}) {
            replay(path,Change::Write,x,false); // x=256 hits checkpoint 368, x=0 misses
            replay(path,Change::Write,x,true);
        }
        for(auto event:{Change::Unrelated,Change::Busy,Change::Reset}) replay(path,event,0,true);
        if(path!=Path::Gop) replay(path,Change::PostCache,0,true);
    }
    std::puts("PASS mixed commit, built-in and custom callback routes, late-window 102400/204800 control, GOP+DPU rejection, reset, busy, wrap and retry");
}
