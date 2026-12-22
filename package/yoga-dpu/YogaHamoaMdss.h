// SPDX-License-Identifier: MIT
// Internal panel only. Hamoa DPU 9.2 register descriptions and 83ED
// assumptions are documented in docs/yoga-dpu-dp3.md. No MMIO discovery,
// address translation, power voting, interrupt enables or mode changes here.
#pragma once
#include "YogaDp3Monitor.h"
#include "YogaVigScanout.h"

#if defined(YOGA_DISPLAY_LINK)
class IOMemoryDescriptor;
class OSObject;
class IOService;
extern "C" int yoga_backlight_properties(IOService *,OSObject *);
extern "C" int yoga_backlight_gated(IOService *,int);
extern "C" void yoga_backlight_swap(IOService *,uint64_t);
#endif
class IOService;
class IOMemoryMap;
namespace yoga::dpu::hamoa {
// Lifecycle entry points in YogaDisplay.cpp, called on the display gate.
bool modeHeld();
void followPanelRate(IOService *,uint32_t milliHz);
void dispatchPanelVblank(IOService *,uint64_t);
unsigned vblankDelay();
void panelWakeStat(bool);
enum class Direct : uint8_t { Gop, Visible, Retry, Blocked, Pending };
#if defined(YOGA_DISPLAY_LINK)
bool cb4Active();
bool cb4Pending();
bool cb4Firmware();
Direct cb4Present(IOMemoryDescriptor *,OSObject *,uint64_t,bool,void *,bool (*)(void *),uint64_t &);
uint64_t cb4TakeLatch(uint64_t,OSObject *,IOMemoryDescriptor *,bool);
#endif
void relinquishMode(IOService *);
void logicalPower(IOService *,IOMemoryMap *,bool);
enum class Flip : uint8_t { Refused, Pending, Latched, Lost };
enum class Use : uint8_t { Observe, Inspect, Program, Verify };
constexpr uint32_t kPitch = 2944 * 4, kBytes = kPitch * 1840;
static_assert(kBytes % 4096 == 0);

// A platform session retains all mappings including the boot framebuffer
// up to detach. Only an in-kernel owner can supply this binding. The masks
// below describe its live obligations and are never read from DT/boot args.
enum : uint32_t {
    PanelLen8ac2 = 1, Dp3OnIntf5 = 2, LinkPhy = 4, LinkPixelClocks = 8,
    MdpClocks = 16, MdssPower = 32, Mmcx = 64, Interconnects = 128,
    ExclusiveCtl0Vig01 = 256, DisplaySmmu = 512, LinearBgra = 1024,
    TimingOnly = PanelLen8ac2 | Dp3OnIntf5 | LinkPhy | LinkPixelClocks |
                 MdpClocks | MdssPower | Mmcx | Interconnects,
    Present = TimingOnly | ExclusiveCtl0Vig01 | DisplaySmmu | LinearBgra,
    // Firmware continues to own PHY/MMCX/interconnect votes. This profile
    // may only use the unchanged boot configuration while it remains live.
    FirmwareMode = 2048, ExclusiveBoot = 4096, AwakePanel = 8192, MeasuredCadence = 16384,
    BootTiming = FirmwareMode | ExclusiveBoot | AwakePanel | Dp3OnIntf5 |
                 LinkPixelClocks | MdpClocks | MdssPower,
    BootPresent = BootTiming | MeasuredCadence | ExclusiveCtl0Vig01 | DisplaySmmu | LinearBgra
};
inline constexpr bool canPresent(uint32_t state) {return state==Present || state==BootPresent;}
struct Surface {
    uint32_t iova, length;
};
struct Binding {
    uint64_t display, epoch;
    uint32_t held, pixelHz;
    Surface boot, slot[3]; // display-domain IOVAs, not CPU addresses
    bool countersMoving=false;
    bool directObserver=false; // timing only, shared with the board's CB4 presenter
};

// pin must hold the display session, route, resources and power steady
// until unpin. For Program it also attests producer completion, cache
// maintenance and independent, immutable, readable scanout mappings.
// Revocation blocks new pins BEFORE clocks/mappings change. Every callback
// is nonblocking, including the final current test on unpin.
struct Platform {
    void *ctx;
    bool (*pin)(void *,const Binding &,Use,uint32_t target);
    bool (*current)(void *,uint64_t epoch);
    bool (*unpin)(void *,uint64_t epoch);
    uint64_t (*nowNs)(void *);
    bool (*fetchStopped)(void *,uint64_t epoch);
    bool (*load)(const volatile uint32_t *,uint32_t &)=nullptr;
    bool (*store)(void *,volatile uint32_t *,uint32_t)=nullptr;
    // The boot owner can write only its existing console mapping. The
    // source is the confirmed active private slot, never a producer VA.
    bool (*prepareBoot)(void *,uint64_t epoch,uint32_t active)=nullptr;
    // A failed timing or boot-plane probe precedes DP3 registration.
    void (*probeRejected)(void *,Status)=nullptr;
    // Queried only under the current pin, including after calibration
    // when the direct presenter keeps its original DP3 registration.
    uint32_t (*measuredHz)(void *)=nullptr;
};

// SDK constants are supplied by the IOKit caller. The three IOMemoryMaps
// must remain retained by the platform. The provider never constructs a
// physical descriptor from a guessed address or accepts a larger mapping.
struct MapOptions {
    uint32_t cacheMask, inhibitCache, readOnly, mapperNone;
};

class Provider final {
    static constexpr uint32_t kMdp = 0x0ae01000, kAhb = 0x0aea0000, kLink = 0x0aea0400;
    static constexpr uint32_t kMdpBytes = 0x8f000, kAhbBytes = 0x200, kLinkBytes = 0xc00;
    static constexpr uint32_t kCtlFlush = 0x15018, kFetch = 0x150fc;
    static constexpr uint32_t kLeft = 0x4000, kRight = 0x6000, kAddress = 0x14;
    static constexpr uint32_t kFrame = 0x390ac;
    static constexpr uint64_t kTimeout = 100000000ull;
    static constexpr uint32_t kPipes = 3;
    struct Views {
        volatile uint32_t *mdp;
        const volatile uint32_t *ahb, *link;
    };
    Views view{};
    Binding board{};
    Platform owner{};
    uint64_t registration{}, nextToken{}, deadline{};
    uint32_t guard{}, active{}, pending{}, postFrame{}, hz{};
    panel::Timing mode{};
    bool lost{};

