// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include "common/types.h"
#include "shader_recompiler/frontend/tessellation.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/regs_shader.h"
#include "video_core/amdgpu/regs_vertex.h"

namespace Shader {

enum class HwStage : u32 {
    Fragment,
    Vertex,
    Geometry,
    Export,
    Hull,
    Local,
    Compute,
};

// Vertex intentionally comes after TCS/TES due to order of compilation
enum class SwStage : u32 {
    Fragment,
    TessellationControl,
    TessellationEval,
    Vertex,
    Geometry,
    Compute,
    NumLogicalStages
};

constexpr u32 MaxStageTypes = static_cast<u32>(SwStage::NumLogicalStages);
constexpr auto MaxEmulatedClipDistances = 4u;

constexpr HwStage StageFromIndex(size_t index) noexcept {
    return static_cast<HwStage>(index);
}

enum class Output : u8 {
    None,
    PointSize,
    EdgeFlag,
    KillFlag,
    GsCutFlag,
    RenderTargetIndex,
    ViewportIndex,
    CullDist0,
    CullDist1,
    CullDist2,
    CullDist3,
    CullDist4,
    CullDist5,
    CullDist6,
    CullDist7,
    ClipDist0,
    ClipDist1,
    ClipDist2,
    ClipDist3,
    ClipDist4,
    ClipDist5,
    ClipDist6,
    ClipDist7,
};
using OutputMap = std::array<Output, 4>;

struct SwVertexRuntimeInfo {
    u32 step_rate_0;
    u32 step_rate_1;
    u16 vertex_sgpr_offset{};
    u16 instance_sgpr_offset{};
    bool tess_emulated_primitive{};

    bool operator==(const SwVertexRuntimeInfo& other) const noexcept = default;
};

/// bbport: object motion vectors for temporal upscaling. G-buffer vertex shaders store their
/// clip-space positions per referenced vertex and read the previous frame's; the
/// fragment shader writes the screen-space difference to an extra color attachment.
struct MotionVectors {
    static constexpr u32 CurrentLocation = 30;  ///< varying: current clip position
    static constexpr u32 PreviousLocation = 31; ///< varying: previous clip position, z = valid
    static constexpr u32 Output = 7;            ///< color attachment index
    /// Per-draw parameters (u32x4: store base, load base, vertices per instance, flags) and
    /// the position array (vec4 per vertex; element 0 is scratch), fixed for the session.
    static inline u64 params_address = 0;
    static inline u64 positions_address = 0;
    /// The motion vertex shader reads both addresses from its push constants (MotionPushData,
    /// resource.h): its code does not depend on the session's buffers, nor does the pipeline the
    /// driver keeps for it. (Stand-in constants patched into each module made the driver's pipeline
    /// differ whenever the buffers moved: the launcher's Prepare shaders had other addresses.)
    static constexpr u32 FlagStore = 1;
    static constexpr u32 FlagLoad = 2;
    /// Vertices of one frame's half of the position array (ObjectMotion::PositionsPerFrame) and the array's elements
    /// (element 0, then both halves). The motion vertex shader accesses no element at or past PositionElements
    /// whatever its parameter says: a wrong store or load base from the CPU costs vectors, not the device (code
    /// review 2026-11-27 #1). (The lean buffer, BB_LEAN_MOTION, is smaller, but only parameter 0 is ever used with it,
    /// whose flags are clear.)
    static constexpr u32 PositionsPerFrame = 4u << 20;
    static constexpr u32 PositionElements = 1 + 2 * PositionsPerFrame;
    /// bbport (from BilalReloaded's Uncharted port, #84): Uncharted's G-buffer passes (one or
    /// more targets, the scene depth, stencil writes) may carry object motion; the rasterizer
    /// stores it for the draws whose vertices the GPU wrote this session (skinned characters),
    /// instead of the 5-target G-buffer and bone palettes of Bloodborne. BB_CHARACTER_MOTION=1: on (off by default).
    static inline bool characters = false;
};

/// bbport diagnosis (BB_VS_CHECK=1): vertex shaders record their program hash at this buffer
/// device address when they output a non-finite or huge position (u32 count, then hashes).
struct VertexCheck {
    static inline u64 address = 0;
    static constexpr u32 Slots = 1024;
    /// Per record: hash, vertex index, instance index, position x, y, z, w (bits), unused.
    static constexpr u32 RecordWords = 8;
};

/// bbport diagnosis (BB_LOOP_COUNT=1): every shader counts the loop back edges each invocation takes,
/// and an invocation that reaches Threshold records its program hash and stage once at the buffer
/// device address (u32 count, then two-word records from +16). Nothing is limited. The shaders hold
/// Placeholder (CompileSPV puts the session's address in), so they are cached as usual, in a shader
/// cache folder of their own.
struct LoopCount {
    static constexpr u64 Placeholder = 0x5EC0E00000000000ull;
    static inline u64 address = 0; ///< 0: off
    static constexpr u32 Threshold = 1u << 16;
    static constexpr u32 Slots = 1024;
    static constexpr u32 RecordWords = 2;
};

/// bbport (from eFMann's shadPS4 Bloodborne fork, 2.1.0-pre.4): the temporal upscaler's jitter added
/// to the vertex shader's clip position (push data xoffset / yoffset, in NDC, times w) instead of
/// offsetting the viewport. With a fractional viewport edge AMD's drivers leave out the last column
/// and row of the image when the jitter is negative, and the upscaler smears that in as thin white
/// lines along the right and bottom edges (FSR 4 on RDNA4). Clip-enabled vertex shaders only: the
/// push data offsets are used only by clip-disabled ones (ConvertPositionToClipSpace).
struct ClipJitter {
    static constexpr u8 Version = 1;    ///< bump when the jitter code changes
    static inline bool enabled = false; ///< fixed at startup (not NVIDIA, or BB_CLIP_JITTER=1)
};

struct HwLocalRuntimeInfo {
    u32 ls_stride;

