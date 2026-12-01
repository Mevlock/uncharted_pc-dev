// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdlib>

#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/passes/resource_pass.h"
#include "shader_recompiler/ir/program.h"

namespace Shader {
struct Profile;
void InjectClipDistanceAttributes(IR::Program& program, RuntimeInfo& runtime_info);

/// bbport: SharedMemoryBarrierPass also covers workgroups larger than one 64-lane wave.
/// BB_WAVE_LDS_BARRIERS=0: only workgroups of exactly one wave, as before (part of the shader
/// cache version, so a change rebuilds the cache).
inline bool WaveLdsBarriers() {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_WAVE_LDS_BARRIERS");
        return !(env && env[0] == '0');
    }();
    return enabled;
}
} // namespace Shader

namespace Shader::Optimization {

void SsaRewritePass(IR::Program& program);
/// bbport (exact variant key): replaces a vertex shader's v1/v2 placeholders (instance ID over a
/// step rate) after the SSA rewrite and records which of them the program reads.
void LowerInstanceStepRatePass(IR::Program& program, const RuntimeInfo& runtime_info);
void SsaRepairPass(IR::Program& program);
void PhiSimplificationPass(IR::Program& program);
void InverseBallotEliminationPass(IR::Program& program);
void SharedMemoryBoundsPass(IR::Program& program, const RuntimeInfo& runtime_info,
                            const Profile& profile);
void LowerWave64BallotPass(IR::Program& program, const RuntimeInfo& runtime_info,
                           const Profile& profile);
void LowerHardwareIntrinsics(IR::Program& program);
void LowerPhisToRegsPass(IR::Program& program);
void DeadCodeEliminationPass(IR::Program& program);
/// bbport: exact integers from interpolated float varyings on GPUs without manual interpolation.
void InterpolatedIntegerPass(IR::Program& program);
void ConstantPropagationPass(IR::BlockList& program);
void FlattenExtendedUserdataPass(IR::Program& program);
void ReadLaneEliminationPass(IR::Program& program);
ResourceDiscoveryList ResourceDiscoverPass(IR::Program& program, const Profile& profile);
void ResourcePatchingPass(Shader::Info& info, const ResourceDiscoveryList& sharp_usages,
                          const Profile& profile);
void CollectShaderInfoPass(IR::Program& program, const Profile& profile);
void LowerBufferFormatToRaw(IR::Program& program);
void LowerUserClipPlanes(IR::Program& program, const RuntimeInfo& runtime_info);
void LowerFp64ToFp32(IR::Program& program);
void RingAccessElimination(const IR::Program& program, const RuntimeInfo& runtime_info);
void TessellationPreprocess(IR::Program& program, RuntimeInfo& runtime_info);
void HullShaderTransform(IR::Program& program, const RuntimeInfo& runtime_info);
void DomainShaderTransform(const IR::Program& program, const RuntimeInfo& runtime_info);
void SharedMemoryBarrierPass(IR::Program& program, const RuntimeInfo& runtime_info,
                             const Profile& profile);
/// bbport diagnosis, BB_BARRIER_CHECK=1: logs shaders with barriers in divergent control flow.
void BarrierDivergenceCheck(const IR::Program& program);
void SharedMemorySimplifyPass(IR::Program& program, const Profile& profile);
void SharedMemoryToStoragePass(IR::Program& program, const RuntimeInfo& runtime_info,
                               const Profile& profile);
/// bbport: clamps the per-vertex loop bound of the effect/crowd skinning shaders
/// (effect_loop_clamp_pass.cpp); EffectLoopClamp tells whether a shader gets it (cache names).
void EffectLoopClampPass(IR::Program& program);
bool EffectLoopClamp(u64 pgm_hash);
/// bbport: wider sun shadow edges (sun_shadow_edges_pass.cpp, BB_SUN_SHADOW_EDGES): the filter of the
/// sun shadow resolve shader over 5 x 5 or 7 x 7 bilinear samples instead of 3 x 3. SunShadowEdges
/// gives the block size a shader gets (5 or 7; 0: untouched), also for its cache name.
void SunShadowEdgesPass(IR::Program& program);
u32 SunShadowEdges(u64 pgm_hash);
/// Part of the cache name of the shaders the pass changes: one more with every change to what it emits.
inline constexpr u32 SunShadowEdgesVersion = 2;

} // namespace Shader::Optimization