    static bool valid(const Binding &b) {
        if (!b.display || !b.epoch || (!b.pixelHz && !(b.held & FirmwareMode))) return false;
        if (b.directObserver && b.held!=BootTiming) return false;
        if (b.countersMoving && !(b.held & FirmwareMode)) return false;
        if (b.held != TimingOnly && b.held != BootTiming && !canPresent(b.held)) return false;
        const Surface planes[] = {b.boot,b.slot[0],b.slot[1],b.slot[2]};
        for (unsigned i = 0; i < 4; ++i) {
            const auto &s = planes[i];
            if (!canPresent(b.held)) {
                if (s.iova || s.length) return false;
                continue;
            }
            if (!s.iova || (s.iova & 4095u) || s.length != kBytes ||
                uint64_t(s.iova) + kBytes > (1ull << 32)) return false;
            for (unsigned j = 0; j < i; ++j)
                if (uint64_t(planes[j].iova) + kBytes > s.iova &&
                    uint64_t(s.iova) + kBytes > planes[j].iova) return false;
        }
        return true;
    }

    template<class Map,class Task>
    static volatile uint32_t *check(Map *map,Task task,MapOptions options,
                                    uint32_t pa,uint32_t bytes,bool writable) {
        if (!map || !task || map->getAddressTask() != task || map->getLength() != bytes) return nullptr;
        const auto flags = map->getMapOptions();
        if ((flags & options.cacheMask) != options.inhibitCache ||
            bool(flags & options.readOnly) == writable) return nullptr;
        auto span = map->getLength();
        if (map->getPhysicalSegment(0,&span,options.mapperNone) != pa || span < bytes)
            return nullptr;
        const uintptr_t va = map->getVirtualAddress();
        if (!va || va > UINTPTR_MAX - bytes || ((va ^ pa) & 4095u)) return nullptr;
        return reinterpret_cast<volatile uint32_t *>(va);
    }
    static bool overlap(const volatile uint32_t *a,uint32_t n,
                        const volatile uint32_t *b,uint32_t m) {
        return uintptr_t(a) + n > uintptr_t(b) && uintptr_t(b) + m > uintptr_t(a);
    }
    enum class Enter { Busy, Denied, Held };
    Enter enter(Use use,uint32_t target) {
        uint32_t expected = 0;
        if (!__atomic_compare_exchange_n(&guard,&expected,1u,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED))
            return Enter::Busy;
        if (nextToken == UINT64_MAX || !owner.pin(owner.ctx,board,use,target)) {
            __atomic_store_n(&guard,0u,__ATOMIC_RELEASE);
            return Enter::Denied;
        }
        ++nextToken;
        return Enter::Held;
    }
    bool leave() {
        const bool ok = owner.unpin(owner.ctx,board.epoch);
        __atomic_store_n(&guard,0u,__ATOMIC_RELEASE);
        return ok;
    }
    bool current() const { return owner.current(owner.ctx,board.epoch); }