    bool operator==(const HwLocalRuntimeInfo& other) const noexcept = default;
};

struct HwExportRuntimeInfo {
    u32 vertex_data_size;

    bool operator==(const HwExportRuntimeInfo& other) const noexcept = default;
};

struct HwVertexRuntimeInfo {
    u32 num_outputs;
    std::array<OutputMap, 3> outputs;
    bool emulate_depth_negative_one_to_one{};
    bool clip_disable{};
    u32 user_clip_plane_mask{};
    /// bbport: object motion vectors (G-buffer draws), see MotionVectors below.
    bool motion_vectors{};
    /// bbport: ClipJitter above: 0 = off, else its Version (fills padding: earlier caches read 0).
    u8 clip_jitter{};
    /// bbport: ultrawide UI (runtime_ultrawide.c): the horizontal clip position is multiplied by
    /// this factor (float bits; 0 = off), except at the screen edges, so the UI drawn over a
    /// widened frame keeps its 16:9 layout in the middle.
    u32 ui_squeeze_bits{};

    bool operator==(const HwVertexRuntimeInfo& other) const noexcept = default;
};

struct SwTessControlRuntimeInfo {
    u32 hs_output_cp_stride;
    u32 num_input_control_points;
    u32 num_threads;
    AmdGpu::TessellationType tess_type;
    bool offchip_lds_enable;
    u32 ls_stride;
    u32 hs_output_base;

    bool operator==(const SwTessControlRuntimeInfo&) const = default;

    // It might be possible for a non-passthrough TCS to have these conditions, in some dumb
    // situation. In that case, it should be fine to assume passthrough and declare some extra
    // output control points and attributes that shouldnt be read by the TES anyways
    bool IsPassthrough() const {
        return hs_output_base == 0 && ls_stride == hs_output_cp_stride && num_threads == 1;
    };

    // regs.ls_hs_config.hs_output_control_points contains the number of threads, which
    // isn't exactly the number of output control points.
    // For passthrough shaders, the register field is set to 1, so use the number of
    // input control points
    u32 NumOutputControlPoints() const {
        return IsPassthrough() ? num_input_control_points : num_threads;
    }
};

struct SwTessEvalRuntimeInfo {
    u32 hs_output_cp_stride;
    AmdGpu::TessellationType tess_type;
    AmdGpu::TessellationTopology tess_topology;
    AmdGpu::TessellationPartitioning tess_partitioning;

    bool operator==(const SwTessEvalRuntimeInfo&) const noexcept = default;
};

static constexpr auto GsMaxOutputStreams = 4u;
using GsOutputPrimTypes = std::array<AmdGpu::GsOutputPrimitiveType, GsMaxOutputStreams>;
struct HwGeometryRuntimeInfo {
    u32 num_outputs;
    std::array<OutputMap, 3> outputs;
    u32 num_invocations{};
    u32 output_vertices{};
    u32 in_vertex_data_size{};
    u32 out_vertex_data_size{};
    AmdGpu::PrimitiveType in_primitive;
    GsOutputPrimTypes out_primitive;
    AmdGpu::GsScenario mode;
    std::span<const u32> vs_copy;
    u64 vs_copy_hash;

