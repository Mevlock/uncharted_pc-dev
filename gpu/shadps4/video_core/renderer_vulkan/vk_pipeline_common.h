// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/renderer_vulkan/vk_common.h"

#include <boost/container/small_vector.hpp>

namespace Shader {
struct Info;
struct PushData;
} // namespace Shader

namespace Vulkan {

static constexpr auto AllGraphicsStageBits =
    vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eTessellationControl |
    vk::ShaderStageFlagBits::eTessellationEvaluation | vk::ShaderStageFlagBits::eGeometry |
    vk::ShaderStageFlagBits::eFragment;

class Instance;
class Scheduler;
class DescriptorHeap;

class Pipeline {
public:
    Pipeline(const Instance& instance, Scheduler& scheduler, DescriptorHeap& desc_heap,
             const Shader::Profile& profile, vk::PipelineCache pipeline_cache,
             bool is_compute = false);
    virtual ~Pipeline();

    vk::Pipeline Handle() const noexcept {
        return *pipeline;
    }

    /// bbport: false when the driver could not create the pipeline.
    bool IsValid() const noexcept {
        return static_cast<bool>(pipeline);
    }

    vk::PipelineLayout GetLayout() const noexcept {
        return *pipeline_layout;
    }

    auto GetStages() const {
        static_assert(static_cast<u32>(Shader::SwStage::Compute) == Shader::MaxStageTypes - 1);
        if (is_compute) {
            return std::span{stages.cend() - 1, stages.cend()};
        } else {
            return std::span{stages.cbegin(), stages.cend() - 1};
        }
    }

    const Shader::Info& GetStage(Shader::SwStage stage) const noexcept {
        return *stages[u32(stage)];
    }

    bool IsCompute() const {
        return is_compute;
    }

    using DescriptorWrites = std::vector<vk::WriteDescriptorSet>;
    /// `set1_first`: with a split layout (BB_GPL), the first write of descriptor set 1 (the pre-raster stages);
    /// the writes before it are set 0 (the fragment stage).
    void BindResources(DescriptorWrites& set_writes, const Shader::PushData& push_data,
                       size_t set1_first = ~size_t{0}) const;

    bool SplitSets() const {
        return split_sets;
    }

protected:
    [[nodiscard]] std::string GetDebugString() const;

    /// bbport: the submission (BbGpuShaders generation) this pipeline's shaders were last noted for the
    /// device-lost report (shim/bbport_gpu_shaders.cpp): once per pipeline and submission.
    mutable std::atomic<u64> bb_noted_generation{0};

    /// bbport (perf10): set 0 pushed through a descriptor update template (one per write layout:
    /// bindings, counts, types), its descriptors packed in binding order straight into the
    /// recording chunk. False when the writes don't fit one (the caller pushes the writes).
    bool PushWithTemplate(vk::PipelineLayout layout, const DescriptorWrites& set_writes) const;

    struct PushTemplate {
        std::vector<u64> keys; ///< per write: binding, array element, count, type
        vk::DescriptorUpdateTemplate handle;
        u32 slots;
    };
    mutable std::vector<PushTemplate> push_templates;

    const Instance& instance;
    Scheduler& scheduler;
    DescriptorHeap& desc_heap;
    const Shader::Profile& profile;
    vk::UniquePipeline pipeline;
    vk::UniquePipelineLayout pipeline_layout;
    vk::UniqueDescriptorSetLayout desc_layout;
    vk::UniqueDescriptorSetLayout pre_raster_layout; ///< bbport (BB_GPL): set 1 of a split layout
    std::array<const Shader::Info*, Shader::MaxStageTypes> stages{};
    bool uses_push_descriptors{};
    bool split_sets{}; ///< bbport (BB_GPL): fragment set 0 (desc_layout) + pre-raster set 1 (pre_raster_layout)
    /// bbport (object motion): a pipeline with the motion attachment: its push range goes on with the motion buffers'
    /// addresses (Shader::MotionPushData, 16 bytes after PushData), pushed with every BindResources.
    bool motion_push{};
    bool is_compute;
};

} // namespace Vulkan
