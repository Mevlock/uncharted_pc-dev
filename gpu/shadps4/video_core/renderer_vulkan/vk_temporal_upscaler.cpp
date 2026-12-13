// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_temporal_upscaler.h"
#include "video_core/renderer_vulkan/vk_dynres.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "video_core/renderer_vulkan/motion_history.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/renderer_vulkan/vk_scene_resolution.h"
#include "video_core/renderer_vulkan/ui_composition.h"

#include <map>
#include <set>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <utility>

#include <vk_mem_alloc.h>

#include "bbport_sizes.h"
#include "bbport_hdr.h"
#include "bbport_live.h"
#include "bbport_settings.h"
#include "bbport_upscaler_order.h"
#include "bbport_thumbnail.h"
#include "bbport_saves.h"
#include "bbport_threads.h"
#include "common/thread.h"
#include "bbport_toggles.h"
#include <atomic>
#include <chrono>
#include "ffx_vk_portable.h"
#include "video_core/host_shaders/hdr_composite_comp.h"
#include "video_core/host_shaders/hdr_split_comp.h"
#include "video_core/host_shaders/upscale_merge_comp.h"
#include "video_core/host_shaders/upscale_reactive_comp.h"
#include "video_core/host_shaders/taa_comp.h"
#include "video_core/host_shaders/taa_sharpen_comp.h"
#include "video_core/host_shaders/taa_sharpen_ldr_comp.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vk_camera_motion.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"
#include "video_core/renderer_vulkan/vk_frame_generation.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_low_latency.h"
#include "video_core/texture_cache/texture_cache.h"

// bbport: the crash report's recent events (shim/bbport_crash_events.cpp)
extern "C" void bb_crash_event(const char* what, unsigned long long a, unsigned long long b);

namespace Vulkan {

// BB_GPU_CHECKPOINTS: our own passes between checkpoints, so a GPU crash report names them.
void BbGpuCheckpoint(vk::CommandBuffer cmd, const char* kind, u32 a, u32 b); // vk_rasterizer.cpp
extern std::atomic<long long> g_fade_cut_ns; // below (FadeReset)
extern "C" float* runtime_projection_jitter_slot; // runtime_ultrawide.c (prototype), or null
// The phase advanced on the game side (runtime_ultrawide.c): the cycle's table, its length, the frame clock; the
// stub's record (count, entries of 16 bytes, camera addresses) to find that clock.
extern "C" float* runtime_projection_jitter_table;
extern "C" volatile uint32_t* runtime_projection_jitter_phases;
extern "C" const volatile uint32_t* runtime_projection_jitter_frame;
extern "C" unsigned runtime_scene_own_width, runtime_scene_own_height; // runtime_scenesize.c (BB_SCENE_OWN_SIZE=1)
extern "C" int runtime_uncharted_game;            // runtime_ultrawide.c: 1, 2, 3 once the game code is patched
static int g_frames_since_cut = 100000; // bbport: frames since the last camera cut (dumps)
void BbDrawLogNote(const char* text); // vk_rasterizer.cpp
extern std::atomic<u64> g_flips;       // vk_rasterizer.cpp: flips so far

/// bbport: the frame time the temporal upscalers get (DLSS's InFrameTimeDeltaInMsec, FSR's frame
/// time): the frame's world step, i.e. the time between this picture and the last one on screen and
/// in the game's frame clock (LowLatency::FrameStepNs). It was the time between the evaluations
/// on the GPU thread, whose recording follows the GPU: at a 60 cap with the GPU holds on the
/// game's queue (combo2) the recording ran into the holds' releases on a stretch of the U3 horse
/// ride, and the times went 5-9 / 23-28 ms in turns while the pictures came every 16.7 ms (the
/// user: Nate flickering there, at every start). Without a frame start hook (no world steps) the
/// GPU thread's time is all there is. BB_UPSCALER_FRAME_TIME=cpu: that time always (A/B).
float TemporalUpscaler::FrameMs() {
    const auto now = std::chrono::steady_clock::now();
    float cpu_ms = std::chrono::duration<float, std::milli>(now - last_frame).count();
    last_frame = now;
    if (cpu_ms <= 0.0f || cpu_ms > 200.0f) {
        cpu_ms = 16.6f;
    }
    static const bool cpu_only = [] {
        const char* env = std::getenv("BB_UPSCALER_FRAME_TIME");
        const bool v = env && std::strcmp(env, "cpu") == 0;
        std::printf("Upscaler: frame time = %s (BB_UPSCALER_FRAME_TIME)\n",
                    v ? "the GPU thread's time between evaluations" : "the frame's world step");
        return v;
    }();
    const s64 step = cpu_only ? 0 : LowLatency::FrameStepNs();
    last_frame_cpu_ms = cpu_ms;
    return step > 0 && step < 200'000'000 ? float(double(step) / 1e6) : cpu_ms;
}

namespace {

FfxVkPortableImage Describe(vk::Image image, vk::Format format, u32 width, u32 height,
                            vk::ImageUsageFlags usage, vk::ImageAspectFlags aspect,
                            FfxVkPortableResourceState state) {
    FfxVkPortableImage out{};
    out.structSize = sizeof(out);
    out.image = image;
    out.format = static_cast<VkFormat>(format);
    out.extent = {width, height};
    out.mipCount = 1;
    out.arrayLayers = 1;
    out.usage = static_cast<VkImageUsageFlags>(usage);
    out.aspect = static_cast<VkImageAspectFlags>(aspect);
    out.state = state;
    return out;
}

/// bbport: BB_DUMP_TRIGGER=<file> BB_DUMP_DIR=<dir> (default out/dump): creating the file dumps
/// the upscaler's images of the next BB_DUMP_FRAMES (8) frames as raw files
/// <dir>/fNNN_<name>_<w>x<h>_<format>.raw, for checking temporal stability offline.
/// Returns the frame number to dump, or -1.
int DumpFrame() {
    static const char* trigger = std::getenv("BB_DUMP_TRIGGER");
    static int remaining = 0, index = 0, polls = 0;
    if (!trigger) {
        return -1;
    }
    if (remaining == 0) {
        if (++polls % 30 != 0 || std::remove(trigger) != 0) {
            return -1;
        }
        const char* frames = std::getenv("BB_DUMP_FRAMES");
        remaining = frames ? std::max(1, std::atoi(frames)) : 8;
        // BB_DUMP_CONTINUE=1: later bursts continue the numbering (f008.. after f000..f007).
        static const bool keep_numbering = std::getenv("BB_DUMP_CONTINUE") != nullptr;
        if (!keep_numbering) {
            index = 0;
        }
    }
    --remaining;
    return index++;
}

struct DumpImage {
    vk::Image image; ///< in layout General
    u32 width, height, bytes_per_pixel;
    const char* name;
    const char* format;
    vk::ImageAspectFlagBits aspect = vk::ImageAspectFlagBits::eColor;
};

/// Copies `images` into host buffers after the commands recorded so far and writes them to
/// files once the GPU is done.
void DumpImages(const Instance& instance, Scheduler& scheduler, vk::CommandBuffer cmdbuf,
                int frame, std::initializer_list<DumpImage> images) {
    static const std::string dir = [] {
        const char* env = std::getenv("BB_DUMP_DIR");
        return std::string{env && env[0] ? env : "out/dump"};
    }();
    const vk::MemoryBarrier2 before{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &before});
    for (const auto& image : images) {
        const VkDeviceSize size = VkDeviceSize(image.width) * image.height * image.bytes_per_pixel;
        const VkBufferCreateInfo buffer_ci{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = size,
            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        };
        const VmaAllocationCreateInfo alloc_ci{
            .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                     VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
        };
        VkBuffer buffer{};
        VmaAllocation allocation{};
        VmaAllocationInfo info{};
        if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation,
                            &info) != VK_SUCCESS) {
            std::printf("Dump: no host memory for %s\n", image.name);
            continue;
        }
        const vk::BufferImageCopy region{
            .imageSubresource = {image.aspect, 0, 0, 1},
            .imageExtent = {image.width, image.height, 1},
        };
        cmdbuf.copyImageToBuffer(image.image, vk::ImageLayout::eGeneral, buffer, region);
        char path[512];
        std::snprintf(path, sizeof(path), "%s/f%03d_%s_%ux%u_%s.raw", dir.c_str(), frame,
                      image.name, image.width, image.height, image.format);
        scheduler.DeferPriorityOperation(
            [allocator = instance.GetAllocator(), buffer, allocation, info, size,
             file = std::string{path}] {
                vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
                if (FILE* f = std::fopen(file.c_str(), "wb")) {
                    std::fwrite(info.pMappedData, 1, size, f);
                    std::fclose(f);
                }
                vmaDestroyBuffer(allocator, buffer, allocation);
            });
    }
    const vk::MemoryBarrier2 after{
        .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eNone,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eNone,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &after});
    std::printf("Dump: frame %d -> %s\n", frame, dir.c_str());
}

/// bbport: with sub-pixel jitter the scene's last row and column can differ from the rest in some
/// jitter phases (AMD truncates the fractional viewport edge: the column is not drawn on half the
/// frames; full-screen passes read past the edge): a shimmering or white line at the right and
/// bottom edges once upscaled (FSR 4 on RDNA4, DLSS edge shimmer). The row and column before them
/// are copied over them before the upscaler reads the scene. BB_UPSCALE_EDGE_CLAMP=0: off.
static bool EdgeClampOn() {
    static const bool on = [] {
        const char* env = std::getenv("BB_UPSCALE_EDGE_CLAMP");
        const bool v = !(env && env[0] == '0');
        std::printf("Upscaler: scene edge clamp %s (BB_UPSCALE_EDGE_CLAMP)\n", v ? "on" : "off");
        return v;
    }();
    return on;
}

static void ClampSceneEdges(vk::CommandBuffer cmdbuf, vk::Image image, u32 width, u32 height) {
    if (!EdgeClampOn() || width < 2 || height < 2) {
        return;
    }
    const vk::MemoryBarrier2 before{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &before});
    const vk::ImageSubresourceLayers layers{vk::ImageAspectFlagBits::eColor, 0, 0, 1};
    const vk::ImageCopy column{
        .srcSubresource = layers,
        .srcOffset = {s32(width - 2), 0, 0},
        .dstSubresource = layers,
        .dstOffset = {s32(width - 1), 0, 0},
        .extent = {1, height, 1},
    };
    cmdbuf.copyImage(image, vk::ImageLayout::eGeneral, image, vk::ImageLayout::eGeneral, column);
    // The row after the column: its corner takes the clamped column's value.
    const vk::MemoryBarrier2 between{
        .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &between});
    const vk::ImageCopy row{
        .srcSubresource = layers,
        .srcOffset = {0, s32(height - 2), 0},
        .dstSubresource = layers,
        .dstOffset = {0, s32(height - 1), 0},
        .extent = {width, 1, 1},
    };
    cmdbuf.copyImage(image, vk::ImageLayout::eGeneral, image, vk::ImageLayout::eGeneral, row);
    const vk::MemoryBarrier2 after{
        .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &after});
}

void PrintIssues(const char* what, u64 issues) {
    std::printf("Upscaler: %s invalid:", what);
    for (u32 bit = 0; bit < 64; ++bit) {
        if (issues & (1ull << bit)) {
            std::printf(" %s", ffxVkPortableValidationIssueName(1ull << bit));
        }
    }
    std::printf("\n");
}

FfxVkPortableDeviceInfo MakeDeviceInfo(const Instance& instance) {
    FfxVkPortableDeviceInfo device_info{};
    device_info.structSize = sizeof(device_info);
    device_info.instance = instance.GetInstance();
    device_info.physicalDevice = instance.GetPhysicalDevice();
    device_info.device = instance.GetDevice();
    device_info.getDeviceProcAddr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr;
    device_info.queue = instance.GetGraphicsQueue();
    device_info.queueFamilyIndex = instance.GetGraphicsQueueFamilyIndex();
    device_info.shaderFloat16Enabled = instance.IsShaderFloat16Enabled();
    device_info.subgroupSizeControlEnabled = instance.IsSubgroupSizeControlEnabled();
    device_info.synchronization2Enabled = VK_TRUE;
    device_info.shaderStorageImageWriteWithoutFormatEnabled = VK_TRUE;
    return device_info;
}

FfxVkPortableUpscaleCreateInfo MakeCreateInfo(u32 w, u32 h, u32 ow, u32 oh, bool hdr) {
    FfxVkPortableUpscaleCreateInfo create_info{};
    create_info.structSize = sizeof(create_info);
    // Native AA runs on the HDR scene color; scaled presets on the game's tonemapped frame.
    create_info.flags = hdr ? FFX_VK_PORTABLE_CONTEXT_HDR_COLOR_INPUT |
                                  FFX_VK_PORTABLE_CONTEXT_AUTO_EXPOSURE
                            : 0;
    // Dynamic resolution (vk_dynres.h): the frames may be drawn smaller than the context's size.
    if (hdr && DynRes::Enabled()) {
        create_info.flags |= FFX_VK_PORTABLE_CONTEXT_DYNAMIC_RESOLUTION;
    }
    create_info.maxRenderSize = {w, h};
    create_info.maxOutputSize = {ow, oh};
    return create_info;
}

} // namespace

void TemporalUpscaler::StartContextPrecreate(u32 w, u32 h, u32 ow, u32 oh, bool hdr,
                                             bool make_context) {
    precreate_started = true;
    const FfxVkPortableDeviceInfo device_info = MakeDeviceInfo(instance);
    const FfxVkPortableUpscaleCreateInfo create_info = MakeCreateInfo(w, h, ow, oh, hdr);
    make_context = make_context && !ffxVkPortableValidateUpscaleCreateInfo(&create_info);
    precreate_thread = std::jthread([this, device_info, create_info, w, h, ow, oh, hdr,
                                     make_context] {
        Common::SetCurrentThreadName("bb:FsrContext");
        BbThreads::MakeBelowNormal();
        const auto start = std::chrono::steady_clock::now();
        // The pipelines do not depend on the size and are needed by every provider.
        CreatePipelines();
        std::printf("Upscaler: pipelines made ahead of the scene in %.1f ms\n",
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                              start)
                        .count());
        if (!make_context) {
            return;
        }
        FfxVkPortableUpscaleContext* created = nullptr;
        if (ffxVkPortableUpscaleContextCreate(&device_info, &create_info, &created) !=
            FFX_VK_PORTABLE_OK) {
            return;
        }
        precreated = {created, w, h, ow, oh, hdr};
        std::printf("Upscaler: FSR 3 context %ux%u made ahead of the scene in %.1f ms\n", ow, oh,
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                              start)
                        .count());
    });
}

TemporalUpscaler::TemporalUpscaler(const Instance& instance_, Scheduler& scheduler_,
                                   VideoCore::TextureCache& texture_cache_, Runtime& runtime_,
                                   CameraMotion& camera_motion_, SceneTargets& scene_targets_)
    : instance{instance_}, scheduler{scheduler_}, texture_cache{texture_cache_},
      runtime{runtime_}, camera_motion{camera_motion_}, scene_targets{scene_targets_} {
    // Reject unsupported shaders before allocating resources or recording a frame.
    BbSettings::ConfigureUpscalerSupport(instance.IsFsr4Int8Supported(),
                                         instance.IsFsr411Supported());
    fsr4 = std::make_unique<Fsr4Upscaler>(instance, scheduler);
    upscaler_in_use = BbSettings::Get().upscaler.load();
    {
        const Dlss* dlss = Dlss::Get();
        static std::string problem;
        problem = !dlss ? "bbport_dlss.dll and nvngx_dlss.dll are not installed"
                        : dlss->Problem();
        BbSettings::ConfigureDlssSupport(dlss && dlss->Available(), problem.c_str());
    }
    {
        const Xess* xess = Xess::Get();
        static std::string problem;
        problem = !xess ? "libxess.dll is not installed (Intel XeSS SDK)" : xess->Problem();
        BbSettings::ConfigureXessSupport(xess && xess->Available(), problem.c_str());
    }
    // Available unless BB_UPSCALER=none; on/off and the parameters are the menu's settings.
    const char* env = std::getenv("BB_UPSCALER");
    enabled = !(env && std::strcmp(env, "none") == 0);
    if (const char* hash = std::getenv("BB_UPSCALE_BEFORE_CS")) {
        trigger_hash = std::strtoull(hash, nullptr, 16);
    }
    if (const char* hash = std::getenv("BB_UI_TRIGGER_VS")) {
        ui_trigger_vs = std::strtoull(hash, nullptr, 16);
    }
    if (const char* hash = std::getenv("BB_HUDLESS_PS")) {
        hudless_hash = u32(std::strtoull(hash, nullptr, 16));
    }
    if (const char* res = std::getenv("BB_OUTPUT_RES")) {
        u32 w = 0, h = 0;
        if (std::sscanf(res, "%ux%u", &w, &h) == 2 && w && h) {
            target_width = w;
            target_height = h;
        }
    }
    // Explicit resolution overrides retain the old compatibility path. Normal presets
    // keep guest allocations/UI native and change only host raster targets at frame boundaries.
    scaled_session = std::getenv("BB_RENDER_RES") && std::getenv("BB_RENDER_RES")[0];
    render_width = 1920;
    render_height = 1080;
    if (const char* res = std::getenv("BB_RENDER_RES")) {
        u32 w = 0, h = 0;
        if (std::sscanf(res, "%ux%u", &w, &h) == 2 && w && h) {
            bb_game_size(&w, &h); // as runtime_patch_resolution patches it (bbport_sizes.h)
            render_width = w;
            render_height = h;
        }
    }
    // bbport (DLSS rework 3): Native at a patched size (render = output) upscales before the
    // post-processing: DLSS/FSR no longer accumulate the depth of field, bloom and motion blur
    // output, and get HDR colour (highlights, the game's dithered haze before it is blurred).
    if (scaled_session) {
        const char* env = std::getenv("BB_NATIVE_BEFORE_POST");
        const bool wanted = !(env && env[0] == '0');
        // Render = output as the game is patched: both sizes rounded (bb_render_scaled, the rule bb-probe's split and
        // the scene size use; review 2026-11-27b window_scaling W1). At 1366x768 the game is 1360x768 for a render
        // size of 1366x768 as well: compared with the raw output that was 'scaled' here while bb-probe had made the
        // game output-size with a smaller scene, so nothing upscaled that scene. The game's size is then the
        // upscaler's output too (the presenter scales its frames to the window, as for every native size).
        early_native = wanted && bb_render_scaled(render_width, render_height, target_width, target_height) == 0;
        if (early_native && (target_width != render_width || target_height != render_height)) {
            std::printf("Upscaler: output %ux%u is the game's %ux%u\n", target_width, target_height, render_width,
                        render_height);
            target_width = render_width;
            target_height = render_height;
        }
        std::printf("Upscaler: native before post-processing %s (BB_NATIVE_BEFORE_POST; render "
                    "%ux%u, output %ux%u)\n",
                    early_native ? "on" : wanted ? "not used (scaled)" : "off", render_width,
                    render_height, target_width, target_height);
        // The stand-ins for scene targets follow the patched size.
        scene_targets.SetNative({render_width, render_height});
        // DLSS rework 12: a smaller scene inside the output-size game (probe.c, BB_SCALED_BEFORE_POST=1).
        if (const char* scene = std::getenv("BB_SCENE_SIZE"); scene && early_native) {
            u32 w = 0, h = 0;
            if (std::sscanf(scene, "%ux%u", &w, &h) == 2 && w >= 64 && h >= 64 && w <= render_width &&
                h <= render_height && (w < render_width || h < render_height)) {
                // as the game's own scene targets are made (runtime_scenesize.c), one rounding (review 2026-11-27b
                // window_scaling M4: the DLSS feature made ahead had the other size); even, so half-size passes
                // halve it exactly
                bb_game_size(&w, &h);
                early_scene_width = w;
                early_scene_height = h;
                std::printf("Upscaler: scaled before post-processing: scene %ux%u in a %ux%u game "
                            "(BB_SCALED_BEFORE_POST)\n", early_scene_width, early_scene_height,
                            render_width, render_height);
            }
        }
    }
    // Scene depth copied into the output-size UI depth by a blit (depth aspect).
    const auto features = instance.GetPhysicalDevice()
                              .getFormatProperties(vk::Format::eD32SfloatS8Uint)
                              .optimalTilingFeatures;
    depth_blit = (features & vk::FormatFeatureFlagBits::eBlitSrc) &&
                 (features & vk::FormatFeatureFlagBits::eBlitDst);
    if (enabled && !instance.IsStorageImageWriteWithoutFormatEnabled()) {
        std::printf("Upscaler: shaderStorageImageWriteWithoutFormat unsupported, FSR 3 off\n");
        enabled = false;
    }
    if (enabled) {
        std::printf("Upscaler: FSR 3.1 available (%s) on scene color before compute shader "
                    "%016llx\n",
                    upscaler_in_use != BbSettings::UpscalerOff ? "on" : "off",
                    static_cast<unsigned long long>(trigger_hash));
    }
    // bbport: scene HDR (HdrScene): with the port's HDR10 output in Uncharted 2, on the upscaled
    // frames of a render resolution (the velocity path), with the pass after the tone pass known.
    if (BbHdr::Scene()) {
        hdr_scene = enabled && hudless_hash != 0 && scaled_session;
        std::printf("HDR: scene HDR %s\n",
                    hdr_scene ? "on (frames upscaled after the post-processing with DLSS, FSR 4, "
                                "XeSS or TAA; any frame upscaled before it)"
                              : "off: it needs a render resolution (Display page) and an upscaler");
        std::fflush(stdout);
    }
}

// bbport: the DLSS feature made ahead of the scene. Creating it (NVIDIA NGX: the DLSS model's CUDA kernels loaded and
// JIT-compiled) took 0.2 s, and in some starts 10 s, inline on the recording thread at the first scene frame: the game's
// frame job then waited for that frame's GPU end of pipe (2 s at a time) and the picture held (2026-11-27 runs t4, u2h-u2o:
// a start straight into play took 15 s instead of 5). Here it is made on a thread of its own, behind the menus or the
// start's cover, with its own command pool; the submission takes the graphics queue's lock. RecordDlss joins the thread
// first and uses the feature when it is the one wanted (else makes its own, as before).
void TemporalUpscaler::StartDlssPrecreate(u32 w, u32 h, u32 ow, u32 oh) {
    dlss_precreate_started = true;
    Dlss* dlss = Dlss::Get();
    if (!dlss || !dlss->Available() || !w || !h || !ow || !oh || std::getenv("BB_NO_PRECREATE")) {
        return;
    }
    const Dlss::FeatureDesc desc{w, h, ow, oh, Dlss::QualityForScale(float(ow) / float(w)), true,
                                 BbLive::Render().dlss_model};
    dlss_precreate_thread = std::jthread([this, desc] {
        Common::SetCurrentThreadName("bb:DlssCreate");
        const auto start = std::chrono::steady_clock::now();
        const vk::Device device = instance.GetDevice();
        const auto pool = device.createCommandPoolUnique(
            {.flags = vk::CommandPoolCreateFlagBits::eTransient,
             .queueFamilyIndex = instance.GetGraphicsQueueFamilyIndex()});
        if (pool.result != vk::Result::eSuccess) {
            return;
        }
        const auto buffers = device.allocateCommandBuffers(
            {.commandPool = *pool.value, .level = vk::CommandBufferLevel::ePrimary, .commandBufferCount = 1});
        if (buffers.result != vk::Result::eSuccess || buffers.value.empty()) {
            return;
        }
        const vk::CommandBuffer cmd = buffers.value[0];
        (void)cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        const u64 usage_before = instance.GetDeviceMemoryUsage(); // fix/memfoot
        const bool ok = Dlss::Get()->CreateFeature(cmd, desc);
        std::printf("DLSS: feature made ahead (%ux%u -> %ux%u): driver usage %+lld MiB\n",
                    desc.input_width, desc.input_height, desc.output_width, desc.output_height,
                    (static_cast<long long>(instance.GetDeviceMemoryUsage()) -
                     static_cast<long long>(usage_before)) / (1 << 20));
        (void)cmd.end();
        if (ok) {
            const auto fence = device.createFenceUnique({});
            if (fence.result == vk::Result::eSuccess) {
                const vk::SubmitInfo submit{.commandBufferCount = 1, .pCommandBuffers = &cmd};
                vk::Result r;
                {
                    std::scoped_lock lock{g_graphics_queue_mutex};
                    r = instance.GetGraphicsQueue().submit(1, &submit, *fence.value);
                }
                if (r == vk::Result::eSuccess) {
                    (void)device.waitForFences(*fence.value, VK_TRUE, UINT64_MAX);
                }
            }
        }
        std::printf("DLSS: feature %ux%u -> %ux%u made ahead of the scene in %.1f ms%s\n", desc.input_width,
                    desc.input_height, desc.output_width, desc.output_height,
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(),
                    ok ? "" : " (failed: made at the first scene frame instead)");
        std::fflush(stdout);
    });
}

TemporalUpscaler::~TemporalUpscaler() {
    dlss_precreate_thread = {}; // joins
    precreate_thread = {}; // joins
    if (precreated.context) {
        ffxVkPortableUpscaleContextDestroy(precreated.context);
        precreated.context = nullptr;
    }
    if (resources_ready) scheduler.Finish();
    if (context) {
        scheduler.Finish();
        ffxVkPortableUpscaleContextDestroy(context);
    }
    // bbport: the save picture's image and host buffer (CaptureCleanPicture), once the GPU is done with them.
    if (clean_picture.image || clean_picture.buffer) {
        scheduler.Finish();
        if (clean_picture.image) {
            vmaDestroyImage(instance.GetAllocator(), VkImage(clean_picture.image), clean_picture.image_allocation);
        }
        if (clean_picture.buffer) {
            vmaDestroyBuffer(instance.GetAllocator(), VkBuffer(clean_picture.buffer), clean_picture.buffer_allocation);
        }
        clean_picture = {};
    }
    if (motion.image || motion.buffer) {
        scheduler.Finish();
        if (motion.image) {
            vmaDestroyImage(instance.GetAllocator(), VkImage(motion.image), motion.image_allocation);
        }
        if (motion.buffer) {
            vmaDestroyBuffer(instance.GetAllocator(), VkBuffer(motion.buffer), motion.buffer_allocation);
        }
    }
}

bool TemporalUpscaler::Active() const {
    // Toggle 1 << 24 switches it off at run time (A/B); history restarts after.
    return enabled && !failed &&
           (upscaler_in_use == BbSettings::UpscalerFsr3 ||
            BbSettings::IsFsr4(upscaler_in_use) ||
            upscaler_in_use == BbSettings::UpscalerTaa ||
            upscaler_in_use == BbSettings::UpscalerDlss ||
            upscaler_in_use == BbSettings::UpscalerXess) &&
           !BbToggle::Disabled(1u << 24);
}

bool TemporalUpscaler::ReactiveOn() const {
    // FSR 4 takes no reactive mask: the opaque snapshot and the mask pass would be wasted.
    return BbSettings::Get().reactive && !BbToggle::Disabled(1u << 27) && !UseFsr4() && !UseDlss() && !UseXess() &&
           upscaler_in_use != BbSettings::UpscalerTaa;
}

void TemporalUpscaler::OnSceneColor(VideoCore::ImageId color) {
    scene_color = color;
}

