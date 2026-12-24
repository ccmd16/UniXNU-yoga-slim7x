// SPDX-License-Identifier: MIT
// One copy in the NativeMetal bundle, shared by its ObjC++, PM4 and AIR TUs.
// No processor changes layout under a live resource or mutates a shared cache.
#pragma once

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

namespace yoga_glass {
enum : unsigned {
    Automatic = 0, Sysmem = 1, Gmem = 2, Denied = 16,
    Uncompressed = 4, Tile = 8, Caps = 32, Early = 64, Fine = 128,
    Mesa = 256, Window = 512, Live = Uncompressed | Tile, Launch = Caps | Early | Fine | Mesa,
};
enum Event : unsigned {
    URequested, TRequested, UTRequested, UbwcSkipped, TileCleared, BothHit,
    MesaSelected, MesaEntered,
    CapsSelected = 8, EarlySelected, FineSelected, Tier1Reported,
    FamilySuppressed, EarlyEnabled, FineEmitted, AppDenied,
};
constexpr unsigned launchSeconds = 300;
struct Preference {
    unsigned mode = Automatic;
    time_t stamp = 0;
    ino_t file = 0;
    long nanos = 0;
    bool sameRequest(const Preference &other) const {
        return mode == other.mode && file == other.file && stamp == other.stamp && nanos == other.nanos;
    }
    bool fresh(unsigned seconds) const {
        return uint64_t(std::time(nullptr)) - uint64_t(stamp) < seconds;
    }
};

inline Preference readPreference() {
    const int fd = open("/Library/Preferences/org.unixnu.yoga.ws-route",
                        O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno == EACCES || errno == EPERM || errno == ELOOP) return {Denied};
        return {};
    }
    struct stat info{};
    Preference result{};
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_uid != 0 ||
        (info.st_mode & (S_IWGRP | S_IWOTH))) {
        result.mode = Denied;
    } else {
        char buf[8];
        const ssize_t n = read(fd, buf, sizeof(buf));
        if (n == info.st_size && n > 0) {
            const auto len = size_t(n - (buf[n - 1] == '\n'));
            auto is = [&](const char *s) { return len == std::strlen(s) && !std::memcmp(buf, s, len); };
            if (is("sysmem")) result.mode = Sysmem;
            else if (is("gmem")) result.mode = Gmem;
            else if (is("u")) result.mode = Uncompressed;
            else if (is("t")) result.mode = Tile;
            else if (is("ut")) result.mode = Live;
            else {
                // The w prefix applies only to immutable launch profiles.
                const bool ws = len > 1 && buf[0] == 'w';
                const auto code = [&](const char *s) {
                    return len - ws == std::strlen(s) && !std::memcmp(buf + ws, s, len - ws);
                };
                if (code("b")) result.mode = Caps;
                else if (code("e")) result.mode = Early;
                else if (code("f")) result.mode = Fine;
                else if (code("c")) result.mode = Early | Fine;
                else if (code("bc")) result.mode = Caps | Early | Fine;
                else if (code("m")) result.mode = Mesa;
                else if (code("bcm")) result.mode = Launch;
                if (ws && result.mode) result.mode |= Window;
            }
            result.stamp = info.st_mtime;
            result.file = info.st_ino;
#ifdef __APPLE__
            result.nanos = info.st_mtimespec.tv_nsec;
#else
            result.nanos = info.st_mtim.tv_nsec;
#endif
        }
    }
    close(fd);
    return result;
}

// The existing publisher uses 0x41475900 | milestone. Each event is sent
// at most once per process, outside descriptor packing / allocation.
inline std::atomic<unsigned> observed{0}, sent{0};
inline void mark(Event event) {
    if (!(observed.load(std::memory_order_relaxed) & (1u << event)))
        observed.fetch_or(1u << event, std::memory_order_relaxed);
}
template<class Sender> inline void publish(unsigned port, Sender send) {
    if (!port) return;
    const unsigned bits = observed.load(std::memory_order_relaxed);
    if (bits == sent.load(std::memory_order_relaxed)) return;
    unsigned pending = bits & ~sent.fetch_or(bits, std::memory_order_relaxed);
    for (; pending; pending &= pending - 1u) send(port, 0x50u + __builtin_ctz(pending));
}