    bool operator==(const HwGeometryRuntimeInfo& other) const {
        return num_outputs == other.num_outputs && outputs == other.outputs && num_invocations &&
               other.num_invocations && output_vertices == other.output_vertices &&
               in_primitive == other.in_primitive &&
               std::ranges::equal(out_primitive, other.out_primitive) &&
               vs_copy_hash == other.vs_copy_hash;
    }
};

enum class MrtSwizzle : u8 {
    Identity = 0,
    Alt = 1,
    Reverse = 2,
    ReverseAlt = 3,
};
static constexpr u32 MaxColorBuffers = 8;

struct PsColorBuffer {
    AmdGpu::DataFormat data_format : 6;
    AmdGpu::NumberFormat num_format : 4;
    AmdGpu::NumberConversion num_conversion : 3;
    AmdGpu::ShaderExportFormat export_format : 4;
    // GCN applies blend factors to min/max ops while Vulkan ignores them. For the self-scaled
    // pattern min/max(src*src, dst*dst) the shader squares its color output instead, keeping
    // the attachment in the squared domain end to end.
    u32 blend_self_scale : 1;
    // bbport (Linux, 2026-11-30): the bitfields fill their u32. Without this, the SysV ABI put
    // `swizzle` at byte 3 (straight after bit 17) and MinGW's MS layout at byte 4. The shipped
    // variant and key lists hold this struct as bytes recorded on Windows (cb=), so on Linux every
    // colour buffer's swizzle read one byte early: (0,R,G,B) for (R,G,B,A). Pixel shaders lost an
    // export component and the code feeding it, their prepared variants bound fewer resources than
    // the game's, and a vertex stage numbered on from them overlapped it (U1 ch1: NVIDIA Xid 13).
    u32 : 14;
    AmdGpu::CompMapping swizzle;

    bool operator==(const PsColorBuffer& other) const = default;
};
// The same layout on every ABI (the variant/key lists and the caches hold it as bytes).
static_assert(offsetof(PsColorBuffer, swizzle) == 4 && sizeof(PsColorBuffer) == 8);

struct HwFragmentRuntimeInfo {
    struct PsInput {
        u8 param_index;
        bool is_default;
        bool is_flat;
        u8 default_value;

        bool IsDefault() const {
            return is_default && !is_flat;
        }

        bool IsPassthrough() const {
            return is_default && is_flat;
        }

        bool operator==(const PsInput&) const noexcept = default;
    };
    AmdGpu::PsInput en_flags;
    AmdGpu::PsInput addr_flags;
    u32 num_inputs;
    std::array<PsInput, 32> inputs;
    std::array<PsColorBuffer, MaxColorBuffers> color_buffers;
    AmdGpu::ShaderExportFormat z_export_format;
    u8 num_samples{1};
    u8 mrtz_mask{};
    bool front_face_all_bits{false};
    bool dual_source_blending{false};
    bool clip_distance_emulation{false};
    /// bbport: writes the object motion vector to MotionVectors::Output.
    bool motion_vectors{false};

    bool operator==(const HwFragmentRuntimeInfo& other) const noexcept {
        return std::ranges::equal(color_buffers, other.color_buffers) &&
               en_flags == other.en_flags && addr_flags == other.addr_flags &&
               num_inputs == other.num_inputs && z_export_format == other.z_export_format &&
               num_samples == other.num_samples && mrtz_mask == other.mrtz_mask &&
               front_face_all_bits == other.front_face_all_bits &&
               dual_source_blending == other.dual_source_blending &&
               clip_distance_emulation == other.clip_distance_emulation &&
               motion_vectors == other.motion_vectors &&
               std::ranges::equal(inputs.begin(), inputs.begin() + num_inputs, other.inputs.begin(),
                                  other.inputs.begin() + num_inputs);
    }
};

struct HwComputeRuntimeInfo {
    u32 shared_memory_size;
    std::array<u32, 3> workgroup_size;
    std::array<bool, 3> tgid_enable;
    bool indirect; ///< bbport: dispatched indirectly (workgroup count in GPU memory)