namespace {
/// bbport: the last DLSS evaluation was in a fade (FadeReset: its history reset, or the picture still getting
/// brighter or darker): the next frame is drawn without jitter (BB_DLSS_FADE_NOJITTER=0: with it, as before). Through a fade (a load, a checkpoint restart, U3's
/// white haze) the jitter showed the games' screen-door dither (haze, dust trails) as a blocky checkerboard band and
/// a shimmer for ~1-2 s, at 60 FPS clearly (a player's RTX 5060 at ~68), at 144 hardly: with the history reset each
/// frame and with it kept alike (and with preset K too). U3 #389 checkpoint restart at 60 FPS: band gone; U2 #213
/// (the fade stripes the reset is for) stays clean (0.04, reset with jitter 0.00, no reset 1.13). DLSS only.
bool fade_was_resetting = false;
/// With the jitter in the game's projection the fade fixes are off unless asked for (the user's tests, 2026-11-15):
/// BB_DLSS_FADE_NOJITTER / BB_DLSS_FADE_RESET = 1 / 0 force them on / off; unset: on without projection jitter.
bool FadeFixOn(const char* name) {
    const char* env = std::getenv(name);
    if (env && env[0]) {
        return env[0] != '0';
    }
    return !CameraMotion::ProjectionJitterActive();
}
bool FadeNoJitter() {
    return FadeFixOn("BB_DLSS_FADE_NOJITTER");
}

float Halton(u32 index, u32 base) {
    float f = 1.0f, result = 0.0f;
    for (u32 i = index; i > 0; i /= base) {
        f /= float(base);
        result += f * float(i % base);
    }
    return result;
}
} // namespace

bool TemporalUpscaler::OwnScene() const noexcept {
    return EarlyScaled() && runtime_scene_own_width != 0;
}

bool TemporalUpscaler::ReducedScene(const VideoCore::Image& color) const {
    return (!scaled_session || EarlyScaled()) && scene_targets.Reduced() &&
           scene_targets.EligibleScene(color);
}

bool TemporalUpscaler::RasterScaling() const {
    return (!scaled_session || EarlyScaled()) && scene_targets.Reduced() && !done_this_frame;
}

u32 TemporalUpscaler::SceneWidth() const {
    if (OwnScene()) return runtime_scene_own_width; // the game's own scene targets, no stand-ins
    return EarlyScaled() ? scene_targets.Size().width
           : Scaled() || early_native ? render_width : scene_targets.Size().width;
}

u32 TemporalUpscaler::SceneHeight() const {
    if (OwnScene()) return runtime_scene_own_height;
    return EarlyScaled() ? scene_targets.Size().height
           : Scaled() || early_native ? render_height : scene_targets.Size().height;
}

bool TemporalUpscaler::DynResPath() const noexcept {
    return DynRes::Enabled() && EarlyScaled() && !OwnScene();
}

std::array<u32, 2> TemporalUpscaler::ResourceSize(u32 w, u32 h) const noexcept {
    if (DynResPath() && w <= early_scene_width && h <= early_scene_height) {
        return {early_scene_width, early_scene_height};
    }
    return {w, h};
}

bool TemporalUpscaler::BeforePostWanted(int upscaler) const {
    if (!scaled_session) {
        return true; // the game's own size, not patched: always the scene (Run)
    }
    // Quality .. Performance: the game is patched to the render size (after) or to the output size with a smaller
    // scene (before), by bb-probe at start.
    if (early_scene_width != 0 || render_width != target_width || render_height != target_height) {
        return bb_scaled_before_post(BbSettings::UpscalerName(upscaler)) != 0;
    }
    // Native (render = output): before the post-processing (DLSS rework 3) unless BB_NATIVE_BEFORE_POST=0;
    // Uncharted 1 only with BB_NATIVE_BEFORE_POST=1 (rework 3d).
    const char* env = std::getenv("BB_NATIVE_BEFORE_POST");
    if (env && env[0] == '0') {
        return false;
    }
    if (runtime_uncharted_game == 1) {
        // FSR quality (2026-11-22): BB_FSR_U1_NATIVE_BEFORE_POST=1 lets FSR 3.1 / FSR 4 at Native in Uncharted 1 take
        // the scene before the post-processing. Off by default (softer and less steady there, as DLSS).
        const char* fsr_env = std::getenv("BB_FSR_U1_NATIVE_BEFORE_POST");
        const bool fsr = upscaler == BbSettings::UpscalerFsr3 || BbSettings::IsFsr4(upscaler);
        return (env && env[0] == '1') || (fsr && fsr_env && fsr_env[0] == '1' && !(env && env[0]));
    }
    return true;
}

void TemporalUpscaler::PublishOrder(int upscaler) {
    // Which path a frame takes is fixed by the session: Run (the scene, before the post-processing) without a
    // patched size and with early_native, RunScaledVelocity (the finished frame) otherwise.
    const bool before = !scaled_session || early_native;
    const int order = before ? BbSettings::OrderBeforePost : BbSettings::OrderAfterPost;
    auto& settings = BbSettings::Get();
    // The rule's inputs besides the environment: the session's order and the game (known a little after the start).
    // Worked out again only when one changes: this runs for every draw into the display buffer.
    if (const int key = order | runtime_uncharted_game << 8; key != order_key) {
        order_key = key;
        unsigned live = 1u << BbSettings::UpscalerOff;
        for (int u = BbSettings::UpscalerOff + 1; u < BbSettings::UpscalerCount; ++u) {
            if (BeforePostWanted(u) == before) {
                live |= 1u << u;
            }
        }
        settings.upscaler_live_mask.store(live, std::memory_order_relaxed);
        settings.upscaler_order.store(order, std::memory_order_relaxed);
    }
    if (logged_order == order && logged_upscaler == upscaler) {
        return;
    }
    const unsigned live = settings.upscaler_live_mask.load(std::memory_order_relaxed);
    char from[48] = "start";
    if (logged_upscaler >= 0 && logged_upscaler != upscaler) {
        std::snprintf(from, sizeof(from), "live switch from %s", BbSettings::UpscalerName(logged_upscaler));
    } else if (logged_upscaler >= 0) {
        std::snprintf(from, sizeof(from), "order changed");
    }
    if (upscaler == BbSettings::UpscalerOff) {
        std::printf("Upscaler order: off, no upscaler runs; the session upscales %s [%s]\n",
                    BbSettings::UpscalerOrderName(order), from);
    } else if (live >> upscaler & 1u) {
        std::printf("Upscaler order: %s takes the picture %s, its own order [%s]\n",
                    BbSettings::UpscalerName(upscaler), BbSettings::UpscalerOrderName(order), from);
    } else {
        // Not from the menus (SelectUpscaler keeps such a choice for the next start): a provider that failed and
        // fell back, or a start whose BB_UPSCALER was not the upscaler that came up.
        std::printf("Upscaler order: %s takes the picture %s, NOT its own order (a start with it upscales %s): "
                    "the game's size was patched at start for another upscaler [%s]\n",
                    BbSettings::UpscalerName(upscaler), BbSettings::UpscalerOrderName(order),
                    BbSettings::UpscalerOrderName(before ? BbSettings::OrderAfterPost
                                                         : BbSettings::OrderBeforePost), from);
    }
    std::fflush(stdout);
    logged_order = order;
    logged_upscaler = upscaler;
}

void TemporalUpscaler::TakeUpscalerChoice() {
    // bbport: the choice (the overlay, BB_PRESET_FILE) changes at any moment; the upscaler in use changes here only,
    // and never between a frame's velocity pass (BeforeDisplayPass: EnsureResources for the upscaler of that moment)
    // and its upscale (RunScaledVelocity). The setting was read again at each use: a change in between (the preset
    // file is read by OnFrameStart, right after BeforeDisplayPass in the same draw) recorded the upscale with the new
    // choice on the old one's resources. DLSS, FSR or XeSS -> TAA: RecordTaa's barrier on the TAA history images that
    // were never made (null handles: a read fault inside the NVIDIA driver, 0.3.6.68 and before); DLSS, FSR 4, XeSS
    // or TAA -> FSR 3.1: a dispatch on the FSR 3 context that was not made.
    if (velocity_pending) {
        return; // taken over once this frame is upscaled, or by the next frame's velocity pass
    }
    const int chosen = BbSettings::Get().upscaler.load();
    if (chosen == upscaler_in_use) {
        return;
    }
    // A failed provider keeps a fatal flag internally; a user retry gets a fresh context.
    scheduler.Finish();
    fsr4 = std::make_unique<Fsr4Upscaler>(instance, scheduler);
    if (BbSettings::IsFsr4(chosen)) BbSettings::Get().fsr4_problem = nullptr;
    fsr4_failed = false; // retry after a menu change
    // The same for an upscaler that could not run here (TAA at an upscaled render size: EnsureResources): the next
    // choice starts afresh (the upscaling stayed off until "Off" was chosen once).
    failed = false;
    upscaler_in_use = chosen;
}

bool TemporalUpscaler::OnFrameStart() {
    // bbport: BB_PRESET_FILE=<file> holding a preset number, read about once a second: switches
    // the preset like the menu does (scripted tests of live preset changes).
    static const char* preset_file = std::getenv("BB_PRESET_FILE");
    if (preset_file && ++preset_file_frames % 64 == 0) {
        if (FILE* f = std::fopen(preset_file, "r")) {
            int value = 0;
            int output = -1;
            int provider = -1;
            const int fields = std::fscanf(f, "%d %d %d", &value, &output, &provider);
            if (fields >= 1 && value >= 0 &&
                value < BbSettings::PresetCount) {
                BbSettings::Get().preset.store(value);
            }
            if (fields >= 2 && output >= 0 && output < BbSettings::OutputCount) {
                BbSettings::Get().output_res.store(output);
            }
            if (fields == 3 && provider >= 0 && provider < BbSettings::UpscalerCount) {
                BbSettings::SelectUpscaler(provider); // as the menu: live, or kept for the next start
            }
            std::fclose(f);
        }
    }
    TakeUpscalerChoice();
    // bbport (DLSS rework 3d): Uncharted 1 keeps the upscaler on the finished frame at Native unless
    // BB_NATIVE_BEFORE_POST=1: before the post-processing its still picture measured about 4% softer
    // than 0.3.6.57 even with the final-frame sharpening (U2 and U3: equal or crisper). The game is
    // known once its code is patched, after this object is made: checked here, once.
    if (static bool checked = false; !checked && runtime_uncharted_game != 0) {
        checked = true;
        if (runtime_uncharted_game == 1 && early_native && !EarlyScaled() &&
            !BeforePostWanted(BbSettings::Get().startup_upscaler)) {
            early_native = false;
            reset = true;
            std::printf("Upscaler: Uncharted 1: native before post-processing not used (softer there); "
                        "BB_NATIVE_BEFORE_POST=1 turns it on\n");
        }
    }
    const auto& settings = BbSettings::Get();
    // FSR quality fix 4: the launcher's Default sharpness follows the upscaler in use (also after a
    // switch in the menu). A value the player chose (launcher or menu slider) is kept as it is.
    if (settings.sharpness_auto) {
        const int upscaler_now = settings.upscaler.load();
        const float wanted = BbSettings::AutoSharpness(upscaler_now);
        if (BbSettings::Get().sharpness.load() != wanted) {
            BbSettings::Get().sharpness.store(wanted);
        }
        static int noted = -1;
        if (noted != upscaler_now) {
            noted = upscaler_now;
            std::printf("Upscaler: sharpness %.2f, the default for %s (anti-aliasing sharpness Default)\n",
                        wanted, BbSettings::UpscalerName(upscaler_now));
        }
    }
    // The guest's startup resolution patch remains in effect until restart. Keep the FSR
    // model at the applied preset while the menu saves the requested one for run.sh.
    // Velocity mode (Uncharted) runs at the game's own size: anti-aliasing (Native AA) only.
    // bbport (experiment): BB_UNCHARTED_SCALED=1 lets velocity mode (Uncharted) use the scaled
    // presets and outputs too; BB_OUTPUT_RES then keeps its size (also non-16:9 ones).
    static const bool velocity_scaled = [] {
        const char* env = std::getenv("BB_UNCHARTED_SCALED");
        return env && env[0] == '1';
    }();
    static const bool custom_output = [] {
        const char* env = std::getenv("BB_OUTPUT_RES");
        return env && env[0];
    }();
    const bool native_only = camera_motion.VelocityMode() && !velocity_scaled;
    BbSettings::Get().game_size_only.store(native_only, std::memory_order_relaxed);
    const int preset = native_only ? 0 : BbSettings::RenderPreset();
    if (applied_preset != preset || upscaler_in_use == BbSettings::UpscalerOff) failed = false;
    const bool active = Active();
    const bool jitter_on = active && settings.jitter && !BbToggle::Disabled(1u << 25);
    const int upscaler = upscaler_in_use;
    const int output = native_only ? BbSettings::OutputDefault : settings.output_res.load();
    const bool output_changed = !scaled_session && !custom_output && applied_output != output;
    if (output_changed) {
        target_width = BbSettings::OutputWidths[output];
        target_height = BbSettings::OutputHeights[output];
        std::printf("Output resolution: %ux%u (live)\n", target_width, target_height);
        failed = false;
        fsr4_failed = false;
    }
    const bool changed = output_changed || applied_preset != preset || active != last_active ||
                         jitter_on != last_jitter || applied_upscaler != upscaler;
    PublishOrder(upscaler);
    // Dynamic scene resolution scaling (live preset switching) works on all GPUs.
    // On GPUs without D32S8 blit support, UI depth is cleared instead of copied from scene.
    if (!scaled_session) {
        scene_targets.SetSize(SceneResolution::ForPreset(active ? preset : 0,
                                                        {target_width, target_height}));
        render_width = scene_targets.Size().width;
        render_height = scene_targets.Size().height;
        // Native AA (the only mode of this game) runs at the game's size on the HDR scene color:
        // make the FSR 3 context for it now, behind the menus, instead of at the first 3D scene.
        if (!precreate_started && enabled && !std::getenv("BB_NO_PRECREATE")) {
            StartContextPrecreate(render_width, render_height, render_width, render_height, true,
                                  upscaler == BbSettings::UpscalerFsr3);
        }
    }
    // The DLSS feature for the scene ahead of it (before the post-processing, HDR input: RecordDlss's first call).
    if (!dlss_precreate_started && enabled && scaled_session && early_native && UseDlss()) {
        const bool scaled = early_scene_width && early_scene_height;
        StartDlssPrecreate(scaled ? early_scene_width : render_width, scaled ? early_scene_height : render_height,
                           render_width, render_height);
    }
    // DLSS rework 12: the scene's stand-ins at the wanted size while the upscaler is on.
    if (EarlyScaled()) {
        // (the game's own scene size, OwnScene: the game's targets are that size, no stand-ins)
        SceneResolution::Size size{early_scene_width, early_scene_height};
        // Dynamic resolution: the share of that size the governor picked, once per shown frame. This is the display
        // pass: the frame's scene has been upscaled, the next one is drawn at the new size.
        if (DynResPath()) {
            const u64 flip = g_flips.load(std::memory_order_relaxed);
            if (flip != dynres_flip) {
                dynres_flip = flip;
                const bool capable = UseDlss() || (upscaler_in_use == BbSettings::UpscalerFsr3 && !UseFsr4() &&
                                                   !UseXess());
                const double share = target_width ? double(early_scene_width) / double(target_width) : 1.0;
                // (effects first: only when lowering them makes a stand-in smaller at this render size)
                const bool effects_room = scene_targets.EffectsRoom(size, 0.5);
                const auto level = DynRes::Tick(active && dispatched_last_frame && capable, capable, share,
                                                effects_room);
                dynres_scale = level.scale;
                dynres_effects = level.effects;
            }
            DynRes::ScaledSize(dynres_scale, early_scene_width, early_scene_height, size.width, size.height);
        }
        const bool stand_ins = active && !OwnScene();
        scene_targets.SetSize(stand_ins ? size : scene_targets.Native(),
                              stand_ins && DynResPath() ? dynres_effects : 1.0);
    }
    BbSettings::Get().active_render_width = SceneWidth();
    BbSettings::Get().active_render_height = SceneHeight();
    // bbport: once per shown frame. Velocity mode passes here for every draw into the display
    // buffer (U3: ~6 a frame); after the upscale had set dispatched_last_frame, the next UI
    // draw cleared it and the one after found it clear: every DLSS evaluation in U3 had its
    // history reset, so each output was that frame alone, the jitter showing as a constant
    // shake (the title screen's rifle and dunes, at native too).
    const u64 start_now = g_flips.load(std::memory_order_relaxed);
    const bool new_frame = start_now != start_flip;
    start_flip = start_now;
    if (changed || (new_frame && !dispatched_last_frame)) reset = true;
    if (changed) jitter_index = 0;
    applied_preset = preset;
    applied_output = output;
    applied_upscaler = upscaler;
    last_active = active;
    last_jitter = jitter_on;
    if (new_frame) {
        dispatched_last_frame = false;
    }

    // The display pass of an upscaled frame reads the upscaled UI image.
    display_redirect = ui_phase && !velocity_ui;
    // Velocity mode: every draw into the display buffer passes here, the UI drawn after the
    // upscale too (Uncharted 3's tutorial text, then its button icons). Their UI phase lasts
    // until the frame is shown; restarting it at the second UI draw sent the rest of the UI to
    // the guest buffer and showed that one (no text, not upscaled).
    const bool velocity_ui_on = velocity_ui && ui_phase &&
                                g_flips.load(std::memory_order_relaxed) == velocity_ui_flip;
    if (!velocity_ui_on) {
        ui_phase = false;
        velocity_ui = false;
    }
    ui_read_barrier = false;
    done_this_frame = false;
    frame_gen_captured = false;
    ldr_target = {};
    scene_color = {};
    snapshot_taken = false;
    opaque_valid = false;
    mask_ready = false;
    // Halton(2, 3); the menu or toggle 1 << 25 disables it.
    if (!jitter_on) {
        jitter = {};
        // No jitter in the game's projection either (slot and cycle).
        if (runtime_projection_jitter_slot) {
            runtime_projection_jitter_slot[0] = runtime_projection_jitter_slot[1] = 0.0f;
            if (runtime_projection_jitter_table) {
                std::memset(runtime_projection_jitter_table, 0, 128 * 4 * sizeof(float));
            }
        }
        return changed;
    }
    // CameraMotion::OnDisplayPass has already cleared Depth(). Use the context's render
    // size, which survives the frame boundary (Performance 960 -> 1920 needs 32 phases).
    const u32 phases = Scaled() || early_native ? Motion::JitterPhases(SceneWidth(), target_width)
        : Motion::JitterPhases(scene_targets.Size().width, 1920);
    // bbport: once per shown frame. In velocity mode every draw into the display buffer comes
    // here, the UI drawn after the upscale too: U3's title screen stepped the sequence 6 times a
    // frame, so with Performance's 33 phases the scene saw 11 badly spread positions (every
    // sixth Halton point) and DLSS left its thin edges shimmering.
    const u64 flip = g_flips.load(std::memory_order_relaxed);
    if (flip == jitter_flip && !changed) {
        return changed;
    }
    jitter_flip = flip;
    jitter_index = jitter_index % phases + 1;
    jitter = {Halton(jitter_index, 2) - 0.5f, Halton(jitter_index, 3) - 0.5f};
    if (fade_was_resetting && FadeNoJitter() && upscaler_in_use == BbSettings::UpscalerDlss) {
        jitter = {};
    }
    // bbport (DLSS rework 5, opt-in BB_JITTER_FADE=1): the jitter shrinks while the camera moves:
    // full up to 0.25 render pixels of picture motion a frame, none from 1 pixel, the speed
    // decaying slowly (x0.85 a frame) so a pan's end does not snap back. Off by default:
    // NVIDIA's guide lists jitter only when static as a risk.
    if (static const bool fade = [] {
            const char* env = std::getenv("BB_JITTER_FADE");
            const bool v = env && env[0] == '1';
            std::printf("Upscaler: jitter fade with camera speed %s (BB_JITTER_FADE)\n",
                        v ? "on" : "off");
            return v;
        }();
        fade) {
        static float speed = 0.0f;
        const float width = float(Scaled() || early_native ? render_width
                                                            : scene_targets.Size().width);
        speed = std::max(camera_motion.PictureSpeed() * width, speed * 0.85f);
        const float keep = std::clamp((1.0f - speed) / 0.75f, 0.0f, 1.0f);
        jitter = {jitter[0] * keep, jitter[1] * keep};
    }
    // bbport diagnosis (BB_JITTER_OFF=1): no jitter at all (motion-vector error measurements
    // compare consecutive frames pixel for pixel).
    if (static const bool off = [] {
            const char* env = std::getenv("BB_JITTER_OFF");
            return env && env[0] == '1';
        }();
        off) {
        jitter = {};
    }
    // Projection jitter (prototype): the next jitter for the game's camera, in NDC (x right, y up).
    if (ProjectionJitterOn()) {
        const float w = float(SceneWidth());
        const float h = float(SceneHeight());
        const bool on = Active() && BbSettings::Get().jitter && !BbToggle::Disabled(1u << 25);
        // The phase is advanced on the game side when the game's frame number was found (runtime_ultrawide.c): the
        // whole cycle is published (the same Halton values, in the projection's units) and every camera build takes
        // table[frame % phases] by the frame it belongs to. This thread writes one value per shown frame only
        // without it (BB_PROJECTION_JITTER_GAME=0, BB_JITTER_FADE=1, or no frame check found in the game program).
        bool game_side = false;
        if (runtime_projection_jitter_table && runtime_projection_jitter_frame && w > 0.0f && h > 0.0f) {
            const u32 n = std::clamp(phases, 1u, 128u);
            static u32 table_n = 0;
            static float table_w = 0.0f, table_h = 0.0f;
            static bool table_on = false;
            // (cleared when the jitter was off: written again)
            const bool cleared = on && runtime_projection_jitter_table[1] == 0.0f;
            if (n != table_n || w != table_w || h != table_h || on != table_on || cleared) {
                for (u32 k = 0; k < n; ++k) {
                    const float jx = Halton(k + 1, 2) - 0.5f, jy = Halton(k + 1, 3) - 0.5f;
                    runtime_projection_jitter_table[k * 4 + 0] = on ? 2.0f * jx / w : 0.0f;
                    runtime_projection_jitter_table[k * 4 + 1] = on ? -2.0f * jy / h : 0.0f;
                    runtime_projection_jitter_table[k * 4 + 2] = 0.0f;
                    runtime_projection_jitter_table[k * 4 + 3] = 0.0f;
                }
                *runtime_projection_jitter_phases = n;
                table_n = n;
                table_w = w;
                table_h = h;
                table_on = on;
            }
            game_side = true;
        }
        if (!game_side) {
            runtime_projection_jitter_slot[0] = on && w > 0.0f ? 2.0f * jitter[0] / w : 0.0f;
            runtime_projection_jitter_slot[1] = on && h > 0.0f ? -2.0f * jitter[1] / h : 0.0f;
        }
    } else if (runtime_projection_jitter_slot) {
        // Patched, but this upscaler keeps the viewport jitter (BB_PROJECTION_JITTER_FSR3=0): none in the projection.
        runtime_projection_jitter_slot[0] = runtime_projection_jitter_slot[1] = 0.0f;
        if (runtime_projection_jitter_table && runtime_projection_jitter_table[1] != 0.0f) {
            std::memset(runtime_projection_jitter_table, 0, 128 * 4 * sizeof(float));
        }
    }
    // bbport diagnosis (BB_JITTER_DIAG=1): jitter steps per shown frame, and the distinct jitter
    // positions the upscaler was given over 5 s.
    if (static const bool diag = std::getenv("BB_JITTER_DIAG") != nullptr; diag) {
        static u32 last_flip = 0, steps = 0;
        static std::map<u32, u32> steps_per_flip;
        static std::set<u32> evaluated;
        static auto window = std::chrono::steady_clock::now();
        const u32 flip = g_flips.load(std::memory_order_relaxed);
        if (flip != last_flip) {
            ++steps_per_flip[steps];
            steps = 0;
            last_flip = flip;
        }
        ++steps;
        evaluated.insert(jitter_index);
        if (const auto now = std::chrono::steady_clock::now(); now - window >= std::chrono::seconds(5)) {
            std::printf("Jitter diag (5 s): %u phases; steps per shown frame:", phases);
            for (const auto& [n, count] : steps_per_flip) {
                std::printf(" %u x%u", n, count);
            }
            std::printf("; %zu distinct jitter indices\n", evaluated.size());
            steps_per_flip.clear();
            evaluated.clear();
            window = now;
        }
    }
    return changed;
}

void TemporalUpscaler::OnDispatch(u64 cs_hash) {
    if (cs_hash != trigger_hash || done_this_frame) {
        return;
    }
    // Before the upscale: it changes the scene color only, and frame generation runs with
    // the upscaler off as well.
    if (frame_generator && frame_generator->Wanted() && camera_motion.VelocityMode() &&
        !frame_gen_captured) {
        frame_gen_captured = true;
        hudless_pending = false; // a frame not shown (its picture without UI is not this one's)
        CaptureFrameGen();
    }
    if (failed || Scaled()) {
        return;
    }
    done_this_frame = true;
    if (!scene_color || !camera_motion.Ready() || !Active()) {
        // bbport: why the trigger passed without running (first few times; diagnosis).
        static int reported = 0;
        if (camera_motion.VelocityMode() && Active() && reported < 3) {
            ++reported;
            std::printf("Upscaler: not run (scene color %d, depth %d, camera %d)\n",
                        int(bool(scene_color)), int(bool(camera_motion.Depth())),
                        int(camera_motion.Ready()));
        }
        reset = true;
        return;
    }
    Run();
}