    // No unrestricted byte offset is exposed to a data producer.
    static bool readTiming(void *ctx,uint64_t token,uint64_t epoch,dp3::Word w,uint32_t *out) {
        auto &p = *static_cast<Provider *>(ctx);
        if (token != p.nextToken || epoch != p.board.epoch || !p.current()) return false;
        const auto *base = w.region == dp3::Region::Mdp0 ? p.view.mdp :
                           w.region == dp3::Region::Dp3Ahb0 ? p.view.ahb : p.view.link;
        // Only dp3::decode feeds this private callback.
        if(p.owner.load) return p.owner.load(base+w.byte/4,*out);
        *out = base[w.byte / 4];
        return true;
    }
    static uint64_t now(void *ctx) {
        auto &p = *static_cast<Provider *>(ctx);
        return p.owner.nowNs(p.owner.ctx);
    }
    dp3::Service service() {
        return {this,
            [](void *ctx,uint64_t id,dp3::Lease *out) {
                auto &p = *static_cast<Provider *>(ctx);
                if (id != p.board.display || p.enter(Use::Observe,0) != Enter::Held) return false;
                *out = {id,p.nextToken,p.board.epoch,kMdpBytes,kAhbBytes,kLinkBytes,
                        2944,1840,kPitch,p.board.pixelHz,5,3,true,true,true,true,p.board.countersMoving,
                        bool(p.board.held & FirmwareMode),p.measuredHz()};
                return true;
            },
            readTiming, now,
            [](void *ctx,uint64_t token,uint64_t epoch) {
                auto &p = *static_cast<Provider *>(ctx);
                const bool ok = token == p.nextToken && epoch == p.board.epoch;
                return p.leave() && ok;
            }};
    }