    bool operator==(const HwComputeRuntimeInfo& other) const noexcept {
        // bbport: the shared memory size too: it sizes the shared array and bounds its accesses
        // (SharedMemoryBoundsPass), and the same shader is dispatched with different sizes.
        return shared_memory_size == other.shared_memory_size &&
               workgroup_size == other.workgroup_size && tgid_enable == other.tgid_enable &&
               indirect == other.indirect;
    }
};

/// bbport: how many workgroups of 256 threads one guest workgroup runs as (1 = unchanged).
/// On NVIDIA a 1024-thread workgroup compiled to 64 registers per thread needs the whole register
/// file of an SM (65536); the scheduler then intermittently rejects it under load
/// (SKEDCHECK19_CTA_REGISTER_CONSUMPTION, device lost; the U1/U2 skinning shader above 55 FPS).
/// 256 threads x 255 registers always fit. Only one-dimensional workgroups of shaders that do not
/// share anything within the workgroup (`eligible`), dispatched directly (the workgroup count is
/// multiplied when recording).
inline u32 WorkgroupSplit(bool eligible, const HwComputeRuntimeInfo& cs) {
    constexpr u32 SplitSize = 256;
    const u32 x = cs.workgroup_size[0];
    if (!eligible || cs.indirect || cs.workgroup_size[1] != 1 || cs.workgroup_size[2] != 1 ||
        x <= SplitSize || x % SplitSize != 0) {
        return 1;
    }
    return x / SplitSize;
}

/**
 * Stores information relevant to shader compilation sourced from liverpool registers.
 * It may potentially differ with the same shader module so must be checked.
 * It's also possible to store any other custom information that needs to be part of shader key.
 */
struct RuntimeInfo {
    SwStage sw_stage;
    HwStage hw_stage;
    struct Properties {
        AmdGpu::FpDenormMode fp_denorm_mode32;
        AmdGpu::FpDenormMode fp_denorm_mode16_64;
        AmdGpu::FpRoundMode fp_round_mode32;
        AmdGpu::FpRoundMode fp_round_mode16_64;
        u32 num_user_data;
        u32 num_input_vgprs;
        u32 num_allocated_vgprs;
        bool operator==(const Properties&) const noexcept = default;
    } props;
    union SwInfo {
        SwVertexRuntimeInfo vs;
        SwTessControlRuntimeInfo tcs;
        SwTessEvalRuntimeInfo tes;
    } sw;
    union HwInfo {
        HwLocalRuntimeInfo ls;
        HwExportRuntimeInfo es;
        HwGeometryRuntimeInfo gs;
        HwVertexRuntimeInfo vs;
        HwFragmentRuntimeInfo fs;
        HwComputeRuntimeInfo cs;
    } hw;

    void Initialize(HwStage stage, SwStage l_stage) {
        memset(this, 0, sizeof(*this));
        this->hw_stage = stage;
        this->sw_stage = l_stage;
        if (stage == HwStage::Fragment) {
            hw.fs.num_samples = 1;
        }
    }

    bool operator==(const RuntimeInfo& other) const noexcept {
        return hw_stage == other.hw_stage && sw_stage == other.sw_stage && props == other.props &&
               HasSameSwInfo(other.sw) && HasSameHwInfo(other.hw);
    }

    bool HasSameSwInfo(const SwInfo& other) const noexcept {
        switch (sw_stage) {
        case SwStage::Vertex:
            return sw.vs == other.vs;
        case SwStage::TessellationControl:
            return sw.tcs == other.tcs;
        case SwStage::TessellationEval:
            return sw.tes == other.tes;
        default:
            return true;
        }
    }

    bool HasSameHwInfo(const HwInfo& other) const noexcept {
        switch (hw_stage) {
        case HwStage::Local:
            return hw.ls == other.ls;
        case HwStage::Export:
            return hw.es == other.es;
        case HwStage::Geometry:
            return hw.gs == other.gs;
        case HwStage::Vertex:
            return hw.vs == other.vs;
        case HwStage::Fragment:
            return hw.fs == other.fs;
        case HwStage::Compute:
            return hw.cs == other.cs;
        default:
            return true;
        }
    }

    void InitFromTessConstants(Shader::TessellationDataConstantBuffer& tess_constants) {
        if (sw_stage == SwStage::TessellationControl) {
            sw.tcs.hs_output_cp_stride = tess_constants.hs_cp_stride;
            sw.tcs.ls_stride = tess_constants.ls_stride;
            sw.tcs.hs_output_base = tess_constants.hs_output_base;
        } else if (sw_stage == SwStage::TessellationEval) {
            sw.tes.hs_output_cp_stride = tess_constants.hs_cp_stride;
        }
    }
};

} // namespace Shader

template <>
struct fmt::formatter<Shader::HwStage> {
    constexpr auto parse(format_parse_context& ctx) {
        return ctx.begin();
    }
    auto format(const Shader::HwStage stage, format_context& ctx) const {
        constexpr static std::array names = {"fs", "vs", "gs", "es", "hs", "ls", "cs"};
        return fmt::format_to(ctx.out(), "{}", names[static_cast<size_t>(stage)]);
    }
};