// Only the existing X1-85 WindowServer timer calls refresh. The generation
// also changes on two atomic replacements during a single second. Bits 0/1
// record actual conversions of this generation, never of previous requests.
inline std::atomic<uint64_t> session{0};
inline void refresh(const Preference &p) {
    static std::mutex lock;
    static Preference prev;
    static uint32_t generation = 0;
    std::lock_guard<std::mutex> hold(lock);
    if (!(p.mode & Live) || !p.fresh(30)) {
        if (prev.mode) session.store(0, std::memory_order_relaxed);
        prev = {};
        return;
    }
    if (prev.sameRequest(p)) return;
    prev = p;
    session.store((uint64_t(p.stamp) << 32) | (++generation << 4) | p.mode,
                  std::memory_order_relaxed);
    mark(p.mode == Live ? UTRequested : p.mode == Tile ? TRequested : URequested);
}

inline uint64_t active(unsigned flag) {
    uint64_t word = session.load(std::memory_order_relaxed);
    if (!(word & flag) || uint64_t(std::time(nullptr)) - (word >> 32) >= 30) return 0;
    return word & ~3ULL;
}

inline void converted(uint64_t token, unsigned flag) {
    if (!token) return;
    const uint64_t bit = flag >> 2;
    uint64_t word = session.load(std::memory_order_relaxed);
    while ((word & ~3ULL) == token && !(word & bit)) {
        if (session.compare_exchange_weak(word, word | bit, std::memory_order_relaxed)) {
            mark(flag == Tile ? TileCleared : UbwcSkipped);
            if ((token & Live) == Live && ((word | bit) & 3u) == 3u) mark(BothHit);
            break;
        }
    }
}

// Metal families and compiler options are sampled once before the first
// X1-85 MTLDevice is published. Never toggle capabilities on a live device.
inline std::atomic<unsigned> profile{0};
inline Preference select(const char *name) {
    if (!name) return {};
    const bool ws = !std::strcmp(name, "WindowServer");
    if (!ws && std::strcmp(name, "System Settings") && std::strcmp(name, "KeyboardSetupAssistant") &&
        std::strcmp(name, "Calculator") && std::strcmp(name, "TextEdit")) return {};
    const Preference p = readPreference();
    if (p.mode == Denied) mark(AppDenied);
    if (!(p.mode & Launch) || bool(p.mode & Window) != ws || !p.fresh(launchSeconds)) return {};
    if (p.mode & Caps) mark(CapsSelected);
    if (p.mode & Early) mark(EarlySelected);
    if (p.mode & Fine) mark(FineSelected);
    if (p.mode & Mesa) mark(MesaSelected);
    return p; // Keep Window in the AIR cache revision, even for identical options.
}

using Sender = void (*)(unsigned, unsigned);
inline Preference consumedWindow{};
inline void start(const char *name, unsigned port, Sender send) {
    // Device recreation in this process must not consume a later request,
    // reset telemetry or touch the immutable AIR cache namespace.
    static std::once_flag once;
    std::call_once(once, [&] {
        const Preference selected = select(name);
        if (name && !std::strcmp(name, "WindowServer")) {
            consumedWindow = selected;
            send(port, 0x68u); // new WS, clear previous WS startup and pending bits
        }
        profile.store(selected.mode, std::memory_order_release);
        publish(port, send);
    });
}
inline unsigned app() { return profile.load(std::memory_order_acquire); }

// The same file written again is a new request, even within one second.
// A consumed file never re-arms the WindowServer that selected it.
inline unsigned waiting(const Preference &p) {
    if (!(p.mode & Window) || p.sameRequest(consumedWindow) || !p.fresh(launchSeconds)) return 0;
    switch (p.mode & Launch) {
        case Caps:                return 1; // wb
        case Early:               return 2; // we
        case Fine:                return 3; // wf
        case Early | Fine:        return 4; // wc
        case Caps | Early | Fine: return 5; // wbc
        case Mesa:                return 6; // wm
        case Launch:              return 7; // wbcm
        default:                  return 0;
    }
}

// One read per tick. Serialize across Metal devices so an older poll cannot
// overwrite the result from a more recent request. This is timer-only work.
inline unsigned pollWindow(unsigned port, Sender send, unsigned (*poll)()) {
    static std::mutex lock;
    static unsigned reported = 0;
    std::lock_guard<std::mutex> hold(lock);
    const unsigned status = poll();
    const unsigned pending = (status >> 5) & 7u;
    if (port && reported != pending) {
        send(port, 0x60u + pending);
        reported = pending;
    }
    publish(port, send);
    return status & 31u;
}
} // namespace yoga_glass
