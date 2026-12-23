# SPDX-License-Identifier: MIT
"""Temporary WindowServer comparison of two legal single-sample PM4 routes."""
from pathlib import Path

# sqlsec c0d3d987 v59 uses a file to select both routing and sync policy.
# Isolate the route here. Keep native CLEAR, flushes, blend and shaders intact.
PROBE = r'''
#include <cerrno>
#include <ctime>
#include <fcntl.h>
#include <sys/stat.h>

namespace yoga_route {
enum : unsigned { Auto = 0, Sysmem = 1, Gmem = 2, Denied = 16 };
static std::atomic<uint64_t> request{0};
static std::atomic<unsigned> emitted{0};

static unsigned active(uint64_t token) {
    // One timestamp per *active batch*. A suspended timer cannot keep
    // the preference alive, even on the first frame after a long pause.
    if (!token) return Auto;
    const uint64_t age = uint64_t(std::time(nullptr)) - (token >> 2);
    return age < 30 ? unsigned(token & 3u) : Auto;
}

static unsigned refresh() {
    // The board profile protects /Library/GPUBundles. Read a root-owned
    // data file instead. Never follow a link or block on a pipe.
    const int fd = open("/Library/Preferences/org.unixnu.yoga.ws-route",
                        O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    unsigned mode = Auto;
    struct stat info{};
    if (fd < 0) {
        if (errno == EACCES || errno == EPERM || errno == ELOOP) mode = Denied;
    } else {
        if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_uid != 0 ||
            (info.st_mode & (S_IWGRP | S_IWOTH))) {
            mode = Denied;
        } else {
            char buf[8];
            const ssize_t n = read(fd, buf, sizeof(buf));
            if (n == info.st_size && n > 0) {
                const ssize_t len = n - (buf[n - 1] == '\n');
                if (len == 6 && !std::memcmp(buf, "sysmem", 6)) mode = Sysmem;
                if (len == 4 && !std::memcmp(buf, "gmem", 4)) mode = Gmem;
            }
        }
        close(fd);
    }
    const uint64_t token = mode == Sysmem || mode == Gmem
        ? (uint64_t(info.st_mtime) << 2) | mode : 0;
    const unsigned live = active(token);
    request.store(live ? token : 0, std::memory_order_relaxed);
    return mode == Denied ? Denied : live;
}
} // namespace yoga_route

extern "C" unsigned yoga_poll_ws_route(void) {
    const auto current = yoga_route::refresh();
    return current | (yoga_route::emitted.exchange(0u, std::memory_order_relaxed) << 2);
}
'''

TIMER = r'''#if TARGET_OS_OSX && !defined(NM_V2_HOST_TEST)
        const char *process = getprogname();
        if (_devInfo.chip_id == NM_ADRENO_X185_CHIP_ID && process && !strcmp(process, "WindowServer")) {
            _yogaRouteTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, _ioSurfaceMaintQueue);
            if (_yogaRouteTimer) {
                __weak NMV2DeviceState *owner = self;
                dispatch_source_set_event_handler(_yogaRouteTimer, ^{
                    NMV2DeviceState *device = owner;
                    if (!device) return;
                    const unsigned status = yoga_poll_ws_route();
                    if (status & 16u) yoga_ws_once(device->_acceleratorPort, 39u);
                    for (unsigned i = 0; i < 4; ++i)
                        if (status & (1u << i)) yoga_ws_once(device->_acceleratorPort, 58u + i);
                });
                dispatch_source_set_timer(_yogaRouteTimer, DISPATCH_TIME_NOW, NSEC_PER_SEC, NSEC_PER_SEC / 10);
                dispatch_resume(_yogaRouteTimer);
            }
        }
#endif
'''

# The planner can downgrade self-feedback, unsafe resolves and unapproved
# imports before PM4 sees them. Never promote such passes back to GMEM.
CHOICE = '''                    const unsigned yogaPass = yogaRoute && rp.render_mode == NM_RENDER_MODE_GMEM &&
                        rp.sample_count <= 1u && !raster_order_feedback && can_fallback_to_sysmem(rp)
                        ? yogaRoute : yoga_route::Auto;
                    const bool yogaGmem = yogaPass == yoga_route::Gmem;
                    const bool preferGmem1x = basePreferGmem1x || yogaGmem;
                    if (yogaPass == yoga_route::Sysmem) rp.render_mode = NM_RENDER_MODE_SYSMEM;
'''


def edit(path, replacements):
    text = original = path.read_text()
    for before, after in replacements:
        if text.count(after) == 1:
            continue
        if text.count(before) != 1:
            raise ValueError(f"Review changed {path.name} near {before[:60]}")
        text = text.replace(before, after)
    if text != original:
        path.write_bytes(text.encode())


def patch(nm: Path):
    emitter = nm / 'cpp/pm4-a740/src/emitter.cpp'
    objc = nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm'
    decl = '    dispatch_source_t _ioSurfaceSweepTimer;'
    timer = '        _ioSurfaceSweepTimer = dispatch_source_create('
    cancel = '            if (_ioSurfaceSweepTimer) {'
    edit(objc, [
        ('@implementation NMV2DeviceState\n',
         'extern "C" unsigned yoga_poll_ws_route(void);\n\n@implementation NMV2DeviceState\n'),
        (decl, decl + '\n    dispatch_source_t _yogaRouteTimer;'),
        (timer, TIMER + timer),
        (cancel, '''            if (_yogaRouteTimer) {
                dispatch_source_cancel(_yogaRouteTimer);
                _yogaRouteTimer = nil;
            }
''' + cancel),
    ])
    header = '#include <vector>\n'
    init = '    uint64_t batch_sysmem_emitted = 0ULL;'
    default = '                    const bool preferGmem1x = limits.prefer_gmem_1x || envPreferGmemTiled1x;'
    after_plan = '''                    if (rp.render_mode == NM_RENDER_MODE_GMEM) {
                        if (gmem_end_ci == hdr.command_count)'''
    finish = '        if (batch_a740_high_tile_demoted > 0ULL) {'
    edit(emitter, [
        (header, header + PROBE),
        (init, init + '''
    const unsigned yogaRoute = limits.chip_id == NM_ADRENO_X185_CHIP_ID
        ? yoga_route::active(yoga_route::request.load(std::memory_order_relaxed)) : yoga_route::Auto;
    unsigned yogaEmitted = 0;'''),
        (default, default.replace('preferGmem1x', 'basePreferGmem1x')),
        (after_plan, CHOICE + after_plan),
        # Bypass only cost heuristics, preserving the planner, general
        # barriers, UAV side effects, framebuffer support and IB limits.
        ('if (!pre_vsc_fb_guard_disabled() &&', 'if (!yogaGmem && !pre_vsc_fb_guard_disabled() &&'),
        ('base_high_tile_demote || a740_high_tile_color_demote || a740_linear_mrt_ls_demote;',
         '!yogaGmem && (base_high_tile_demote || a740_high_tile_color_demote || a740_linear_mrt_ls_demote);'),
        ('                            batch_gmem_emitted += 1ULL;', '''                            batch_gmem_emitted += 1ULL;
                            if (yogaGmem) yogaEmitted |= yoga_route::Gmem;'''),
        ('                    batch_sysmem_emitted += 1ULL;', '''                    batch_sysmem_emitted += 1ULL;
                    if (yogaPass == yoga_route::Sysmem) yogaEmitted |= yoga_route::Sysmem;'''),
        (finish, '''        if (yogaEmitted) yoga_route::emitted.fetch_or(yogaEmitted, std::memory_order_relaxed);
''' + finish),
    ])
