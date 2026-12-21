// SPDX-License-Identifier: MIT
// Test the pinned emitter, including a cropped, padded readback. No GPU access.
// Report every IB and its tail, including the continuation after a split.
#define main original_main
#include "pm4_a740_test.cpp"
#undef main

namespace {
using namespace nm::pm4;
constexpr uint32_t yoga = NM_ADRENO_X185_CHIP_ID;

void inspect(const char *label, uint32_t chip, const SegmentedBatch &b, bool target,
             size_t tail = 0) {
    const auto &s = b.segments.front();
    const size_t end = s.word_offset + s.word_count;
    assert(!tail || (end >= tail && end - tail <= 24u));
    size_t last = 0;
    bool ordered = false;
    unsigned stage = 0;
    for (size_t i = s.word_offset; i < end;) {
        const uint32_t h = b.words[i++], type = h >> 28, op = (h >> 16) & 127;
        assert(type == 4 || type == 7);
        const unsigned n = h & (type == 4 ? 127u : 0x3fffu);
        assert(n <= end - i);
        if (type == 7 && op == CP_BLIT) {
            last = i + n;
            stage = 0;
            ordered = false;
        } else if (type == 7 && last && i > tail) {
            if (op == CP_EVENT_WRITE7 && n) {
                const auto ev = b.words[i] & 255u;
                if (ev == CCU_CLEAN_COLOR) stage = 1;
                if (ev == CCU_RESOLVE_CLEAN && stage == 1) stage = 2;
                if (ev == CACHE_FLUSH7 && stage == 2) stage = 3;
                if (ev == CCU_INVALIDATE_COLOR || ev == CCU_INVALIDATE_DEPTH || ev == CACHE_INVALIDATE7)
                    stage = 0;
            }
            if (op == CP_WAIT_MEM_WRITES && stage == 3) stage = 4;
            if (op == CP_WAIT_FOR_IDLE && stage == 4) ordered = true;
        }
        i += n;
    }
    if (target) {
        assert(last && (s.flags & NM_IB_SEG_CONTAINS_BLIT) && (s.flags & NM_IB_SEG_HAS_POST_BARRIER));
    }
    std::printf("%x-%s %d %d ", chip, label, target, ordered);
    for (const auto &seg : b.segments) {
        assert(size_t(seg.word_offset) + seg.word_count <= b.words.size());
        std::printf("%u:%u:%u:%u:%u:%u:%u:%u,", seg.ib_index, seg.word_offset, seg.word_count,
                    seg.bo_ref_start, seg.bo_ref_count, seg.reloc_start, seg.reloc_count, seg.flags);
    }
    std::putchar('/');
    for (auto word : b.words) std::printf("%08x", word);
    std::putchar('/');
    for (auto word : b.ib2_words) std::printf("%08x", word);
    std::putchar('\n');
}

void copy(uint32_t chip, bool read) {
    constexpr uint32_t width = 320, height = 48, pitch = width * 4;
    const std::vector<NmResourceDescriptor> resources{
        make_res(1, NM_RES_BUFFER, 0x1a3000000ULL, 1536 * height, 1),
        make_res(2, NM_RES_TEXTURE_2D, 0x1a3100000ULL, pitch * height, 1,
                 NM_FMT_BGRA8_UNORM, width, height, pitch, NM_LAYOUT_LINEAR),
    };
    NmBufferTextureCopyPayload p{};
    p.buf_va = resources[0].gpu_addr.va;
    p.tex_va = resources[1].gpu_addr.va;
    p.buf_bytes_per_row = 1536;
    p.tex_bytes_per_row = pitch;
    p.tex_size_bytes = pitch * height;
    p.tex_width = width;
    p.tex_height = height;
    p.copy_width = 300;
    p.copy_height = 36;
    p.pixel_format = NM_FMT_BGRA8_UNORM;
    p.tex_layout = NM_LAYOUT_LINEAR;
    std::vector<uint8_t> data(sizeof(p));
    std::memcpy(data.data(), &p, sizeof(p));
    NmCommandRecord cmd{};
    cmd.opcode = read ? NM_CMD_BLIT_COPY_TEXTURE_TO_BUFFER : NM_CMD_BLIT_COPY_BUFFER_TO_TEXTURE;
    cmd.flags = NM_CMD_FLAG_SAFE_SPLIT_POINT;
    cmd.resource_count = 2;
    cmd.payload_bytes = sizeof(p);
    auto batch = build_batch(1, {cmd}, resources, {}, {}, data);
    IbLimits lim{};
    lim.chip_id = chip;
    SegmentedBatch b;
    assert(emit_command_batch(batch.data(), batch.size(), 1, lim, b) == NM_EMIT_OK);
    assert(b.segments.size() == 1);
    inspect(read ? "read" : "write", chip, b, chip == yoga);
}

enum Kind { FlagOnly, Render, Scratch, Final, Split, Prior };
void segment(Kind kind, const char *label) {
    IbLimits lim{};
    lim.chip_id = yoga;
    lim.max_bo_refs_per_ib = 1;
    lim.emit_ib1_preamble = kind != Scratch;
    IbWriter w(lim);
    const uint32_t arg = 0;
    const auto flags = kind == Render ? NM_IB_SEG_CONTAINS_RENDER_PASS : NM_IB_SEG_CONTAINS_BLIT;
    assert(w.ensure_budget(64, 1, 0, flags) == NM_EMIT_OK);
    assert(w.add_bo_ref({1u, 1u, NM_RES_TEXTURE_2D, 0u}) == NM_EMIT_OK);
    assert(w.emit_pkt7(kind == FlagOnly ? CP_NOP : CP_BLIT, &arg, 1) == NM_EMIT_OK);
    if (kind == Prior) assert(w.emit_a740_barrier(true, false, true) == NM_EMIT_OK);
    const size_t tail = w.word_count();
    if (kind == Split) {
        assert(w.ensure_budget(4, 1, 0, NM_IB_SEG_CONTAINS_COMPUTE) == NM_EMIT_OK);
        assert(w.emit_pkt7(CP_NOP, &arg, 1) == NM_EMIT_OK);
    }
    SegmentedBatch b;
    assert(w.finish(b) == NM_EMIT_OK && b.segments.size() == (kind == Split ? 2u : 1u));
    if (kind == Split) assert(!(b.segments.back().flags & NM_IB_SEG_CONTAINS_BLIT));
    inspect(label, yoga, b, kind >= Final, tail);
}
}

int main() {
    for (auto chip : {NM_ADRENO740_CHIP_ID, NM_ADRENO750_CHIP_ID}) {
        copy(chip, true);
        copy(chip, false);
    }
    segment(FlagOnly, "flag");
    segment(Render, "render");
    segment(Scratch, "scratch");
    copy(yoga, true);
    copy(yoga, false);
    segment(Final, "final");
    segment(Split, "split");
    segment(Prior, "prior");
}