bool TemporalUpscaler::EnsureResources(u32 w, u32 h, u32 ow, u32 oh, bool hdr) {
    // DLSS and XeSS, like FSR 4, have their own context: no portable FSR 3 context is made.
    const bool use_fsr4 = UseFsr4() || UseDlss() || UseXess();
    const bool use_taa = upscaler_in_use == BbSettings::UpscalerTaa;
    if (use_taa && (w != ow || h != oh)) {
        std::printf("TAA: remove BB_RENDER_RES to use native-resolution TAA\n");
        return false;
    }
    if (resources_ready && w == width && h == height && ow == out_width && oh == out_height &&
        hdr == context_hdr && use_fsr4 == resources_fsr4 && use_taa == resources_taa) {
        return true;
    }
    const auto device = instance.GetDevice();
    const auto t_begin = std::chrono::steady_clock::now();
    double ctx_ms = 0.0;
    bool adopted = false;
    // FSR 4 owns no portable FSR 3 context, but its images can still be in flight.
    scheduler.Finish();
    const double finish_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_begin).count();
    resources_ready = false;
    if (context) {
        ffxVkPortableUpscaleContextDestroy(context);
        context = nullptr;
    }
    width = w;
    height = h;
    dispatch_width = w;
    dispatch_height = h;
    out_width = ow;
    out_height = oh;
    context_hdr = hdr;

    // The context made ahead of the scene (StartContextPrecreate), if it is the one wanted now.
    precreate_thread = {}; // joins: a creation still running is waited for
    if (precreated.context &&
        (use_fsr4 || use_taa || precreated.width != w || precreated.height != h ||
         precreated.out_width != ow || precreated.out_height != oh || precreated.hdr != hdr)) {
        ffxVkPortableUpscaleContextDestroy(precreated.context);
        precreated.context = nullptr;
    }
    const FfxVkPortableDeviceInfo device_info = MakeDeviceInfo(instance);
    const FfxVkPortableUpscaleCreateInfo create_info = MakeCreateInfo(w, h, ow, oh, hdr);
    // FSR 4 has its own model context (vk_fsr4); the images below are shared.
    if (!use_fsr4 && !use_taa) {
        if (precreated.context) {
            context = std::exchange(precreated.context, nullptr);
            adopted = true;
        } else {
            if (const u64 issues = ffxVkPortableValidateUpscaleCreateInfo(&create_info)) {
                PrintIssues("create info", issues);
                return false;
            }
            const auto t_ctx = std::chrono::steady_clock::now();
            const auto created =
                ffxVkPortableUpscaleContextCreate(&device_info, &create_info, &context);
            ctx_ms = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - t_ctx)
                         .count();
            if (created != FFX_VK_PORTABLE_OK) {
                std::printf("Upscaler: FSR 3 context creation failed\n");
                context = nullptr;
                return false;
            }
        }
    }

    const auto allocator = instance.GetAllocator();
    motion_view.reset();
    output_view.reset();
    motion_image = VideoCore::UniqueImage(device, allocator);
    motion_image.Create(vk::ImageCreateInfo{
        .imageType = vk::ImageType::e2D,
        .format = vk::Format::eR16G16Sfloat,
        .extent = {w, h, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
        .initialLayout = vk::ImageLayout::eUndefined,
    });
    output_image = VideoCore::UniqueImage(device, allocator);
    output_image.Create(vk::ImageCreateInfo{
        .imageType = vk::ImageType::e2D,
        .format = vk::Format::eR16G16B16A16Sfloat,
        .extent = {ow, oh, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                 vk::ImageUsageFlagBits::eTransferSrc,
        .initialLayout = vk::ImageLayout::eUndefined,
    });
    output_view = Check(device.createImageViewUnique({
        .image = vk::Image(output_image),
        .viewType = vk::ImageViewType::e2D,
        .format = vk::Format::eR16G16B16A16Sfloat,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    }));
    motion_view = Check(device.createImageViewUnique({
        .image = vk::Image(motion_image),
        .viewType = vk::ImageViewType::e2D,
        .format = vk::Format::eR16G16Sfloat,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    }));
    const auto make_image = [&](VideoCore::UniqueImage& image, vk::UniqueImageView& view,
                                vk::Format format, vk::ImageUsageFlags usage, u32 iw = 0,
                                u32 ih = 0, vk::ImageAspectFlags aspect =
                                                vk::ImageAspectFlagBits::eColor,
                                vk::ImageCreateFlags flags = {}) {
        view.reset();
        image = VideoCore::UniqueImage(device, allocator);
        image.Create(vk::ImageCreateInfo{
            .flags = flags,
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent = {iw ? iw : w, ih ? ih : h, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = usage,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        view = Check(device.createImageViewUnique({
            .image = vk::Image(image),
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = {aspect, 0, 1, 0, 1},
        }));
    };
    make_image(opaque_image, opaque_view, vk::Format::eR16G16B16A16Sfloat,
               vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst |
                   vk::ImageUsageFlagBits::eTransferSrc);
    make_image(reactive_image, reactive_view, vk::Format::eR8Unorm,
               vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled);
    for (u32 i = 0; i < taa_history.size(); ++i) {
        taa_history_views[i].reset();
        taa_history[i] = VideoCore::UniqueImage{};
        if (use_taa) {
            make_image(taa_history[i], taa_history_views[i], vk::Format::eR32G32B32A32Sfloat,
                       vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                           vk::ImageUsageFlagBits::eTransferSrc,
                       ow, oh);
        }
    }
    taa_next = 0;
    const auto t_pipes = std::chrono::steady_clock::now();
    CreatePipelines();
    const double pipes_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_pipes).count();
    opaque_valid = false;
    reset = true;
    resources_ready = true;
    resources_fsr4 = use_fsr4;
    resources_taa = use_taa;
    if (use_taa) {
        std::printf("TAA: context %ux%u -> %ux%u (%s), no FSR model\n", w, h, ow, oh,
                    hdr ? "HDR scene color" : "tonemapped frame");
        return true;
    }
    if (use_fsr4) {
        std::printf("Upscaler: FSR 4 inputs %ux%u -> %ux%u\n", w, h, ow, oh);
        return true;
    }
    FfxVkPortableMemoryUsage usage{};
    usage.structSize = sizeof(usage);
    ffxVkPortableUpscaleContextGetMemoryUsage(context, &usage);
    bb_crash_event("FSR 3.1 context made, output %llux%llu", ow, oh);
    std::printf("Upscaler: FSR 3 context %ux%u -> %ux%u (%s), %.1f MB, %.1f ms on the GPU thread "
                "(wait for the GPU %.1f, context %.1f, pipelines %.1f%s)\n",
                w, h, ow, oh, hdr ? "HDR scene color" : "tonemapped frame",
                usage.totalUsageInBytes / 1e6,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                          t_begin)
                    .count(),
                finish_ms, ctx_ms, pipes_ms, adopted ? "; context made ahead of the scene" : "");
    return true;
}

void TemporalUpscaler::CreatePipelines() {
    if (merge_pipeline) {
        return;
    }
    const auto device = instance.GetDevice();
    const auto storage_layout = [&](u32 count, vk::UniqueDescriptorSetLayout& layout,
                                    vk::UniquePipelineLayout& pipeline_layout, u32 push_size) {
        std::array<vk::DescriptorSetLayoutBinding, 3> bindings{};
        for (u32 i = 0; i < count; ++i) {
            bindings[i] = {.binding = i,
                           .descriptorType = vk::DescriptorType::eStorageImage,
                           .descriptorCount = 1,
                           .stageFlags = vk::ShaderStageFlagBits::eCompute};
        }
        layout = Check(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = count,
            .pBindings = bindings.data(),
        }));
        const vk::PushConstantRange push{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                         .offset = 0,
                                         .size = push_size};
        pipeline_layout = Check(device.createPipelineLayoutUnique({
            .setLayoutCount = 1,
            .pSetLayouts = &*layout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &push,
        }));
    };
    const auto compute = [&](const auto& code, vk::PipelineLayout layout) {
        const auto module = CompileSPV(code, device);
        auto pipeline = Check(device.createComputePipelineUnique(
            {}, vk::ComputePipelineCreateInfo{
                    .stage = {.stage = vk::ShaderStageFlagBits::eCompute,
                              .module = module,
                              .pName = "main"},
                    .layout = layout,
                }));
        device.destroyShaderModule(module);
        return pipeline;
    };
    {
        // Merge: three storage images, then the motion and object motion images (debug).
        std::array<vk::DescriptorSetLayoutBinding, 5> bindings{};
        for (u32 i = 0; i < bindings.size(); ++i) {
            bindings[i] = {.binding = i,
                           .descriptorType = i < 3 ? vk::DescriptorType::eStorageImage
                                                   : vk::DescriptorType::eSampledImage,
                           .descriptorCount = 1,
                           .stageFlags = vk::ShaderStageFlagBits::eCompute};
        }
        merge_desc_layout = Check(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = u32(bindings.size()),
            .pBindings = bindings.data(),
        }));
        const vk::PushConstantRange push{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                         .offset = 0,
                                         .size = sizeof(u32)};
        merge_pipeline_layout = Check(device.createPipelineLayoutUnique({
            .setLayoutCount = 1,
            .pSetLayouts = &*merge_desc_layout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &push,
        }));
    }
    merge_pipeline = compute(UPSCALE_MERGE_COMP, *merge_pipeline_layout);
    storage_layout(3, reactive_desc_layout, reactive_pipeline_layout, 3 * sizeof(float));
    reactive_pipeline = compute(UPSCALE_REACTIVE_COMP, *reactive_pipeline_layout);
    storage_layout(2, taa_sharpen_desc_layout, taa_sharpen_pipeline_layout, sizeof(float));
    taa_sharpen_pipeline = compute(TAA_SHARPEN_COMP, *taa_sharpen_pipeline_layout);
    taa_sharpen_ldr_pipeline = compute(TAA_SHARPEN_LDR_COMP, *taa_sharpen_pipeline_layout);
    {
        std::array<vk::DescriptorSetLayoutBinding, 7> bindings{};
        for (u32 i = 0; i < bindings.size(); ++i) {
            bindings[i] = {.binding = i,
                .descriptorType = i < 4 ? vk::DescriptorType::eCombinedImageSampler
                                        : vk::DescriptorType::eStorageImage,
                .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute};
        }
        taa_desc_layout = Check(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = u32(bindings.size()), .pBindings = bindings.data()}));
        const vk::PushConstantRange push{vk::ShaderStageFlagBits::eCompute, 0, 64};
        taa_pipeline_layout = Check(device.createPipelineLayoutUnique({
            .setLayoutCount = 1, .pSetLayouts = &*taa_desc_layout,
            .pushConstantRangeCount = 1, .pPushConstantRanges = &push}));
        taa_sampler = Check(device.createSamplerUnique({
            .magFilter = vk::Filter::eNearest, .minFilter = vk::Filter::eNearest,
            .mipmapMode = vk::SamplerMipmapMode::eNearest,
            .addressModeU = vk::SamplerAddressMode::eClampToEdge,
            .addressModeV = vk::SamplerAddressMode::eClampToEdge,
            .addressModeW = vk::SamplerAddressMode::eClampToEdge}));
        taa_pipeline = compute(TAA_COMP, *taa_pipeline_layout);
    }
}

void TemporalUpscaler::RecordTaa(vk::CommandBuffer cmdbuf, vk::ImageView color,
                                vk::ImageView depth) {
    // Make scene writes and the last storage-image history writes visible to sampled reads.
    const vk::MemoryBarrier2 inputs{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite |
                         vk::AccessFlagBits2::eShaderStorageWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead |
                         vk::AccessFlagBits2::eShaderStorageWrite,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1,.pMemoryBarriers = &inputs});
    // Histories alternate between reads and writes. Queue ordering plus this dependency
    // protects both the previous write and a reused destination's previous read.
    std::array<vk::ImageMemoryBarrier2, 2> barriers{};
    for (u32 i = 0; i < barriers.size(); ++i) {
        barriers[i] = {.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite |
                             vk::AccessFlagBits2::eShaderStorageWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead |
                             vk::AccessFlagBits2::eShaderStorageWrite,
            .oldLayout = reset ? vk::ImageLayout::eUndefined : vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = vk::Image(taa_history[i]),
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}};
    }
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = u32(barriers.size()),
                             .pImageMemoryBarriers = barriers.data()});
    const std::array<vk::ImageView, 7> views{
        color, depth, *motion_view, *taa_history_views[1 - taa_next],
        *output_view, *taa_history_views[taa_next], *opaque_view};
    std::array<vk::DescriptorImageInfo, 7> infos{};
    std::array<vk::WriteDescriptorSet, 7> writes{};
    for (u32 i = 0; i < infos.size(); ++i) {
        infos[i] = {.sampler = i < 4 ? *taa_sampler : vk::Sampler{},
                    .imageView = views[i], .imageLayout = vk::ImageLayout::eGeneral};
        writes[i] = {.dstBinding = i, .descriptorCount = 1,
            .descriptorType = i < 4 ? vk::DescriptorType::eCombinedImageSampler
                                    : vk::DescriptorType::eStorageImage,
            .pImageInfo = &infos[i]};
    }
    struct Params {
        std::array<float, 2> jitter;
        u32 reset, pad;
        std::array<std::array<float, 4>, 3> depth;
    } params{jitter, reset ? 1u : 0u, std::getenv("BB_TAA_DIAGNOSTICS") ?
                 u32(std::clamp(std::atoi(std::getenv("BB_TAA_DIAGNOSTICS")),1,3)) : 0u,
             camera_motion.TaaDepthParameters()};
    // Optional techniques for A/B in one run (BB_TOGGLE_FILE bits 51-54): tonemapped blending,
    // YCoCg clipping, variance clipping, 3x3 reconstruction. Measured in game on 2026-10-02
    // (static and panning camera, interleaved captures): none improved stability beyond run
    // noise; YCoCg clipping and the reconstruction made it worse. Default: all off.
    params.pad |= (BbToggle::Disabled(BbToggle::TaaTonemapBlend) ? 1u << 8 : 0u) |
                  (BbToggle::Disabled(BbToggle::TaaClip) ? 2u << 8 : 0u) |
                  (BbToggle::Disabled(BbToggle::TaaVariance) ? 4u << 8 : 0u) |
                  (BbToggle::Disabled(BbToggle::TaaFilter) ? 8u << 8 : 0u) |
                  (BbToggle::Disabled(BbToggle::TaaKeepNearerHistory) ? 16u << 8 : 0u);
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *taa_pipeline);
    if (params.pad & 0xffu) {
        static u32 diagnostic_frames = 0;
        if (diagnostic_frames++ < 16)
            std::printf("TAA diagnostic: reset=%u jitter=%.6f,%.6f mode=%u\n",
                        params.reset, jitter[0], jitter[1], params.pad);
    }
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *taa_pipeline_layout, 0, writes);
    cmdbuf.pushConstants(*taa_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0,
                         sizeof(params), &params);
    cmdbuf.dispatch((out_width + 7) / 8, (out_height + 7) / 8, 1);
    const auto& settings = BbSettings::Get();
    const float strength = std::clamp(settings.sharpness.load(), 0.0f, 2.0f);
    if (settings.sharpen && strength > 0.0f && !(params.pad & 0xffu)) {
        const vk::MemoryBarrier2 resolved{
            .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderStorageRead |
                             vk::AccessFlagBits2::eShaderStorageWrite};
        cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &resolved});
        const std::array<vk::DescriptorImageInfo, 2> sharpen_infos{{
            {.imageView = *taa_history_views[taa_next], .imageLayout = vk::ImageLayout::eGeneral},
            {.imageView = *output_view, .imageLayout = vk::ImageLayout::eGeneral}}};
        std::array<vk::WriteDescriptorSet, 2> sharpen_writes{};
        for (u32 i = 0; i < sharpen_writes.size(); ++i)
            sharpen_writes[i] = {.dstBinding = i, .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eStorageImage, .pImageInfo = &sharpen_infos[i]};
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *taa_sharpen_pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute,
                                    *taa_sharpen_pipeline_layout, 0, sharpen_writes);
        cmdbuf.pushConstants(*taa_sharpen_pipeline_layout, vk::ShaderStageFlagBits::eCompute,
                             0, sizeof(strength), &strength);
        cmdbuf.dispatch((out_width + 7) / 8, (out_height + 7) / 8, 1);
    }
    taa_next = 1 - taa_next;
}

// The commands of ExtraSharpen, from handles only: recorded at once or later by the recording thread.
static void RecordExtraSharpen(vk::CommandBuffer cmdbuf, vk::Image target, vk::Image copy,
                               vk::ImageView copy_view, vk::ImageView target_view,
                               vk::Pipeline pipeline, vk::PipelineLayout layout, u32 w, u32 h,
                               float strength) {
    const auto image_barrier = [&](vk::Image image, vk::ImageLayout old_layout,
                                   vk::PipelineStageFlags2 src, vk::AccessFlags2 src_access,
                                   vk::PipelineStageFlags2 dst, vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = src, .srcAccessMask = src_access,
            .dstStageMask = dst, .dstAccessMask = dst_access,
            .oldLayout = old_layout, .newLayout = vk::ImageLayout::eGeneral,
            .image = image, .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}};
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    constexpr auto all = vk::PipelineStageFlagBits2::eAllCommands;
    constexpr auto rw = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
    image_barrier(target, vk::ImageLayout::eGeneral, all, rw, vk::PipelineStageFlagBits2::eBlit,
                  vk::AccessFlagBits2::eTransferRead);
    image_barrier(copy, vk::ImageLayout::eUndefined, all, rw,
                  vk::PipelineStageFlagBits2::eBlit, vk::AccessFlagBits2::eTransferWrite);
    const vk::ImageBlit region{
        .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .srcOffsets = std::array{vk::Offset3D{}, vk::Offset3D{s32(w), s32(h), 1}},
        .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .dstOffsets = std::array{vk::Offset3D{}, vk::Offset3D{s32(w), s32(h), 1}},
    };
    cmdbuf.blitImage(target, vk::ImageLayout::eGeneral, copy, vk::ImageLayout::eGeneral, region,
                     vk::Filter::eNearest);
    image_barrier(copy, vk::ImageLayout::eGeneral,
                  vk::PipelineStageFlagBits2::eBlit, vk::AccessFlagBits2::eTransferWrite,
                  vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderStorageRead);
    image_barrier(target, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eBlit,
                  vk::AccessFlagBits2::eTransferRead, vk::PipelineStageFlagBits2::eComputeShader,
                  vk::AccessFlagBits2::eShaderStorageWrite);
    const std::array<vk::DescriptorImageInfo, 2> infos{{
        {.imageView = copy_view, .imageLayout = vk::ImageLayout::eGeneral},
        {.imageView = target_view, .imageLayout = vk::ImageLayout::eGeneral}}};
    std::array<vk::WriteDescriptorSet, 2> writes{};
    for (u32 i = 0; i < writes.size(); ++i)
        writes[i] = {.dstBinding = i, .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageImage, .pImageInfo = &infos[i]};
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, layout, 0, writes);
    cmdbuf.pushConstants(layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(strength), &strength);
    cmdbuf.dispatch((w + 7) / 8, (h + 7) / 8, 1);
    image_barrier(target, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                  vk::AccessFlagBits2::eShaderStorageWrite, all, rw);
}

