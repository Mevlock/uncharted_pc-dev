// SPDX-FileCopyrightText: Copyright 2026 gow3_pc
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <unordered_set>
#include <vector>

#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/program.h"

namespace Shader::Optimization {

// bbport: softer sun shadow edges (BB_SUN_SHADOW_EDGES=normal|soft; the option "Sun shadow edges";
// sharp, the games' own, is the default and changes nothing).
//
// The sun's shadows are resolved by one full-screen pixel shader, f614041e in Uncharted 1, 2 and 3
// (versions 1.02; the renderer's "weighted filter", its shader number 0x44; 1.00 does not have this
// shader). Per pixel it picks the cascade, and filters the shadow map with four compare-gathers at
// the texel offsets (-1,-1), (-1,1), (1,-1), (1,1): 4 x 4 compares, added up as the nine bilinear
// samples of a 3 x 3 block, times 1/9. Within the fade distance after a cascade's start it does the
// same in the cascade before and blends the two. The filter's width is fixed in texels, so the
// edges get half as wide with shadow maps of twice the size ("Sun shadows: High").
//
// The pass keeps the shader as it is and replaces only the two filter sums, each by the same filter
// over a wider block: the bilinear samples of 5 x 5 (nine gathers, 6 x 6 compares) or 7 x 7 (sixteen
// gathers, 8 x 8 compares). In one direction, with f the fraction of the sample point between two
// texel centres, the texels -R .. R+1 around it weigh (1 - f), 1, ..., 1, f (R = 1: the game's own
// weights), and the sum is divided by (2R + 1)^2. The cascade choice, the bias and the fade between
// cascades are the game's code, untouched. The shader's first gather is the pattern: anything else
// (another shader under this hash, a translation that looks different) is left alone and logged.
//
//   normal: 5 x 5 when the shadow maps are 4096 (BB_SUN_SHADOWS=high|high+|4096): about the edge
//           width the PS4 has (5 texels of half the size against its 3); the game's own otherwise
//   soft:   7 x 7: a little wider than the PS4's edges at 4096, more than twice as wide at 2048
//
// The translated shader's cache name gets the block size (vk_pipeline_serialization.cpp BinaryName):
// a binary of another setting is never taken, the rest of the cache stays.
constexpr u64 SunShadowResolve = 0xf614041e;

u32 SunShadowEdges(u64 pgm_hash) {
    static const u32 radius = [] {
        const char* edges = std::getenv("BB_SUN_SHADOW_EDGES");
        if (!edges) {
            return 1u;
        }
        if (!std::strcmp(edges, "soft")) {
            return 3u;
        }
        if (std::strcmp(edges, "normal")) {
            return 1u;
        }
        const char* size = std::getenv("BB_SUN_SHADOWS");
        const bool large = size && (!std::strcmp(size, "high") || !std::strcmp(size, "high+") ||
                                    !std::strcmp(size, "4096"));
        return large ? 2u : 1u;
    }();
    return pgm_hash == SunShadowResolve && radius > 1 ? 2 * radius + 1 : 0;
}

namespace {

struct Filter {
    std::vector<IR::Inst*> gathers; ///< the four gathers of one cascade's lookup
    IR::Inst* scale{};              ///< sum * 1/9
};

bool IsNinth(const IR::Value& value) {
    return value.IsImmediate() && value.Type() == IR::Type::F32 &&
           std::fabs(value.F32() - 1.0f / 9.0f) < 1e-6f;
}

/// The offset of a gather: both numbers +-1 (bit 0: x = 1, bit 1: y = 1), or -1.
int Corner(const IR::Value& offset) {
    if (offset.IsImmediate() || offset.IsEmpty()) {
        return -1;
    }
    const IR::Inst* const inst = offset.Inst();
    if (inst->GetOpcode() != IR::Opcode::CompositeConstructU32x2 || !inst->AreAllArgsImmediates()) {
        return -1;
    }
    const s32 x = static_cast<s32>(inst->Arg(0).U32());
    const s32 y = static_cast<s32>(inst->Arg(1).U32());
    if ((x != 1 && x != -1) || (y != 1 && y != -1)) {
        return -1;
    }
    return (x == 1 ? 1 : 0) | (y == 1 ? 2 : 0);
}

/// The same point and compare value, number by number (for the log: the wider filter takes the first
/// gather's).
bool SamePoint(const IR::Inst* a, const IR::Inst* b) {
    const IR::Inst* const pa = a->Arg(1).Inst();
    const IR::Inst* const pb = b->Arg(1).Inst();
    return a->Arg(3) == b->Arg(3) && pa->Arg(0) == pb->Arg(0) && pa->Arg(1) == pb->Arg(1) &&
           pa->Arg(2) == pb->Arg(2);
}

/// Whether `value` is computed from one of `gathers`.
bool DependsOn(const IR::Value& value, const std::vector<IR::Inst*>& gathers,
               std::unordered_set<const IR::Inst*>& seen) {
    if (value.IsImmediate() || value.IsEmpty()) {
        return false;
    }
    IR::Inst* const inst = value.Inst();
    for (IR::Inst* const gather : gathers) {
        if (inst == gather) {
            return true;
        }
    }
    if (inst->GetOpcode() == IR::Opcode::Phi || !seen.insert(inst).second) {
        return false;
    }
    for (size_t i = 0; i < inst->NumArgs(); ++i) {
        if (DependsOn(inst->Arg(i), gathers, seen)) {
            return true;
        }
    }
    return false;
}

using Weight = std::optional<IR::F32>; ///< none: 1

IR::F32 Times(IR::IREmitter& ir, const IR::F32& value, const Weight& weight) {
    return weight ? IR::F32{ir.FPMul(value, *weight)} : value;
}

/// The wider filter in place of `filter.scale`'s result.
void Widen(const Filter& filter, s32 radius) {
    IR::Inst* const first = filter.gathers.front();
    const IR::Value handle = first->Arg(0);
    const IR::Value coords = first->Arg(1);
    const IR::F32 dref{first->Arg(3)};
    const auto info = first->Flags<IR::TextureInstInfo>();
    const IR::Inst* const point = coords.Inst();
    IR::IREmitter ir{*filter.scale->GetParent(),
                     IR::Block::InstructionList::s_iterator_to(*filter.scale)};
    const IR::Value size = ir.ImageQueryDimension(handle, ir.Imm32(0u), ir.Imm1(false), info);
    Weight low[2], high[2]; // of the first and the last texel, x and y
    for (u32 axis = 0; axis < 2; ++axis) {
        const IR::F32 texels{ir.ConvertUToF(32, 32, IR::U32{ir.CompositeExtract(size, axis)})};
        const IR::F32 at{ir.FPAdd(ir.FPMul(IR::F32{point->Arg(axis)}, texels), ir.Imm32(0.5f))};
        const IR::F32 fraction{ir.FPFract(at)};
        high[axis] = fraction;
        low[axis] = IR::F32{ir.FPSub(ir.Imm32(1.0f), fraction)};
    }
    const auto weight = [&](u32 axis, s32 texel) -> Weight {
        return texel == -radius ? low[axis] : texel == radius + 1 ? high[axis] : Weight{};
    };
    IR::F32 sum{};
    for (s32 y = -radius; y <= radius; y += 2) {
        for (s32 x = -radius; x <= radius; x += 2) {
            const IR::Value offset = ir.CompositeConstruct(ir.Imm32(x), ir.Imm32(y));
            const IR::Value texels = ir.ImageGatherDref(handle, coords, offset, dref, info);
            // A gather's four results: (0,1), (1,1), (1,0), (0,0) from its offset.
            const IR::F32 t01{ir.CompositeExtract(texels, 0)}, t11{ir.CompositeExtract(texels, 1)};
            const IR::F32 t10{ir.CompositeExtract(texels, 2)}, t00{ir.CompositeExtract(texels, 3)};
            const IR::F32 upper{ir.FPAdd(Times(ir, t00, weight(0, x)), Times(ir, t10, weight(0, x + 1)))};
            const IR::F32 lower{ir.FPAdd(Times(ir, t01, weight(0, x)), Times(ir, t11, weight(0, x + 1)))};
            const IR::F32 block{
                ir.FPAdd(Times(ir, upper, weight(1, y)), Times(ir, lower, weight(1, y + 1)))};
            sum = sum.IsEmpty() ? block : IR::F32{ir.FPAdd(sum, block)};
        }
    }
    const f32 samples = static_cast<f32>((2 * radius + 1) * (2 * radius + 1));
    filter.scale->ReplaceUsesWith(IR::F32{ir.FPMul(sum, ir.Imm32(1.0f / samples))});
}

} // Anonymous namespace

void SunShadowEdgesPass(IR::Program& program) {
    const u32 block = SunShadowEdges(program.info.pgm_hash);
    if (block == 0) {
        return;
    }
    // The lookups: four gathers of one point with the four corner offsets, in the order they come.
    std::vector<Filter> filters;
    std::vector<IR::Inst*> scales;
    u32 gathers = 0;
    for (IR::Block* const bb : program.blocks) {
        for (IR::Inst& inst : bb->Instructions()) {
            if (inst.GetOpcode() == IR::Opcode::FPMul32 &&
                (IsNinth(inst.Arg(0)) != IsNinth(inst.Arg(1)))) {
                scales.push_back(&inst);
            }
            if (inst.GetOpcode() != IR::Opcode::ImageGatherDref) {
                continue;
            }
            ++gathers;
            if (Corner(inst.Arg(2)) < 0 || inst.Arg(1).IsImmediate() ||
                inst.Arg(1).Inst()->GetOpcode() != IR::Opcode::CompositeConstructF32x3) {
                continue;
            }
            // Four gathers of one image in a row are one lookup (its four corners are checked below).
            // Every gather has its own (u, v, layer) vector, so the vectors are no way to tell.
            if (filters.empty() || filters.back().gathers.size() == 4 ||
                !(filters.back().gathers.front()->Arg(0) == inst.Arg(0))) {
                filters.emplace_back();
            }
            Filter* const into = &filters.back();
            into->gathers.push_back(&inst);
        }
    }
    bool known = !filters.empty() && filters.size() <= 2 && gathers == 4 * filters.size() &&
                 scales.size() == filters.size();
    for (Filter& filter : filters) {
        u32 corners = 0;
        for (const IR::Inst* const gather : filter.gathers) {
            corners |= 1u << Corner(gather->Arg(2));
        }
        known = known && filter.gathers.size() == 4 && corners == 0xf;
        for (const IR::Inst* const gather : filter.gathers) {
            known = known && SamePoint(filter.gathers.front(), gather);
        }
        for (IR::Inst* const scale : scales) {
            std::unordered_set<const IR::Inst*> seen;
            if (known &&
                DependsOn(scale->Arg(IsNinth(scale->Arg(0)) ? 1 : 0), filter.gathers, seen)) {
                known = !filter.scale; // one sum per lookup
                filter.scale = scale;
            }
        }
        known = known && filter.scale;
    }
    if (known && filters.size() == 2 && filters[0].scale == filters[1].scale) {
        known = false;
    }
    static u32 reports = 0;
    if (!known) {
        if (reports++ < 4) {
            std::printf("GPU: sun shadow shader %#llx is not the filter the wider edges are made for "
                        "(%u gathers, %zu lookups, %zu sums): the game's own stays\n",
                        static_cast<unsigned long long>(program.info.pgm_hash), gathers, filters.size(),
                        scales.size());
            // What was found, lookup by lookup: the gathers' corners (x + 2y) and whether a sum is theirs.
            for (size_t i = 0; i < filters.size() && i < 8; ++i) {
                std::printf("GPU:   lookup %zu: %zu gathers, corners", i, filters[i].gathers.size());
                for (const IR::Inst* const gather : filters[i].gathers) {
                    std::printf(" %d", Corner(gather->Arg(2)));
                }
                bool same = true;
                for (const IR::Inst* const gather : filters[i].gathers) {
                    same = same && SamePoint(filters[i].gathers.front(), gather);
                }
                std::printf(", one point %s, sum %s\n", same ? "yes" : "no",
                            filters[i].scale ? "found" : "none");
            }
            std::fflush(stdout);
        }
        return;
    }
    for (const Filter& filter : filters) {
        Widen(filter, static_cast<s32>(block / 2));
    }
    if (reports++ < 4) {
        std::printf("GPU: sun shadow shader %#llx: filter %u x %u instead of 3 x 3 in %zu lookup(s) "
                    "(BB_SUN_SHADOW_EDGES)\n",
                    static_cast<unsigned long long>(program.info.pgm_hash), block, block, filters.size());
        std::fflush(stdout);
    }
}

} // namespace Shader::Optimization
