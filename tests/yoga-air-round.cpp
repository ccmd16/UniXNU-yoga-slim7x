// SPDX-License-Identifier: MIT
// Evaluate production AIR lowering with the Mesa constant evaluator.
#include "air_to_nir_internal.hpp"
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string_view>
using namespace nm::air;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); std::abort(); } } while (0)

static bool starts_with(std::string_view s, std::string_view prefix) { return s.starts_with(prefix); }

static unsigned run(uint32_t chip, AirStage stage, std::string_view op, unsigned bits, const float (&v)[4]) {
    const bool round = op.starts_with("air.round.") || op.starts_with("llvm.round.");
    const bool fixed = chip == NM_AIR_CHIP_ADRENO_X185 && stage == AirStage::Fragment && round;
    fd_dev_id id{};
    id.chip_id = UINT64_C(0xffff00000000) | chip;
    ir3_compiler compiler{}, *compiler_ = &compiler;
    compiler.dev_id = &id;
    AirEntryPointMeta entry_{};
    entry_.stage = stage;
    LoweredReflectionMeta meta_{};
    nir_shader_compiler_options opts{};
    auto b_ = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, &opts, "round");
    b_.constant_fold_alu = true;
    nir_const_value items[4]{};
    for (int i = 0; i < 4; ++i)
        items[i] = nir_const_value_for_float(v[i], bits);
    auto *input = nir_build_imm(&b_, 4, bits, items);
    auto a0 = [&] { return input; };
    struct { nir_def *ssa; } out{};
    const auto mode = b_.fp_math_ctrl;
    auto emit = [&] {
#include "round.inc"
        return false;
    };
    CHECK(emit() && b_.fp_math_ctrl == mode && meta_.yoga_round_away == fixed);
    CHECK(out.ssa && out.ssa->num_components == 4 && out.ssa->bit_size == bits);
    CHECK(nir_def_instr(out.ssa)->type == nir_instr_type_load_const);
    auto *result = nir_instr_as_load_const(nir_def_instr(out.ssa));
    unsigned disagreements = 0;
    for (int i = 0; i < 4; ++i) {
        float got = nir_const_value_as_float(result->value[i], bits);
        float expected = fixed ? std::round(v[i]) : std::nearbyint(v[i]);
        CHECK((std::isnan(got) && std::isnan(expected)) ||
              std::bit_cast<unsigned>(got) == std::bit_cast<unsigned>(expected));
        if (std::isfinite(v[i]) && got != std::round(v[i])) ++disagreements;
    }
    ralloc_free(b_.shader);
    return disagreements;
}

int main() {
    constexpr auto x1 = NM_AIR_CHIP_ADRENO_X185;
    constexpr auto fs = AirStage::Fragment;
    for (unsigned bits : {16u, 32u}) {
        const float center[] = {0.5f, 1.5f, 2.5f, 3.5f};
        for (auto chip : {x1, NM_AIR_CHIP_ADRENO_740, NM_AIR_CHIP_ADRENO_750}) {
            for (auto stage : {fs, AirStage::Compute, AirStage::Vertex}) {
                CHECK(run(chip, stage, "air.round.", bits, center) == (chip == x1 && stage == fs ? 0 : 2));
                for (auto name : {"air.rint.", "llvm.rint.", "llvm.roundeven."})
                    CHECK(run(chip, stage, name, bits, center) == 2);
            }
        }
        const float negative[] = {-0.5f, -1.5f, -2.5f, -3.5f};
        run(x1, fs, "llvm.round.", bits, negative);
        run(x1, fs, "air.round.", bits, {0.0f, -0.0f, -0.25f, 0.25f});
        run(x1, fs, "air.round.", bits, {-INFINITY, INFINITY, NAN, -NAN});
    }
    for (unsigned base = 0; base < 65536; base += 4) {
        float v[4];
        for (unsigned i = 0; i < 4; ++i)
            v[i] = std::bit_cast<_Float16>(static_cast<uint16_t>(base + i));
        run(x1, fs, "air.round.v4f16", 16, v);
    }
    for (int p = -2944; p <= 2944; ++p) {
        float x = p + 0.5f;
        run(x1, fs, "air.round.v4f32", 32, {std::nextafter(x, -INFINITY), x, std::nextafter(x, INFINITY), float(p)});
    }
    float max = std::numeric_limits<float>::max();
    run(x1, fs, "air.round.v4f32", 32, {max, -max, 8388609.f, -8388609.f});
    std::puts("PASS Mesa NIR MSL round, all 65536 half encodings, 5889 float ties and neighbors, rint/chip/stage controls");
}