void TemporalUpscaler::ExtraSharpen(vk::CommandBuffer cmdbuf, vk::Image target, bool ldr, u32 w,
                                    u32 h, vk::ImageView view, bool srgb_source, bool deferred) {
    const auto& settings = BbSettings::Get();
    // FSR 3/4 sharpen up to 1 themselves (their RCAS): this pass adds the rest. DLSS no longer
    // sharpens (its sharpness parameter is ignored since 2.5.1, preset K included): the whole
    // strength comes from here, so the launcher's Anti-aliasing sharpness works with DLSS too.
    // XeSS has no sharpening of its own either (and its DP4a path on non-Intel GPUs is soft).
    const float sharpness = std::clamp(settings.sharpness.load(), 0.0f, 2.0f);
    const float extra = (UseDlss() || UseXess()) ? sharpness : sharpness - 1.0f;
    if (!settings.sharpen || extra <= 0.0f) {
        return;
    }
    const auto device = instance.GetDevice();
    if (extra_sharpen_width != w || extra_sharpen_height != h) {
        // Retired command buffers may still read the old copy. `cmdbuf` stays open.
        scheduler.WaitSubmitted();
        extra_sharpen_view.reset();
        extra_sharpen_image = VideoCore::UniqueImage(device, instance.GetAllocator());
        extra_sharpen_image.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eR32G32B32A32Sfloat,
            .extent = {w, h, 1},
            .mipLevels = 1, .arrayLayers = 1, .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        extra_sharpen_view = Check(device.createImageViewUnique({
            .image = vk::Image(extra_sharpen_image), .viewType = vk::ImageViewType::e2D,
            .format = vk::Format::eR32G32B32A32Sfloat,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        extra_sharpen_width = w;
        extra_sharpen_height = h;
    }
    vk::ImageView target_view = *output_view;
    if (view) {
        // Another target than the UI image (SharpenDisplay) or output_image (HdrEarlyFrame).
        target_view = view;
    } else if (ldr) {
        if (!ui_storage_view) {
            // The UI image's own format may be sRGB; FSR 3 writes it through a UNORM view too.
            ui_storage_view = Check(device.createImageViewUnique({
                .image = target, .viewType = vk::ImageViewType::e2D,
                .format = vk::Format::eR8G8B8A8Unorm,
                .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
            }));
        }
        target_view = *ui_storage_view;
    }
    // An sRGB-format target: the blit linearises the copy; a negative strength tells the shader
    // to encode it again (the result is written as encoded values through the UNORM view).
    const float strength = srgb_source ? -extra : extra;
    const vk::Image copy = vk::Image(extra_sharpen_image);
    const vk::ImageView copy_view = *extra_sharpen_view;
    const vk::Pipeline pipeline = ldr ? *taa_sharpen_ldr_pipeline : *taa_sharpen_pipeline;
    const vk::PipelineLayout layout = *taa_sharpen_pipeline_layout;
    if (deferred) {
        scheduler.Record([=](vk::CommandBuffer recorded) {
            RecordExtraSharpen(recorded, target, copy, copy_view, target_view, pipeline, layout, w, h,
                               strength);
        });
        return;
    }
    RecordExtraSharpen(cmdbuf, target, copy, copy_view, target_view, pipeline, layout, w, h, strength);
}

void TemporalUpscaler::OnBlendedSceneDraw() {
    // The mask is opt-in (menu, BB_REACTIVE=1): in Uncharted 3 it marked the hazy distance and the desert, FSR 3.1
    // dropped its history there and the jitter shimmered (desert still view: ~20x the frame-to-frame change); on
    // Bloodborne's thin mist likewise. Toggle 1 << 27 switches it off.
    if (snapshot_taken || !scene_color || !Active() || !ReactiveOn()) {
        return;
    }
    snapshot_taken = true;
    auto& color = texture_cache.GetImage(scene_color);
    // With a live preset the scene is in the reduced proxy: the mask and the FSR context
    // must use that size, or each frame would recreate the context (native <-> reduced).
    const bool reduced = ReducedScene(color);
    const u32 ow = color.info.size.width, oh = color.info.size.height;
    // Scaled presets: the scene fills the top-left of its aligned targets (see RunScaled).
    const auto scene = Scaled() ? SceneSize(ow, oh) : std::array<u32, 2>{ow, oh};
    const u32 w = reduced ? scene_targets.Size().width : scene[0];
    const u32 h = reduced ? scene_targets.Size().height : scene[1];
    if (color.info.pixel_format != vk::Format::eR16G16B16A16Sfloat ||
        !(color.usage_flags & vk::ImageUsageFlagBits::eTransferSrc)) {
        return;
    }
    const auto rs = ResourceSize(w, h);
    if (!EnsureResources(rs[0], rs[1], Scaled() ? target_width : ow,
                         Scaled() ? target_height : oh, !Scaled())) {
        failed = true;
        return;
    }
    dispatch_width = w;
    dispatch_height = h;
    scheduler.EndRendering();
    vk::Image source = color.GetImage();
    vk::ImageLayout source_layout = vk::ImageLayout::eTransferSrcOptimal;
    if (reduced) {
        VideoCore::ImageViewInfo ci;
        ci.format = color.info.pixel_format;
        source = scene_targets.Read(scene_color, ci, vk::PipelineStageFlagBits2::eTransfer,
                                    vk::AccessFlagBits2::eTransferRead).image;
        source_layout = vk::ImageLayout::eGeneral;
    } else {
        runtime.Transit(&color, vk::ImageLayout::eTransferSrcOptimal,
                        vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
        runtime.FlushBarriers();
    }
    const vk::Image opaque = vk::Image(opaque_image);
    const vk::ImageCopy region{
        .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .extent = {w, h, 1},
    };
    // On the recording thread: direct recording here would move the rest of the scene there.
    scheduler.Record([opaque, source, source_layout, region](vk::CommandBuffer cmdbuf) {
        const auto to_general = [&](vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access,
                                    vk::ImageLayout old_layout, vk::PipelineStageFlags2 dst_stage,
                                    vk::AccessFlags2 dst_access) {
            const vk::ImageMemoryBarrier2 barrier{
                .srcStageMask = src_stage,
                .srcAccessMask = src_access,
                .dstStageMask = dst_stage,
                .dstAccessMask = dst_access,
                .oldLayout = old_layout,
                .newLayout = vk::ImageLayout::eGeneral,
                .image = opaque,
                .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
            };
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
        };
        // The previous frame's mask pass read it: wait for that before overwriting.
        to_general(vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eNone,
                   vk::ImageLayout::eUndefined, vk::PipelineStageFlagBits2::eTransfer,
                   vk::AccessFlagBits2::eTransferWrite);
        cmdbuf.copyImage(source, source_layout, opaque, vk::ImageLayout::eGeneral, region);
        to_general(vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite,
                   vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                   vk::AccessFlagBits2::eShaderRead);
    });
    opaque_valid = true;
}

void TemporalUpscaler::OnSceneComposite() {
    if (!opaque_valid || mask_ready || failed || !ReactiveOn()) {
        return;
    }
    auto& color = texture_cache.GetImage(scene_color);
    const bool reduced = ReducedScene(color);
    const auto scene = Scaled() ? SceneSize(color.info.size.width, color.info.size.height)
                                : std::array<u32, 2>{color.info.size.width, color.info.size.height};
    const u32 w = reduced ? scene_targets.Size().width : scene[0];
    const u32 h = reduced ? scene_targets.Size().height : scene[1];
    const auto rs = ResourceSize(w, h);
    if (rs[0] != width || rs[1] != height || w != dispatch_width || h != dispatch_height ||
        !(color.usage_flags & vk::ImageUsageFlagBits::eStorage)) {
        return;
    }
    scheduler.EndRendering();
    if (reduced) {
        VideoCore::ImageViewInfo ci;
        ci.format = color.info.pixel_format;
        const auto proxy = scene_targets.Read(scene_color, ci);
        mask_ready = RecordReactive(proxy.view);
        return;
    }
    const auto device = instance.GetDevice();
    const auto color_view = Check(device.createImageView({
        .image = vk::Image(color.backing->image),
        .viewType = vk::ImageViewType::e2D,
        .format = vk::Format::eR16G16B16A16Sfloat,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    }));
    runtime.Transit(&color, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
    runtime.FlushBarriers();
    mask_ready = RecordReactive(color_view);
    scheduler.DeferOperation([device, color_view] { device.destroyImageView(color_view); });
}

bool TemporalUpscaler::RecordReactive(vk::ImageView color_view) {
    if (!opaque_valid || !ReactiveOn()) {
        return false;
    }
    const vk::Image reactive = vk::Image(reactive_image);
    const vk::ImageView opaque = *opaque_view, mask = *reactive_view;
    const vk::Pipeline pipeline = *reactive_pipeline;
    const vk::PipelineLayout layout = *reactive_pipeline_layout;
    const u32 w = dispatch_width, h = dispatch_height;
    // Relative color change times the scale (default 1), zero below the threshold (0.2), at
    // most the maximum (0.9, never fully reactive) — the defaults of AMD's mask generator.
    const auto& settings = BbSettings::Get();
    const std::array<float, 3> params{settings.reactive_scale, settings.reactive_max,
                                      settings.reactive_threshold};
    if (static bool noted = false; !noted) {
        noted = true;
        std::printf("Upscaler: FSR 3.1 reactive mask on, %ux%u (scale %.2f, threshold %.2f, max %.2f; "
                    "BB_REACTIVE=0: off)\n", w, h, params[0], params[2], params[1]);
    }
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        const vk::ImageMemoryBarrier2 to_write{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eNone,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = reactive,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_write});
        const vk::DescriptorImageInfo opaque_info{.imageView = opaque,
                                                  .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo scene_info{.imageView = color_view,
                                                 .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo mask_info{.imageView = mask,
                                                .imageLayout = vk::ImageLayout::eGeneral};
        const std::array<vk::WriteDescriptorSet, 3> writes = {{
            {.dstBinding = 0,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &opaque_info},
            {.dstBinding = 1,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &scene_info},
            {.dstBinding = 2,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &mask_info},
        }};
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, layout, 0,
                                    writes);
        cmdbuf.pushConstants(layout, vk::ShaderStageFlagBits::eCompute, 0,
                             sizeof(params), params.data());
        cmdbuf.dispatch((w + 7) / 8, (h + 7) / 8, 1);
        const vk::ImageMemoryBarrier2 to_read{
            .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = reactive,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_read});
    });
    return true;
}

void TemporalUpscaler::Run() {
    if (auto* profiler = GpuProfiler::Get()) {
        const char* label = upscaler_in_use == BbSettings::UpscalerTaa
            ? "upscaler Run (TAA)" : "upscaler Run (FSR)";
        profiler->Mark(0xF5A0'0000ull ^ std::hash<std::string_view>{}(label),
                       [label] { return std::string{label}; });
    }
    auto& color = texture_cache.GetImage(scene_color);
    auto& depth = texture_cache.GetImage(camera_motion.Depth());
    const u32 iw = color.info.size.width, ih = color.info.size.height;
    // The game's own scene size (OwnScene): the scene colour is the render size; the output is the game's size, written
    // to the output-size copy the post-processing reads (with a copy of the depth).
    bool own = OwnScene() && iw == runtime_scene_own_width && ih == runtime_scene_own_height;
    // The depth copy: a blit where the GPU can blit the depth format (NVIDIA), else a full-screen draw writing depth
    // and stencil (AMD has no blit of D32_SFLOAT_S8_UINT). BB_SCENE_DEPTH_COPY=draw: the draw everywhere (tests).
    static const bool depth_draw_forced = [] {
        const char* env = std::getenv("BB_SCENE_DEPTH_COPY");
        return env && !std::strcmp(env, "draw");
    }();
    const bool depth_draw = own && (!depth_blit || depth_draw_forced);
    const u32 ow = own ? render_width : iw, oh = own ? render_height : ih;
    const bool reduced = ReducedScene(color) && scene_targets.EligibleScene(depth);
    const u32 w = reduced ? scene_targets.Size().width : iw;
    const u32 h = reduced ? scene_targets.Size().height : ih;
    if (color.info.pixel_format != vk::Format::eR16G16B16A16Sfloat ||
        depth.info.size.width != iw || depth.info.size.height != ih ||
        !(color.usage_flags & vk::ImageUsageFlagBits::eStorage)) {
        // bbport: say so once: this path silently did nothing in U1/U2 at native before the
        // launcher passed BB_OUTPUT_RES there (no anti-aliasing, only the jitter).
        static bool noted = false;
        if (!noted) {
            noted = true;
            std::printf("Upscaler: scene %ux%u (format %d, depth %ux%u) not taken: no anti-aliasing "
                        "on this path\n", ow, oh, int(color.info.pixel_format),
                        depth.info.size.width, depth.info.size.height);
        }
        return;
    }
    const auto rs = ResourceSize(w, h);
    if (!EnsureResources(rs[0], rs[1], ow, oh, true)) {
        failed = true;
        return;
    }
    dispatch_width = w;
    dispatch_height = h;
    post_depth_drawn = false;
    if (own) {
        EnsurePostCopies(ow, oh, depth.info.pixel_format);
        if (depth_draw) {
            static bool said = false;
            if (!said) {
                said = true;
                std::printf("Scene size: the depth copy is made by a draw (%s)\n",
                            depth_blit ? "BB_SCENE_DEPTH_COPY=draw" : "this GPU cannot blit the depth format");
            }
            const auto aspect = vk::ImageAspectFlagBits::eDepth |
                (post_depth_format == vk::Format::eD32SfloatS8Uint ? vk::ImageAspectFlagBits::eStencil
                                                                 : vk::ImageAspectFlags{});
            const auto barrier = [&](vk::ImageLayout from, vk::ImageLayout to) {
                const vk::ImageMemoryBarrier2 b{
                    .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                    .srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
                    .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                    .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
                    .oldLayout = from,
                    .newLayout = to,
                    .image = vk::Image(post_depth),
                    .subresourceRange = {aspect, 0, 1, 0, 1},
                };
                scheduler.Record([b](vk::CommandBuffer cmd) {
                    cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
                });
            };
            scheduler.EndRendering();
            runtime.Transit(&depth, vk::ImageLayout::eShaderReadOnlyOptimal, vk::PipelineStageFlagBits2::eFragmentShader,
                            vk::AccessFlagBits2::eShaderSampledRead);
            runtime.FlushBarriers();
            barrier(vk::ImageLayout::eUndefined, vk::ImageLayout::eDepthStencilAttachmentOptimal);
            scene_targets.ResampleDepth(depth.GetImage(), vk::Image(post_depth), depth, vk::Extent2D{ow, oh});
            barrier(vk::ImageLayout::eDepthStencilAttachmentOptimal, vk::ImageLayout::eGeneral);
            post_depth_drawn = true;
        }
    }
    UseProjectionJitter(w, h);
    {
        // bbport: the mode this path runs, once per change (tests can confirm FSR 4 / TAA / DLSS).
        static int last_mode = -1;
        const int mode = upscaler_in_use;
        if (mode != last_mode) {
            last_mode = mode;
            std::printf("Upscaler: %s on the scene, %ux%u -> %ux%u\n",
                        mode == BbSettings::UpscalerTaa    ? "TAA"
                        : mode == BbSettings::UpscalerDlss ? "DLSS"
                        : BbSettings::IsFsr4(mode)         ? "FSR 4"
                                                           : "FSR 3.1",
                        w, h, ow, oh);
        }
    }
    const auto depth_format = depth.info.pixel_format;
    const auto depth_view =
        CachedView(depth, depth_format, vk::ImageAspectFlagBits::eDepth);
    const auto color_view =
        CachedView(color, vk::Format::eR16G16B16A16Sfloat, vk::ImageAspectFlagBits::eColor);

    scheduler.EndRendering();
    runtime.Transit(&depth, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
    runtime.Transit(&color, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
    runtime.FlushBarriers();
    vk::Image input_color = color.GetImage(), input_depth = depth.GetImage();
    vk::ImageView input_color_view = color_view, input_depth_view = depth_view;
    vk::ImageView input_stencil_view = StencilView(depth);
    if (reduced) {
        VideoCore::ImageViewInfo ci;
        ci.format = color.info.pixel_format;
        const auto c = scene_targets.Read(scene_color, ci);
        ci.format = depth.info.pixel_format;
        const auto d = scene_targets.Read(camera_motion.Depth(), ci);
        input_color = c.image;
        input_depth = d.image;
        input_color_view = c.view;
        input_depth_view = d.view;
        // The proxy's stencil (SceneTargets::View: format S8 asks for the stencil aspect).
        ci.format = vk::Format::eS8Uint;
        input_stencil_view =
            input_stencil_view ? scene_targets.Read(camera_motion.Depth(), ci).view : vk::ImageView{};
    }
    const auto cmdbuf = scheduler.CommandBuffer();

    const auto own_barrier = [&](vk::Image image, vk::ImageLayout old_layout,
                                 vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access,
                                 vk::ImageLayout new_layout, vk::PipelineStageFlags2 dst_stage,
                                 vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 barrier{
            .srcStageMask = src_stage,
            .srcAccessMask = src_access,
            .dstStageMask = dst_stage,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = new_layout,
            .image = image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
    };
    const auto all = vk::PipelineStageFlagBits2::eAllCommands;
    const auto rw = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
    // Previous contents are not needed: the layouts start from undefined every frame.
    own_barrier(vk::Image(motion_image), vk::ImageLayout::eUndefined, all,
                vk::AccessFlagBits2::eNone, vk::ImageLayout::eGeneral,
                vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite);
    own_barrier(vk::Image(output_image), vk::ImageLayout::eUndefined, all,
                vk::AccessFlagBits2::eNone, vk::ImageLayout::eGeneral, all, rw);

    if (camera_motion.VelocityMode()) {
        camera_motion.RecordVelocity(cmdbuf, input_depth_view, *motion_view, w, h, 1.0f,
                                     input_stencil_view);
    } else {
        camera_motion.RecordMotion(cmdbuf, input_depth_view, *motion_view, w, h);
    }
    own_barrier(vk::Image(motion_image), vk::ImageLayout::eGeneral,
                vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite,
                vk::ImageLayout::eGeneral, all, vk::AccessFlagBits2::eShaderRead);

    // bbport (DLSS rework 3): camera cuts reset the history here too, as in the LDR path
    // (RunScaledVelocity); this path left them to the zero motion of the cut frame.
    if (camera_motion.VelocityMode() && camera_motion.ConsumeCut()) {
        reset = true;
        g_frames_since_cut = 0;
        g_fade_cut_ns.store(1, std::memory_order_relaxed); // a new fade-in window (FadeReset)
    }
    if (upscaler_in_use != BbSettings::UpscalerTaa) {
        ClampSceneEdges(cmdbuf, input_color, w, h);
    }
    const bool has_reactive = mask_ready || RecordReactive(input_color_view);

    const float frame_ms = FrameMs();

    bool dispatched = false;
    if (upscaler_in_use == BbSettings::UpscalerTaa) {
        RecordTaa(cmdbuf, input_color_view, input_depth_view);
        dispatched = true;
    } else if (UseFsr4()) {
        dispatched = RecordFsr4(cmdbuf, {input_color, input_color_view, w, h},
                                {input_depth, input_depth_view, w, h}, w, h, ow, oh, frame_ms);
    } else if (UseDlss()) {
        dispatched = RecordDlss(
            cmdbuf,
            {input_color, input_color_view, color.info.pixel_format, vk::ImageAspectFlagBits::eColor, w, h},
            {input_depth, input_depth_view, depth_format, vk::ImageAspectFlagBits::eDepth, w, h}, w, h,
            ow, oh, frame_ms, true);
    } else if (UseXess()) {
        dispatched = RecordXess(
            cmdbuf,
            {input_color, input_color_view, color.info.pixel_format, vk::ImageAspectFlagBits::eColor, w, h},
            {input_depth, input_depth_view, depth_format, vk::ImageAspectFlagBits::eDepth, w, h}, w, h,
            ow, oh, true);
    } else {
        FfxVkPortableUpscaleDispatchInfo info{};
        info.structSize = sizeof(info);
        info.commandBuffer = cmdbuf;
        info.color = Describe(input_color, color.info.pixel_format, w, h,
                              color.usage_flags, vk::ImageAspectFlagBits::eColor,
                              FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
        info.depth = Describe(input_depth, depth_format, w, h, depth.usage_flags,
                              vk::ImageAspectFlagBits::eDepth,
                              FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
        info.motionVectors = Describe(vk::Image(motion_image), vk::Format::eR16G16Sfloat, w, h,
                                      vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
                                      vk::ImageAspectFlagBits::eColor,
                                      FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
        info.output = Describe(vk::Image(output_image), vk::Format::eR16G16B16A16Sfloat, ow, oh,
                               vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                                   vk::ImageUsageFlagBits::eTransferSrc,
                               vk::ImageAspectFlagBits::eColor,
                               FFX_VK_PORTABLE_RESOURCE_STATE_UNORDERED_ACCESS);
        // Optional inputs, absent: a described but null image.
        info.exposure.structSize = sizeof(info.exposure);
        info.reactiveMask.structSize = sizeof(info.reactiveMask);
        if (has_reactive) {
            info.reactiveMask = Describe(vk::Image(reactive_image), vk::Format::eR8Unorm, w, h,
                                         vk::ImageUsageFlagBits::eStorage |
                                             vk::ImageUsageFlagBits::eSampled,
                                         vk::ImageAspectFlagBits::eColor,
                                         FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
        }
        info.transparencyAndCompositionMask.structSize = sizeof(info.transparencyAndCompositionMask);
        // Toggle 1 << 26 (tests): the opposite sign convention for FSR.
        const float sign = BbToggle::Disabled(1u << 26) ? -1.0f : 1.0f;
        info.jitterOffset = {sign * jitter[0], sign * jitter[1]};
        info.motionVectorScale = {1.0f, 1.0f};
        info.renderSize = {w, h};
        info.outputSize = {ow, oh};
        info.frameTimeMilliseconds = frame_ms;
        info.preExposure = 1.0f;
        info.cameraNear = camera_motion.Near();
        info.cameraFar = camera_motion.Far(camera_motion.VelocityMode() ? 10000.0f : 3000.0f);
        info.cameraVerticalFovRadians = camera_motion.VerticalFov();
        info.viewSpaceToMeters = 1.0f;
        // RCAS strength 0..1 (menu, BB_FSR_SHARPNESS); jitter at 1:1 softens the image slightly.
        // AMD's RCAS ends at 1; ExtraSharpen adds the rest of the menu's 0..2.
        info.sharpness = std::min(BbSettings::Get().sharpness.load(), 1.0f);
        info.enableSharpening = BbSettings::Get().sharpen ? VK_TRUE : VK_FALSE;
        info.reset = reset ? VK_TRUE : VK_FALSE;
        info.frameId = frame_id++;
    
        FfxVkPortableUpscaleCreateInfo create_info{};
        create_info.structSize = sizeof(create_info);
        create_info.flags = FFX_VK_PORTABLE_CONTEXT_HDR_COLOR_INPUT | FFX_VK_PORTABLE_CONTEXT_AUTO_EXPOSURE;
        create_info.maxRenderSize = {width, height}; // the context's (dynamic resolution: w x h is within it)
        create_info.maxOutputSize = {ow, oh};
        BbGpuCheckpoint(cmdbuf, "fsr3 upscale", ow, oh);
        if (const u64 issues = ffxVkPortableValidateUpscaleDispatchInfo(&create_info, &info)) {
            static bool printed = false;
            if (!printed) {
                printed = true;
                PrintIssues("dispatch", issues);
            }
            failed = true;
        } else if (ffxVkPortableUpscaleContextRecordDispatch(context, &info) !=
                   FFX_VK_PORTABLE_OK) {
            std::printf("Upscaler: FSR 3 dispatch failed\n");
            failed = true;
        } else {
            dispatched = true;
        }
        BbGpuCheckpoint(cmdbuf, "fsr3 upscale done", ow, oh);
    }
    if (dispatched) {
        // Diagnosis (BB_DUMP_TRIGGER): this path's inputs and output, and the jitter the upscaler was told.
        if (const int dump = DumpFrame(); dump >= 0) {
            const bool packed = color.info.pixel_format == vk::Format::eB10G11R11UfloatPack32;
            std::printf("Dump: frame %d jitter %.5f %.5f px, reset %d, input format %d, depth %#llx %ux%u, color %#llx %ux%u\n", dump, jitter[0],
                        jitter[1], int(reset), int(color.info.pixel_format),
                        static_cast<unsigned long long>(depth.info.guest_address), depth.info.size.width,
                        depth.info.size.height, static_cast<unsigned long long>(color.info.guest_address),
                        color.info.size.width, color.info.size.height);
            DumpImages(instance, scheduler, cmdbuf, dump,
                       {{input_color, w, h, packed ? 4u : 8u, "input", packed ? "b10g11r11f" : "rgba16f"},
                        {vk::Image(motion_image), w, h, 4, "motion", "rg16f"},
                        {vk::Image(output_image), ow, oh, 8, "output", "rgba16f"}});
            DumpImages(instance, scheduler, cmdbuf, dump,
                       {{input_depth, w, h, 4, "depth", "f32", vk::ImageAspectFlagBits::eDepth}});
            if (reduced && !packed) {
                // The game's own (output-size) scene color and depth: what the stand-ins were filled from.
                DumpImages(instance, scheduler, cmdbuf, dump,
                           {{color.GetImage(), ow, oh, 8, "nativecolor", "rgba16f"},
                            {depth.GetImage(), ow, oh, 4, "nativedepth", "f32", vk::ImageAspectFlagBits::eDepth}});
            }
            if (input_stencil_view) {
                DumpImages(instance, scheduler, cmdbuf, dump,
                           {{input_depth, w, h, 1, "stencil", "u8", vk::ImageAspectFlagBits::eStencil}});
            }
            if (has_reactive) {
                DumpImages(instance, scheduler, cmdbuf, dump,
                           {{vk::Image(reactive_image), w, h, 1, "reactive", "u8"}});
            }
            // The characters' own vectors (BB_CHARACTER_MOTION=1; layout General after the motion pass read them).
            if (Shader::MotionVectors::characters) {
                if (const vk::Image objects = camera_motion.ObjectMotionImage(w, h)) {
                    DumpImages(instance, scheduler, cmdbuf, dump, {{objects, w, h, 16, "objects", "rgba32f"}});
                }
            }
        }
        reset = false;
        dispatched_last_frame = true;
        // bbport (DLSS rework 3c): Native before post: sharpening the HDR scene here left the final
        // picture softer than before (the tonemap, bloom, depth of field and motion blur come after
        // it): the pass now runs on the finished display frame, before the UI (OnDrawRecorded ->
        // SharpenDisplay), where it ran when the upscaler worked on that frame.
        // BB_SHARPEN_AFTER_POST=0: here, on the HDR scene.
        static const bool after_post = [] {
            const char* env = std::getenv("BB_SHARPEN_AFTER_POST");
            const bool v = !(env && env[0] == '0');
            std::printf("Upscaler: sharpening after the post-processing at Native %s "
                        "(BB_SHARPEN_AFTER_POST)\n", v ? "on" : "off");
            return v;
        }();
        sharpen_pending = false;
        if (upscaler_in_use != BbSettings::UpscalerTaa) {
            if (early_native && after_post && hudless_hash && !sharpen_display_failed) {
                sharpen_pending = true;
            } else {
                ExtraSharpen(cmdbuf, vk::Image(output_image), false, ow, oh);
            }
        }
        // The result replaces the scene color's RGB (its alpha carries data for the post).
        own_barrier(vk::Image(output_image), vk::ImageLayout::eGeneral, all, rw,
                    vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
        vk::ImageView merge_target = color_view;
        if (own) {
            // The output-size copies: the scene colour stretched (its alpha is what the merge below keeps; the RGB is
            // replaced by the upscaler's output) and the depth with its stencil, nearest.
            runtime.Transit(&color, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eTransfer,
                            vk::AccessFlagBits2::eTransferRead);
            if (!post_depth_drawn) {
                runtime.Transit(&depth, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eTransfer,
                                vk::AccessFlagBits2::eTransferRead);
            }
            runtime.FlushBarriers();
            const auto depth_aspect = vk::ImageAspectFlagBits::eDepth |
                (post_depth_format == vk::Format::eD32SfloatS8Uint ? vk::ImageAspectFlagBits::eStencil
                                                                 : vk::ImageAspectFlags{});
            const auto copy_barrier = [&](vk::Image image, vk::ImageAspectFlags aspect, vk::ImageLayout from,
                                          vk::ImageLayout to) {
                const vk::ImageMemoryBarrier2 barrier{
                    .srcStageMask = all,
                    .srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
                    .dstStageMask = all,
                    .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
                    .oldLayout = from,
                    .newLayout = to,
                    .image = image,
                    .subresourceRange = {aspect, 0, 1, 0, 1},
                };
                cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
            };
            const auto stretch = [&](vk::Image from, vk::Image to, vk::ImageAspectFlags aspect, vk::Filter filter) {
                const vk::ImageBlit region{
                    .srcSubresource = {aspect, 0, 0, 1},
                    .srcOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(iw), s32(ih), 1}},
                    .dstSubresource = {aspect, 0, 0, 1},
                    .dstOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(ow), s32(oh), 1}},
                };
                cmdbuf.blitImage(from, vk::ImageLayout::eTransferSrcOptimal, to, vk::ImageLayout::eTransferDstOptimal,
                                 region, filter);
            };
            copy_barrier(vk::Image(post_color), vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eUndefined,
                         vk::ImageLayout::eTransferDstOptimal);
            stretch(color.GetImage(), vk::Image(post_color), vk::ImageAspectFlagBits::eColor, vk::Filter::eLinear);
            copy_barrier(vk::Image(post_color), vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eTransferDstOptimal,
                         vk::ImageLayout::eGeneral);
            if (!post_depth_drawn) {
                copy_barrier(vk::Image(post_depth), depth_aspect, vk::ImageLayout::eUndefined,
                             vk::ImageLayout::eTransferDstOptimal);
                stretch(depth.GetImage(), vk::Image(post_depth), depth_aspect, vk::Filter::eNearest);
                copy_barrier(vk::Image(post_depth), depth_aspect, vk::ImageLayout::eTransferDstOptimal,
                             vk::ImageLayout::eGeneral);
            }
            merge_target = PostColorView(vk::Format::eR16G16B16A16Sfloat, {});
            post_color_id = scene_color;
            post_depth_id = camera_motion.Depth();
            post_wrote = {1, 0}; // the merge below writes the colour copy
            static bool said = false;
            if (!said) {
                said = true;
                std::printf("Scene size: the post-processing reads output-size copies of the scene colour (the "
                            "upscaler's output, %ux%u -> %ux%u) and the scene depth\n", iw, ih, ow, oh);
            }
            post_phase = true;
        } else {
            runtime.Transit(&color, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                            vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
            runtime.FlushBarriers();
        }
        const vk::DescriptorImageInfo out_info{.imageView = *output_view,
                                               .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo scene_info{.imageView = merge_target,
                                                 .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo mask_info{.imageView = *reactive_view,
                                                .imageLayout = vk::ImageLayout::eGeneral};
        // Sampled for the debug view only; the object image falls back to the motion image.
        const vk::ImageView objects = camera_motion.ObjectMotionView();
        const vk::DescriptorImageInfo motion_info{.imageView = *motion_view,
                                                  .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo objects_info{
            .imageView = objects ? objects : *motion_view,
            .imageLayout = vk::ImageLayout::eGeneral};
        const std::array<vk::WriteDescriptorSet, 5> writes = {{
            {.dstBinding = 0,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &out_info},
            {.dstBinding = 1,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &scene_info},
            {.dstBinding = 2,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &mask_info},
            {.dstBinding = 3,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eSampledImage,
             .pImageInfo = &motion_info},
            {.dstBinding = 4,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eSampledImage,
             .pImageInfo = &objects_info},
        }};
        // Debug (menu or toggle 1 << 28): the reactive mask in red over a darkened frame;
        // or the motion vectors (menu).
        const int debug_view = BbSettings::Get().debug_view;
        const u32 mode = has_reactive && (debug_view == BbSettings::DebugReactive ||
                                          BbToggle::Disabled(1u << 28))
                             ? 1
                         : debug_view == BbSettings::DebugMotion ? 2
                                                                 : 0;
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *merge_pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *merge_pipeline_layout, 0,
                                    writes);
        cmdbuf.pushConstants(*merge_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0,
                             sizeof(mode), &mode);
        cmdbuf.dispatch((ow + 7) / 8, (oh + 7) / 8, 1);
    }
}

void TemporalUpscaler::CaptureFrameGen() {
    if (!camera_motion.Depth()) {
        return;
    }
    auto& depth = texture_cache.GetImage(camera_motion.Depth());
    const auto depth_view =
        CachedView(depth, depth.info.pixel_format, vk::ImageAspectFlagBits::eDepth);
    scheduler.EndRendering();
    runtime.Transit(&depth, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
    runtime.FlushBarriers();
    const auto cmdbuf = scheduler.CommandBuffer();
    const u32 w = depth.info.size.width, h = depth.info.size.height;
    {
        const auto [sw, sh] = SceneSize(w, h);
        UseProjectionJitter(sw, sh);
    }
    // The same motion vectors the upscaler computes: camera motion, previous minus current.
    vk::Extent2D capture{};
    if (const vk::ImageView motion =
            frame_generator->BeginCapture(cmdbuf, depth_view, w, h, capture)) {
        // A larger render taken at the frame's size: motion vectors in its pixels.
        const bool scaled = capture.width != w || capture.height != h;
        const float s = scaled ? float(capture.width) / float(w) : 1.0f;
        camera_motion.RecordVelocity(cmdbuf, scaled ? frame_generator->CaptureDepth() : depth_view,
                                     motion, capture.width, capture.height, s, StencilView(depth));
        frame_generator->EndCapture(cmdbuf,
                                    Active() ? std::array<float, 2>{jitter[0] * s, jitter[1] * s}
                                             : std::array<float, 2>{},
                                    camera_motion.Ready());
        Dlss::FrameGenCamera camera{};
        camera_motion.RealCamera(camera); // DLSS rework 9 (valid false without the camera)
        frame_generator->SetCaptureCamera(camera);
        frame_generator->SetCaptureClip(camera_motion.Near(), camera_motion.Far(10000.0f),
                                        camera_motion.VerticalFov());
    }
}

void TemporalUpscaler::OnDrawRecorded(u64 ps_hash, VideoCore::ImageId color) {
    // This draw starts the upscaler's next frame (OnFrameStart: it writes the display buffer);
    // the frame generator knows whether this frame's inputs were taken.
    if (!hudless_hash || u32(ps_hash) != hudless_hash || !color) {
        return;
    }
    // The finished frame before its UI: the sharpening the upscale left for it (Native before
    // post); frame generation's picture without UI then is the sharpened one, as the frame shown.
    // Scene HDR: the HDR copy of this pass (the Scene shadow) is the frame shown: the sharpening
    // goes to it, and the display frame is written again from it (HdrEarlyFrame).
    if (HdrEarlyFrame(color)) {
        sharpen_pending = false;
    }
    if (sharpen_pending) {
        sharpen_pending = false;
        SharpenDisplay(color);
    }
    if (!frame_generator || !frame_generator->Wanted()) {
        return;
    }
    // Upscaled at a patched size: the frame without UI is the upscaled one (RunScaledVelocity).
    if (velocity_pending) {
        return;
    }
    // Not here: the game's FXAA still draws into this buffer (full-screen passes, vertex shader
    // f585649d). Taken before the first UI draw (OnDraw) or when the frame is shown
    // (DisplayOverride), as the upscaled frames are (RunScaledVelocity).
    hudless_pending = true;
    hudless_color = color;
    hudless_address = texture_cache.GetImage(color).info.guest_address;
}

void TemporalUpscaler::CaptureHudlessNow(VideoCore::ImageId color, const char* where) {
    hudless_pending = false;
    if (!frame_generator || !frame_generator->Wanted() || !color) {
        return;
    }
    auto& image = texture_cache.GetImage(color);
    if (image.info.guest_address != hudless_address) {
        return;
    }
    if (static bool noted = false; !noted) {
        noted = true;
        std::printf("Frame generation: the picture without UI taken after the game's full-screen "
                    "passes (%s)\n", where);
    }
    scheduler.EndRendering();
    runtime.Transit(&image, vk::ImageLayout::eTransferSrcOptimal,
                    vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
    runtime.FlushBarriers();
    frame_generator->CaptureHudless(scheduler.CommandBuffer(), image.GetImage(),
                                    image.info.pixel_format, image.info.size.width,
                                    image.info.size.height);
}

// bbport (scene HDR where the upscaler runs before the post-processing: Native / DLAA in Uncharted
// 2 and 3, BB_SCALED_BEFORE_POST): the game's post-processing then works at the display's size, so
// the Scene shadow its last pass drew (RecordHdrShadow) already is the finished HDR frame; no
// upscale comes after it (RunScaledVelocity, where the scene HDR is taken otherwise, does not run).
// Here, right after that pass and before the UI: the sharpening left for the finished frame on the
// HDR scene (linear, as the upscaled HDR scene is sharpened in DispatchToUi), then the split: the
// display buffer gets the 8-bit frame the HUD draws over, made from the HDR scene (the composite at
// the flip finds the HUD by comparing with exactly that), the shadow the presenter's domain.
bool TemporalUpscaler::HdrEarlyFrame(VideoCore::ImageId color) {
    if (!hdr_scene || !early_native) {
        return false;
    }
    const bool drawn = scene_shadow.drawn;
    tone_shadow.drawn = scene_shadow.drawn = blur1_shadow.drawn = blur2_shadow.drawn = false;
    auto& image = texture_cache.GetImage(color);
    const auto format = image.info.pixel_format;
    const u32 w = image.info.size.width, h = image.info.size.height;
    const VAddr address = image.info.guest_address;
    const char* why = !drawn ? "no HDR copy of the pass was drawn"
                      : scene_shadow.width != w || scene_shadow.height != h
                            ? "the HDR copy has another size"
                      : format != vk::Format::eR8G8B8A8Unorm && format != vk::Format::eR8G8B8A8Srgb
                            ? "the frame is not an 8-bit one"
                      : !(image.usage_flags & vk::ImageUsageFlagBits::eStorage)
                            ? "the frame cannot be written by a compute pass"
                      : !FrameCapture::IsDisplayBuffer(address) ? "the pass does not draw a display buffer"
                                                                : nullptr;
    if (why) {
        static int noted = 0;
        if (noted < 4) {
            ++noted;
            std::printf("HDR: no scene HDR for a frame drawn before the UI at %ux%u: %s\n", w, h, why);
        }
        if (hdr_early && hdr_address == address) {
            hdr_frame = false; // the buffer holds an SDR frame now
        }
        return false;
    }
    const auto view = CachedView(image, vk::Format::eR8G8B8A8Unorm, vk::ImageAspectFlagBits::eColor);
    scheduler.EndRendering();
    runtime.Transit(&image, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
    runtime.FlushBarriers();
    const auto cmdbuf = scheduler.CommandBuffer();
    const bool sharpen = sharpen_pending && upscaler_in_use != BbSettings::UpscalerTaa;
    if (sharpen) {
        ExtraSharpen(cmdbuf, vk::Image(scene_shadow.image), false, w, h, *scene_shadow.view);
        static bool told = false;
        if (!told) {
            told = true;
            std::printf("HDR: the HDR scene is sharpened after the post-processing, before the UI "
                        "(strength %.2f)\n", BbSettings::Get().sharpness.load());
        }
    }
    RecordHdrSplit(cmdbuf, vk::Image(scene_shadow.image), *scene_shadow.view, image.GetImage(), view,
                   w, h);
    hdr_frame = true;
    hdr_early = true;
    hdr_early_color = color;
    hdr_early_flip = g_flips.load(std::memory_order_relaxed);
    hdr_address = address;
    static bool noted = false;
    if (!noted) {
        noted = true;
        std::printf("HDR: the HDR scene %ux%u after the post-processing is the frame shown (the "
                    "upscaler ran before it)\n", w, h);
    }
    return true;
}

void TemporalUpscaler::SharpenDisplay(VideoCore::ImageId color) {
    auto& image = texture_cache.GetImage(color);
    const auto format = image.info.pixel_format;
    if ((format != vk::Format::eR8G8B8A8Unorm && format != vk::Format::eR8G8B8A8Srgb) ||
        !(image.usage_flags & vk::ImageUsageFlagBits::eStorage)) {
        // Another kind of display buffer (HDR output): the pass goes back before the post.
        sharpen_display_failed = true;
        std::printf("Upscaler: the display frame (format %d) cannot be sharpened after the "
                    "post-processing: sharpening the scene before it\n", int(format));
        return;
    }
    const u32 w = image.info.size.width, h = image.info.size.height;
    // Encoded values through a UNORM view, as the upscaled UI image was sharpened.
    const auto view = CachedView(image, vk::Format::eR8G8B8A8Unorm, vk::ImageAspectFlagBits::eColor);
    scheduler.EndRendering();
    runtime.Transit(&image, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
    runtime.FlushBarriers();
    // Recorded in order by the recording thread: taking the command buffer here made the GPU
    // thread wait for that thread once more every frame (U3 market route at Native: 10 waits a
    // frame instead of 7.5, the dip about 4% lower). Not while the copy image must be (re)created
    // (ExtraSharpen then waits for the submitted work with its command buffer open), and not
    // with BB_SHARPEN_DISPLAY_DEFERRED=0.
    static const bool deferred_on = [] {
        const char* env = std::getenv("BB_SHARPEN_DISPLAY_DEFERRED");
        return !(env && env[0] == '0');
    }();
    const auto& settings = BbSettings::Get();
    const bool pass_runs = settings.sharpen && std::clamp(settings.sharpness.load(), 0.0f, 2.0f) -
                                                       ((UseDlss() || UseXess()) ? 0.0f : 1.0f) > 0.0f;
    const bool deferred = deferred_on && extra_sharpen_width == w && extra_sharpen_height == h;
    if (pass_runs) {
        ExtraSharpen(deferred ? vk::CommandBuffer{} : scheduler.CommandBuffer(), image.GetImage(), true,
                     w, h, view, format == vk::Format::eR8G8B8A8Srgb, deferred);
    }
    static bool noted = false;
    if (!noted) {
        noted = true;
        std::printf("Upscaler: display frame %ux%u (%s) sharpened after the post-processing, before "
                    "the UI (strength %.2f)\n", w, h,
                    format == vk::Format::eR8G8B8A8Srgb ? "sRGB" : "UNORM",
                    BbSettings::Get().sharpness.load());
    }
}

vk::ImageView TemporalUpscaler::StencilView(const VideoCore::Image& depth) {
    if (!(depth.aspect_mask & vk::ImageAspectFlagBits::eStencil)) {
        return {};
    }
    return CachedView(depth, depth.info.pixel_format, vk::ImageAspectFlagBits::eStencil);
}

vk::ImageView TemporalUpscaler::CachedView(const VideoCore::Image& image, vk::Format format,
                                           vk::ImageAspectFlags aspect) {
    const vk::Image handle = image.GetImage();
    ViewEntry* oldest = &view_cache[0];
    for (auto& entry : view_cache) {
        if (entry.view && entry.image == handle && entry.uid == image.image_uid &&
            entry.format == format && entry.aspect == aspect) {
            entry.last_use = ++view_uses;
            return entry.view;
        }
        if (entry.last_use < oldest->last_use) {
            oldest = &entry;
        }
    }
    const auto device = instance.GetDevice();
    if (oldest->view) {
        scheduler.DeferOperation([device, view = oldest->view] { device.destroyImageView(view); });
    }
    *oldest = {
        .image = handle,
        .uid = image.image_uid,
        .format = format,
        .aspect = aspect,
        .view = Check(device.createImageView({
            .image = handle,
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = {aspect, 0, 1, 0, 1},
        })),
        .last_use = ++view_uses,
    };
    return oldest->view;
}

} // namespace Vulkan

namespace Vulkan {

std::array<u32, 2> TemporalUpscaler::SceneSize(u32 w, u32 h) const {
    if (!scaled_session) return {render_width, render_height};
    // The game's own render size (scene constants); BB_RENDER_RES until the first camera.
    auto size = camera_motion.RenderSize();
    if (size[0] == 0 || size[1] == 0) {
        size = {render_width, render_height};
    }
    return {std::min(size[0], w), std::min(size[1], h)};
}

float TemporalUpscaler::SceneMipBias() const {
    if (!Active() || upscaler_in_use == BbSettings::UpscalerTaa) return 0.0f;
    const float render = float(BbSettings::Get().active_render_width.load());
    const float output = float(Scaled() || early_native ? target_width : 1920u);
    const float ratio = render > 0.0f && render < output ? std::log2(render / output) : 0.0f;
    // bbport: an extra DLSS mip bias (NVIDIA's DLSS programming guide 3.5 suggests
    // log2(render/display) - 1) is off by default: on every scene draw it made fine, high-contrast
    // textures (sand ripples, stone, foliage cut-outs) shimmer in fast motion (Uncharted 3's horse
    // rides), which the same guide warns about ("flickering and/or moire"). Off = the render/output
    // ratio only, as in 0.3.6.56. BB_DLSS_MIP_BIAS=<levels> (e.g. -1) for comparison.
    static const float dlss_extra = [] {
        const char* env = std::getenv("BB_DLSS_MIP_BIAS");
        const float v = env && env[0] ? static_cast<float>(std::atof(env)) : 0.0f;
        std::printf("Upscaler: DLSS extra mip bias %.2f (BB_DLSS_MIP_BIAS)\n", v);
        return std::clamp(v, -3.0f, 1.0f);
    }();
    // FSR quality fix 3 (2026-11-22): AMD's FSR integration guide asks for log2(render/display) - 1
    // (Quality -1.58, Performance -2, Native AA -1); FSR had the ratio only, a mip level softer than
    // that. BB_FSR_MIP_BIAS (FSR 3.1) and BB_FSR4_MIP_BIAS (FSR 4, which AMD documents with the same
    // formula) = the extra levels; 0 = as before. Defaults from the desert still view (2026-11-22 night): FSR 3.1
    // -1 (no steadiness cost measured, sharper texture); FSR 4 0 (with -1 its sand detail was less steady:
    // frame-to-frame detail correlation 0.79 vs 0.89 at 0, distant dunes 0.77 vs 0.62 change).
    static const auto fsr_extra = [](const char* name) {
        const char* env = std::getenv(name);
        const bool fsr4 = std::strcmp(name, "BB_FSR4_MIP_BIAS") == 0;
        const float v = env && env[0] ? static_cast<float>(std::atof(env)) : 0.0f;
        std::printf("Upscaler: %s extra mip bias %.2f (%s)\n",
                    std::strcmp(name, "BB_FSR4_MIP_BIAS") == 0 ? "FSR 4" : "FSR 3.1", v, name);
        return std::clamp(v, -3.0f, 1.0f);
    };
    if (UseDlss()) {
        return ratio + dlss_extra;
    }
    if (UseFsr4()) {
        static const float fsr4_extra = fsr_extra("BB_FSR4_MIP_BIAS");
        return ratio + fsr4_extra;
    }
    if (BbSettings::Get().upscaler == BbSettings::UpscalerFsr3) {
        static const float fsr3_extra = fsr_extra("BB_FSR_MIP_BIAS");
        return ratio + fsr3_extra;
    }
    return ratio;
}

bool TemporalUpscaler::ProjectionJitterOn() noexcept {
    const bool on = CameraMotion::ProjectionJitterActive();
    static bool noted = false, noted_fsr3 = false;
    if (!on && runtime_projection_jitter_slot && !noted_fsr3) {
        noted_fsr3 = true;
        std::printf("Upscaler: FSR 3.1 keeps the viewport / vertex shader jitter and its fixes "
                    "(BB_PROJECTION_JITTER_FSR3=0)\n");
    }
    if (on && !noted) {
        noted = true;
        std::printf("Upscaler: projection jitter on: jitter source = the game's projection, read back "
                    "from the velocity pass; viewport / vertex shader jitter and the per-pass jitter "
                    "fixes are off\n");
    }
    return on;
}

void TemporalUpscaler::UseProjectionJitter(u32 w, u32 h) {
    // The effective jitter set-up, once (the first upscaled scene frame: the game code is patched by then).
    static bool stated = false;
    if (!stated) {
        stated = true;
        const bool projection = CameraMotion::ProjectionJitterActive();
        const char* small = std::getenv("BB_JITTER_SMALL");
        std::printf("Upscaler: jitter source = %s; fade reset %s, fade no-jitter %s, motion dead zone %.3f px, "
                    "small-draw jitter %s (BB_DLSS_FADE_RESET, BB_DLSS_FADE_NOJITTER, BB_MOTION_DEADZONE, "
                    "BB_JITTER_SMALL)\n",
                    projection ? "the game's projection" : "viewport / vertex shaders (as 0.3.6.57)",
                    FadeFixOn("BB_DLSS_FADE_RESET") ? "on" : "off",
                    FadeFixOn("BB_DLSS_FADE_NOJITTER") ? "on" : "off", CameraMotion::MotionDeadzone(),
                    projection ? "not needed (no raster jitter)" : small && small[0] == '0' ? "off" : "on");
    }
    if (!ProjectionJitterOn()) {
        return;
    }
    // The jitter this frame was drawn with, as the velocity pass's projection shows it.
    const auto ndc = camera_motion.GiveProjectionJitter();
    jitter = {ndc[0] * 0.5f * float(w), -ndc[1] * 0.5f * float(h)};
    static int noted = 0;
    if (noted < 3 && (jitter[0] != 0.0f || jitter[1] != 0.0f)) {
        ++noted;
        std::printf("Upscaler: projection jitter read back: %.3f, %.3f px (%ux%u)\n", jitter[0],
                    jitter[1], w, h);
    }
}

bool TemporalUpscaler::Scaled() const {
    if (early_native) {
        return false; // render = output: the HDR path before post (Run)
    }
    return scaled_session || target_width != 1920 || target_height != 1080;
}

void TemporalUpscaler::OnColorTarget(VideoCore::ImageId color) {
    if (ui_phase || !camera_motion.Depth()) {
        return;
    }
    const auto& image = texture_cache.GetImage(color);
    const auto& depth = texture_cache.GetImage(camera_motion.Depth());
    if (image.info.pixel_format == vk::Format::eR8G8B8A8Unorm &&
        image.info.size.width == depth.info.size.width &&
        image.info.size.height == depth.info.size.height) {
        ldr_target = color;
    }
}

void TemporalUpscaler::OnDraw(u64 vs_hash, VideoCore::ImageId color,
                              VideoCore::ImageId depth, bool native_viewport) {
    // Velocity mode at a patched size: the first draw into the display buffer that is not a
    // full-screen pass (vertex shader f585649d: the final composite and its copies) is the UI.
    // The next frame's scene (a draw with the scene depth) ends the UI phase of the last one.
    // UI drawn into the display buffer with the scene depth (prompts in the world) keeps it.
    draw_vs = u32(vs_hash);
    // Frame generation's picture without UI: the finished frame, before this first UI draw.
    if (hudless_pending && color && u32(vs_hash) != 0xf585649du &&
        texture_cache.GetImage(color).info.guest_address == hudless_address) {
        CaptureHudlessNow(color, "at the first UI draw");
    }
    if (velocity_ui && ui_phase && depth && depth == velocity_depth && color != ui_color) {
        ui_phase = false;
    }
    if (velocity_pending && color &&
        texture_cache.GetImage(color).info.guest_address == velocity_address) {
        if (!velocity_display) {
            velocity_display = color; // the final composite (the display pass)
        }
        if (u32(vs_hash) != 0xf585649du) {
            static int noted = 0;
            if (noted++ < 2) {
                std::printf("Upscaler: upscale at the first UI draw (vs %08x)\n", u32(vs_hash));
            }
            BbDrawLogNote(" [UPSCALE-AT-UI]");
            RunScaledVelocity(velocity_display, color);
            return;
        }
    }
    if (!Scaled() && vs_hash == ui_trigger_vs) done_this_frame = true;
    if (!Scaled() || !color) {
        return;
    }
    if (ui_phase) {
        // A UI movie can start without stencil and enable it for later text/masks.
        if (color == ui_color && depth && depth != ui_depth) {
            EnsureUiResources(ui_width, ui_height, ui_format,
                              texture_cache.GetImage(depth).info.pixel_format);
            PrepareUiDepth(depth);
            ui_depth = depth;
        }
        return;
    }
    const auto& image = texture_cache.GetImage(color);
    const bool movie = vs_hash == ui_trigger_vs || UiComposition::MovieShader(vs_hash) ||
                       (scaled_session && native_viewport);
    const bool ui_draw = movie &&
        (image.info.pixel_format == vk::Format::eR8G8B8A8Unorm ||
         image.info.pixel_format == vk::Format::eR8G8B8A8Srgb) &&
        RenderTarget(image.info.size.width, image.info.size.height) &&
        !FrameCapture::IsDisplayBuffer(image.info.guest_address);
    switch (UiComposition::Choose(Scaled(), ui_draw,
                                  camera_motion.Ready() && ldr_target == color,
                                  Active() && !failed)) {
    case UiComposition::Background::None:
        return;
    case UiComposition::Background::Temporal:
        // 0.3.6.71: in velocity mode the scene is upscaled once a frame by RunScaledVelocity. At a
        // render size of exactly 1920x1080 the game's full-screen post passes match the UI viewport
        // (native_viewport) and their 8-bit target, so RunScaled ran a second evaluation mid-frame:
        // with scene HDR the two alternated HDR and 8-bit input and the DLSS/XeSS feature was made
        // again on every call (~8 fps); without HDR two pictures went into one history.
        if (camera_motion.VelocityMode()) {
            return;
        }
        RunScaled();
        if (ui_phase) {
            return;
        }
        // A failed FSR dispatch must not force UI text back to the scene resolution.
        [[fallthrough]];
    case UiComposition::Background::Copy:
        RunUiOnly(color, depth);
        return;
    }
}

void TemporalUpscaler::EnsureUiResources(u32 w, u32 h, vk::Format color, vk::Format depth) {
    const bool resized = w != ui_width || h != ui_height;
    const bool new_color = !ui_image || resized || color != ui_format;
    const bool new_depth = !ui_depth_image || resized || depth != ui_depth_format;
    if (!new_color && !new_depth) {
        return;
    }
    scheduler.Finish();
    const auto device = instance.GetDevice();
    const auto allocator = instance.GetAllocator();
    ui_width = w;
    ui_height = h;
    if (new_color) {
        ui_views.clear();
        ui_view.reset();
        ui_storage_view.reset();
        ui_image = VideoCore::UniqueImage(device, allocator);
        ui_image.Create(vk::ImageCreateInfo{
            .flags = vk::ImageCreateFlagBits::eMutableFormat | vk::ImageCreateFlagBits::eExtendedUsage,
            .imageType = vk::ImageType::e2D,
            .format = color,
            .extent = {w, h, 1},
            .mipLevels = 1, .arrayLayers = 1, .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
                     vk::ImageUsageFlagBits::eTransferSrc,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        ui_format = color;
    }
    if (new_depth) {
        ui_depth_view.reset();
        ui_depth_image = VideoCore::UniqueImage(device, allocator);
        ui_depth_image.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = depth,
            .extent = {w, h, 1},
            .mipLevels = 1, .arrayLayers = 1, .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eDepthStencilAttachment |
                     vk::ImageUsageFlagBits::eTransferDst,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        const auto aspect = vk::ImageAspectFlagBits::eDepth |
            (depth == vk::Format::eD32SfloatS8Uint ? vk::ImageAspectFlagBits::eStencil
                                                : vk::ImageAspectFlags{});
        ui_depth_view = Check(device.createImageViewUnique({
            .image = vk::Image(ui_depth_image), .viewType = vk::ImageViewType::e2D,
            .format = depth, .subresourceRange = {aspect, 0, 1, 0, 1},
        }));
        ui_depth_format = depth;
    }
    std::printf("UI: native composition %ux%u (scene %ux%u), independent of FSR history\n",
                w, h, render_width, render_height);
}

void TemporalUpscaler::PrepareUiDepth(VideoCore::ImageId depth_id) {
    scheduler.EndRendering();
    const auto aspect = vk::ImageAspectFlagBits::eDepth |
        (ui_depth_format == vk::Format::eD32SfloatS8Uint ? vk::ImageAspectFlagBits::eStencil
                                                      : vk::ImageAspectFlags{});
    // Copy depth if blit is supported; otherwise just clear it (UI depth test still works).
    const bool copy = depth_id && depth_blit &&
        texture_cache.GetImage(depth_id).info.pixel_format == ui_depth_format;
    if (copy) {
        runtime.Transit(&texture_cache.GetImage(depth_id), vk::ImageLayout::eTransferSrcOptimal,
                        vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
        runtime.FlushBarriers();
    }
    const auto cmd = scheduler.CommandBuffer();
    const vk::ImageSubresourceRange range{aspect, 0, 1, 0, 1};
    vk::ImageMemoryBarrier2 barrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eTransferDstOptimal,
        .image = vk::Image(ui_depth_image), .subresourceRange = range,
    };
    cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
    cmd.clearDepthStencilImage(vk::Image(ui_depth_image), vk::ImageLayout::eTransferDstOptimal,
                               {.depth = 1.0f, .stencil = 0}, range);
    if (copy) {
        barrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
        barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
        barrier.oldLayout = vk::ImageLayout::eTransferDstOptimal;
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
        const auto& source = texture_cache.GetImage(depth_id);
        const vk::ImageBlit region{
            .srcSubresource = {vk::ImageAspectFlagBits::eDepth, 0, 0, 1},
            .srcOffsets = std::array{vk::Offset3D{0, 0, 0},
                vk::Offset3D{s32(source.info.size.width), s32(source.info.size.height), 1}},
            .dstSubresource = {vk::ImageAspectFlagBits::eDepth, 0, 0, 1},
            .dstOffsets = std::array{vk::Offset3D{0, 0, 0},
                vk::Offset3D{s32(ui_width), s32(ui_height), 1}},
        };
        cmd.blitImage(vk::Image(source.backing->image), vk::ImageLayout::eTransferSrcOptimal,
                      vk::Image(ui_depth_image), vk::ImageLayout::eTransferDstOptimal,
                      region, vk::Filter::eNearest);
    }
    // Without blit support, UI depth is cleared but not copied from the scene.
    // UI elements will still depth-test correctly against the cleared buffer.
    barrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
    barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
    barrier.dstStageMask = vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                           vk::PipelineStageFlagBits2::eLateFragmentTests;
    barrier.dstAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentRead |
                            vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
    barrier.oldLayout = vk::ImageLayout::eTransferDstOptimal;
    barrier.newLayout = vk::ImageLayout::eGeneral;
    cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
}

void TemporalUpscaler::RunUiOnly(VideoCore::ImageId color_id, VideoCore::ImageId depth_id) {
    if (auto* profiler = GpuProfiler::Get()) {
        profiler->Mark(0xF5A1'0000ull, [] { return std::string{"upscaler RunUiOnly"}; });
    }
    const auto& color = texture_cache.GetImage(color_id);
    const auto depth_format = depth_id ? texture_cache.GetImage(depth_id).info.pixel_format
                                      : vk::Format::eD32SfloatS8Uint;
    EnsureUiResources(target_width, target_height, color.info.pixel_format, depth_format);
    PrepareUiDepth(depth_id);
    // Copy only the background already drawn. The subsequent menu/HUD/text draws execute
    // directly at output resolution, including frames with no scene or camera at all.
    vk::Image source = color.GetImage();
    auto source_layout = vk::ImageLayout::eTransferSrcOptimal;
    u32 source_width = color.info.size.width, source_height = color.info.size.height;
    if ((!scaled_session || EarlyScaled()) && camera_motion.Depth() && scene_targets.Reduced() &&
        scene_targets.EligibleScene(color)) {
        VideoCore::ImageViewInfo view;
        view.format = color.info.pixel_format;
        const auto proxy = scene_targets.Read(color_id, view,
                                              vk::PipelineStageFlagBits2::eTransfer,
                                              vk::AccessFlagBits2::eTransferRead);
        source = proxy.image;
        source_layout = proxy.layout;
        source_width = render_width;
        source_height = render_height;
    } else {
        runtime.Transit(&texture_cache.GetImage(color_id), vk::ImageLayout::eTransferSrcOptimal,
                        vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
        runtime.FlushBarriers();
    }
    const auto cmd = scheduler.CommandBuffer();
    vk::ImageMemoryBarrier2 barrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eTransferDstOptimal,
        .image = vk::Image(ui_image),
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    };
    cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
    const vk::ImageBlit region{
        .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .srcOffsets = std::array{vk::Offset3D{0, 0, 0},
            vk::Offset3D{s32(source_width), s32(source_height), 1}},
        .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .dstOffsets = std::array{vk::Offset3D{0, 0, 0},
            vk::Offset3D{s32(ui_width), s32(ui_height), 1}},
    };
    cmd.blitImage(source, source_layout,
                  vk::Image(ui_image), vk::ImageLayout::eTransferDstOptimal, region,
                  vk::Filter::eLinear);
    barrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
    barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
    barrier.dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
    barrier.dstAccessMask = vk::AccessFlagBits2::eColorAttachmentRead |
                            vk::AccessFlagBits2::eColorAttachmentWrite;
    barrier.oldLayout = vk::ImageLayout::eTransferDstOptimal;
    barrier.newLayout = vk::ImageLayout::eGeneral;
    cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
    reset = true; // returning to 3D must not reuse history from before a menu/loading screen
    done_this_frame = ui_phase = true;
    ui_color = color_id;
    ui_depth = depth_id;
    hdr_frame = false; // ui_image holds an SDR frame now
}

void TemporalUpscaler::RunScaled() {
    if (auto* profiler = GpuProfiler::Get()) {
        const char* label = upscaler_in_use == BbSettings::UpscalerTaa
            ? "upscaler RunScaled (TAA)" : "upscaler RunScaled (FSR)";
        profiler->Mark(0xF5A0'0000ull ^ std::hash<std::string_view>{}(label),
                       [label] { return std::string{label}; });
    }
    auto& color = texture_cache.GetImage(ldr_target);
    auto& depth = texture_cache.GetImage(camera_motion.Depth());
    // The scene fills the top-left w x h of its targets (iw x ih, aligned by the game).
    const u32 iw = color.info.size.width, ih = color.info.size.height;
    const auto [w, h] = SceneSize(iw, ih);
    const u32 ow = target_width, oh = target_height;
    if (depth.info.size.width != iw || depth.info.size.height != ih || w > ow || h > oh) {
        return;
    }
    if (!EnsureResources(w, h, ow, oh, false)) {
        failed = true;
        return;
    }
    EnsureUiResources(ow, oh, color.info.pixel_format, depth.info.pixel_format);
    PrepareUiDepth(camera_motion.Depth());
    const auto depth_format = depth.info.pixel_format;
    // Views kept across frames: FSR 4 registers images by view in a registry of eight.
    vk::Image depth_image = depth.GetImage(), color_image = color.GetImage();
    vk::ImageView depth_view{}, color_view{};
    u32 source_width = iw, source_height = ih;
    if (!scaled_session) {
        VideoCore::ImageViewInfo ci, di;
        ci.format = color.info.pixel_format;
        di.format = depth_format;
        const auto cp = scene_targets.Read(ldr_target, ci);
        const auto dp = scene_targets.Read(camera_motion.Depth(), di);
        color_image = cp.image;
        color_view = cp.view;
        depth_image = dp.image;
        depth_view = dp.view;
        source_width = w;
        source_height = h;
    } else {
        depth_view = CachedView(depth, depth_format, vk::ImageAspectFlagBits::eDepth);
        color_view = CachedView(color, color.info.pixel_format, vk::ImageAspectFlagBits::eColor);
        runtime.Transit(&depth, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                        vk::AccessFlagBits2::eShaderRead);
        runtime.Transit(&color, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                        vk::AccessFlagBits2::eShaderRead);
        runtime.FlushBarriers();
    }

    scheduler.EndRendering();
    const auto cmdbuf = scheduler.CommandBuffer();
    const auto barrier = [&](vk::Image image, vk::ImageAspectFlags aspect,
                             vk::ImageLayout old_layout, vk::PipelineStageFlags2 src_stage,
                             vk::AccessFlags2 src_access, vk::ImageLayout new_layout,
                             vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = src_stage,
            .srcAccessMask = src_access,
            .dstStageMask = dst_stage,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = new_layout,
            .image = image,
            .subresourceRange = {aspect, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    const auto all = vk::PipelineStageFlagBits2::eAllCommands;
    const auto color_access = vk::AccessFlagBits2::eColorAttachmentRead |
                              vk::AccessFlagBits2::eColorAttachmentWrite;
    const auto rw = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
    // The previous frame's display pass read it: all commands before.
    barrier(vk::Image(ui_image), vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eUndefined,
            all, vk::AccessFlagBits2::eNone, vk::ImageLayout::eGeneral, all, rw);
    barrier(vk::Image(motion_image), vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eUndefined,
            all, vk::AccessFlagBits2::eNone, vk::ImageLayout::eGeneral,
            vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite);
    camera_motion.RecordMotion(cmdbuf, depth_view, *motion_view, w, h);
    barrier(vk::Image(motion_image), vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eGeneral,
            vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite,
            vk::ImageLayout::eGeneral, all, vk::AccessFlagBits2::eShaderRead);

    const bool ok = DispatchToUi(cmdbuf, color, depth, color_image, color_view,
                                 color.info.pixel_format, depth_image, depth_view, source_width,
                                 source_height, w, h, ow, oh);
    done_this_frame = true; // the UI is not jittered
    hdr_frame = false;      // bbport: ui_image holds an SDR frame now
    if (ok) {
        ui_phase = true;
        ui_color = ldr_target;
        ui_depth = camera_motion.Depth();
    }
}

bool TemporalUpscaler::DispatchToUi(vk::CommandBuffer cmdbuf, const VideoCore::Image& color,
                                    const VideoCore::Image& depth, vk::Image color_image,
                                    vk::ImageView color_view, vk::Format color_format,
                                    vk::Image depth_image, vk::ImageView depth_view,
                                    u32 source_width, u32 source_height, u32 w, u32 h, u32 ow,
                                    u32 oh, bool hdr_input) {
    const auto depth_format = depth.info.pixel_format;
    const auto barrier = [&](vk::Image image, vk::ImageAspectFlags aspect,
                             vk::ImageLayout old_layout, vk::PipelineStageFlags2 src_stage,
                             vk::AccessFlags2 src_access, vk::ImageLayout new_layout,
                             vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = src_stage,
            .srcAccessMask = src_access,
            .dstStageMask = dst_stage,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = new_layout,
            .image = image,
            .subresourceRange = {aspect, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    const auto all = vk::PipelineStageFlagBits2::eAllCommands;
    const auto color_access = vk::AccessFlagBits2::eColorAttachmentRead |
                              vk::AccessFlagBits2::eColorAttachmentWrite;
    const auto rw = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
    const float frame_ms = FrameMs();

    // bbport: FSR 4 writes its HDR-format output, copied into the output-size UI image.
    if (UseFsr4() || UseDlss() || UseXess() ||
        upscaler_in_use == BbSettings::UpscalerTaa) {
        barrier(vk::Image(output_image), vk::ImageAspectFlagBits::eColor,
                vk::ImageLayout::eUndefined, all, vk::AccessFlagBits2::eNone,
                vk::ImageLayout::eGeneral, all, rw);
        bool ok4 = true;
        if (upscaler_in_use == BbSettings::UpscalerTaa) {
            RecordTaa(cmdbuf, color_view, depth_view);
        } else if (UseDlss()) {
            ok4 = RecordDlss(cmdbuf,
                             {color_image, color_view, color_format,
                              vk::ImageAspectFlagBits::eColor, source_width, source_height},
                             {depth_image, depth_view, depth_format, vk::ImageAspectFlagBits::eDepth,
                              source_width, source_height},
                             w, h, ow, oh, frame_ms, hdr_input);
        } else if (UseXess()) {
            ok4 = RecordXess(cmdbuf,
                             {color_image, color_view,
                              hdr_input ? color_format : color.info.pixel_format,
                              vk::ImageAspectFlagBits::eColor, source_width, source_height},
                             {depth_image, depth_view, depth_format, vk::ImageAspectFlagBits::eDepth,
                              source_width, source_height},
                             w, h, ow, oh, hdr_input);
        } else {
            ok4 = RecordFsr4(cmdbuf, {color_image, color_view, source_width, source_height},
                            {depth_image, depth_view, source_width, source_height}, w, h, ow,
                            oh, frame_ms);
        }
        if (ok4) {
            if (upscaler_in_use != BbSettings::UpscalerTaa) {
                ExtraSharpen(cmdbuf, vk::Image(output_image), false, ow, oh);
            }
            if (hdr_input) {
                // bbport (scene HDR): the 8-bit frame for the HUD from the HDR scene.
                RecordHdrSplit(cmdbuf, vk::Image(output_image), *output_view, vk::Image(ui_image),
                               UiStorageView(), ow, oh);
                hdr_early = false;
            } else {
                barrier(vk::Image(output_image), vk::ImageAspectFlagBits::eColor,
                        vk::ImageLayout::eGeneral, all, rw, vk::ImageLayout::eGeneral,
                        vk::PipelineStageFlagBits2::eBlit, vk::AccessFlagBits2::eTransferRead);
                barrier(vk::Image(ui_image), vk::ImageAspectFlagBits::eColor,
                        vk::ImageLayout::eGeneral, all, rw, vk::ImageLayout::eGeneral,
                        vk::PipelineStageFlagBits2::eBlit, vk::AccessFlagBits2::eTransferWrite);
                const vk::ImageBlit region{
                    .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                    .srcOffsets = std::array{vk::Offset3D{0, 0, 0},
                                             vk::Offset3D{s32(ow), s32(oh), 1}},
                    .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                    .dstOffsets = std::array{vk::Offset3D{0, 0, 0},
                                             vk::Offset3D{s32(ow), s32(oh), 1}},
                };
                cmdbuf.blitImage(vk::Image(output_image), vk::ImageLayout::eGeneral,
                                 vk::Image(ui_image), vk::ImageLayout::eGeneral, region,
                                 vk::Filter::eNearest);
                barrier(vk::Image(ui_image), vk::ImageAspectFlagBits::eColor,
                        vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eBlit,
                        vk::AccessFlagBits2::eTransferWrite, vk::ImageLayout::eGeneral,
                        vk::PipelineStageFlagBits2::eColorAttachmentOutput, color_access);
            }
            reset = false;
            dispatched_last_frame = true;
            // bbport diagnosis (BB_DUMP_AFTER_CUT=1 with BB_DUMP_DIR): the upscaler's images 30, 90,
            // 180 and 600 frames after each camera cut, named by that frame count (+1000 per cut).
            int dump = DumpFrame();
            {
                static const bool after_cut = std::getenv("BB_DUMP_AFTER_CUT") != nullptr;
                static int cuts = 0;
                if (g_frames_since_cut == 0) {
                    ++cuts;
                }
                const int f = g_frames_since_cut++;
                if (after_cut && dump < 0 && (f == 30 || f == 90 || f == 180 || f == 300 || f == 450 || f == 600 || f == 900 || f == 1500)) {
                    dump = cuts * 1000 + f;
                }
            }
            if (dump >= 0) {
                DumpImages(instance, scheduler, cmdbuf, dump,
                           {{color_image, source_width, source_height, 4, "input", "rgba"},
                            {vk::Image(motion_image), w, h, 4, "motion", "rg16f"},
                            {vk::Image(output_image), ow, oh, 8, "output", "rgba16f"}});
                DumpImages(instance, scheduler, cmdbuf, dump,
                           {{depth_image, source_width, source_height, 4, "depth", "f32",
                             vk::ImageAspectFlagBits::eDepth}});
                // The stencil the motion vectors read (the scene's own depth target: scaled
                // sessions, BeforeDisplayPass).
                if (depth_image == depth.GetImage() &&
                    (depth.aspect_mask & vk::ImageAspectFlagBits::eStencil)) {
                    DumpImages(instance, scheduler, cmdbuf, dump,
                               {{depth_image, source_width, source_height, 1, "stencil", "u8",
                                 vk::ImageAspectFlagBits::eStencil}});
                }
                if (upscaler_in_use == BbSettings::UpscalerTaa &&
                    std::getenv("BB_TAA_DIAGNOSTICS")) {
                    DumpImages(instance, scheduler, cmdbuf, dump,
                               {{vk::Image(taa_history[taa_next]),ow,oh,16,
                                 "previous_history","rgba32f"},
                                {vk::Image(opaque_image),ow,oh,8,"history_sample","rgba16f"}});
                }
                // ObjectMotion's attachment can be in a different resolution from the FSR
                // inputs: only dump it when it matches, to avoid an out-of-bounds GPU copy.
                if (const auto object = camera_motion.ObjectMotionImage(w, h); object) {
                    DumpImages(instance, scheduler, cmdbuf, dump,
                               {{object, w, h, 16, "objects", "rgba32f"}});
                }
            }
        }
        return ok4;
    }

    const auto& settings = BbSettings::Get();
    FfxVkPortableUpscaleDispatchInfo info{};
    info.structSize = sizeof(info);
    info.commandBuffer = cmdbuf;
    info.color = Describe(color_image, color_format, source_width, source_height,
                          color.usage_flags, vk::ImageAspectFlagBits::eColor,
                          FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
    info.depth = Describe(depth_image, depth_format, source_width, source_height, depth.usage_flags,
                          vk::ImageAspectFlagBits::eDepth,
                          FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
    info.motionVectors = Describe(vk::Image(motion_image), vk::Format::eR16G16Sfloat, w, h,
                                  vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
                                  vk::ImageAspectFlagBits::eColor,
                                  FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
    info.output = Describe(vk::Image(ui_image), vk::Format::eR8G8B8A8Unorm, ow, oh,
                           vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                               vk::ImageUsageFlagBits::eColorAttachment,
                           vk::ImageAspectFlagBits::eColor,
                           FFX_VK_PORTABLE_RESOURCE_STATE_UNORDERED_ACCESS);
    info.exposure.structSize = sizeof(info.exposure);
    info.reactiveMask.structSize = sizeof(info.reactiveMask);
    if (mask_ready && ReactiveOn()) {
        info.reactiveMask = Describe(vk::Image(reactive_image), vk::Format::eR8Unorm, w, h,
            vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
            vk::ImageAspectFlagBits::eColor, FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
    }

    info.transparencyAndCompositionMask.structSize = sizeof(info.transparencyAndCompositionMask);
    const float sign = BbToggle::Disabled(1u << 26) ? -1.0f : 1.0f;
    info.jitterOffset = {sign * jitter[0], sign * jitter[1]};
    info.motionVectorScale = {1.0f, 1.0f};
    info.renderSize = {w, h};
    info.outputSize = {ow, oh};
    info.frameTimeMilliseconds = frame_ms;
    info.preExposure = 1.0f;
    info.cameraNear = camera_motion.Near();
    info.cameraFar = camera_motion.Far(3000.0f);
    info.cameraVerticalFovRadians = camera_motion.VerticalFov();
    info.viewSpaceToMeters = 1.0f;
    info.sharpness = std::min(settings.sharpness.load(), 1.0f);
    info.enableSharpening = settings.sharpen ? VK_TRUE : VK_FALSE;
    info.reset = reset ? VK_TRUE : VK_FALSE;
    info.frameId = frame_id++;

    FfxVkPortableUpscaleCreateInfo create_info{};
    create_info.structSize = sizeof(create_info);
    create_info.maxRenderSize = {w, h};
    create_info.maxOutputSize = {ow, oh};
    bool ok = false;
    BbGpuCheckpoint(cmdbuf, "fsr3 scaled upscale", ow, oh);
    if (const u64 issues = ffxVkPortableValidateUpscaleDispatchInfo(&create_info, &info)) {
        PrintIssues("scaled dispatch", issues);
        failed = true;
    } else if (ffxVkPortableUpscaleContextRecordDispatch(context, &info) != FFX_VK_PORTABLE_OK) {
        std::printf("Upscaler: FSR 3 scaled dispatch failed\n");
        failed = true;
    } else {
        BbGpuCheckpoint(cmdbuf, "fsr3 scaled upscale done", ow, oh);
        ok = true;
        reset = false;
        dispatched_last_frame = true;
        ExtraSharpen(cmdbuf, vk::Image(ui_image), true, ow, oh);
    }
    barrier(vk::Image(ui_image), vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eGeneral, all,
            rw, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            color_access);

    return ok;
}


void TemporalUpscaler::BeforeDisplayPass(VAddr display) {
    // Every draw into a display buffer passes here; the frame's first one still has the depth
    // and camera (OnDisplayPass clears them). Later ones (Uncharted's full-screen copies before
    // the UI) keep the pending upscale.
    // Scene HDR, upscaler before post (HdrEarlyFrame): a draw into that frame's buffer once it was
    // shown starts another picture there (a menu, the next scene frame: its own HDR copy follows).
    // The frame's own UI comes before its flip.
    if (hdr_frame && hdr_early && display == hdr_address &&
        g_flips.load(std::memory_order_relaxed) != hdr_early_flip) {
        hdr_frame = false;
    }
    if (!camera_motion.Depth()) {
        return;
    }
    velocity_pending = false;
    TakeUpscalerChoice(); // before this frame's resources and velocity are made for it
    // Drawn again by this frame's pass after the tone pass. Not the motion blur shadows: this
    // runs at that pass's own start, after the blur (they are cleared after the upscale, or by
    // HdrEarlyFrame where the upscale ran before the post-processing).
    scene_shadow.drawn = false;
    if (!scaled_session || early_native || !camera_motion.VelocityMode() || failed || !Active() ||
        !camera_motion.Ready()) {
        return;
    }
    auto& depth = texture_cache.GetImage(camera_motion.Depth());
    const auto [w, h] = SceneSize(depth.info.size.width, depth.info.size.height);
    const u32 ow = target_width, oh = target_height;
    if (w > ow || h > oh) {
        return;
    }
    if (!EnsureResources(w, h, ow, oh, false)) {
        failed = true;
        return;
    }
    const auto depth_view = CachedView(depth, depth.info.pixel_format,
                                       vk::ImageAspectFlagBits::eDepth);
    scheduler.EndRendering();
    runtime.Transit(&depth, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
    runtime.FlushBarriers();
    // perf11: recorded in order by the Vulkan recording thread (the constants are taken now):
    // the raw command buffer made the draw recording thread wait for that thread to run dry
    // once a frame. Off by default (perf11 ABBA: -0.4%, noise; the other per-frame sync stays):
    // BB_UPSCALER_DEFER=1 turns it on.
    static const bool defer = [] {
        const char* env = std::getenv("BB_UPSCALER_DEFER");
        return env && env[0] == '1';
    }();
    const vk::ImageView stencil_view = StencilView(depth);
    if (defer) {
        camera_motion.RecordVelocityDeferred(vk::Image(motion_image), depth_view, *motion_view, w,
                                             h, stencil_view);
    } else {
        const auto cmdbuf = scheduler.CommandBuffer();
        vk::ImageMemoryBarrier2 b{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eNone,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = vk::Image(motion_image),
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
        camera_motion.RecordVelocity(cmdbuf, depth_view, *motion_view, w, h, 1.0f, stencil_view);
        b.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader;
        b.srcAccessMask = vk::AccessFlagBits2::eShaderWrite;
        b.dstStageMask = vk::PipelineStageFlagBits2::eAllCommands;
        b.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
        b.oldLayout = vk::ImageLayout::eGeneral;
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    }
    velocity_pending = true;
    velocity_depth = camera_motion.Depth();
    velocity_address = display;
    velocity_display = {};
    UseProjectionJitter(w, h);
    velocity_jitter = jitter;
    velocity_width = w;
    velocity_height = h;
    static bool noted = false;
    if (!noted) {
        noted = true;
        std::printf("Upscaler: render %ux%u -> output %ux%u before the UI (velocity mode)\n", w,
                    h, ow, oh);
    }
}

// bbport: the save picture from the scene before the UI (bbport_thumbnail.h). `source` (ui_image, General, UNORM
// holding sRGB-encoded values) is scaled into a small UNORM image (its middle 16:9 part on a wider screen) and copied
// to a host buffer; ReadCleanPicture hands it over once the GPU has run it. About once a second.
void TemporalUpscaler::CaptureCleanPicture(vk::CommandBuffer cmdbuf, vk::Image source, u32 width, u32 height) {
    using BbThumbnail::Height;
    using BbThumbnail::Width;
    if (clean_picture.failed || clean_picture.pending || !source || !width || !height ||
        !BbThumbnail::WantedClean()) {
        return;
    }
    const vk::Format format = vk::Format::eR8G8B8A8Unorm;
    if (!clean_picture.image) {
        const VkImageCreateInfo image_info = static_cast<VkImageCreateInfo>(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent = {Width, Height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .usage = vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eTransferSrc,
        });
        const VmaAllocationCreateInfo image_alloc{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VkImage image{};
        if (vmaCreateImage(instance.GetAllocator(), &image_info, &image_alloc, &image,
                           &clean_picture.image_allocation, nullptr) != VK_SUCCESS) {
            clean_picture.failed = true;
            return;
        }
        clean_picture.image = vk::Image{image};
        const VkBufferCreateInfo buffer_info{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = VkDeviceSize(Width) * Height * 4,
            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        };
        const VmaAllocationCreateInfo buffer_alloc{
            .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
            .usage = VMA_MEMORY_USAGE_AUTO,
        };
        VkBuffer buffer{};
        VmaAllocationInfo out{};
        if (vmaCreateBuffer(instance.GetAllocator(), &buffer_info, &buffer_alloc, &buffer,
                            &clean_picture.buffer_allocation, &out) != VK_SUCCESS ||
            !out.pMappedData) {
            if (buffer) {
                vmaDestroyBuffer(instance.GetAllocator(), buffer, clean_picture.buffer_allocation);
            }
            clean_picture.failed = true;
            return;
        }
        clean_picture.buffer = vk::Buffer{buffer};
        clean_picture.mapped = out.pMappedData;
    }
    // The middle 16:9 part of a wider (ultrawide) or taller scene: the picture box is 16:9.
    u32 sw = width, sh = height;
    if (u64(sw) * 9 > u64(sh) * 16) {
        sw = sh * 16 / 9;
    } else {
        sh = sw * 9 / 16;
    }
    const s32 sx = s32((width - sw) / 2), sy = s32((height - sh) / 2);
    const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
    const vk::ImageSubresourceLayers layers{vk::ImageAspectFlagBits::eColor, 0, 0, 1};
    const std::array before{
        vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eBlit,
            .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = source,
            .subresourceRange = range,
        },
        vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eNone,
            .srcAccessMask = vk::AccessFlagBits2::eNone,
            .dstStageMask = vk::PipelineStageFlagBits2::eBlit,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .image = clean_picture.image,
            .subresourceRange = range,
        },
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = u32(before.size()), .pImageMemoryBarriers = before.data()});
    const vk::ImageBlit blit{
        .srcSubresource = layers,
        .srcOffsets = std::array{vk::Offset3D{sx, sy, 0}, vk::Offset3D{sx + s32(sw), sy + s32(sh), 1}},
        .dstSubresource = layers,
        .dstOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(Width), s32(Height), 1}},
    };
    cmdbuf.blitImage(source, vk::ImageLayout::eGeneral, clean_picture.image, vk::ImageLayout::eTransferDstOptimal,
                     blit, vk::Filter::eLinear);
    const std::array to_copy{
        vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eBlit,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
            .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eTransferSrcOptimal,
            .image = clean_picture.image,
            .subresourceRange = range,
        },
        // the scene goes on as before (the UI is drawn over it next)
        vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eBlit,
            .srcAccessMask = vk::AccessFlagBits2::eTransferRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = source,
            .subresourceRange = range,
        },
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = u32(to_copy.size()), .pImageMemoryBarriers = to_copy.data()});
    const vk::BufferImageCopy copy{
        .imageSubresource = layers,
        .imageExtent = {Width, Height, 1},
    };
    cmdbuf.copyImageToBuffer(clean_picture.image, vk::ImageLayout::eTransferSrcOptimal, clean_picture.buffer, copy);
    const vk::MemoryBarrier2 to_host{
        .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eHost,
        .dstAccessMask = vk::AccessFlagBits2::eHostRead,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &to_host});
    clean_picture.tick = scheduler.CurrentTick();
    clean_picture.pending = true;
}

void TemporalUpscaler::ReadCleanPicture() {
    if (!clean_picture.pending || !scheduler.IsFree(clean_picture.tick)) {
        return;
    }
    clean_picture.pending = false;
    vmaInvalidateAllocation(instance.GetAllocator(), clean_picture.buffer_allocation, 0, VK_WHOLE_SIZE);
    BbThumbnail::StoreClean(static_cast<const unsigned char*>(clean_picture.mapped));
}

// bbport (diagnosis): see the header. One R8 image a fifth of the size, blitted from `source` (General) every frame
// and copied into the frame's slice of one host buffer; the buffer is made when the trigger file appears.
void TemporalUpscaler::CaptureMotion(vk::CommandBuffer cmdbuf, vk::Image source, u32 width, u32 height) {
    static const char* trigger = std::getenv("BB_MOTION_TRIGGER");
    if (!trigger || !*trigger || motion.failed || motion.pending_write || !source || !width || !height) {
        return;
    }
    if (!motion.armed) {
        if (std::remove(trigger) != 0) {
            return; // not asked for (yet)
        }
        const char* env = std::getenv("BB_MOTION_FRAMES");
        motion.frames = std::clamp(env && *env ? std::atoi(env) : 720, 10, 3000);
        motion.width = std::max(width / 5, 16u);
        motion.height = std::max(height / 5, 16u);
        const VkImageCreateInfo image_info = static_cast<VkImageCreateInfo>(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eR8Unorm,
            .extent = {motion.width, motion.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .usage = vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eTransferSrc,
        });
        const VmaAllocationCreateInfo image_alloc{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VkImage image{};
        const VkBufferCreateInfo buffer_info{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = VkDeviceSize(motion.width) * motion.height * VkDeviceSize(motion.frames),
            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        };
        const VmaAllocationCreateInfo buffer_alloc{
            .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
            .usage = VMA_MEMORY_USAGE_AUTO,
        };
        VkBuffer buffer{};
        VmaAllocationInfo out{};
        if (vmaCreateImage(instance.GetAllocator(), &image_info, &image_alloc, &image, &motion.image_allocation,
                           nullptr) != VK_SUCCESS) {
            std::printf("Motion capture: no image\n");
            motion.failed = true;
            return;
        }
        motion.image = vk::Image{image};
        if (vmaCreateBuffer(instance.GetAllocator(), &buffer_info, &buffer_alloc, &buffer, &motion.buffer_allocation,
                            &out) != VK_SUCCESS ||
            !out.pMappedData) {
            if (buffer) {
                vmaDestroyBuffer(instance.GetAllocator(), buffer, motion.buffer_allocation);
            }
            vmaDestroyImage(instance.GetAllocator(), image, motion.image_allocation);
            motion.image = vk::Image{};
            std::printf("Motion capture: no host memory for %d frames\n", motion.frames);
            motion.failed = true;
            return;
        }
        motion.buffer = vk::Buffer{buffer};
        motion.mapped = out.pMappedData;
        motion.taken = 0;
        motion.times.clear();
        motion.start = std::chrono::steady_clock::now();
        motion.armed = true;
        std::printf("Motion capture: %d frames of %ux%u from now\n", motion.frames, motion.width, motion.height);
    }
    const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
    const vk::ImageSubresourceLayers layers{vk::ImageAspectFlagBits::eColor, 0, 0, 1};
    const std::array before{
        vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eBlit,
            .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = source,
            .subresourceRange = range,
        },
        vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
            .srcAccessMask = vk::AccessFlagBits2::eTransferRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eBlit,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .image = motion.image,
            .subresourceRange = range,
        },
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = u32(before.size()), .pImageMemoryBarriers = before.data()});
    const vk::ImageBlit blit{
        .srcSubresource = layers,
        .srcOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(width), s32(height), 1}},
        .dstSubresource = layers,
        .dstOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(motion.width), s32(motion.height), 1}},
    };
    cmdbuf.blitImage(source, vk::ImageLayout::eGeneral, motion.image, vk::ImageLayout::eTransferDstOptimal, blit,
                     vk::Filter::eLinear);
    const std::array to_copy{
        vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eBlit,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
            .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eTransferSrcOptimal,
            .image = motion.image,
            .subresourceRange = range,
        },
        vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eBlit,
            .srcAccessMask = vk::AccessFlagBits2::eTransferRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = source,
            .subresourceRange = range,
        },
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = u32(to_copy.size()), .pImageMemoryBarriers = to_copy.data()});
    const vk::BufferImageCopy copy{
        .bufferOffset = VkDeviceSize(motion.width) * motion.height * VkDeviceSize(motion.taken),
        .imageSubresource = layers,
        .imageExtent = {motion.width, motion.height, 1},
    };
    cmdbuf.copyImageToBuffer(motion.image, vk::ImageLayout::eTransferSrcOptimal, motion.buffer, copy);
    const vk::MemoryBarrier2 to_host{
        .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eHost,
        .dstAccessMask = vk::AccessFlagBits2::eHostRead,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &to_host});
    motion.times.push_back(
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - motion.start).count());
    if (++motion.taken == motion.frames) {
        motion.armed = false;
        motion.pending_write = true;
        motion.write_tick = scheduler.CurrentTick();
    }
}

void TemporalUpscaler::WriteMotion() {
    if (!motion.pending_write || !scheduler.IsFree(motion.write_tick)) {
        return;
    }
    motion.pending_write = false;
    vmaInvalidateAllocation(instance.GetAllocator(), motion.buffer_allocation, 0, VK_WHOLE_SIZE);
    static const std::string dir = [] {
        const std::string trigger = std::getenv("BB_MOTION_TRIGGER");
        const size_t slash = trigger.find_last_of("/\\");
        return slash == std::string::npos ? std::string(".") : trigger.substr(0, slash);
    }();
    const std::string base = dir + "/motion_" + std::to_string(motion.written++);
    bool ok = false;
    if (FILE* f = std::fopen((base + ".raw").c_str(), "wb")) {
        const size_t size = size_t(motion.width) * motion.height * size_t(motion.frames);
        ok = std::fwrite(motion.mapped, 1, size, f) == size;
        ok = std::fclose(f) == 0 && ok;
    }
    if (FILE* f = std::fopen((base + ".txt").c_str(), "w")) {
        std::fprintf(f, "%u %u %d\n", motion.width, motion.height, motion.frames);
        for (const double t : motion.times) {
            std::fprintf(f, "%.3f\n", t);
        }
        ok = std::fclose(f) == 0 && ok;
    }
    std::printf("Motion capture: %s %s.raw (%d frames, %.0f ms)\n", ok ? "written" : "NOT written", base.c_str(),
                motion.frames, motion.times.empty() ? 0.0 : motion.times.back());
    vmaDestroyBuffer(instance.GetAllocator(), VkBuffer(motion.buffer), motion.buffer_allocation);
    vmaDestroyImage(instance.GetAllocator(), VkImage(motion.image), motion.image_allocation);
    motion.buffer = vk::Buffer{};
    motion.image = vk::Image{};
    motion.mapped = nullptr;
}

void TemporalUpscaler::RunScaledVelocity(VideoCore::ImageId source, VideoCore::ImageId target) {
    velocity_pending = false;
    ReadCleanPicture();
    WriteMotion();
    auto& color = texture_cache.GetImage(source);
    auto& depth = texture_cache.GetImage(velocity_depth);
    const u32 w = velocity_width, h = velocity_height, ow = target_width, oh = target_height;
    const u32 iw = color.info.size.width, ih = color.info.size.height;
    if (iw != depth.info.size.width || ih != depth.info.size.height || iw < w || ih < h) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            std::printf("Upscaler: display %ux%u and depth %ux%u differ, not upscaled\n", iw, ih,
                        depth.info.size.width, depth.info.size.height);
        }
        return;
    }
    // ui_image in UNORM: the upscaler reads the sRGB-encoded display through a UNORM view and
    // writes encoded values; the UI and the presenter use sRGB views of it.
    EnsureUiResources(ow, oh, vk::Format::eR8G8B8A8Unorm, depth.info.pixel_format);
    PrepareUiDepth(velocity_depth);
    const auto color_view = CachedView(color, vk::Format::eR8G8B8A8Unorm,
                                       vk::ImageAspectFlagBits::eColor);
    const auto depth_view = CachedView(depth, depth.info.pixel_format,
                                       vk::ImageAspectFlagBits::eDepth);
    scheduler.EndRendering();
    runtime.Transit(&depth, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
    runtime.Transit(&color, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
    runtime.FlushBarriers();
    const auto cmdbuf = scheduler.CommandBuffer();
    const vk::ImageMemoryBarrier2 b{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eNone,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = vk::Image(ui_image),
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    static int noted = 0;
    if (noted++ < 2) {
        std::printf("Upscaler: %s %ux%u -> %ux%u into the UI image\n",
                    UseDlss() ? "DLSS" : UseFsr4() ? "FSR 4" : "FSR 3", w, h, ow, oh);
    }
    if (camera_motion.ConsumeCut()) {
        reset = true; // a camera cut: the history is of the other shot
        g_frames_since_cut = 0;
        g_fade_cut_ns.store(1, std::memory_order_relaxed); // a new fade-in window (FadeReset)
    }
    // bbport (scene HDR): the Scene shadow drawn this frame, at the display's size, upscaled
    // instead of the 8-bit frame by DLSS, FSR 4, XeSS or TAA (FSR 3's context reads the 8-bit
    // frame). Its history holds one domain: a switch resets it.
    const bool hdr_upscaler = UseDlss() || UseFsr4() || UseXess() ||
                              upscaler_in_use == BbSettings::UpscalerTaa;
    const bool hdr_input = hdr_scene && hdr_upscaler && scene_shadow.drawn &&
                           scene_shadow.width == iw && scene_shadow.height == ih;
    if (hdr_scene && scene_shadow.drawn && !hdr_upscaler) {
        static bool noted = false;
        if (!noted) {
            noted = true;
            // FSR quality fix 5: FSR 3.1 has scene HDR where it runs before the post-processing
            // (HdrEarlyFrame), its default at every mode since fix 1; only this old order lacks it.
            std::printf("HDR: FSR 3 after the post-processing (BB_SCALED_BEFORE_POST=0) upscales the "
                        "8-bit frame: no scene HDR on this order (before the post-processing, its "
                        "default, it has it)\n");
        }
    }
    tone_shadow.drawn = scene_shadow.drawn = blur1_shadow.drawn = blur2_shadow.drawn = false;
    if (hdr_input != last_hdr_input) {
        reset = true;
        last_hdr_input = hdr_input;
    }
    if (hdr_input) {
        static bool noted = false;
        if (!noted) {
            noted = true;
            std::printf("HDR: the upscaler reads the HDR scene (%ux%u)\n", iw, ih);
        }
    }
    // The edge clamp (DLSS rework 1b) on the image the upscaler reads: the HDR scene, or the
    // 8-bit frame.
    if (upscaler_in_use != BbSettings::UpscalerTaa) {
        if (hdr_input) {
            ClampSceneEdges(cmdbuf, vk::Image(scene_shadow.image), w, h);
        } else if ((color.usage_flags & vk::ImageUsageFlagBits::eTransferSrc) &&
                   (color.usage_flags & vk::ImageUsageFlagBits::eTransferDst)) {
            ClampSceneEdges(cmdbuf, color.GetImage(), w, h);
        }
    }
    const auto frame_jitter = jitter;
    jitter = velocity_jitter; // the frame's own jitter (OnFrameStart already chose the next)
    const bool ok =
        hdr_input
            ? DispatchToUi(cmdbuf, color, depth, vk::Image(scene_shadow.image), *scene_shadow.view,
                           vk::Format::eR16G16B16A16Sfloat, depth.GetImage(), depth_view, iw, ih,
                           w, h, ow, oh, true)
            : DispatchToUi(cmdbuf, color, depth, color.GetImage(), color_view,
                           vk::Format::eR8G8B8A8Unorm, depth.GetImage(), depth_view, iw, ih, w,
                           h, ow, oh);
    jitter = frame_jitter;
    hdr_frame = ok && hdr_input;
    hdr_address = color.info.guest_address;
    if (!ok) {
        return;
    }
    // the scene before the UI: the save picture (no HUD, no menu)
    CaptureCleanPicture(cmdbuf, vk::Image(ui_image), ow, oh);
    CaptureMotion(cmdbuf, vk::Image(ui_image), ow, oh);
    ui_phase = true;
    velocity_ui = true;
    velocity_ui_flip = g_flips.load(std::memory_order_relaxed);
    ui_color = target;
    ui_depth = velocity_depth;
    // Frame generation: the upscaled frame before the UI is the frame without UI (its size and
    // sharpness match the frame shown).
    if (frame_generator && frame_generator->Wanted()) {
        vk::ImageMemoryBarrier2 t{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eTransferSrcOptimal,
            .image = vk::Image(ui_image),
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &t});
        frame_generator->CaptureHudless(cmdbuf, vk::Image(ui_image), vk::Format::eR8G8B8A8Unorm,
                                        ow, oh);
        t.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
        t.srcAccessMask = vk::AccessFlagBits2::eTransferRead;
        t.dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
        t.dstAccessMask = vk::AccessFlagBits2::eColorAttachmentRead |
                          vk::AccessFlagBits2::eColorAttachmentWrite;
        t.oldLayout = vk::ImageLayout::eTransferSrcOptimal;
        t.newLayout = vk::ImageLayout::eGeneral;
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &t});
    }
    std::scoped_lock lock{display_mutex};
    auto& shown = displays[color.info.guest_address];
    shown.alias = vk::Image(ui_image);
    shown.format = color.info.pixel_format;
    shown.width = ow;
    shown.height = oh;
    shown.valid = true;
}

// bbport: scene HDR (HdrScene). From moistman7's PR #156 to BilalReloaded's port; the composite
// with the HUD is the port's own (its HUD stays in the 8-bit UI image).
TemporalUpscaler::ShadowTarget TemporalUpscaler::HdrShadowTarget(HdrShadow which, u32 w, u32 h) {
    auto& shadow = Shadow(which);
    if (!shadow.image || shadow.width != w || shadow.height != h) {
        const auto device = instance.GetDevice();
        if (shadow.image) {
            // Recorded work may still use the old one: released after it.
            scheduler.DeferOperation([image = std::move(shadow.image),
                                      view = std::move(shadow.view)]() mutable { view.reset(); });
        }
        shadow.image = VideoCore::UniqueImage(device, instance.GetAllocator());
        shadow.image.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eR16G16B16A16Sfloat,
            .extent = {w, h, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            // Transfer destination: the upscaler's edge clamp copies inside the Scene shadow.
            .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc |
                     vk::ImageUsageFlagBits::eTransferDst,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        shadow.view = Check(device.createImageViewUnique({
            .image = vk::Image(shadow.image),
            .viewType = vk::ImageViewType::e2D,
            .format = vk::Format::eR16G16B16A16Sfloat,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        shadow.width = w;
        shadow.height = h;
        static constexpr const char* names[] = {"tone", "scene", "motion blur setup",
                                                "motion blur"};
        std::printf("HDR: %s shadow %ux%u\n", names[u32(which)], w, h);
    }
    return {vk::Image(shadow.image), *shadow.view};
}

void TemporalUpscaler::CreateHdrPipelines() {
    if (hdr_split_pipeline) {
        return;
    }
    const auto device = instance.GetDevice();
    std::array<vk::DescriptorSetLayoutBinding, 3> bindings{};
    for (u32 i = 0; i < bindings.size(); ++i) {
        bindings[i] = {.binding = i,
                       .descriptorType = vk::DescriptorType::eStorageImage,
                       .descriptorCount = 1,
                       .stageFlags = vk::ShaderStageFlagBits::eCompute};
    }
    hdr_desc_layout = Check(device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = u32(bindings.size()),
        .pBindings = bindings.data(),
    }));
    hdr_pipeline_layout = Check(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*hdr_desc_layout,
    }));
    const auto compute = [&](const auto& code) {
        const auto module = CompileSPV(code, device);
        auto pipeline = Check(device.createComputePipelineUnique(
            {}, vk::ComputePipelineCreateInfo{
                    .stage = {.stage = vk::ShaderStageFlagBits::eCompute,
                              .module = module,
                              .pName = "main"},
                    .layout = *hdr_pipeline_layout,
                }));
        device.destroyShaderModule(module);
        return pipeline;
    };
    hdr_split_pipeline = compute(HDR_SPLIT_COMP);
    hdr_composite_pipeline = compute(HDR_COMPOSITE_COMP);
}

vk::ImageView TemporalUpscaler::UiStorageView() {
    if (!ui_storage_view) {
        // The UI image's own format may be sRGB: written through a UNORM view (as FSR 3 does).
        ui_storage_view = Check(instance.GetDevice().createImageViewUnique({
            .image = vk::Image(ui_image), .viewType = vk::ImageViewType::e2D,
            .format = vk::Format::eR8G8B8A8Unorm,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
    }
    return *ui_storage_view;
}

void TemporalUpscaler::RecordHdrSplit(vk::CommandBuffer cmdbuf, vk::Image scene,
                                      vk::ImageView scene_view, vk::Image sdr,
                                      vk::ImageView sdr_view, u32 w, u32 h) {
    CreateHdrPipelines();
    const auto barrier = [&](vk::Image image, vk::PipelineStageFlags2 src,
                             vk::AccessFlags2 src_access, vk::PipelineStageFlags2 dst,
                             vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = src, .srcAccessMask = src_access,
            .dstStageMask = dst, .dstAccessMask = dst_access,
            .oldLayout = vk::ImageLayout::eGeneral, .newLayout = vk::ImageLayout::eGeneral,
            .image = image, .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}};
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    constexpr auto all = vk::PipelineStageFlagBits2::eAllCommands;
    constexpr auto cs = vk::PipelineStageFlagBits2::eComputeShader;
    constexpr auto rw = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
    constexpr auto storage = vk::AccessFlagBits2::eShaderStorageRead |
                             vk::AccessFlagBits2::eShaderStorageWrite;
    barrier(scene, all, rw, cs, storage);
    barrier(sdr, all, rw, cs, vk::AccessFlagBits2::eShaderStorageWrite);
    const std::array<vk::DescriptorImageInfo, 2> infos{{
        {.imageView = scene_view, .imageLayout = vk::ImageLayout::eGeneral},
        {.imageView = sdr_view, .imageLayout = vk::ImageLayout::eGeneral}}};
    std::array<vk::WriteDescriptorSet, 2> writes{};
    for (u32 i = 0; i < writes.size(); ++i) {
        writes[i] = {.dstBinding = i, .descriptorCount = 1,
                     .descriptorType = vk::DescriptorType::eStorageImage, .pImageInfo = &infos[i]};
    }
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *hdr_split_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *hdr_pipeline_layout, 0, writes);
    cmdbuf.dispatch((w + 7) / 8, (h + 7) / 8, 1);
    barrier(scene, cs, vk::AccessFlagBits2::eShaderStorageWrite, all, rw);
    barrier(sdr, cs, vk::AccessFlagBits2::eShaderStorageWrite,
            vk::PipelineStageFlagBits2::eColorAttachmentOutput | all, rw);
    hdr_shown = {scene, scene_view, sdr, sdr_view, w, h};
    hdr_output_layout = vk::ImageLayout::eGeneral;
}

void TemporalUpscaler::RecordHdrComposite(vk::CommandBuffer cmdbuf) {
    CreateHdrPipelines();
    const auto device = instance.GetDevice();
    const u32 w = hdr_shown.width, h = hdr_shown.height;
    if (!hdr_composite_image || hdr_composite_width != w || hdr_composite_height != h) {
        if (hdr_composite_image) {
            scheduler.DeferOperation([image = std::move(hdr_composite_image),
                                      view = std::move(hdr_composite_view)]() mutable {
                view.reset();
            });
        }
        hdr_composite_image = VideoCore::UniqueImage(device, instance.GetAllocator());
        hdr_composite_image.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eR16G16B16A16Sfloat,
            .extent = {w, h, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eTransferSrc,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        hdr_composite_view = Check(device.createImageViewUnique({
            .image = vk::Image(hdr_composite_image),
            .viewType = vk::ImageViewType::e2D,
            .format = vk::Format::eR16G16B16A16Sfloat,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        hdr_composite_width = w;
        hdr_composite_height = h;
        std::printf("HDR: composite %ux%u\n", w, h);
    }
    constexpr auto all = vk::PipelineStageFlagBits2::eAllCommands;
    constexpr auto cs = vk::PipelineStageFlagBits2::eComputeShader;
    constexpr auto rw = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
    const auto image_barrier = [](vk::Image image, vk::ImageLayout from, vk::ImageLayout to,
                                  vk::PipelineStageFlags2 src, vk::AccessFlags2 src_access,
                                  vk::PipelineStageFlags2 dst, vk::AccessFlags2 dst_access) {
        return vk::ImageMemoryBarrier2{
            .srcStageMask = src, .srcAccessMask = src_access,
            .dstStageMask = dst, .dstAccessMask = dst_access,
            .oldLayout = from, .newLayout = to,
            .image = image, .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}};
    };
    const std::array before{
        image_barrier(hdr_shown.sdr, vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
                      all, rw, cs, vk::AccessFlagBits2::eShaderStorageRead),
        image_barrier(hdr_shown.scene, hdr_output_layout, vk::ImageLayout::eGeneral, all,
                      rw, cs, vk::AccessFlagBits2::eShaderStorageRead),
        image_barrier(vk::Image(hdr_composite_image), vk::ImageLayout::eUndefined,
                      vk::ImageLayout::eGeneral, all, rw, cs,
                      vk::AccessFlagBits2::eShaderStorageWrite),
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = u32(before.size()),
                             .pImageMemoryBarriers = before.data()});
    const std::array<vk::DescriptorImageInfo, 3> infos{{
        {.imageView = hdr_shown.scene_view, .imageLayout = vk::ImageLayout::eGeneral},
        {.imageView = hdr_shown.sdr_view, .imageLayout = vk::ImageLayout::eGeneral},
        {.imageView = *hdr_composite_view, .imageLayout = vk::ImageLayout::eGeneral}}};
    std::array<vk::WriteDescriptorSet, 3> writes{};
    for (u32 i = 0; i < writes.size(); ++i) {
        writes[i] = {.dstBinding = i, .descriptorCount = 1,
                     .descriptorType = vk::DescriptorType::eStorageImage, .pImageInfo = &infos[i]};
    }
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *hdr_composite_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *hdr_pipeline_layout, 0, writes);
    cmdbuf.dispatch((w + 7) / 8, (h + 7) / 8, 1);
    // The presenter reads the composite (from General) and, for frame generation, the scene
    // before the UI (sampled, ShaderReadOnlyOptimal); the UI image stays in General.
    const std::array after{
        image_barrier(vk::Image(hdr_composite_image), vk::ImageLayout::eGeneral,
                      vk::ImageLayout::eGeneral, cs, vk::AccessFlagBits2::eShaderStorageWrite,
                      all, vk::AccessFlagBits2::eShaderRead),
        image_barrier(hdr_shown.scene, vk::ImageLayout::eGeneral,
                      vk::ImageLayout::eShaderReadOnlyOptimal, cs,
                      vk::AccessFlagBits2::eShaderStorageRead, all,
                      vk::AccessFlagBits2::eShaderRead),
        image_barrier(hdr_shown.sdr, vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
                      cs, vk::AccessFlagBits2::eShaderStorageRead, all, rw),
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = u32(after.size()),
                             .pImageMemoryBarriers = after.data()});
    hdr_output_layout = vk::ImageLayout::eShaderReadOnlyOptimal;
    static bool noted = false;
    if (!noted) {
        noted = true;
        std::printf("HDR: the HDR scene is shown with the HUD composed over it\n");
    }
}

vk::ImageView TemporalUpscaler::Mirror(vk::Image image, std::vector<MirrorView>& views,
                                       vk::Format format, vk::ComponentMapping mapping) {
    for (const auto& entry : views) {
        if (entry.format == format && entry.mapping == mapping) {
            return *entry.view;
        }
    }
    const vk::ImageViewUsageCreateInfo usage{
        .usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eColorAttachment,
    };
    auto view = Check(instance.GetDevice().createImageViewUnique({
        .pNext = &usage,
        .image = image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .components = mapping,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    }));
    const vk::ImageView handle = *view;
    views.push_back({format, mapping, std::move(view)});
    return handle;
}

bool TemporalUpscaler::EnsurePostCopies(u32 w, u32 h, vk::Format depth) {
    if (post_color && post_depth && w == post_width && h == post_height && depth == post_depth_format) {
        return true;
    }
    scheduler.Finish();
    const auto device = instance.GetDevice();
    post_phase = false;
    post_color_views.clear();
    post_depth_views.clear();
    post_depth_attachment.reset();
    post_color = VideoCore::UniqueImage(device, instance.GetAllocator());
    post_color.Create(vk::ImageCreateInfo{
        .flags = vk::ImageCreateFlagBits::eMutableFormat,
        .imageType = vk::ImageType::e2D,
        .format = vk::Format::eR16G16B16A16Sfloat,
        .extent = {w, h, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                 vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
                 vk::ImageUsageFlagBits::eTransferSrc,
        .initialLayout = vk::ImageLayout::eUndefined,
    });
    post_depth = VideoCore::UniqueImage(device, instance.GetAllocator());
    post_depth.Create(vk::ImageCreateInfo{
        .imageType = vk::ImageType::e2D,
        .format = depth,
        .extent = {w, h, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eSampled |
                 vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eTransferSrc,
        .initialLayout = vk::ImageLayout::eUndefined,
    });
    const auto aspect = vk::ImageAspectFlagBits::eDepth |
        (depth == vk::Format::eD32SfloatS8Uint ? vk::ImageAspectFlagBits::eStencil : vk::ImageAspectFlags{});
    post_depth_attachment = Check(device.createImageViewUnique({
        .image = vk::Image(post_depth), .viewType = vk::ImageViewType::e2D,
        .format = depth, .subresourceRange = {aspect, 0, 1, 0, 1},
    }));
    post_width = w;
    post_height = h;
    post_depth_format = depth;
    std::printf("Scene size: output-size copies of the scene colour and depth made (%ux%u)\n", w, h);
    return true;
}

vk::ImageView TemporalUpscaler::PostColorView(vk::Format format, vk::ComponentMapping mapping) {
    for (const auto& entry : post_color_views) {
        if (entry.format == format && entry.mapping == mapping) {
            return *entry.view;
        }
    }
    auto view = Check(instance.GetDevice().createImageViewUnique({
        .image = vk::Image(post_color),
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .components = mapping,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    }));
    const vk::ImageView handle = *view;
    post_color_views.push_back({format, mapping, std::move(view)});
    return handle;
}

vk::ImageView TemporalUpscaler::PostDepthView(bool stencil, vk::ComponentMapping mapping) {
    // (the entry's format field: S8 for the stencil aspect, the image's format for the depth aspect)
    const vk::Format key = stencil ? vk::Format::eS8Uint : post_depth_format;
    for (const auto& entry : post_depth_views) {
        if (entry.format == key && entry.mapping == mapping) {
            return *entry.view;
        }
    }
    if (stencil) {
        std::printf("Scene size: the game samples the scene depth copy's stencil\n");
    }
    auto view = Check(instance.GetDevice().createImageViewUnique({
        .image = vk::Image(post_depth),
        .viewType = vk::ImageViewType::e2D,
        .format = post_depth_format,
        .components = mapping,
        .subresourceRange = {stencil ? vk::ImageAspectFlagBits::eStencil : vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1},
    }));
    const vk::ImageView handle = *view;
    post_depth_views.push_back({key, mapping, std::move(view)});
    return handle;
}

void TemporalUpscaler::PostBarrier(u32 index, bool attachment, bool storage) {
    // The copies stay in the General layout; a use after a write of another kind waits for it.
    u8& wrote = post_wrote[index];
    if (attachment ? (wrote & 1) != 0 : wrote != 0) {
        scheduler.EndRendering();
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = index ? vk::Image(post_depth) : vk::Image(post_color),
            .subresourceRange = {index ? vk::ImageAspectFlagBits::eDepth |
                                             (post_depth_format == vk::Format::eD32SfloatS8Uint
                                                  ? vk::ImageAspectFlagBits::eStencil : vk::ImageAspectFlags{})
                                       : vk::ImageAspectFlags(vk::ImageAspectFlagBits::eColor),
                                 0, 1, 0, 1},
        };
        scheduler.Record([b](vk::CommandBuffer cmd) {
            cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
        });
        wrote = 0;
    }
    if (attachment) {
        wrote |= 2;
    } else if (storage) {
        wrote |= 1;
    }
}

bool TemporalUpscaler::RedirectColor(VideoCore::ImageId color,
                                     const VideoCore::ImageViewInfo& view_info, Target& target) {
    if (post_phase && color == post_color_id) {
        PostBarrier(0, true, false);
        BbDrawLogNote(" [TO-SCENE-COPY]");
        target = {PostColorView(view_info.format, {}), vk::ImageLayout::eGeneral, post_width, post_height, false, true};
        return true;
    }
    if (ui_phase && color == ui_color) {
        if (velocity_ui && draw_vs == 0xf585649du) {
            // Uncharted 3's full-screen copies of the display buffer after the UI (to another
            // buffer and back) stay in the guest buffer: into the UI image they would cover the
            // upscaled frame and the UI with the render-size one. The shown image is unchanged.
            BbDrawLogNote(" [COPY-KEPT-IN-GUEST]");
            return false;
        }
        BbDrawLogNote(" [TO-UI-IMAGE]");
        target = {Mirror(vk::Image(ui_image), ui_views, view_info.format, {}),
                  vk::ImageLayout::eGeneral, ui_width, ui_height, true};
        return true;
    }
    const auto& image = texture_cache.GetImage(color);
    const VAddr address = image.info.guest_address;
    if (!FrameCapture::IsDisplayBuffer(address)) {
        display_redirect = false;
        return false;
    }
    std::scoped_lock lock{display_mutex};
    auto& display = displays[address];
    if (!display_redirect) {
        display.valid = false; // not upscaled: the presenter shows the guest buffer
        return false;
    }
    if (!display.image || display.format != image.info.pixel_format ||
        display.width != ui_width || display.height != ui_height) {
        const auto device = instance.GetDevice();
        scheduler.Finish();
        display.views.clear();
        std::printf("Display: host buffer %ux%u (live)\n", ui_width, ui_height);
        display.alias = vk::Image{};
        display.format = image.info.pixel_format;
        display.width = ui_width;
        display.height = ui_height;
        display.image = VideoCore::UniqueImage(device, instance.GetAllocator());
        display.image.Create(vk::ImageCreateInfo{
            .flags = vk::ImageCreateFlagBits::eMutableFormat,
            .imageType = vk::ImageType::e2D,
            .format = display.format,
            .extent = {ui_width, ui_height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eTransferSrc,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        display.views.clear();
    }
    scheduler.EndRendering();
    const vk::ImageMemoryBarrier2 b{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eNone,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = vk::Image(display.image),
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    };
    scheduler.Record([b](vk::CommandBuffer cmd) {
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    });
    display.valid = true;
    target = {Mirror(vk::Image(display.image), display.views, view_info.format, {}),
              vk::ImageLayout::eGeneral, ui_width, ui_height};
    return true;
}

bool TemporalUpscaler::RedirectDepth(VideoCore::ImageId depth, Target& target,
                                     bool color_to_ui) {
    if (post_phase && depth == post_depth_id) {
        PostBarrier(1, true, false);
        BbDrawLogNote(" [DEPTH-TO-SCENE-COPY]");
        target = {*post_depth_attachment, vk::ImageLayout::eGeneral, post_width, post_height, false, true};
        return true;
    }
    // Uncharted's UI phase lasts into the next frame's scene, whose draws use the scene depth:
    // that depth is never redirected (a depth-only pass would otherwise go to ui_depth_image).
    // In velocity mode only a pass whose color goes to the UI image too (UI tested against the
    // scene depth: prompts and markers in the world) takes the UI depth: the next frame's depth
    // prepass can come before the flip.
    // bbport (DLSS rework 6, from BilalReloaded's Uncharted port #260 #225 #209, GPL-2.0-or-later):
    // the treasure model (pickup popup, Treasures screen) is drawn into the display buffer with a
    // render-size depth target of its own. Its colour went to the output-size UI image, its depth
    // did not, so the pass had mismatched attachments (the model invisible with upscaling). In the
    // velocity UI phase such a depth target now takes the output-size UI depth too, filled from it
    // (clear + blit) when it is first used. BB_UI_DEPTH_ADOPT=0: off.
    static const bool adopt_on = [] {
        const char* env = std::getenv("BB_UI_DEPTH_ADOPT");
        return !(env && env[0] == '0');
    }();
    if (adopt_on && ui_phase && velocity_ui && color_to_ui && depth && depth != ui_depth &&
        ui_image && ui_width) {
        const auto& image = texture_cache.GetImage(depth);
        const bool depth_format = image.info.pixel_format == vk::Format::eD32SfloatS8Uint ||
                                  image.info.pixel_format == vk::Format::eD32Sfloat ||
                                  image.info.pixel_format == vk::Format::eD16Unorm;
        if (depth_format && image.info.resources.levels == 1 &&
            image.info.size.width <= ui_width && image.info.size.height <= ui_height &&
            image.info.size.width * 2 >= render_width && image.info.size.height * 2 >= render_height) {
            static u32 logged = 0;
            if (logged < 4) {
                ++logged;
                std::printf("Upscaler: UI depth %#llx %ux%u follows the output size (%ux%u)\n",
                            static_cast<unsigned long long>(image.info.guest_address),
                            image.info.size.width, image.info.size.height, ui_width, ui_height);
            }
            EnsureUiResources(ui_width, ui_height, ui_format, image.info.pixel_format);
            PrepareUiDepth(depth);
            ui_depth = depth;
        }
    }
    if (!ui_phase || depth != ui_depth || (velocity_ui && !color_to_ui)) {
        return false;
    }
    if (velocity_ui) {
        BbDrawLogNote(" [DEPTH-TO-UI]");
    }
    target = {*ui_depth_view, vk::ImageLayout::eGeneral, ui_width, ui_height, true};
    return true;
}

bool TemporalUpscaler::RedirectSampled(VideoCore::ImageId image,
                                       const VideoCore::ImageViewInfo& info, vk::ImageView& view,
                                       vk::ImageLayout& layout, bool storage) {
    if (post_phase && (image == post_color_id || image == post_depth_id)) {
        const bool depth = image == post_depth_id;
        PostBarrier(depth, false, storage);
        BbDrawLogNote(depth ? " [READS-DEPTH-COPY]" : storage ? " [STORAGE-SCENE-COPY]" : " [READS-SCENE-COPY]");
        view = depth ? PostDepthView(info.format == vk::Format::eS8Uint &&
                                         post_depth_format == vk::Format::eD32SfloatS8Uint, info.mapping)
                     : PostColorView(info.format, info.mapping);
        layout = vk::ImageLayout::eGeneral;
        return true;
    }
    if (!display_redirect || image != ui_color) {
        return false;
    }
    if (!ui_read_barrier) {
        ui_read_barrier = true;
        scheduler.EndRendering();
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = vk::Image(ui_image),
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        scheduler.Record([b](vk::CommandBuffer cmd) {
            cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
        });
    }
    view = Mirror(vk::Image(ui_image), ui_views, info.format, info.mapping);
    layout = vk::ImageLayout::eGeneral;
    return true;
}

bool TemporalUpscaler::DisplayOverride(VAddr address, Display& display) {
    // A frame without UI draws (cutscenes, a hidden HUD): upscaled when it is shown.
    if (velocity_pending && velocity_display && address == velocity_address) {
        static int noted = 0;
        if (noted++ < 2) {
            std::printf("Upscaler: upscale when shown (no UI draw)\n");
        }
        BbDrawLogNote(" [UPSCALE-AT-FLIP]");
        RunScaledVelocity(velocity_display, velocity_display);
    }
    // Frame generation's picture without UI of a frame without UI draws: the frame shown.
    if (hudless_pending && address == hudless_address) {
        CaptureHudlessNow(hudless_color, "when shown, no UI draw");
    }
    // bbport (scene HDR, the upscaler before the post-processing: HdrEarlyFrame): the game's own
    // display buffer holds the 8-bit frame with its HUD; shown is the composite of the HDR scene
    // (the Scene shadow) and that HUD.
    if (hdr_frame && hdr_early && address == hdr_address && hdr_early_color) {
        auto& image = texture_cache.GetImage(hdr_early_color);
        if (image.info.guest_address == address && image.GetImage() == hdr_shown.sdr &&
            image.info.size.width == hdr_shown.width && image.info.size.height == hdr_shown.height) {
            hdr_shown.sdr_view = CachedView(image, vk::Format::eR8G8B8A8Unorm,
                                            vk::ImageAspectFlagBits::eColor);
            scheduler.EndRendering();
            runtime.Transit(&image, vk::ImageLayout::eGeneral,
                            vk::PipelineStageFlagBits2::eComputeShader,
                            vk::AccessFlagBits2::eShaderRead);
            runtime.FlushBarriers();
            RecordHdrComposite(scheduler.CommandBuffer());
            display = {vk::Image(hdr_composite_image), vk::Format::eR16G16B16A16Sfloat,
                       hdr_composite_width, hdr_composite_height, hdr_shown.scene_view};
            return true;
        }
        hdr_frame = false; // the buffer was made again
    }
    std::scoped_lock lock{display_mutex};
    const auto it = displays.find(address);
    if (it == displays.end() || !it->second.valid) {
        return false;
    }
    display = {it->second.alias ? it->second.alias : vk::Image(it->second.image),
               it->second.format, it->second.width, it->second.height};
    // bbport (scene HDR): the frame of the HDR scene upscaled into the UI image: its composite
    // with the frame's HUD.
    if (hdr_frame && !hdr_early && address == hdr_address &&
        it->second.alias == vk::Image(ui_image) && hdr_shown.sdr == vk::Image(ui_image)) {
        hdr_shown.sdr_view = UiStorageView();
        scheduler.EndRendering();
        RecordHdrComposite(scheduler.CommandBuffer());
        display = {vk::Image(hdr_composite_image), vk::Format::eR16G16B16A16Sfloat,
                   hdr_composite_width, hdr_composite_height, hdr_shown.scene_view};
        return true;
    }
    // Diagnostic capture of the actual completed display buffer, including native UI.
    // BB_PRESENT_DUMP_COUNT=N: the trigger dumps N consecutive frames (temporal stability).
    static const char* dump = std::getenv("BB_PRESENT_DUMP_TRIGGER");
    static const int dump_count = [] {
        const char* env = std::getenv("BB_PRESENT_DUMP_COUNT");
        return env ? std::max(1, std::atoi(env)) : 1;
    }();
    static int dump_index = 0;
    static int dump_remaining = 0;
    if (dump && dump_remaining == 0 && std::remove(dump) == 0) {
        dump_remaining = dump_count;
    }
    if (dump_remaining > 0) {
        --dump_remaining;
        scheduler.EndRendering();
        const bool bgra = display.format == vk::Format::eB8G8R8A8Unorm ||
                          display.format == vk::Format::eB8G8R8A8Srgb;
        DumpImages(instance, scheduler, scheduler.CommandBuffer(), dump_index++,
                   {{display.image, display.width, display.height, 4, "present",
                     bgra ? "bgra" : "rgba"}});
    }
    return true;
}

} // namespace Vulkan

namespace Vulkan {

bool TemporalUpscaler::UseFsr4() const {
    const int selected = upscaler_in_use;
    const bool supported = selected == BbSettings::UpscalerFsr411
                               ? instance.IsFsr411Supported()
                               : instance.IsFsr4Int8Supported();
    return BbSettings::IsFsr4(selected) && supported && !fsr4_failed;
}

bool TemporalUpscaler::RecordFsr4(vk::CommandBuffer cmdbuf, Fsr4Upscaler::Image color,
                                  Fsr4Upscaler::Image depth, u32 w, u32 h, u32 ow, u32 oh,
                                  float frame_ms) {
    const auto& settings = BbSettings::Get();
    // Same jitter convention as FSR 3; the menu (or toggle 1 << 26) flips it for tests.
    const float sign =
        BbToggle::Disabled(1u << 26) != settings.fsr4_invert_jitter.load() ? -1.0f : 1.0f;
    // FSR quality fix 7 (2026-11-22): the model by the real upscale ratio. In velocity mode (Uncharted)
    // applied_preset is always 0 (the render size is a start-up patch), so every scaled mode ran FSR 4's
    // Native AA model ("FSR 4 v07 INT8 native model" at Quality 2288x960 -> 3440x1440). Ratios between AMD's
    // presets (1.0 / 1.5 / 1.7 / 2.0 / 3.0) take the nearer one. BB_FSR4_MODEL_BY_RATIO=0: the preset, as before.
    static const bool by_ratio = [] {
        const char* env = std::getenv("BB_FSR4_MODEL_BY_RATIO");
        const bool v = !(env && env[0] == '0');
        std::printf("Upscaler: FSR 4 model %s (BB_FSR4_MODEL_BY_RATIO)\n",
                    v ? "by the render / output ratio" : "by the preset");
        return v;
    }();
    int model_preset = applied_preset;
    if (by_ratio && w > 0 && h > 0) {
        const float ratio = std::max(float(ow) / float(w), float(oh) / float(h));
        model_preset = ratio < 1.25f ? 0 : ratio < 1.6f ? 1 : ratio < 1.85f ? 2 : ratio < 2.5f ? 3 : 4;
    }
    const bool ok = fsr4->Record({
        .cmdbuf = cmdbuf,
        .color = color,
        .depth = depth,
        .motion = {vk::Image(motion_image), *motion_view, w, h},
        .output = {vk::Image(output_image), *output_view, ow, oh},
        .render_width = w,
        .render_height = h,
        .preset = model_preset,
        .jitter = {sign * jitter[0], sign * jitter[1]},
        .frame_ms = frame_ms,
        .near_plane = camera_motion.Near(),
        .far_plane = camera_motion.Far(3000.0f),
        .vertical_fov = camera_motion.VerticalFov(),
        .sharpness = std::min(settings.sharpness.load(), 1.0f),
        .sharpen = settings.sharpen,
        .reset = reset,
        .auto_exposure = settings.fsr4_auto_exposure,
        .fsr411 = upscaler_in_use == BbSettings::UpscalerFsr411,
    });
    // The menu shows the reason; it outlives this frame (FSR 4 keeps its last message).
    static std::string shown;
    const char* problem = fsr4->Problem();
    if (!problem) {
        BbSettings::Get().fsr4_problem = nullptr;
    } else if (shown != problem) {
        shown = problem;
        static std::array<std::string, 8> kept;
        static u32 next = 0;
        kept[next] = shown;
        BbSettings::Get().fsr4_problem = kept[next].c_str();
        next = (next + 1) % kept.size();
    }
    if (!ok && fsr4->Fatal()) {
        std::printf("Upscaler: falling back to FSR 3.1\n");
        BbSettings::Get().upscaler = BbSettings::UpscalerFsr3;
        fsr4_failed = true; // EnsureResources creates the FSR 3 context next frame
        reset = true;
    }
    return ok;
}


bool TemporalUpscaler::UseDlss() const {
    const Dlss* dlss = Dlss::Get();
    return upscaler_in_use == BbSettings::UpscalerDlss && dlss && dlss->Available() &&
           !dlss_failed;
}

// bbport: fade-in detection for DLSS (see RecordDlss). File-level state: one upscaler at a time.
namespace {
struct FadeSlot {
    VkBuffer buffer{};
    VmaAllocation allocation{};
    void* mapped{};
    u64 tick{};
    u32 bytes_per_pixel{};
    bool pending{};
};
std::array<FadeSlot, 4> fade_slots{};
u32 fade_next = 0;
std::chrono::steady_clock::time_point fade_window_until{}, fade_last_call{};
float fade_previous = -1.0f;
int fade_steady = 0;
int fade_quiet = 0; // frames in a row with the brightness neither rising nor falling (the jitter's hold)
constexpr u32 FadeSamples = 64;
std::array<float, 32> fade_history{}; // brightness readings of the window, a ring
// The same readings per sample point: a fade moves (nearly) all of them the same way, a moving camera some up and
// some down (U3 chapter 2, walking in the street: the mean wobbled 0.78x-1.24x and kept the history resetting).
std::array<std::array<float, FadeSamples>, 32> fade_sample_history{};
size_t fade_history_count = 0;
} // namespace
std::atomic<long long> g_fade_cut_ns{0}; // set at a camera cut (ConsumeCut)

bool TemporalUpscaler::FadeReset(vk::CommandBuffer cmdbuf, const Dlss::Resource& color, bool reset) {
    fade_was_resetting = false; // set again below while a fade is on
    if (!FadeFixOn("BB_DLSS_FADE_RESET")) {
        return false;
    }
    const auto now = std::chrono::steady_clock::now();
    // A new window: the first frame, a return after 0.3 s without the scene, or a camera cut.
    const bool first = fade_last_call.time_since_epoch().count() == 0;
    const long long cut_ns = g_fade_cut_ns.exchange(0, std::memory_order_relaxed);
    if (first || now - fade_last_call > std::chrono::milliseconds(300) || cut_ns != 0) {
        fade_window_until = now + std::chrono::seconds(5);
        fade_steady = 0;
        fade_quiet = 0;
        fade_previous = -1.0f;
        fade_history_count = 0;
    }
    fade_last_call = now;
    u32 bpp = 0;
    switch (color.format) {
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eR8G8B8A8Srgb:
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eB8G8R8A8Srgb:
        bpp = 4;
        break;
    case vk::Format::eR16G16B16A16Sfloat:
        bpp = 8;
        break;
    default:
        return false;
    }
    // The brightness of a frame copied a few frames ago (finished on the GPU by now).
    FadeSlot& slot = fade_slots[fade_next];
    float brightness = -1.0f;
    std::array<float, FadeSamples> samples{};
    if (slot.pending && scheduler.IsFree(slot.tick)) {
        vmaInvalidateAllocation(instance.GetAllocator(), slot.allocation, 0, VK_WHOLE_SIZE);
        float sum = 0.0f;
        for (u32 i = 0; i < FadeSamples; ++i) {
            float value = 0.0f;
            if (slot.bytes_per_pixel == 4) {
                const u8* p = static_cast<const u8*>(slot.mapped) + i * 4;
                value = (p[0] + p[1] + p[2]) / (3.0f * 255.0f);
            } else {
                const u16* p = reinterpret_cast<const u16*>(static_cast<const u8*>(slot.mapped) + i * 8);
                for (int c = 0; c < 3; ++c) {
                    const u16 h = p[c];
                    const u32 e = (h >> 10) & 0x1f, m = h & 0x3ff;
                    const float v = e == 0 ? m / 1024.0f / 16384.0f
                                           : (1.0f + m / 1024.0f) * std::ldexp(1.0f, int(e) - 15);
                    value += std::min(v, 4.0f) / 3.0f;
                }
            }
            samples[i] = value;
            sum += value;
        }
        brightness = sum / FadeSamples;
        slot.pending = false;
    }
    if (!slot.buffer || slot.bytes_per_pixel != bpp) {
        if (slot.buffer) {
            vmaDestroyBuffer(instance.GetAllocator(), slot.buffer, slot.allocation);
            slot = {};
        }
        const VkBufferCreateInfo buffer_ci{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = VkDeviceSize(FadeSamples) * 8,
            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        };
        const VmaAllocationCreateInfo alloc_ci{
            .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
        };
        VmaAllocationInfo info{};
        if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &slot.buffer,
                            &slot.allocation, &info) != VK_SUCCESS) {
            slot = {};
            return false;
        }
        slot.mapped = info.pMappedData;
        slot.bytes_per_pixel = bpp;
    }
    // 64 pixels on an 8x8 grid over the middle 80% of the picture.
    std::array<vk::BufferImageCopy, FadeSamples> regions{};
    for (u32 i = 0; i < FadeSamples; ++i) {
        const u32 gx = i % 8, gy = i / 8;
        regions[i] = vk::BufferImageCopy{
            .bufferOffset = VkDeviceSize(i) * bpp,
            .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .imageOffset = {s32(color.width * (0.1f + 0.8f * (gx + 0.5f) / 8.0f)),
                            s32(color.height * (0.1f + 0.8f * (gy + 0.5f) / 8.0f)), 0},
            .imageExtent = {1, 1, 1},
        };
    }
    const vk::MemoryBarrier2 before{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &before});
    cmdbuf.copyImageToBuffer(color.image, vk::ImageLayout::eGeneral, slot.buffer, regions);
    const vk::MemoryBarrier2 after{
        .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &after});
    slot.tick = scheduler.CurrentTick();
    slot.pending = true;
    fade_next = (fade_next + 1) % fade_slots.size();

    // The games fade in slowly (U2 ice cave: 0.03 -> 0.22 over ~1.8 s, +0.1% a frame at 140 fps), so
    // the rise is measured against the reading ~32 frames earlier (3% and a small floor). Readings
    // are kept on every frame; a (near) black picture also opens the window: a checkpoint restart
    // fades out and in without any camera cut (Drake restarts where he stood).
    // A rise or fall counts as a fade only when the sample points that changed (by more than 1%) went the same way:
    // 4 in 5 of them at least, and 8 or more changed (a fade from black leaves its black parts as they are; the
    // camera moving over the scene brightens some and darkens others).
    bool brightening = false, darkening = false, fast_rise = false;
    int rising = 0, falling = 0;
    const bool have_reading = brightness >= 0.0f;
    if (have_reading) {
        const bool have_earlier = fade_history_count >= fade_history.size();
        const size_t oldest_index = have_earlier ? fade_history_count % fade_history.size() : 0;
        const float oldest = fade_history[oldest_index];
        if (fade_history_count > 0) {
            const auto& before = fade_sample_history[oldest_index];
            for (u32 i = 0; i < FadeSamples; ++i) {
                rising += samples[i] > before[i] * 1.01f + 0.002f;
                falling += samples[i] < before[i] * 0.99f - 0.002f;
            }
        }
        const int changed = rising + falling;
        const bool together_up = changed >= 8 && rising * 5 >= changed * 4;
        const bool together_down = changed >= 8 && falling * 5 >= changed * 4;
        brightening = fade_history_count > 0 && brightness > oldest * 1.03f + 0.002f && together_up;
        darkening = fade_history_count > 0 && brightness < oldest * 0.97f - 0.002f && together_down;
        // The history is reset only while the picture brightens fast (more than 10% on 32 frames): U2's ice cave
        // builds its stripes there (+13-25% to the end of its fade-in), while the slow tail of a fade-in (U3's
        // loads: +7-10% for ~0.75 s, the picture already clear enough to walk in) keeps it, the jitter still off.
        fast_rise = brightening && brightness > oldest * 1.10f + 0.002f;
        fade_sample_history[fade_history_count % fade_history.size()] = samples;
        fade_history[fade_history_count % fade_history.size()] = brightness;
        ++fade_history_count;
        if (brightness < 0.03f) {
            fade_window_until = now + std::chrono::seconds(5);
            fade_steady = 0;
            fade_quiet = 0;
        }
        fade_previous = brightness;
    }
    if (now >= fade_window_until || reset) {
        return false;
    }
    // In the window: reset while the picture gets brighter (darkness alone does not: a dark scene
    // keeps its history), then until 8 steady frames. No reading yet: the start of the window.
    const bool fading = !have_reading ? fade_steady == 0 : fast_rise;
    fade_steady = fading ? 0 : fade_steady + 1;
    const bool resetting = fade_steady < 8;
    // The jitter stays off while the picture changes either way (U3's checkpoint restart: black, a white flash,
    // then the haze clears, darker for ~2 s, then the eye adaptation brightens): a reset frame, or any rise or
    // fall, until 8 quiet frames.
    const bool changing = !have_reading ? fade_quiet == 0 : (brightening || darkening);
    fade_quiet = changing ? 0 : fade_quiet + 1;
    fade_was_resetting = resetting || fade_quiet < 8;
    // The history is reset in fades in Uncharted 2 only: its ice cave builds stripes from the fade frames without
    // (stripe score 1.15 kept, 0.04 reset). Uncharted 1 and 3 keep it, the jitter still off: their loads fade in
    // from black fast too, and walking during it showed thin detail without DLSS's history for ~2 s (U3 chapter 2's
    // chain railings); they never had stripes. BB_DLSS_FADE_KEEP_HISTORY=1 / =0: keep / reset in every game.
    static const bool keep_history = [] {
        const char* env = std::getenv("BB_DLSS_FADE_KEEP_HISTORY");
        if (env && *env) {
            return env[0] == '1';
        }
        const bool u2 = BbSaves::Game() == 2;
        std::printf("DLSS fade: history %s during fades (%s)\n", u2 ? "reset" : "kept",
                    u2 ? "Uncharted 2" : "not Uncharted 2");
        return !u2;
    }();
    const bool reset_now = resetting && !keep_history;
    static int noted = 0;
    if (noted < 4000 && std::getenv("BB_DLSS_FADE_LOG")) {
        ++noted;
        std::printf("DLSS fade: t=%.3f brightness %.4f %s (steady %d)%s up %d down %d\n",
                    std::chrono::duration<double>(now.time_since_epoch()).count(), brightness,
                    reset_now ? "reset" : resetting ? "kept (fading)" : "kept", fade_steady,
                    fade_was_resetting ? " no jitter" : "", rising, falling);
    }
    return reset_now;
}

bool TemporalUpscaler::RecordDlss(vk::CommandBuffer cmdbuf, const Dlss::Resource& color,
                                  const Dlss::Resource& depth, u32 w, u32 h, u32 ow, u32 oh,
                                  float frame_ms, bool hdr) {
    Dlss* dlss = Dlss::Get();
    // (the model: the frame's value, BbLive; a new one makes a new feature below, as a new size does)
    // Dynamic resolution: the feature keeps the largest size; the frame's own is its render subrect (the bridge).
    const auto fs = ResourceSize(w, h);
    const Dlss::FeatureDesc desc{fs[0], fs[1], ow, oh, Dlss::QualityForScale(float(ow) / float(fs[0])), hdr,
                                 BbLive::Render().dlss_model};
    bool ok = true;
    if (dlss_precreate_thread.joinable()) {
        dlss_precreate_thread = {}; // joins: a feature still being made ahead is waited for
        if (!dlss->HasFeature(desc)) {
            std::printf("DLSS: the feature made ahead is not the one wanted (%ux%u -> %ux%u): made again\n", w, h, ow, oh);
        }
    }
    if (!dlss->HasFeature(desc)) {
        // The previous feature may still be in use by submitted work; `cmdbuf` stays open.
        scheduler.WaitSubmitted();
        const u64 usage_before = instance.GetDeviceMemoryUsage(); // fix/memfoot
        dlss->ReleaseFeature();
        ok = dlss->CreateFeature(cmdbuf, desc);
        std::printf("DLSS: feature made (%ux%u -> %ux%u): driver usage %+lld MiB (the old one released)\n",
                    w, h, ow, oh,
                    (static_cast<long long>(instance.GetDeviceMemoryUsage()) -
                     static_cast<long long>(usage_before)) / (1 << 20));
        reset = true;
    }
    if (ok) {
        // The jitter and motion vectors FSR 3 gets: render pixels, current to previous.
        const float sign = BbToggle::Disabled(1u << 26) ? -1.0f : 1.0f;
        const auto& settings = BbSettings::Get();
        // bbport diagnosis (BB_JITTER_DIAG=1): evaluations and history resets, every 5 s.
        if (static const bool diag = std::getenv("BB_JITTER_DIAG") != nullptr; diag) {
            static u64 evaluations = 0, resets = 0;
            static auto window = std::chrono::steady_clock::now();
            ++evaluations;
            resets += reset;
            if (const auto now = std::chrono::steady_clock::now(); now - window >= std::chrono::seconds(5)) {
                std::printf("Jitter diag (5 s): DLSS %llu evaluations, %llu with the history reset\n",
                            (unsigned long long)evaluations, (unsigned long long)resets);
                evaluations = resets = 0;
                window = now;
            }
        }
        // bbport: DLSS (preset K most) built fine vertical stripes into its history from the frames of
        // a fade in from black (U2 ice cave after a load or a checkpoint restart, 2026-11-06: the input
        // was clean, the output striped for 3-4 s; a history reset on those frames removed them). For
        // 5 s after a camera cut or a return to the scene, the history is reset on every frame whose
        // picture is still dark or getting brighter, and until it has held steady for 8 frames.
        // Brightness: 64 pixels of the input copied to a ring of host buffers, read 4 frames later (no
        // wait). BB_DLSS_FADE_RESET=0: off.
        const bool settling = FadeReset(cmdbuf, color, reset);
        ok = dlss->Evaluate(cmdbuf, {
            .color = color,
            .depth = depth,
            .motion = {vk::Image(motion_image), *motion_view, vk::Format::eR16G16Sfloat,
                       vk::ImageAspectFlagBits::eColor, w, h},
            .output = {vk::Image(output_image), *output_view, vk::Format::eR16G16B16A16Sfloat,
                       vk::ImageAspectFlagBits::eColor, ow, oh},
            .jitter_x = sign * jitter[0],
            .jitter_y = sign * jitter[1],
            .reset = reset || settling,
            .frame_ms = frame_ms,
            .sharpness = settings.sharpen ? std::min(settings.sharpness.load(), 1.0f) : 0.0f,
        });
    }
    if (!ok) {
        std::printf("Upscaler: DLSS failed; falling back to FSR 3.1\n");
        BbSettings::Get().upscaler = BbSettings::UpscalerFsr3;
        dlss_failed = true; // EnsureResources creates the FSR 3 context next frame
        reset = true;
    }
    return ok;
}

bool TemporalUpscaler::UseXess() const {
    const Xess* xess = Xess::Get();
    return upscaler_in_use == BbSettings::UpscalerXess && xess && xess->Available() &&
           !xess_failed;
}

bool TemporalUpscaler::RecordXess(vk::CommandBuffer cmdbuf, const Xess::Resource& color,
                                  const Xess::Resource& depth, u32 w, u32 h, u32 ow, u32 oh,
                                  bool hdr) {
    Xess* xess = Xess::Get();
    const Xess::FeatureDesc desc{w, h, ow, oh, Xess::QualityForScale(float(ow) / float(w)), hdr};
    bool ok = true;
    if (!xess->HasFeature(desc)) {
        // The previous feature may still be in use by submitted work; `cmdbuf` stays open.
        scheduler.WaitSubmitted();
        xess->ReleaseFeature();
        ok = xess->CreateFeature(desc);
        reset = true;
    }
    if (ok) {
        // XeSS reads its inputs as sampled images in ShaderReadOnlyOptimal; the games' images
        // (and the motion vectors made above) are kept in General, so they go there and back.
        const std::array<std::pair<vk::Image, vk::ImageAspectFlags>, 3> inputs = {{
            {color.image, color.aspect},
            {depth.image, depth.aspect},
            {vk::Image(motion_image), vk::ImageAspectFlagBits::eColor},
        }};
        const auto transition = [&](vk::ImageLayout from, vk::ImageLayout to,
                                    vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access,
                                    vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access) {
            std::array<vk::ImageMemoryBarrier2, 3> barriers;
            for (size_t i = 0; i < inputs.size(); ++i) {
                barriers[i] = vk::ImageMemoryBarrier2{
                    .srcStageMask = src_stage,
                    .srcAccessMask = src_access,
                    .dstStageMask = dst_stage,
                    .dstAccessMask = dst_access,
                    .oldLayout = from,
                    .newLayout = to,
                    .image = inputs[i].first,
                    .subresourceRange = {inputs[i].second, 0, 1, 0, 1},
                };
            }
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = u32(barriers.size()),
                                     .pImageMemoryBarriers = barriers.data()});
        };
        const auto all = vk::PipelineStageFlagBits2::eAllCommands;
        const auto compute = vk::PipelineStageFlagBits2::eComputeShader;
        const auto write = vk::AccessFlagBits2::eMemoryWrite;
        const auto rw = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
        transition(vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal, all, write,
                   compute, vk::AccessFlagBits2::eShaderRead);
        // The jitter and motion vectors FSR 3 gets: render pixels, current to previous.
        const float sign = BbToggle::Disabled(1u << 26) ? -1.0f : 1.0f;
        // Diagnosis (BB_XESS_JITTER=<x sign>,<y sign>, e.g. -1,1): the jitter's sign per axis.
        static const std::array<float, 2> axis = [] {
            std::array<float, 2> v{1.0f, 1.0f};
            if (const char* env = std::getenv("BB_XESS_JITTER")) {
                std::sscanf(env, "%f,%f", &v[0], &v[1]);
                std::printf("XeSS: jitter signs %.0f, %.0f (BB_XESS_JITTER)\n", v[0], v[1]);
            }
            return v;
        }();
        ok = xess->Evaluate(cmdbuf, {
            .color = color,
            .depth = depth,
            .motion = {vk::Image(motion_image), *motion_view, vk::Format::eR16G16Sfloat,
                       vk::ImageAspectFlagBits::eColor, w, h},
            .output = {vk::Image(output_image), *output_view, vk::Format::eR16G16B16A16Sfloat,
                       vk::ImageAspectFlagBits::eColor, ow, oh},
            .jitter_x = sign * axis[0] * jitter[0],
            .jitter_y = sign * axis[1] * jitter[1],
            .reset = reset,
        });
        transition(vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageLayout::eGeneral, compute,
                   vk::AccessFlagBits2::eNone, all, rw);
    }
    if (!ok) {
        std::printf("Upscaler: XeSS failed; falling back to FSR 3.1\n");
        BbSettings::Get().upscaler = BbSettings::UpscalerFsr3;
        xess_failed = true; // EnsureResources creates the FSR 3 context next frame
        reset = true;
    }
    return ok;
}

} // namespace Vulkan
