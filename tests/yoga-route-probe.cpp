// SPDX-License-Identifier: MIT
// Run on the host only. The fixture uses NativeMetal's batch builder helpers.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include "native_metal/command_batch.h"
#include "pm4_a740/ib_writer.hpp"
#include "pm4_a740/pm4_a740_cabi.h"
#include "batch.inc"

extern "C" unsigned yoga_poll_ws_route(void);
unsigned probeOwner = getuid();
long probeClock;

static void writeMode(const char *name, unsigned permissions = 0644) {
    auto *file = fopen("mode", "wb");
    assert(file);
    assert(fputs(name, file) >= 0 && fclose(file) == 0);
    assert(chmod("mode", permissions) == 0);
    struct stat st{};
    assert(stat("mode", &st) == 0);
    probeClock = st.st_mtime;
}

enum { Sysmem = 1, Gmem = 2, EmittedS = 4, EmittedG = 8, Denied = 16 };

static std::vector<uint32_t> draw(uint32_t chip, bool full = false, bool sys = false,
                                  bool ordered = false, unsigned samples = 1, bool barrier = false) {
    const uint64_t gen = 22;
    const uint32_t w = full ? 2944 : 128, h = full ? 1840 : 128, pitch = w * 4 * samples;
    std::vector<NmResourceDescriptor> resources = {
        make_res(1, NM_RES_SHADER_BINARY, 0x109100000ULL, 4096, gen),
        make_res(2, NM_RES_SHADER_BINARY, 0x109110000ULL, 4096, gen),
        make_res(3, NM_RES_TEXTURE_2D, 0x109200000ULL, pitch*h, gen, NM_FMT_BGRA8_UNORM, w, h, pitch),
    };
    NmRenderPassBeginPayload rp{};
    rp.render_mode = sys ? NM_RENDER_MODE_SYSMEM : NM_RENDER_MODE_GMEM;
    rp.color_count = 1;
    auto &a = rp.colors[0];
    a.sample_count = rp.sample_count = samples;
    a.width = rp.render_width = w;
    a.height = rp.render_height = h;
    a.va = resources.back().gpu_addr.va;
    a.size_bytes = a.array_pitch_bytes = pitch * h;
    a.stride_bytes = pitch;
    a.pixel_format = NM_FMT_BGRA8_UNORM;
    a.layout = NM_LAYOUT_LINEAR;
    a.load_action = samples == 1 ? NM_LOAD_ACTION_LOAD : NM_LOAD_ACTION_CLEAR;
    a.store_action = NM_STORE_ACTION_STORE;
    NmRenderPipelinePayload pipe{};
    pipe.vs_va = resources[0].gpu_addr.va;
    pipe.fs_va = resources[1].gpu_addr.va;
    pipe.vs_constlen_vec4s = 8;
    pipe.fs_constlen_vec4s = 4;
    pipe.vs_instrlen = pipe.fs_instrlen = pipe.vs_full_regs = pipe.fs_full_regs = 2;
    pipe.vpc_stride = 4;
    pipe.psize_loc = 255;
    pipe.ps_ij_persp_pixel_regid = 0xfc;
    pipe.sample_count = samples;
    pipe.mrt0_format = a.pixel_format;
    pipe.color_write_mask = 15;
    // Single-tile clipped fetch vs high-tile full display with no fetch.
    if (!full && samples == 1) pipe.fs_flags = 1u << 8;
    NmViewportScissorPayload vp{};
    vp.width = w;
    vp.height = h;
    vp.zfar = 1;
    vp.scissor_x = 8;
    vp.scissor_w = w - 16;
    vp.scissor_h = h;
    vp.viewport_count = 1;

    std::vector<uint8_t> payload;
    std::vector<NmCommandRecord> cmds;
    auto add = [&](unsigned kind, const void *data = nullptr, unsigned length = 0) -> NmCommandRecord & {
        NmCommandRecord &cmd = cmds.emplace_back();
        cmd.opcode = kind;
        cmd.pass_id = 1;
        cmd.flags = NM_CMD_FLAG_IN_UNSPLITTABLE_PASS;
        if (length) {
            while (payload.size() % 8) payload.push_back(0);
            cmd.payload_offset = payload.size();
            cmd.payload_bytes = length;
            payload.resize(payload.size() + length);
            std::memcpy(payload.data() + cmd.payload_offset, data, length);
        }
        return cmd;
    };
    auto &begin = add(NM_CMD_BEGIN_PASS, &rp, sizeof(rp));
    begin.resource_start = 2;
    begin.resource_count = begin.inline_args[0] = begin.inline_args[1] = 1;
    if (ordered) begin.inline_args[2] = NM_BEGIN_PASS_FLAG_RASTER_ORDER_FEEDBACK;
    add(NM_CMD_BIND_RENDER_PIPELINE, &pipe, sizeof(pipe)).resource_count = 2;
    if (!full) add(NM_CMD_SET_VIEWPORT_SCISSOR, &vp, sizeof(vp));
    if (pipe.fs_flags || barrier) {
        auto &bar = add(NM_CMD_BARRIER);
        bar.flags |= NM_CMD_FLAG_REQUIRES_CACHE_FLUSH | NM_CMD_FLAG_REQUIRES_CACHE_INVALIDATE;
        bar.inline_args[0] = !barrier;
    }
    auto &dr = add(NM_CMD_DRAW_PRIMITIVES);
    dr.inline_args[0] = NM_PRIM_TRIANGLE_LIST;
    dr.inline_args[1] = 3ULL << 32;
    dr.inline_args[2] = 1;
    auto &end = add(NM_CMD_END_PASS);
    end.flags = NM_CMD_FLAG_SAFE_SPLIT_POINT;
    end.inline_args[0] = 1;
    auto batch = build_batch(gen, cmds, resources, {}, {}, payload);
    NmPm4EmitConfig cfg{65536, 128, 128, 16, chip, 0};
    NmPm4SegmentedResult result{};
    assert(nm_pm4_a740_emit_batch(batch.data(), batch.size(), gen, &cfg, &result) == NM_EMIT_OK);
    assert(result.word_count && result.segment_count == 1);
    std::vector<uint32_t> words(result.words, result.words + result.word_count);
    nm_pm4_a740_result_free(&result);
    return words;
}

