// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <array>
#include <memory>
#include <optional>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include "video_core/renderer_vulkan/scene_resolution.h"
#include "video_core/texture_cache/image.h"

namespace VideoCore { class TextureCache; }
namespace Vulkan {
class Instance;
class Runtime;
class Scheduler;

// Reduced raster targets, with native-size images retained for unmodified guest compute,
// integer texture loads, copies and CPU readbacks. All native access passes Runtime::Transit.
class SceneTargets {
public:
    SceneTargets(const Instance&, Scheduler&, Runtime&, VideoCore::TextureCache&);
    using Lookup = std::function<VideoCore::Image*(VideoCore::ImageId, u64)>;
    SceneTargets(const Instance&, Scheduler&, Runtime&, Lookup);
    ~SceneTargets();
    /// The scene's size; the effects' share stays.
    bool SetSize(SceneResolution::Size);
    /// The scene's size and the effects' share (dynamic resolution's effects stage, 0.25 .. 1): the stand-ins of
    /// half-size targets are that share of half the scene size and quarter-size targets get stand-ins at that share
    /// of their size, neither below the console's size of them (SceneResolution::Console() / 2, / 4). Like a size
    /// change: the stand-ins are resolved into their native images and made again (no frame is lost).
    bool SetSize(SceneResolution::Size, double effects);
    double Effects() const { return effects; }
    SceneResolution::Size Size() const { return size; }
    bool Reduced() const { return size != native; }
    /// The game's own target size (1920x1080, or the size BB_RENDER_RES patched in): proxies stand
    /// in for targets of this size and of half of it. Also makes the scene size that size.
    void SetNative(SceneResolution::Size value);
    SceneResolution::Size Native() const { return native; }
    /// The scene size as the shaders' FragCoord conversion takes it: that code multiplies by
    /// SceneResolution::Console() / width and height (constants in every translated shader, cached
    /// ones too: 1920x1080), so for another native size (BB_RENDER_RES) the width
    /// and height are given in those terms.
    /// `div`: the pass's targets' divisor (Divisor): a half- or quarter-size pass takes the scene size its
    /// stand-ins are a half / quarter of (Equivalent), the scene size itself while the effects are at 100%.
    u32 PackedForShaders(u32 div = 1) const {
        const auto shader = SceneResolution::Console();
        const auto equivalent = Equivalent(div);
        const u32 w = u32(std::lround(double(shader.width) * equivalent.width / native.width));
        const u32 h = u32(std::lround(double(shader.height) * equivalent.height / native.height));
        return SceneResolution::Pack({std::max(1u, w), std::max(1u, h)});
    }
    /// 1: the scene size, 2: half of it, 4: a quarter (only while the effects are lowered), 0: no stand-in.
    u32 Divisor(const VideoCore::ImageInfo&) const;
    /// The scene size a pass of targets of this divisor is drawn at the scale of (its stand-ins times `div`).
    SceneResolution::Size Equivalent(u32 div) const;
    /// Whether effects at `fx` would make a stand-in smaller with the scene at `scene`.
    bool EffectsRoom(SceneResolution::Size scene, double fx) const;
    /// A reduced proxy can stand in for the image: a 1920x1080 scene target or, scaled by
    /// the same factor, a half-resolution (960x540) one (toggle SceneHalfRes).
    bool Eligible(const VideoCore::Image&) const;
    /// Eligible at the full scene size (1920x1080): the upscaler's inputs, the scene start.
    bool EligibleScene(const VideoCore::Image&) const;
    /// The proxy size of an eligible image: the scene size divided like the native size.
    SceneResolution::Size ProxySize(const VideoCore::Image&, u32 level = 0) const;
    /// `base` (a target of the native size / `div`) at `fx`, not below SceneResolution::Console() / `div` unless
    /// `base` already is.
    static SceneResolution::Size EffectSize(SceneResolution::Size base, u32 div, double fx);
    struct Target {
        vk::Image image;
        vk::ImageView view;
        vk::ImageLayout layout;
        vk::ImageUsageFlags usage;
    };
    /// `writes`: the pass may write the target (false: a depth only tested keeps its coherence state).
    Target Attachment(VideoCore::ImageId, const VideoCore::ImageViewInfo&, bool writes = true);
    Target Read(VideoCore::ImageId, const VideoCore::ImageViewInfo&,
                vk::PipelineStageFlags2 = vk::PipelineStageFlagBits2::eComputeShader,
                vk::AccessFlags2 = vk::AccessFlagBits2::eShaderRead);
    void NativeAccess(VideoCore::Image&, vk::AccessFlags2);
    /// The proxy of `image` for sampling when it holds the current content (else nullopt: the
    /// native image is current). Transitions only after other use (attachment, copy).
    /// Mipmapped targets have one proxy per level: views of one level only.
    std::optional<Target> SampleProxy(const VideoCore::Image& image,
                                      const VideoCore::ImageViewInfo& info);
    /// Whether SampleProxy would return the proxy of `image` for these levels.
    [[nodiscard]] bool ProxyCurrent(const VideoCore::Image& image, u32 level = 0,
                                    u32 levels = 1) const;
    /// SampleProxy for a view obtained before (valid while Generation() is unchanged): the
    /// layout to sample it in.
    vk::ImageLayout PrepareSample(const VideoCore::Image& image, u32 level = 0);
    /// Changes when proxies and their views are destroyed (SetSize).
    [[nodiscard]] u64 Generation() const noexcept {
        return generation;
    }
    /// Whether NativeAccess has work for this image (a reduced-size proxy exists).
    [[nodiscard]] bool Tracks(u64 image_uid) const {
        return !copying && tracked.contains(image_uid);
    }
    void ResolveAll();
    /// bbport (the game's own scene size, TemporalUpscaler::OnSceneStart): a depth (and stencil) image stretched into
    /// another image of its format by a full-screen draw that writes the depth and the stencil (nearest), for GPUs
    /// that cannot blit the format (AMD: D32_SFLOAT_S8_UINT). `src` in ShaderReadOnlyOptimal, `dst` in
    /// DepthStencilAttachmentOptimal; `original` is the cache image `src` belongs to (format, aspects).
    void ResampleDepth(vk::Image src, vk::Image dst, const VideoCore::Image& original, vk::Extent2D dst_size) {
        Resample(src, dst, original, dst_size);
    }
    /// Once per shown frame: drops the stand-ins of native images the texture cache no longer has (freed when the GPU
    /// is past this point). They were kept until a size change: U1 and U2 replace scene-size images during play, and
    /// their orphaned stand-ins filled the video memory (12.3 of 9.3 GiB, texture eviction, 6-17 FPS).
    void Sweep();
    bool debug = false; ///< BB_SCENE_DEBUG frame: print resolves and fills
private:
    struct Entry {
        VideoCore::ImageId source{};
        u64 uid = 0;
        u32 level = 0; ///< mip level of the native image this proxy stands for
        VideoCore::UniqueImage image;
        std::vector<std::pair<VideoCore::ImageViewInfo, vk::UniqueImageView>> views;
        vk::ImageLayout layout = vk::ImageLayout::eUndefined;
        SceneResolution::Coherence state;
    };
    static constexpr u64 Key(u64 uid, u32 level) {
        return uid << 4 | level;
    }
    Entry& Get(VideoCore::ImageId, u32 level = 0);
    vk::ImageView View(Entry&, const VideoCore::Image&, const VideoCore::ImageViewInfo&);
    void Copy(Entry&, VideoCore::Image&, bool to_native);
    // Depth/stencil formats without blit support (D32S8 on RADV) are resampled by a
    // fullscreen draw writing gl_FragDepth and, with stencil export, the stencil value.
    vk::FormatFeatureFlags Features(vk::Format) const;
    bool Blittable(vk::Format) const;
    bool ShaderResampled(const VideoCore::Image&) const;
    void Resample(vk::Image src, vk::Image dst, const VideoCore::Image& original,
                  vk::Extent2D dst_size);
    vk::Pipeline ResamplePipeline(vk::Format, bool stencil);
    void CreateResampleResources();
    void Transition(Entry&, vk::ImageAspectFlags, vk::ImageLayout,
                    vk::PipelineStageFlags2, vk::AccessFlags2);
    const Instance& instance;
    Scheduler& scheduler;
    Runtime& runtime;
    Lookup lookup;
    SceneResolution::Size size;
    SceneResolution::Size native;
    double effects = 1.0; ///< the effects' share (SetSize)
    SceneResolution::Size HalfSize() const;
    SceneResolution::Size QuarterSize() const;
    std::unordered_map<u64, std::unique_ptr<Entry>> entries; ///< by Key(uid, level)
    std::unordered_set<u64> tracked; ///< uids with proxies
    bool copying = false;
    bool force_stencil_bits = false; ///< test the portable resampler on any driver
    u64 generation = 0;
    mutable std::unordered_map<vk::Format, vk::FormatFeatureFlags> format_features;
    mutable std::array<vk::FormatFeatureFlags, 256> format_table{};
    mutable std::array<bool, 256> format_known{};
    std::array<std::pair<u64, Entry*>, 8> recent{}; ///< last entries by Key
    u32 recent_next = 0;
    u64 swept_flip = ~0ull;  ///< the frame of the last Sweep
    u64 swept_total = 0;     ///< stand-ins dropped by Sweep
    vk::UniqueShaderModule fs_tri_vert, depth_frag, depth_stencil_frag, stencil_bits_frag;
    vk::UniqueDescriptorSetLayout resample_set_layout;
    vk::UniquePipelineLayout resample_layout;
    std::vector<std::pair<std::pair<vk::Format, bool>, vk::UniquePipeline>> resample_pipelines;
};
} // namespace Vulkan