    uint32_t measuredHz() const {
        return owner.measuredHz ? owner.measuredHz(owner.ctx) : 0;
    }
    // Reuse the same bracketed timing validation under our existing pin.
    Status beam(Beam &b) {
        const Owner o{this,nullptr,
            [](void *ctx,uint64_t epoch,Window win,uint32_t off,uint32_t *out) {
                auto &p = *static_cast<Provider *>(ctx);
                dp3::Word w{};
                return dp3::decode(win,off,w) && readTiming(ctx,p.nextToken,epoch,w,out);
            },now,nullptr};
        const Grant g{board.epoch,panel::kMdpSpan,panel::kEdpSpan,2944,1840,kPitch,board.pixelHz,5,true,true,true,board.countersMoving,
                      bool(board.held & FirmwareMode),measuredHz()};
        return panel::capture(o,g,b);
    }
    bool read(uint32_t off,uint32_t &out) const {
        if (!current()) return false;
        if (owner.load) {
            if (owner.load(view.mdp+off/4,out)) return true;
            if (!registration && owner.probeRejected) owner.probeRejected(owner.ctx,Status::ReadFailed);
            return false;
        }
        out = view.mdp[off / 4];
        return true;
    }
    bool is(uint32_t off,uint32_t expected) const {
        uint32_t value;
        return read(off,value) && value == expected;
    }
    // The legacy queue writes the same base to both pipes. Permit any
    // contiguous split with that contract. CB4 also supports distinct
    // byte displacements via VigScanout::adopt().
    struct LinearPipe {
        uint32_t size, stride, format, operation;
    } inherited[2]{};
    uint32_t fetchMask{};
    bool planes(uint32_t address) {
        uint32_t mask=0,start=0,route=0;
        if(!read(VigScanout::intfActive,route) || !VigScanout::validRoute(route)) return false;
        if(!read(kFetch,mask) || !VigScanout::validFetch(mask)) return false;
        if(registration && mask!=fetchMask) return false;
        for(unsigned i=0;i<2;++i) {
            const auto off=i?kRight:kLeft;
            LinearPipe p{};
            uint32_t unpack=0;
            if(!read(off,p.size) || !is(off+8,start) || !is(off+0xc,p.size) ||
               !is(off+kAddress,address) || !read(off+0x24,p.stride) ||
               !read(off+0x30,p.format) || !read(off+0x34,unpack) ||
               !read(off+0x38,p.operation)) return false;
            const unsigned span=p.size&65535u;
            if((p.size>>16)!=VigScanout::height || !span || span>VigScanout::width-start ||
               (p.stride&65535u)!=kPitch || !VigScanout::validUnpack(p.format,unpack) ||
               !VigScanout::validOperation(p.operation)) return false;
            auto &saved=inherited[i];
            if(!registration) saved=p;
            else if(saved.size!=p.size || saved.stride!=p.stride || saved.format!=p.format ||
                    saved.operation!=p.operation) return false;
            start+=span;
        }
        if(!registration) fetchMask=mask;
        return start==VigScanout::width;
    }
    static void barrier() {
#if defined(__aarch64__)
        __asm__ volatile("dsb sy" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    }
    Flip fail() { lost = true; return Flip::Lost; }

    Flip program(uint64_t generation,uint32_t address) {
        if (lost) return Flip::Lost;
        if (!registration || !canPresent(board.held)) return Flip::Refused;
        if (generation != board.epoch) return fail();
        if (pending || address == active) return Flip::Refused;
        if (board.held==BootPresent && address==bootIova()) {
            // The firmware framebuffer has not followed the native flips.
            // Keep the current private front scanned until its complete
            // image has been published to GOP. Never recycle it on error.
            const auto pin=enter(Use::Verify,active);
            if (pin!=Enter::Held) return pin==Enter::Busy ? Flip::Refused : fail();
            const bool staged=is(kCtlFlush,0) && planes(active) && current() &&
                owner.prepareBoot(owner.ctx,board.epoch,active);
            if (!leave() || !staged) return fail();
            // A copy can span one or more frame boundaries. Reacquire the
            // domain and sample a fresh beam and both planes below.
        }
        const auto state = enter(Use::Program,address);
        if (state != Enter::Held) return state == Enter::Busy ? Flip::Refused : fail();
        Beam b{};
        const auto status = beam(b);
        uint32_t before = 0;
        const bool observed = status == Status::Ready && b.hz == hz && mode.same(b.timing) &&
            is(kCtlFlush,0) && planes(active) && read(kFrame,before);
        if (!observed || before != b.frame || !current()) {
            const bool valid = leave();
            // A boundary between the timing probe and the final guard is
            // harmless. No stores have happened yet. Keep the old scanout.
            return valid && (status == Status::Unstable || (observed && before != b.frame))
                ? Flip::Refused : fail();
        }
        // No change to stride, mode, blending, CTL layers, or the SMMU.
        // Once either pipe has changed, only a confirmed latch or a stopped
        // fetch can release the backing stores. Never try a blind rollback.
        pending = address;
        // A bus error may arrive after a store has reached the controller.
        // Never write another word or release a possible fetch on failure.
        bool ok = owner.store(owner.ctx,view.mdp+(kLeft+kAddress)/4,address);
        if (ok) ok = current();
        if (ok) {
            ok = owner.store(owner.ctx,view.mdp+(kRight+kAddress)/4,address);
            barrier();
            if (ok && (ok = current())) {
                ok = owner.store(owner.ctx,view.mdp+kCtlFlush/4,kPipes);
                barrier();
                // Never infer success from seeing zero after an ignored
                // write. Even a missed fast latch has to be quarantined.
                ok = ok && is(kCtlFlush,kPipes) && read(kFrame,postFrame);
            }
        }
        if (ok) {
            const uint64_t ns = now(this);
            ok = ns >= b.ns && ns <= UINT64_MAX - kTimeout && ns - b.ns < kTimeout;
            deadline = ns + kTimeout;
        }
        return leave() && ok ? Flip::Pending : fail();
    }

public:
    Provider() = default;
    Provider(const Provider &) = delete;
    Provider &operator=(const Provider &) = delete;

    // Call on the one owner workloop after bindGop. Keep the maps, callback
    // context, power references and all surfaces until detach succeeds.
    // A timing-only session requires read-only MDP and no IOVAs.
    template<class Map,class Task>
    bool acquire(const Binding &b,const Platform &p,Map *mdp,Map *ahb,Map *link,
                 Task kernelTask,MapOptions options) {
        if (registration || b.epoch <= board.epoch || !valid(b) ||
            !(__atomic_load_n(&panel::choice,__ATOMIC_ACQUIRE) & panel::kBound) ||
            !p.ctx || !p.pin || !p.current || !p.unpin || !p.nowNs ||
            (canPresent(b.held) && (!p.fetchStopped || !p.store)) ||
            (b.held==BootPresent && !p.prepareBoot) ||
            ((b.held & FirmwareMode) && !p.load) ||
            !options.inhibitCache || !options.readOnly ||
            (options.cacheMask & options.inhibitCache) != options.inhibitCache ||
            (options.cacheMask & options.readOnly)) return false;
        const auto previous = board.epoch;
        lost = false;
        board = b;
        owner = p;
        bool accepted = false;
        if (enter(Use::Inspect,b.boot.iova) == Enter::Held) {
            const bool flip = canPresent(b.held);
            if (current()) view.mdp = check(mdp,kernelTask,options,kMdp,kMdpBytes,flip || b.directObserver);
            if (view.mdp && current()) view.ahb = check(ahb,kernelTask,options,kAhb,kAhbBytes,false);
            if (view.ahb && current()) view.link = check(link,kernelTask,options,kLink,kLinkBytes,false);
            Beam probe{};
            const bool mapped = view.link &&
                !overlap(view.mdp,kMdpBytes,view.ahb,kAhbBytes) &&
                !overlap(view.mdp,kMdpBytes,view.link,kLinkBytes) &&
                !overlap(view.ahb,kAhbBytes,view.link,kLinkBytes);
            // An edge can bisect the timing sample or the following CTL/VIG
            // inspection. Share one retry under this pin and never reuse the
            // old plane checks. A failed read or layout mismatch is terminal.
            for (unsigned attempt=0; attempt<2; ++attempt) {
                Status result = mapped ? beam(probe) : Status::BadGrant;
                if(result==Status::Ready && flip && !probe.hz) result=Status::RateMismatch;
                if (result==Status::Ready && flip) {
                    uint32_t after=0;
                    if (!is(kCtlFlush,0) || !planes(b.boot.iova) || !read(kFrame,after)) break;
                    if (after!=probe.frame)
                        result = uint32_t(after-probe.frame)==1u ? Status::Unstable : Status::RateMismatch;
                }
                if (!attempt && result==Status::Unstable && current()) continue;
                accepted = result==Status::Ready;
                if (!accepted && owner.probeRejected) owner.probeRejected(owner.ctx,result);
                break;
            }
            hz = probe.hz;
            mode = probe.timing;
            accepted = leave() && accepted;
        }
        if (accepted) registration = dp3::attach(service(),b.display);
        if (!registration) {
            board = {};
            board.epoch = previous;
            owner = {};
            view = {};
            return false;
        }
        active = b.boot.iova;
        return true;
    }
    uint64_t epoch() const { return registration ? board.epoch : 0; }
    uint32_t bootIova() const { return registration ? board.boot.iova : 0; }
    uint32_t slotIova(unsigned idx) const {
        return registration && idx < 3 ? board.slot[idx].iova : 0;
    }
    Measurement sampleForStart() {
        if (!registration || lost) return {Status::NoOwner,0,0,0};
        return dp3::ReadPort(service(),board.display).sample();
    }
    Flip submit(uint64_t generation,uint32_t address,uint32_t pitch) {
        if (lost) return Flip::Lost;
        if (!address || pitch != kPitch ||
            (address != slotIova(0) && address != slotIova(1) && address != slotIova(2)))
            return Flip::Refused;
        return program(generation,address);
    }
    Flip restore(uint64_t generation) {
        if (lost) return Flip::Lost;
        if (!registration || !canPresent(board.held)) return Flip::Refused;
        if (generation != board.epoch) return fail();
        if (pending) return Flip::Refused;
        if (active != bootIova()) return program(generation,bootIova());
        const auto state = enter(Use::Verify,active);
        if (state != Enter::Held) return state == Enter::Busy ? Flip::Refused : fail();
        const bool ok = is(kCtlFlush,0) && planes(active);
        return leave() && ok ? Flip::Latched : fail();
    }
    Flip latch(uint64_t generation,uint32_t address) {
        if (!registration) return Flip::Lost;
        if (lost || generation != board.epoch || !pending || pending != address) return fail();
        const auto state = enter(Use::Verify,address);
        if (state != Enter::Held) return state == Enter::Busy ? Flip::Pending : fail();
        Beam b{};
        const auto status = beam(b);
        uint32_t flush = 0;
        const auto ns = now(this);
        bool ok = ns >= deadline - kTimeout && ns < deadline;
        bool ready = false;
        if (ok && status != Status::Unstable) {
            const uint64_t elapsed = ns - (deadline - kTimeout);
            const uint64_t delta = b.frame - postFrame; // modulo 2^32
            // One tick of phase uncertainty, up to 1 ms bracket skew.
            // Reject implausible jumps or an edge under a frozen clock.
            ok = status == Status::Ready && b.hz == hz && mode.same(b.timing) && (!delta || elapsed) &&
                 delta * panel::kSecond <= panel::kSecond + (elapsed + 1000000ull) * hz &&
                 read(kCtlFlush,flush) && !(flush & ~kPipes);
            if (ok && !flush && b.frame != postFrame) {
                barrier();
                ok = planes(address) && is(kCtlFlush,0);
                uint32_t after = 0;
                if (ok) ok = read(kFrame,after);
                ready = ok && after == b.frame;
            }
        }
        if (!leave() || !ok) return fail();
        if (!ready) return Flip::Pending;
        active = pending;
        pending = 0;
        return Flip::Latched;
    }
    // Workloop-only. Never let a timeout or a missing callback free memory
    // that can still be fetched. The platform must positively prove quiescence.
    bool detach(uint64_t generation) {
        if (!registration || generation != board.epoch) return false;
        if (canPresent(board.held) && (pending || active != bootIova() || lost) &&
            !owner.fetchStopped(owner.ctx,generation)) return false;
        if (!dp3::detach(registration)) return false;
        registration = 0;
        view = {};
        owner = {};
        pending = active = 0;
        lost = false;
        return true;
    }
};
} // namespace yoga::dpu::hamoa