int main() {
    constexpr auto chip = NM_ADRENO_X185_CHIP_ID;
    assert(!yoga_poll_ws_route());
    const auto clipped = draw(chip), full = draw(chip, true);
    const auto general = draw(chip, true, false, false, 1, true);
    const auto fromPlanner = draw(chip, false, true);
    const auto ordered = draw(chip, false, false, true), msaa = draw(chip, false, false, false, 4);
    const auto a740 = draw(NM_ADRENO740_CHIP_ID), a750 = draw(NM_ADRENO750_CHIP_ID);
    assert(clipped != fromPlanner);
    for (auto text : {"", "sysmem2", "gmem\ngmem\n", "gmem ", "00", "auto\n"}) {
        writeMode(text);
        assert(!yoga_poll_ws_route());
    }
    writeMode("sysmem", 0664);
    assert(yoga_poll_ws_route() == Denied);
    writeMode("sysmem");
    ++probeOwner;
    assert(yoga_poll_ws_route() == Denied);
    --probeOwner;
    assert(rename("mode", "saved") == 0 && symlink("saved", "mode") == 0);
    assert(yoga_poll_ws_route() == Denied);
    assert(unlink("mode") == 0 && mkfifo("mode", 0600) == 0);
    assert(yoga_poll_ws_route() == Denied);
    assert(unlink("mode") == 0);

    writeMode("sysmem\n");
    assert(yoga_poll_ws_route() == Sysmem);
    assert(draw(NM_ADRENO740_CHIP_ID) == a740 && draw(NM_ADRENO750_CHIP_ID) == a750);
    assert(draw(chip, false, false, true) == ordered);
    assert(draw(chip, false, false, false, 4) == msaa);
    assert(yoga_poll_ws_route() == Sysmem);
    assert(draw(chip) == fromPlanner);
    assert(yoga_poll_ws_route() == (Sysmem | EmittedS));
    probeClock += 29;
    assert(draw(chip) == fromPlanner);
    ++probeClock;
    assert(draw(chip) == clipped);
    assert(yoga_poll_ws_route() == EmittedS);
    assert(!yoga_poll_ws_route());
    writeMode("gmem");
    assert(yoga_poll_ws_route() == Gmem);
    assert(draw(chip, false, true) == fromPlanner);
    assert(draw(chip, true, false, false, 1, true) == general);
    assert(yoga_poll_ws_route() == Gmem);
    assert(draw(chip) == clipped);
    assert(yoga_poll_ws_route() == (Gmem | EmittedG));
    assert(draw(chip, true) != full);
    assert(yoga_poll_ws_route() == (Gmem | EmittedG));
    assert(unlink("mode") == 0 && !yoga_poll_ws_route());
    assert(draw(chip) == clipped && draw(chip, true) == full);
    puts("PASS PM4 WS route A/B, 30 s expiry, explicit SYSMEM, general barriers, scissor/FB fetch, 2944x1840, MSAA, ordered feedback, A740/750 and ownership");
}
