// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/debug.h"
#include "common/elf_info.h"
#include "common/io_file.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/videoout/driver.h"
#include "core/libraries/videoout/game_frame.h"
#include "sdl_window.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderdoc.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "bbport_hdr.h"
#include "bbport_live.h"
#include "bbport_overlay.h"
#include "bbport_benchmark.h"
#include "bbport_perfmon.h"
#include "bbport_start.h"
#include "bbport_thumbnail.h"
#include "bbport_shot.h"
#include "video_core/renderer_vulkan/vk_temporal_upscaler.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/vk_pipeline_serialization.h"
#include "video_core/renderer_vulkan/vk_low_latency.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_vram.h"
#include "video_core/texture_cache/image.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csetjmp>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <system_error>
#include <thread>
#include <algorithm>
#include <string>
#include <vector>
#include <vk_mem_alloc.h>
#include "video_core/renderer_vulkan/vk_vram.h"
#ifdef MemoryBarrier
#undef MemoryBarrier // bbport: winnt.h macro (through fmt), clashes with vk::MemoryBarrier
#endif

namespace Vulkan {

bool CanBlitToSwapchain(const vk::PhysicalDevice physical_device, vk::Format format) {
    const vk::FormatProperties props{physical_device.getFormatProperties(format)};
    return static_cast<bool>(props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst);
}

[[nodiscard]] vk::ImageSubresourceLayers MakeImageSubresourceLayers() {
    return vk::ImageSubresourceLayers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlit(s32 frame_width, s32 frame_height, s32 dst_width,
                                          s32 dst_height, s32 offset_x, s32 offset_y) {
    return vk::ImageBlit{
        .srcSubresource = MakeImageSubresourceLayers(),
        .srcOffsets =
            std::array{
                vk::Offset3D{
                    .x = 0,
                    .y = 0,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = frame_width,
                    .y = frame_height,
                    .z = 1,
                },
            },
        .dstSubresource = MakeImageSubresourceLayers(),
        .dstOffsets =
            std::array{
                vk::Offset3D{
                    .x = offset_x,
                    .y = offset_y,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = offset_x + dst_width,
                    .y = offset_y + dst_height,
                    .z = 1,
                },
            },
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlitStretch(s32 frame_width, s32 frame_height,
                                                 s32 swapchain_width, s32 swapchain_height) {
    return MakeImageBlit(frame_width, frame_height, swapchain_width, swapchain_height, 0, 0);
}

// bbport: set by the loader when the game's view was widened to the window (runtime_ultrawide.c):
// gameplay frames then fill the window; menus, loading screens and movies stay 16:9.
extern "C" int runtime_ultrawide_fill;
extern "C" void runtime_output_flush(void); // probe.c: console output written before the process ends
// bbport: the shape the view was widened for at start (runtime_ultrawide.c; 0 when not widened): a frame that fills
// the window is made and shown at that shape, letterboxed in an output of another one (review 2026-11-27b window W3).
extern "C" float runtime_ultrawide_aspect;
// bbport: the game renders at BB_RENDER_RES (runtime_ultrawide.c) with its 16:9 layout stretched over
// it: frames that do not fill the window are shown at 16:9, not at the buffer's shape.
extern "C" int runtime_render_resolution;
// bbport: src/probe.c movie_start_called: the intro logo movie was not asked for (BB_SKIP_INTRO=1).
extern "C" volatile int runtime_logo_skipped;
// src/runtime_menumouse.c: a game menu showed (the title, after the boot).
extern "C" volatile int runtime_title_shown;
extern std::atomic<bool> g_last_frame_drew_scene; // vk_rasterizer.cpp TakeSceneFrame
extern std::atomic<bool> g_last_frame_scene;      // vk_rasterizer.cpp TakeSceneFrame: gameplay (its UI squeezed)

// bbport: the frame last presented, for the menu mouse (window.cpp bbgpu_frame_fills_window; review 2026-11-27b window
// W4): 0 shown 16:9 in the middle, 1 filling (its UI squeezed back to 16:9: gameplay), 2 filling with its UI not
// squeezed (Always fill's menus, stretched); and the filling frame's place in the output, fractions of it.
std::atomic<int> g_presented_fill{0};
std::atomic<float> g_presented_fill_x0{0.0f}, g_presented_fill_y0{0.0f}, g_presented_fill_w{1.0f},
    g_presented_fill_h{1.0f};

namespace {
/// bbport: skipped intro logos (BB_SKIP_INTRO=1). The games load their title level while the logo movie
/// plays, and the movie is drawn over their own frames until it ends. Without it those frames show: Uncharted 2
/// clears its scene to the title's fog grey (0.63) and runs its post process over it for about a second before
/// the temple is drawn: a grey 16:9 screen (sometimes: when the grey clear comes before the first scene draws).
/// So from the skip until the first frame that draws the 3D scene, or a menu shows (at most 15 s), the frames are
/// shown black, as the movie's last picture would be.
bool CoverSkippedLogos() {
    static int state = 0; // 0 no skip yet, 1 covering, 2 done
    static std::chrono::steady_clock::time_point since;
    static u32 covered = 0;
    if (state == 2) {
        return false;
    }
    if (state == 0) {
        if (!runtime_logo_skipped) {
            return false;
        }
        state = 1;
        since = std::chrono::steady_clock::now();
    }
    const bool scene = g_last_frame_drew_scene.load(std::memory_order_relaxed);
    if (scene || runtime_title_shown || std::chrono::steady_clock::now() - since > std::chrono::seconds(15)) {
        state = 2;
        std::printf("Intro: %u frames before the title's picture shown black (skipped logos; ended by %s)\n", covered,
                    scene ? "the title's 3D scene" : runtime_title_shown ? "a menu" : "the 15 s limit");
        return false;
    }
    ++covered;
    return true;
}
} // namespace

static vk::Rect2D FitImage(s32 frame_width, s32 frame_height, s32 swapchain_width,
                           s32 swapchain_height, bool fill = false) {
    float swapchain_aspect = static_cast<float>(swapchain_width) / swapchain_height;
    // A filling frame has the shape the view was widened for (SetExpectedGameSize): the whole area when it is that
    // shape (within 0.5%), else fitted at its own shape (review W3: stretched over a window resized to another shape
    // or moved to a monitor of another shape).
    const float own_aspect = static_cast<float>(frame_width) / frame_height;
    if (fill && std::abs(own_aspect / swapchain_aspect - 1.0f) <= 0.005f) {
        return vk::Rect2D{{0, 0}, {static_cast<u32>(swapchain_width), static_cast<u32>(swapchain_height)}};
    }
    float frame_aspect = runtime_render_resolution && !fill ? 16.0f / 9.0f : own_aspect;

    u32 dst_width = swapchain_width;
    u32 dst_height = swapchain_height;

    if (frame_aspect > swapchain_aspect) {
        dst_height = static_cast<s32>(swapchain_width / frame_aspect);
    } else {
        dst_width = static_cast<s32>(swapchain_height * frame_aspect);
    }

    const s32 offset_x = (swapchain_width - dst_width) / 2;
    const s32 offset_y = (swapchain_height - dst_height) / 2;

    return vk::Rect2D{{offset_x, offset_y}, {dst_width, dst_height}};
}

[[nodiscard]] vk::ImageBlit MakeImageBlitFit(s32 frame_width, s32 frame_height, s32 swapchain_width,
                                             s32 swapchain_height, bool fill = false) {
    const auto& dst_rect = FitImage(frame_width, frame_height, swapchain_width, swapchain_height, fill);

    return MakeImageBlit(frame_width, frame_height, dst_rect.extent.width, dst_rect.extent.height,
                         dst_rect.offset.x, dst_rect.offset.y);
}

// bbport: the same, inside `area` of the swapchain image (the output's place: the whole image, or a fullscreen
// picture below the screen's size scaled into it, Presenter::OutputRect).
[[nodiscard]] vk::ImageBlit MakeImageBlitFitIn(s32 frame_width, s32 frame_height, const vk::Rect2D& area,
                                               bool fill) {
    const auto& dst_rect = FitImage(frame_width, frame_height, s32(area.extent.width), s32(area.extent.height), fill);
    return MakeImageBlit(frame_width, frame_height, dst_rect.extent.width, dst_rect.extent.height,
                         area.offset.x + dst_rect.offset.x, area.offset.y + dst_rect.offset.y);
}

// bbport: screenshot capture and ImGui overlays removed; the port presents directly.

Presenter::Presenter(Frontend::WindowSDL& window_, AmdGpu::Liverpool* liverpool_)
    : window{window_}, liverpool{liverpool_},
      instance{window, EmulatorSettings.GetGpuId(), EmulatorSettings.IsVkValidationEnabled(),
               EmulatorSettings.IsVkCrashDiagnosticEnabled()},
      draw_scheduler{instance, true}, present_scheduler{instance}, flip_scheduler{instance},
      swapchain{instance, window}, runtime{instance, draw_scheduler},
      rasterizer{std::make_unique<Rasterizer>(instance, draw_scheduler, runtime, liverpool)},
      texture_cache{rasterizer->GetTextureCache()} {
    const u32 num_images = swapchain.GetImageCount();
    const vk::Device device = instance.GetDevice();

    // Create presentation frames (made at the output size from the first one on: the window's, or the fullscreen
    // resolution below the screen's).
    {
        const vk::Extent2D output = OutputSize(swapchain.GetExtent());
        SetExpectedGameSize(s32(output.width), s32(output.height));
    }
    present_frames.resize(num_images);
    for (u32 i = 0; i < num_images; i++) {
        Frame& frame = present_frames[i];
        frame.id = i;
        auto fence = Check<"create present done fence">(
            device.createFence({.flags = vk::FenceCreateFlagBits::eSignaled}));
        frame.present_done = fence;
        free_queue.push(&frame);
    }

    // (the final scaling and sharpening, fsr_settings: each frame's values, set in PrepareFrame)

    fsr_pass.Create(device, instance.GetAllocator(), num_images);
    // bbport: frames are composed in RGBA8 (what frame generation reads and writes) and
    // blitted into the swapchain's format.
    // HDR10 output (BbHdr, the swapchain chose an HDR10 format at start): the frames hold the
    // HDR10 signal in A2B10G10R10 (an 8-bit frame would band), the post process pass encodes it
    // and the overlay is blended on at its own white (BbHdr::UiNits). Nothing of it is made with HDR off.
    own_hdr = BbHdr::Output() && swapchain.GetHDR();
    if (own_hdr) {
        FrameGenerator::ColorFormat = vk::Format::eA2B10G10R10UnormPack32;
        pp_settings.hdr = HostPasses::PostProcessingPass::HdrEncode;
        pp_settings.paper_nits = BbHdr::PaperWhite(); // then each frame (PrepareFrame)
        pp_settings.peak_nits = BbHdr::PeakNits();
        pp_pass.Create(device, FrameGenerator::ColorFormat, swapchain.GetHdrFormat());
    } else {
        pp_pass.Create(device, FrameGenerator::ColorFormat);
    }
    BbOverlay::Init(instance, swapchain.GetSurfaceFormat().format, num_images);
    BbPerfMon::SetGpu(instance.GetPhysicalDevice(), instance.CanReportMemoryUsage());

    frame_generator = std::make_unique<FrameGenerator>(instance, draw_scheduler);
    rasterizer->GetUpscaler().SetFrameGenerator(frame_generator.get());

    // bbport even presents: paced frames held to their targets on the release queue
    // (vk_present_release.h; the swapchain presents there). Without it (BB_EVEN_RELEASE=0, A/B
    // only, or a device without such a queue) the presenter thread holds them, as before.
    // Frame pacing only on NVIDIA RTX 50-series desktop cards (decided in Swapchain's constructor).
    PresentRelease::DecideForDevice(instance);
    if (swapchain.UsesReleaseQueue() ||
        (PresentRelease::Mode() >= 1 && PresentRelease::Supported(instance))) {
        release = std::make_unique<PresentRelease>(instance);
        LowLatency::SetGpuHolds(release->Ready()
                                    ? (swapchain.UsesReleaseQueue() ? 2
                                       : release->HostTimed()       ? 3
                                       : release->ShortSpin()       ? 4
                                                                    : 1)
                                    : 0);
    }
    // No GPU holds on this device: the presenter thread's hold (mode 0) gates and holds every paced
    // frame with no GPU-bound step-aside (the old CPU gate's FPS loss), so even presents are off
    // instead. BB_EVEN_RELEASE=0 asks for that hold on purpose (A/B) and keeps it.
    if (LowLatency::EvenPresents() && PresentRelease::Mode() != 0 && !(release && release->Ready())) {
        LowLatency::EvenPresentsOff(release ? "the device clock's calibration failed"
                                            : "no GPU holds on this device: it lacks the shader device clock, "
                                              "calibrated timestamps or 64-bit timestamps");
    }
}

Presenter::~Presenter() {
    rasterizer->GetUpscaler().SetFrameGenerator(nullptr);

    draw_scheduler.Finish();
    present_scheduler.Finish();
    flip_scheduler.Finish();
    Check(draw_scheduler.CommandBuffer().reset());
    Check(present_scheduler.CommandBuffer().reset());
    Check(flip_scheduler.CommandBuffer().reset());

    const vk::Device device = instance.GetDevice();
    release.reset(); // waits for the release queue
    if (overlay_image) {
        device.destroyImageView(overlay_view);
        vmaDestroyImage(instance.GetAllocator(), overlay_image, overlay_allocation);
    }
    for (auto& frame : present_frames) {
        DestroyGenerated(&frame);
        vmaDestroyImage(instance.GetAllocator(), frame.image, frame.allocation);
        device.destroyImageView(frame.image_view);
        if (frame.other.image) {
            device.destroyImageView(frame.other.image_view);
            vmaDestroyImage(instance.GetAllocator(), frame.other.image, frame.other.allocation);
        }
        device.destroyFence(frame.present_done);
    }
    if (hudless_frame.image) {
        vmaDestroyImage(instance.GetAllocator(), hudless_frame.image, hudless_frame.allocation);
        device.destroyImageView(hudless_frame.image_view);
    }
    if (thumbnail.image) {
        vmaDestroyImage(instance.GetAllocator(), thumbnail.image, thumbnail.image_allocation);
    }
    if (thumbnail.buffer) {
        vmaDestroyBuffer(instance.GetAllocator(), thumbnail.buffer, thumbnail.buffer_allocation);
    }
    if (shot.buffer) {
        vmaDestroyBuffer(instance.GetAllocator(), shot.buffer, shot.allocation);
    }
}

void Presenter::DestroyGenerated(Frame* frame) {
    const vk::Device device = instance.GetDevice();
    for (auto& generated : frame->generated) {
        if (generated.view) {
            device.destroyImageView(generated.view);
        }
        if (generated.image) {
            vmaDestroyImage(instance.GetAllocator(), generated.image, generated.allocation);
        }
        generated = {};
    }
    frame->generated_count = 0;
}

void Presenter::EnsureGenerated(Frame* frame) {
    if (frame->generated[0].image) {
        return;
    }
    const vk::Device device = instance.GetDevice();
    for (u32 i = 0; i < frame->generated.size(); ++i) {
        auto& generated = frame->generated[i];
        const VkImageCreateInfo image_info = static_cast<VkImageCreateInfo>(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = FrameGenerator::ColorFormat,
            .extent = {frame->width, frame->height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        });
        const VmaAllocationCreateInfo alloc_info = {
            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        };
        VkImage image{};
        if (vmaCreateImage(instance.GetAllocator(), &image_info, &alloc_info, &image,
                           &generated.allocation, nullptr) != VK_SUCCESS) {
            LOG_ERROR(Render_Vulkan, "Frame generation: no memory for the generated frames");
            DestroyGenerated(frame);
            return;
        }
        generated.image = vk::Image{image};
        SetObjectName(device, generated.image, "Generated frame #{}.{}", frame->id, i);
        generated.view = Check<"create generated frame view">(device.createImageView({
            .image = generated.image,
            .viewType = vk::ImageViewType::e2D,
            .format = FrameGenerator::ColorFormat,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
    }
}

void Presenter::RenderOverlayHdr(vk::CommandBuffer cmdbuf, vk::Extent2D extent) {
    const vk::Device device = instance.GetDevice();
    const vk::Format format = swapchain.GetSurfaceFormat().format; // the overlay's own (SDR)
    if (!overlay_image || overlay_extent != extent) {
        if (overlay_image) {
            // The previous image may still be read by a frame in flight. vkDeviceWaitIdle needs the
            // queues externally synchronized: Scheduler::WaitDeviceIdle (no lock held here).
            Check(Scheduler::WaitDeviceIdle(device));
            device.destroyImageView(overlay_view);
            vmaDestroyImage(instance.GetAllocator(), overlay_image, overlay_allocation);
            overlay_image = vk::Image{};
        }
        const VkImageCreateInfo image_info = static_cast<VkImageCreateInfo>(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent = {extent.width, extent.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .usage = vk::ImageUsageFlagBits::eColorAttachment |
                     vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled,
        });
        const VmaAllocationCreateInfo alloc_info = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VkImage image{};
        if (vmaCreateImage(instance.GetAllocator(), &image_info, &alloc_info, &image,
                           &overlay_allocation, nullptr) != VK_SUCCESS) {
            return;
        }
        overlay_image = vk::Image{image};
        SetObjectName(device, overlay_image, "HDR overlay image");
        overlay_view = Check<"create HDR overlay view">(device.createImageView({
            .image = overlay_image,
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        overlay_extent = extent;
    }
    const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
    const auto barrier = [&](vk::ImageLayout from, vk::ImageLayout to, vk::AccessFlags src,
                             vk::AccessFlags dst) {
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                               vk::PipelineStageFlagBits::eAllCommands, {}, {}, {},
                               vk::ImageMemoryBarrier{
                                   .srcAccessMask = src,
                                   .dstAccessMask = dst,
                                   .oldLayout = from,
                                   .newLayout = to,
                                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .image = overlay_image,
                                   .subresourceRange = range,
                               });
    };
    barrier(vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal, {},
            vk::AccessFlagBits::eTransferWrite);
    cmdbuf.clearColorImage(overlay_image, vk::ImageLayout::eTransferDstOptimal,
                           vk::ClearColorValue{std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f}},
                           range);
    barrier(vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eColorAttachmentOptimal,
            vk::AccessFlagBits::eTransferWrite,
            vk::AccessFlagBits::eColorAttachmentRead | vk::AccessFlagBits::eColorAttachmentWrite);
    BbOverlay::Render(cmdbuf, overlay_view, extent);
    barrier(vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
            vk::AccessFlagBits::eColorAttachmentWrite, vk::AccessFlagBits::eShaderRead);
    pp_pass.RenderOverlay(cmdbuf, overlay_view, swapchain.ImageView(), extent, BbHdr::UiNits());
}

bool Presenter::IsVideoOutSurface(const AmdGpu::ColorBuffer& color_buffer) const {
    std::scoped_lock lock{vo_buffers_mutex};
    return std::ranges::find(vo_buffers_addr, color_buffer.Address()) != vo_buffers_addr.cend();
}

bool Presenter::KeepFrameSizes() const {
    // bbport: both frame sizes stay allocated (about 20 MiB a frame more at 3440x1440, plus the FSR
    // pass's images when it runs) unless video memory is tight: a card or budget under 5 GB, as the
    // staging pool's and the texture cache's own rules (GetTotalMemoryBudget already is the
    // simulated card's with BB_VRAM_SIMULATE_MIB / BB_TEST_VRAM_MB). BB_KEEP_FRAME_SIZES=0/1
    // overrides. Off for the rest of the session once an image made ahead found no room.
    static const bool keep = [this] {
        const char* env = std::getenv("BB_KEEP_FRAME_SIZES");
        const bool on = env ? env[0] != '0' : instance.GetTotalMemoryBudget() >= 5_GB;
        std::printf("Presenter: both frame sizes kept: %s (budget %llu MiB, %s)\n", on ? "yes" : "no",
                    static_cast<unsigned long long>(instance.GetTotalMemoryBudget() >> 20),
                    env ? "BB_KEEP_FRAME_SIZES" : "5 GB rule");
        return on;
    }();
    return keep && !frame_sizes_dropped.load(std::memory_order_relaxed);
}

bool Presenter::FitsBudget(u64 bytes) const {
    // bbport: an image made ahead only when it fits the live budget with room to spare, counted as
    // the texture cache counts it (fix/review-vram): free space inside VMA's blocks is free.
    if (!instance.CanReportMemoryUsage()) {
        return true; // the 5 GB rule alone
    }
    u64 usage = 0, budget = 0;
    instance.QueryMemory(usage, budget);
    const u64 holes = Vram::Legacy() ? 0 : instance.VmaFreeBlockBytes();
    usage = usage > holes ? usage - holes : 0;
    return budget != 0 && usage + bytes + 512_MB <= budget;
}

void Presenter::DropFrameSizes(const char* why) {
    if (!frame_sizes_dropped.exchange(true, std::memory_order_relaxed)) {
        std::printf("Presenter: both frame sizes kept: no longer (%s); the kept images go as each "
                    "frame changes size\n",
                    why);
        std::fflush(stdout);
    }
}

void Presenter::DestroyOther(Frame* frame) {
    if (frame->other.image) {
        instance.GetDevice().destroyImageView(frame->other.image_view);
        vmaDestroyImage(instance.GetAllocator(), frame->other.image, frame->other.allocation);
    }
    frame->other = {};
}

bool Presenter::MakeFrameImage(Frame* frame, u32 width, u32 height, bool ahead) {
    const vk::Device device = instance.GetDevice();
    const vk::Format format = FrameGenerator::ColorFormat;
    const vk::ImageCreateInfo image_info = {
        .flags = vk::ImageCreateFlagBits::eMutableFormat,
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
                 vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled,
    };
    VmaAllocationCreateInfo alloc_info = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
    };
    const VkImageCreateInfo unsafe_image_info = static_cast<VkImageCreateInfo>(image_info);
    const vk::DeviceImageMemoryRequirements req{.pCreateInfo = &image_info};
    const u64 bytes = device.getImageMemoryRequirements(req).memoryRequirements.size;
    if (ahead && (!FitsBudget(bytes) || !Vram::Allows(bytes))) {
        return false;
    }
    VkImage unsafe_image{};
    VmaAllocation allocation{};
    VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (Vram::Allows(bytes)) {
        result = vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &alloc_info,
                                &unsafe_image, &allocation, nullptr);
    }
    if (result != VK_SUCCESS && ahead) {
        return false;
    }
    if (result != VK_SUCCESS && !Vram::Legacy()) {
        // bbport (review 2026-11-27b window C3; one path with fix/r2-window-hotpath's): a frame the presenter needs now found no room within
        // the budget (a card near it, at a gameplay/menu switch). Not an assertion: the kept other
        // size goes first, then the driver may place it over the budget (it pages other memory
        // out), then system memory, as the texture cache does for its images (image.cpp).
        Vram::failed_allocs.fetch_add(1, std::memory_order_relaxed);
        Vram::urgent.store(true, std::memory_order_relaxed);
        const char* outcome = "made over the budget";
        if (frame->other.image) {
            DestroyOther(frame);
            DropFrameSizes("a frame found no room within the budget");
            if (Vram::Allows(bytes)) {
                result = vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &alloc_info,
                                        &unsafe_image, &allocation, nullptr);
            }
            outcome = "made within the budget once the kept other size went";
        }
        if (result != VK_SUCCESS && (!Vram::Strict() || Vram::Allows(bytes))) {
            alloc_info.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
            result = vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &alloc_info,
                                    &unsafe_image, &allocation, nullptr);
            outcome = "made over the budget";
        }
        if (result != VK_SUCCESS) {
            alloc_info.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
            alloc_info.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
            result = vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &alloc_info,
                                    &unsafe_image, &allocation, nullptr);
            outcome = "made in system memory (slow until the frame is made again)";
            if (result == VK_SUCCESS) {
                Vram::host_fallbacks.fetch_add(1, std::memory_order_relaxed);
            }
        } else {
            Vram::recovered_allocs.fetch_add(1, std::memory_order_relaxed);
        }
        static std::atomic<u32> reported{0};
        if (reported.fetch_add(1, std::memory_order_relaxed) < 8 || result != VK_SUCCESS) {
            std::printf("Presenter: frame #%u (%ux%u, %llu MiB) found no video memory within the "
                        "budget: %s\n",
                        frame->id, width, height, static_cast<unsigned long long>(bytes >> 20),
                        result == VK_SUCCESS ? outcome : "no memory for it anywhere");
        }
        if (result != VK_SUCCESS) {
            // A clean stop that says what ran out, not an assertion (as image.cpp).
            std::printf("STOP: out of video and system memory for a frame image (%s); lower the "
                        "render size or texture settings\n",
                        vk::to_string(vk::Result{result}).c_str());
            std::fflush(stdout);
            runtime_output_flush();
            std::_Exit(23);
        }
        std::fflush(stdout);
    }
    if (result != VK_SUCCESS) [[unlikely]] {
        LOG_CRITICAL(Render_Vulkan, "Failed allocating texture with error {}",
                     vk::to_string(vk::Result{result}));
        UNREACHABLE();
    }
    frame->image = vk::Image{unsafe_image};
    frame->allocation = allocation;
    SetObjectName(device, frame->image, "Frame image #{}", frame->id);

    const vk::ImageViewCreateInfo view_info = {
        .image = frame->image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };
    frame->image_view = Check<"create frame image view">(device.createImageView(view_info));
    frame->width = width;
    frame->height = height;
    frame->is_hdr = swapchain.GetHDR();
    // Rare (the first frames, a window or HDR change, a size made ahead): a gameplay/menu switch
    // with both sizes kept prints none of these.
    std::printf("Presenter: frame #%u image made at %ux%u%s\n", frame->id, width, height,
                ahead ? " (the other size, made ahead and kept)" : "");
    return true;
}

void Presenter::RecreateFrame(Frame* frame, u32 width, u32 height) {
    const vk::Device device = instance.GetDevice();
    DestroyGenerated(frame); // made again at the new size when needed
    // bbport: the presenter switches between two frame sizes (16:9 menus and scenes, gameplay
    // filling an ultrawide window). Making the frames (and the FSR pass images) again at each
    // switch put ~316 MiB of new video memory in one frame at U3's gameplay start, and the
    // kernel then blocked a queue submission for 18-24 ms ~0.5 s later (the horse ride's worst
    // hitch, 25-32 ms, in 10 of 11 runs before; none in 6 runs with this). The
    // other size's image is kept and swapped in; it is made ahead (PrewarmFrame).
    const bool hdr = swapchain.GetHDR();
    if (KeepFrameSizes() && frame->image && frame != &hudless_frame) {
        if (frame->other.image && frame->other.width == width && frame->other.height == height &&
            frame->other.is_hdr == hdr) {
            std::swap(frame->image, frame->other.image);
            std::swap(frame->image_view, frame->other.image_view);
            std::swap(frame->allocation, frame->other.allocation);
            std::swap(frame->width, frame->other.width);
            std::swap(frame->height, frame->other.height);
            std::swap(frame->is_hdr, frame->other.is_hdr);
            if (frame->id == 0) {
                std::printf("Presenter: frames switched to %ux%u (the kept images, nothing made)\n",
                            width, height);
            }
            return;
        }
        DestroyOther(frame);
        frame->other = {frame->width, frame->height, frame->is_hdr, frame->allocation, frame->image,
                        frame->image_view};
        frame->image = vk::Image{};
        frame->image_view = vk::ImageView{};
        frame->allocation = nullptr;
    } else {
        DestroyOther(frame); // sizes no longer kept (or never were): nothing stays aside
    }
    if (frame->image_view) {
        device.destroyImageView(frame->image_view);
    }
    if (frame->image) {
        vmaDestroyImage(instance.GetAllocator(), frame->image, frame->allocation);
    }
    frame->image = vk::Image{};
    frame->image_view = vk::ImageView{};
    frame->allocation = nullptr;
    MakeFrameImage(frame, width, height, false);
}

void Presenter::PrewarmFrame(Frame* frame, u32 width, u32 height) {
    // The other size's image, made now (before it is needed) and put aside, only when it fits the
    // live budget; otherwise sizes are no longer kept and a switch makes the frame as before.
    if (!KeepFrameSizes() || frame->width == 0 || width == 0 || height == 0 ||
        (frame->width == width && frame->height == height) ||
        (frame->other.image && frame->other.width == width && frame->other.height == height &&
         frame->other.is_hdr == swapchain.GetHDR())) {
        return;
    }
    DestroyOther(frame); // another size or HDR mode
    const Frame::Other current{frame->width,      frame->height, frame->is_hdr,
                               frame->allocation, frame->image,  frame->image_view};
    frame->image = vk::Image{};
    frame->image_view = vk::ImageView{};
    frame->allocation = nullptr;
    const bool made = MakeFrameImage(frame, width, height, true);
    if (made) {
        frame->other = {frame->width, frame->height, frame->is_hdr, frame->allocation, frame->image,
                        frame->image_view};
    }
    frame->width = current.width;
    frame->height = current.height;
    frame->is_hdr = current.is_hdr;
    frame->allocation = current.allocation;
    frame->image = current.image;
    frame->image_view = current.image_view;
    if (!made) {
        DropFrameSizes("the other size did not fit the live video memory budget");
    }
}

Frame* Presenter::PrepareLastFrame() {
    if (last_submit_frame == nullptr) {
        return nullptr;
    }

    Frame* frame = last_submit_frame;

    while (true) {
        vk::Result result = instance.GetDevice().waitForFences(frame->present_done, false,
                                                               std::numeric_limits<u64>::max());
        if (result == vk::Result::eSuccess) {
            break;
        }
        if (result == vk::Result::eTimeout) {
            continue;
        }
        // bbport: the device-lost report (DeviceLost), not an assertion that ends the game first
        if (result == vk::Result::eErrorDeviceLost) {
            DeviceLost(instance.GetDevice());
        }
    }

    auto& scheduler = flip_scheduler;
    scheduler.EndRendering();
    const auto cmdbuf = scheduler.CommandBuffer();

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier =
        vk::ImageMemoryBarrier2{.srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
                                .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
                                .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                                .newLayout = vk::ImageLayout::eGeneral,
                                .image = frame->image,
                                .subresourceRange{frame_subresources}};

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

Frame* Presenter::PreparePausedFrame() {
    Frame* frame = last_submit_frame;
    if (frame == nullptr) {
        return nullptr;
    }
    if (paused_frame != frame) {
        ReleasePausedFrame();
        // Out of the free list, if it is still there: a frame the GPU thread has taken is being written.
        std::scoped_lock fl{free_mutex};
        std::queue<Frame*> rest;
        bool found = false;
        while (!free_queue.empty()) {
            Frame* f = free_queue.front();
            free_queue.pop();
            if (f == frame) {
                found = true;
            } else {
                rest.push(f);
            }
        }
        free_queue = std::move(rest);
        if (!found) {
            return nullptr;
        }
        paused_frame = frame;
    }
    // Its last present done (its fence is reset and signalled again by the next one). The frame's image stays as
    // that present left it (General) and its ready semaphore value is long reached: nothing to record.
    while (true) {
        const vk::Result result =
            instance.GetDevice().waitForFences(frame->present_done, false, std::numeric_limits<u64>::max());
        if (result == vk::Result::eSuccess) {
            break;
        }
        // bbport: the device-lost report (DeviceLost), not an assertion that ends the game first
        if (result == vk::Result::eErrorDeviceLost) {
            DeviceLost(instance.GetDevice());
        }
    }
    return frame;
}

void Presenter::ReleasePausedFrame() {
    if (paused_frame == nullptr) {
        return;
    }
    {
        std::scoped_lock fl{free_mutex};
        free_queue.push(paused_frame);
    }
    free_cv.notify_one();
    paused_frame = nullptr;
}

static vk::Format GetFrameViewFormat(const Libraries::VideoOut::PixelFormat format) {
    switch (format) {
    case Libraries::VideoOut::PixelFormat::A8B8G8R8Srgb:
        return vk::Format::eR8G8B8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A8R8G8B8Srgb:
        return vk::Format::eB8G8R8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A2R10G10B10:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Bt2020Pq:
        return vk::Format::eA2R10G10B10UnormPack32;
    default:
        break;
    }
    UNREACHABLE_MSG("Unknown format={}", static_cast<u32>(format));
    return {};
}

// bbport: raw copy of an image for BB_FRAME_DUMP_TRIGGER, written once the GPU is done.
static void DumpRaw(const Instance& instance, Scheduler& scheduler, vk::CommandBuffer cmdbuf,
                    vk::Image image, vk::ImageLayout layout, u32 w, u32 h, const char* name,
                    int index) {
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = VkDeviceSize(w) * h * 4,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    const VmaAllocationCreateInfo alloc_ci{
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation,
                        &info) != VK_SUCCESS) {
        return;
    }
    cmdbuf.copyImageToBuffer(image, layout, buffer,
                             vk::BufferImageCopy{.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                                 .imageExtent = {w, h, 1}});
    const char* dir = std::getenv("BB_DUMP_DIR");
    char path[512];
    std::snprintf(path, sizeof(path), "%s/%s_%03d_%ux%u.raw", dir && *dir ? dir : "out/dump", name,
                  index, w, h);
    scheduler.DeferPriorityOperation([allocator = instance.GetAllocator(), buffer, allocation, info,
                                      size = buffer_ci.size, file = std::string{path}] {
        vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        if (FILE* f = std::fopen(file.c_str(), "wb")) {
            std::fwrite(info.pMappedData, 1, size, f);
            std::fclose(f);
        }
        vmaDestroyBuffer(allocator, buffer, allocation);
    });
}

// bbport diagnosis (U2 train flicker, 2026-11-02): BB_FLASH_LOG=<file>: per presented frame, the mean brightness of a
// 16x9 grid of cells (every 8th row read back), appended as one record: u32 frame, then 144 u32 cell means read as
// 8-bit channels and 144 as 10-bit channels (the frame's format is either). A one-frame white flash is a spike there.
static void FlashSample(const Instance& instance, Scheduler& scheduler, vk::CommandBuffer cmdbuf,
                        vk::Image image, vk::ImageLayout layout, u32 w, u32 h) {
    static std::FILE* out = [] {
        const char* path = std::getenv("BB_FLASH_LOG");
        return path && *path ? std::fopen(path, "wb") : nullptr;
    }();
    static u32 frame = 0;
    if (!out || w < 16 || h < 72) {
        return;
    }
    constexpr u32 Step = 8;
    const u32 rows = h / Step;
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = VkDeviceSize(w) * rows * 4,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    const VmaAllocationCreateInfo alloc_ci{
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation,
                        &info) != VK_SUCCESS) {
        return;
    }
    std::vector<vk::BufferImageCopy> regions(rows);
    for (u32 r = 0; r < rows; ++r) {
        regions[r] = vk::BufferImageCopy{
            .bufferOffset = VkDeviceSize(r) * w * 4,
            .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .imageOffset = {0, s32(r * Step), 0},
            .imageExtent = {w, 1, 1}};
    }
    cmdbuf.copyImageToBuffer(image, layout, buffer, regions);
    // BB_FLASH_TIMES=<file>: "frame microseconds" per sampled frame (steady clock when presented), to line flashes up
    // with other logs (BB_LATE_WRITE_CHECK).
    static std::FILE* times = [] {
        const char* path = std::getenv("BB_FLASH_TIMES");
        return path && *path ? std::fopen(path, "w") : nullptr;
    }();
    if (times) {
        std::fprintf(times, "%u %lld\n", frame,
                     static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                std::chrono::steady_clock::now().time_since_epoch())
                                                .count()));
    }
    scheduler.DeferPriorityOperation([allocator = instance.GetAllocator(), buffer, allocation, info,
                                      w, rows, index = frame++] {
        vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        const auto* px = static_cast<const u32*>(info.pMappedData);
        // BB_FLASH_GRID=64: a 64x36 grid of one-byte means (8-bit channels, 0-255), record = u32 frame
        // + 2304 bytes; otherwise 16x9 as below.
        static const bool fine = [] {
            const char* env = std::getenv("BB_FLASH_GRID");
            return env && std::atoi(env) == 64;
        }();
        if (fine) {
            constexpr u32 GW = 64, GH = 36;
            std::vector<u64> sum(GW * GH);
            std::vector<u32> cnt(GW * GH);
            for (u32 r = 0; r < rows; ++r) {
                const u32 cy = std::min<u32>(GH - 1, r * GH / rows);
                for (u32 x = 0; x < w; ++x) {
                    const u32 v = px[size_t(r) * w + x];
                    const u32 cell = cy * GW + std::min<u32>(GW - 1, x * GW / w);
                    sum[cell] += (v & 0xff) + ((v >> 8) & 0xff) + ((v >> 16) & 0xff);
                    ++cnt[cell];
                }
            }
            std::vector<u8> bytes(GW * GH);
            for (u32 c = 0; c < GW * GH; ++c) {
                bytes[c] = cnt[c] ? u8(sum[c] / (3 * cnt[c])) : 0;
            }
            std::fwrite(&index, sizeof(u32), 1, out);
            std::fwrite(bytes.data(), 1, bytes.size(), out);
            std::fflush(out);
            vmaDestroyBuffer(allocator, buffer, allocation);
            return;
        }
        std::array<u64, 144> sum8{}, sum10{};
        std::array<u32, 144> count{};
        for (u32 r = 0; r < rows; ++r) {
            const u32 cy = std::min<u32>(8, r * 9 / rows);
            for (u32 x = 0; x < w; ++x) {
                const u32 v = px[size_t(r) * w + x];
                const u32 cell = cy * 16 + std::min<u32>(15, x * 16 / w);
                sum8[cell] += (v & 0xff) + ((v >> 8) & 0xff) + ((v >> 16) & 0xff);
                sum10[cell] += (v & 0x3ff) + ((v >> 10) & 0x3ff) + ((v >> 20) & 0x3ff);
                ++count[cell];
            }
        }
        std::array<u32, 1 + 288> record{};
        record[0] = index;
        for (u32 c = 0; c < 144; ++c) {
            record[1 + c] = count[c] ? u32(sum8[c] / count[c]) : 0;
            record[145 + c] = count[c] ? u32(sum10[c] / count[c]) : 0;
        }
        std::fwrite(record.data(), sizeof(u32), record.size(), out);
        std::fflush(out);
        vmaDestroyBuffer(allocator, buffer, allocation);
    });
}

Frame* Presenter::PrepareFrame(const Libraries::VideoOut::BufferAttributeGroup& attribute,
                               VAddr cpu_address) {
    // bbport: BB_FRAME_DUMP_TRIGGER=<file>: when the file exists it is removed and this frame's
    // guest display buffer and presented image are written to BB_DUMP_DIR (default out/dump)
    // as raw 32-bit pixels (menus and movies included; the upscaler dumps scene frames only).
    static const char* frame_dump_trigger = std::getenv("BB_FRAME_DUMP_TRIGGER");
    static int frame_dump_index = 0;
    // BB_FRAME_DUMP_BURST=N (diagnosis): one trigger dumps N consecutive frames.
    static const int frame_dump_burst = [] {
        const char* env = std::getenv("BB_FRAME_DUMP_BURST");
        return env ? std::max(1, std::atoi(env)) : 1;
    }();
    static int frame_dump_left = 0;
    // The file is looked for every 30th frame: a remove() each frame cost stage B ~1.4% in tests.
    static u32 frame_dump_poll = 0;
    if (frame_dump_trigger && frame_dump_poll++ % 30 == 0 && std::remove(frame_dump_trigger) == 0) {
        frame_dump_left = frame_dump_burst;
    }
    // bbport (diagnosis, picture A/Bs that must show the same moment): counted in gameplay frames from the first one
    // (frame_scene_count, below). BB_FRAME_DUMP_AT=<n>[,<n>...]: a burst of presented frames at each, and the
    // upscaler's dump (BB_DUMP_TRIGGER's file is created). BB_FRAME_PAD_AT=<n>:<token>[,<n>:<token>...]: the
    // tokens are written to BB_PAD_FILE at that frame (a pan that starts on the same frame in every run).
    static u32 frame_scene_count = 0;
    static u32 frame_scene_seen = ~0u;
    if (frame_scene_count != frame_scene_seen) {
        frame_scene_seen = frame_scene_count;
        static const std::vector<u32> dump_at = [] {
            std::vector<u32> at;
            for (const char* p = std::getenv("BB_FRAME_DUMP_AT"); p && *p;) {
                char* end = nullptr;
                at.push_back(u32(std::strtoul(p, &end, 10)));
                p = (end && *end == ',') ? end + 1 : nullptr;
            }
            return at;
        }();
        if (frame_scene_count && std::ranges::find(dump_at, frame_scene_count) != dump_at.end()) {
            frame_dump_left = frame_dump_burst;
            if (const char* up = std::getenv("BB_DUMP_TRIGGER")) {
                if (FILE* f = std::fopen(up, "w")) {
                    std::fclose(f);
                }
            }
            std::printf("Frame dump: gameplay frame %u\n", frame_scene_count);
        }
        static const std::vector<std::pair<u32, std::string>> pad_at = [] {
            std::vector<std::pair<u32, std::string>> at;
            std::string all = std::getenv("BB_FRAME_PAD_AT") ? std::getenv("BB_FRAME_PAD_AT") : "";
            for (size_t pos = 0; pos < all.size();) {
                size_t end = all.find(',', pos);
                if (end == std::string::npos) {
                    end = all.size();
                }
                const std::string item = all.substr(pos, end - pos);
                if (const size_t colon = item.find(':'); colon != std::string::npos) {
                    at.emplace_back(u32(std::strtoul(item.c_str(), nullptr, 10)), item.substr(colon + 1));
                }
                pos = end + 1;
            }
            return at;
        }();
        for (const auto& [at, tokens] : pad_at) {
            const char* pad_file = std::getenv("BB_PAD_FILE");
            if (at == frame_scene_count && pad_file) {
                if (FILE* f = std::fopen(pad_file, "w")) {
                    std::fputs(tokens.c_str(), f);
                    std::fclose(f);
                }
                std::printf("Frame pad: gameplay frame %u: '%s'\n", at, tokens.c_str());
            }
        }
    }
    const bool frame_dump = frame_dump_left > 0;
    if (frame_dump) {
        --frame_dump_left;
    }
    // bbport: scaled upscaler presets: the output-size display buffer drawn by the port.
    TemporalUpscaler::Display display{};
    const bool upscaled = rasterizer->GetUpscaler().DisplayOverride(cpu_address, display);
    VideoCore::ImageId image_id{};
    if (!upscaled) {
        auto desc = VideoCore::TextureCache::ImageDesc{attribute, cpu_address};
        image_id = texture_cache.FindImage(desc);
        texture_cache.UpdateImage(image_id);
    }

    // bbport: a widened gameplay frame fills the window (runtime_ultrawide.c).
    const bool scene = rasterizer->TakeSceneFrame();
    BbStart::SceneFrame(scene); // bbport: play began (a start straight into play, the benchmark)
    {
        // bbport: the final picture's scaling and sharpening (the launcher's and the in-game menu's Upscaling and
        // Sharpening), the frame's values (BbLive, taken over in TakeSceneFrame just above).
        const BbLive::Values& live = BbLive::Render();
        fsr_settings.enable = live.fsr1;
        fsr_settings.use_rcas = live.rcas;
        fsr_settings.rcas_attenuation = static_cast<float>(live.rcas_attenuation) / 1000.f;
    }
    // (BB_FRAME_DUMP_AT / BB_FRAME_PAD_AT: gameplay frames since the first one; checked at the next frame.)
    if (scene || frame_scene_count) {
        ++frame_scene_count;
    }
    if (runtime_ultrawide_fill) {
        static bool noted = false;
        if (scene && !noted) {
            noted = true;
            std::printf("Ultrawide: gameplay frames fill the window (menus and movies stay 16:9)\n");
        }
        // BB_ULTRAWIDE_STATS=1 (diagnosis): the share of filled frames.
        static const bool stats = [] {
            const char* env = std::getenv("BB_ULTRAWIDE_STATS");
            return env && env[0] == '1';
        }();
        static u32 frames = 0, filled = 0;
        filled += scene;
        if (stats && ++frames == 600) {
            std::printf("Ultrawide: %u of the last 600 frames filled the window\n", filled);
            frames = filled = 0;
        }
    }
    Frame* frame = GetRenderFrame(runtime_ultrawide_fill && scene);
    // bbport: the FSR pass's images at the gameplay size (filling the window) made ahead, as the
    // frames' other size (GetRenderFrame). Here, not in GetRenderFrame: only this thread runs the
    // pass (a blank frame may be prepared on the present thread).
    if (KeepFrameSizes() && fsr_settings.enable &&
        (window_frame_width != expected_frame_width || window_frame_height != expected_frame_height)) {
        fsr_pass.SetKeepSizes(true);
        if (!fsr_pass.Prewarm({window_frame_width, window_frame_height},
                              [this](u64 bytes) { return FitsBudget(bytes) && Vram::Allows(bytes); })) {
            DropFrameSizes("the FSR pass's images at the window size did not fit the live budget");
            fsr_pass.SetKeepSizes(false);
        }
    }
    frame->ui_squeezed = frame->fill && g_last_frame_scene.load(std::memory_order_relaxed);

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange{frame_subresources},
    };

    draw_scheduler.EndRendering();
    const auto cmdbuf = draw_scheduler.CommandBuffer();
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    VideoCore::ImageViewInfo view_info{};
    view_info.format = GetFrameViewFormat(attribute.attrib.pixel_format);
    // Exclude alpha from output frame to avoid blending with UI.
    view_info.mapping.a = vk::ComponentSwizzle::eOne;

    vk::ImageView image_view{};
    vk::Extent2D image_size{};
    // bbport (scene HDR): the upscaler's HDR composite (RGBA16F, linear, read as it is).
    const bool float_display = upscaled && display.format == vk::Format::eR16G16B16A16Sfloat;
    if (upscaled) {
        const auto device = instance.GetDevice();
        image_view = Check(device.createImageView({
            .image = display.image,
            .viewType = vk::ImageViewType::e2D,
            .format = float_display ? display.format : view_info.format,
            // The HDR composite's alpha is the HUD's share of the pixel (the vivid HUD): read as
            // it is; forced to one it made the whole picture count as HUD.
            .components = {vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eIdentity,
                           vk::ComponentSwizzle::eIdentity,
                           float_display ? vk::ComponentSwizzle::eIdentity
                                         : vk::ComponentSwizzle::eOne},
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        draw_scheduler.DeferOperation([device, image_view] { device.destroyImageView(image_view); });
        image_size = vk::Extent2D{display.width, display.height};
        const vk::ImageMemoryBarrier2 to_read{
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .image = display.image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_read});
    } else {
        auto& image = texture_cache.GetImage(image_id);
        if (frame_dump) {
            runtime.Transit(&image, vk::ImageLayout::eTransferSrcOptimal,
                            vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
            runtime.FlushBarriers();
            DumpRaw(instance, draw_scheduler, cmdbuf, image.GetImage(),
                    vk::ImageLayout::eTransferSrcOptimal, image.info.size.width,
                    image.info.size.height, "display", frame_dump_index);
        }
        image_view = *image.FindView(view_info).image_view;
        image_size = vk::Extent2D{image.info.size.width, image.info.size.height};
        // The FSR pass reads the picture in compute shaders (EASU when upscaling, RCAS), the post
        // process pass in a fragment shader: the barrier covers both (from BilalReloaded's port
        // 0.8.0: AMD menu flicker and black blocks).
        runtime.Transit(&image, vk::ImageLayout::eShaderReadOnlyOptimal,
                        vk::PipelineStageFlagBits2::eFragmentShader |
                            vk::PipelineStageFlagBits2::eComputeShader,
                        vk::AccessFlagBits2::eShaderRead);
        runtime.FlushBarriers();
    }
    expected_ratio = runtime_render_resolution
                         ? 16.0f / 9.0f
                         : static_cast<float>(image_size.width) / static_cast<float>(image_size.height);

    // bbport (review 2026-11-27b window C2): the HDR10 encode follows the swapchain, which is SDR while the
    // display offers no HDR10 (Swapchain::FollowHdrFormat): the frames then hold the SDR picture.
    if (own_hdr) {
        pp_settings.hdr = swapchain.GetHDR() ? HostPasses::PostProcessingPass::HdrEncode : 0;
    }
    // FSR's HDR sampling is for a guest PQ picture; the HDR10 encode reads the game's own one.
    const bool encode_hdr = pp_settings.hdr == HostPasses::PostProcessingPass::HdrEncode;
    // HDR10 output: the menu's HDR settings, live. The scene HDR composite keeps gamma 2.2 and its
    // own colours (its domain: hdr_scene.comp; the tone pass replacement has its own saturation).
    if (encode_hdr) {
        const BbHdr::Tuning tuning = BbHdr::Current();
        pp_settings.paper_nits = tuning.paper_white;
        pp_settings.peak_nits = tuning.peak_nits;
        pp_settings.sdr_gamma = float_display ? 2.2f : tuning.sdr_gamma;
        pp_settings.sdr_saturation = float_display ? 1.0f : tuning.sdr_saturation;
        // Gamut expansion: the last step of both (the overlay keeps accurate colours).
        pp_settings.gamut_expansion = tuning.gamut_expansion;
        // Vivid HUD: only the scene HDR composite carries the HUD's share in its alpha.
        pp_settings.hud_expansion = float_display ? tuning.hud_vivid : 0.0f;
    }
    image_view = fsr_pass.Render(cmdbuf, image_view, image_size, {frame->width, frame->height},
                                 fsr_settings, frame->is_hdr && !encode_hdr);

    // Vulkan has no sRGB variant of the 10-bit format, so an A2R10G10B10Srgb buffer reaches
    // the post process pass still sRGB encoded and has to be decoded there instead.
    pp_settings.srgb_input =
        attribute.attrib.pixel_format == Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb;
    static const u32 downscale_filter = [] {
        const char* env = std::getenv("BB_DOWNSCALE_FILTER");
        return env && env[0] == '0' ? 0u : 1u;
    }();
    pp_settings.downscale = downscale_filter;
    pp_pass.Render(cmdbuf, image_view, image_size, *frame, pp_settings);
    if (CoverSkippedLogos()) {
        // The frame is General after the pass (as the swapchain blit and the dumps read it).
        const vk::MemoryBarrier2 written{.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                         .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                                         .dstStageMask = vk::PipelineStageFlagBits2::eClear,
                                         .dstAccessMask = vk::AccessFlagBits2::eTransferWrite};
        cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &written});
        cmdbuf.clearColorImage(frame->image, vk::ImageLayout::eGeneral,
                               vk::ClearColorValue{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}},
                               vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1});
        const vk::MemoryBarrier2 cleared{.srcStageMask = vk::PipelineStageFlagBits2::eClear,
                                         .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                                         .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                         .dstAccessMask = vk::AccessFlagBits2::eMemoryRead |
                                                          vk::AccessFlagBits2::eMemoryWrite};
        cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &cleared});
    }

    // bbport: frame generation: the frames between the previous frame and this one.
    frame->generated_count = 0;
    // Above about 165 FPS (6 ms) the game is faster than displays show generated frames:
    // generating would only take GPU time from it.
    // With a margin (paused above ~175 FPS, back below ~158): one threshold flipped generation on
    // and off around 165 FPS, which halved and doubled the frames shown (DLSS players near it
    // reported stutter, 2026-11-05).
    static bool fast_game = false;
    static u32 fast_switches = 0;
    {
        const double ms = game_frame_ms.load(std::memory_order_relaxed);
        const bool was = fast_game;
        if (!fast_game && ms < 5.7) {
            fast_game = true;
        } else if (fast_game && ms > 6.3) {
            fast_game = false;
        }
        if (was != fast_game && frame_generator->Wanted()) {
            ++fast_switches;
            if (fast_switches <= 20 || (fast_switches % 100) == 0) {
                std::printf("Frame generation: %s (game %.1f FPS, switch %u)\n",
                            fast_game ? "paused, the game runs above 175 FPS" : "back on",
                            1000.0 / ms, fast_switches);
            }
        }
    }
    // bbport: an upscaled frame (the upscaler's output-size image) is generated from too: its
    // picture before the UI is captured at its own size (TemporalUpscaler::RunScaledVelocity).
    // bbport: with the port's HDR10 output the frames are A2B10G10R10 (FrameGenerator::ColorFormat).
    if (frame_generator->Wanted() && (!frame->is_hdr || own_hdr) && !fast_game) {
        EnsureGenerated(frame);
        // The picture before the UI, composed like the frame (equal outside the UI).
        vk::Image hudless{};
        vk::ImageView hudless_view{};
        vk::Extent2D hudless_size{};
        // Scene HDR: the HDR scene before the UI (the upscaler's, the frame equals it there).
        vk::ImageView source = display.hdr_hudless;
        if (float_display && source) {
            hudless_size = image_size;
        } else {
            source = frame_generator->Hudless(view_info.format, hudless_size);
        }
        if (source && hudless_size == image_size) {
            if (hudless_frame.width != frame->width || hudless_frame.height != frame->height ||
                !hudless_frame.image) {
                // The previous frame's generation may still read it on the GPU (the switch from
                // 16:9 menus to ultrawide gameplay crashed in that frame's DLSS-G evaluation).
                if (hudless_frame.image) {
                    draw_scheduler.WaitSubmitted();
                }
                RecreateFrame(&hudless_frame, frame->width, frame->height);
            }
            const vk::ImageMemoryBarrier2 to_target{
                .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                .srcAccessMask = vk::AccessFlagBits2::eShaderRead,
                .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
                .image = hudless_frame.image,
                .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
            };
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_target});
            const auto scaled = fsr_pass.Render(cmdbuf, source, hudless_size,
                                                {frame->width, frame->height}, fsr_settings,
                                                frame->is_hdr && !encode_hdr);
            pp_pass.Render(cmdbuf, scaled, hudless_size, hudless_frame, pp_settings);
            hudless = hudless_frame.image;
            hudless_view = hudless_frame.image_view;
        }
        if (frame->generated[0].image) {
            std::array<FrameGenerator::Output, FrameGenerator::MaxGenerated> outputs{};
            for (u32 i = 0; i < outputs.size(); ++i) {
                outputs[i] = {frame->generated[i].image, frame->generated[i].view};
            }
            frame->generated_count = frame_generator->Generate(
                cmdbuf, frame->image, frame->image_view,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
                    vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled,
                hudless, hudless_view, frame->width, frame->height, outputs);
        }
    }
    g_frame_gen_shown.store(frame->generated_count, std::memory_order_relaxed);
    if (frame_dump) {
        // The presented image as the swapchain blit reads it (General after the pass), and
        // the generated frames shown before it.
        const vk::MemoryBarrier2 done{.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                      .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                                      .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                                      .dstAccessMask = vk::AccessFlagBits2::eTransferRead};
        cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &done});
        for (u32 i = 0; i < frame->generated_count; ++i) {
            char name[16];
            std::snprintf(name, sizeof(name), "generated%u", i);
            DumpRaw(instance, draw_scheduler, cmdbuf, frame->generated[i].image,
                    vk::ImageLayout::eGeneral, frame->width, frame->height, name,
                    frame_dump_index);
        }
        DumpRaw(instance, draw_scheduler, cmdbuf, frame->image, vk::ImageLayout::eGeneral,
                frame->width, frame->height, "output", frame_dump_index);
        ++frame_dump_index;
    }
    static const bool flash_log = std::getenv("BB_FLASH_LOG") != nullptr;
    if (flash_log) {
        const vk::MemoryBarrier2 done{.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                      .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                                      .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                                      .dstAccessMask = vk::AccessFlagBits2::eTransferRead};
        cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &done});
        FlashSample(instance, draw_scheduler, cmdbuf, frame->image, vk::ImageLayout::eGeneral,
                    frame->width, frame->height);
    }

    // Flush frame creation commands.
    frame->ready_semaphore = draw_scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = draw_scheduler.CurrentTick();
    SubmitInfo info{};
    draw_scheduler.Flush(info);

    // bbport: the GPU command thread runs at most BB_FRAMES_AHEAD (default 1) guest frames
    // ahead of the GPU: it waits here for the frame that many flips back. When the GPU is the
    // bottleneck it finishes frames at an even rate; without this bound the command thread ran
    // ahead and then blocked wherever a resource ran out, so flips (and the guest's frame
    // timing) came in bursts: 12.5/25 ms alternation at 80 FPS. 0 turns it off.
    static const u32 frames_ahead = [] {
        const char* env = std::getenv("BB_FRAMES_AHEAD");
        return env ? u32(std::max(0, std::atoi(env))) : 1u;
    }();
    if (frames_ahead) {
        recent_frame_ticks.push_back(frame->ready_tick);
        while (recent_frame_ticks.size() > frames_ahead) {
            const u64 tick = recent_frame_ticks.front();
            recent_frame_ticks.pop_front();
            if (recent_frame_ticks.size() == frames_ahead) {
                draw_scheduler.Wait(tick);
            }
        }
    }
    return frame;
}

Frame* Presenter::PrepareBlankFrame(bool present_thread) {
    // Request a free presentation frame. bbport: not waiting for one on the present thread while it holds the paused
    // frame (the menu's pause): the GPU thread can hold all the others for its flips, which only this thread presents
    // and gives back, so the wait never ended (the flips queued behind it).
    Frame* frame = GetRenderFrame(false, !(present_thread && paused_frame != nullptr));
    if (frame == nullptr) {
        return nullptr;
    }
    frame->generated_count = 0;

    auto& scheduler = present_thread ? present_scheduler : draw_scheduler;
    scheduler.EndRendering();

    const auto cmdbuf = scheduler.CommandBuffer();

    constexpr vk::ImageSubresourceRange simple_subresource = {
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = 1,
    };
    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const auto post_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const vk::RenderingAttachmentInfo attachment = {
        .imageView = frame->image_view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    const vk::RenderingInfo rendering_info = {
        .renderArea =
            {
                .extent = {frame->width, frame->height},
            },
        .layerCount = 1,
        .colorAttachmentCount = 1u,
        .pColorAttachments = &attachment,
    };

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    cmdbuf.beginRendering(rendering_info);
    cmdbuf.endRendering();

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &post_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

// bbport: the save list's pictures (bbport_thumbnail.h), from BilalReloaded's port (CaptureThumbnail, PR #349 by
// the-best-is-best). The game frame (in TransferSrcOptimal after its blit to the swapchain) is scaled into a small
// RGBA8 image (a frame wider than 16:9, the widened gameplay frame, by its middle 16:9), which is copied to a mapped
// buffer; ReadThumbnail takes it once that frame's present has finished. The overlay is drawn later, straight into
// the swapchain image, so it is never in the picture.
void Presenter::CaptureThumbnail(vk::CommandBuffer cmdbuf, const Frame* frame) {
    using BbThumbnail::Height;
    using BbThumbnail::Width;
    const vk::Device device = instance.GetDevice();
    const vk::Format format = FrameGenerator::ColorFormat; // the frame's own format: the bytes stay as shown
    if (!thumbnail.image) {
        const vk::FormatProperties props = instance.GetPhysicalDevice().getFormatProperties(format);
        if (!(props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst)) {
            thumbnail.failed = true;
            LOG_WARNING(Render_Vulkan, "Save pictures: {} cannot be a blit target", vk::to_string(format));
            return;
        }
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
        VmaAllocationInfo buffer_out{};
        if (vmaCreateImage(instance.GetAllocator(), &image_info, &image_alloc, &image,
                           &thumbnail.image_allocation, nullptr) != VK_SUCCESS) {
            thumbnail.failed = true;
            return;
        }
        thumbnail.image = vk::Image{image};
        if (vmaCreateBuffer(instance.GetAllocator(), &buffer_info, &buffer_alloc, &buffer,
                            &thumbnail.buffer_allocation, &buffer_out) != VK_SUCCESS ||
            !buffer_out.pMappedData) {
            if (buffer) {
                vmaDestroyBuffer(instance.GetAllocator(), buffer, thumbnail.buffer_allocation);
            }
            thumbnail.failed = true;
            return;
        }
        thumbnail.buffer = vk::Buffer{buffer};
        thumbnail.mapped = buffer_out.pMappedData;
        SetObjectName(device, thumbnail.image, "Save picture");
    }
    const vk::ImageSubresourceRange range{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    const vk::ImageMemoryBarrier to_dst{
        .srcAccessMask = vk::AccessFlagBits::eNone,
        .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eTransferDstOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = thumbnail.image,
        .subresourceRange = range,
    };
    cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer, {}, {}, {},
                           to_dst);
    s32 x0 = 0, x1 = s32(frame->width);
    if (u64(frame->width) * 9 > u64(frame->height) * 16 + 16) { // wider than 16:9: its middle
        const s32 w = s32(u64(frame->height) * 16 / 9);
        x0 = (s32(frame->width) - w) / 2;
        x1 = x0 + w;
    }
    const vk::ImageBlit blit{
        .srcSubresource = MakeImageSubresourceLayers(),
        .srcOffsets = std::array{vk::Offset3D{x0, 0, 0}, vk::Offset3D{x1, s32(frame->height), 1}},
        .dstSubresource = MakeImageSubresourceLayers(),
        .dstOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(Width), s32(Height), 1}},
    };
    cmdbuf.blitImage(frame->image, vk::ImageLayout::eTransferSrcOptimal, thumbnail.image,
                     vk::ImageLayout::eTransferDstOptimal, blit, vk::Filter::eLinear);
    const vk::ImageMemoryBarrier to_src{
        .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
        .dstAccessMask = vk::AccessFlagBits::eTransferRead,
        .oldLayout = vk::ImageLayout::eTransferDstOptimal,
        .newLayout = vk::ImageLayout::eTransferSrcOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = thumbnail.image,
        .subresourceRange = range,
    };
    cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer, {}, {}, {},
                           to_src);
    const vk::BufferImageCopy copy{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = MakeImageSubresourceLayers(),
        .imageOffset = {0, 0, 0},
        .imageExtent = {Width, Height, 1},
    };
    cmdbuf.copyImageToBuffer(thumbnail.image, vk::ImageLayout::eTransferSrcOptimal, thumbnail.buffer, copy);
    const vk::BufferMemoryBarrier to_host{
        .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
        .dstAccessMask = vk::AccessFlagBits::eHostRead,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = thumbnail.buffer,
        .offset = 0,
        .size = VK_WHOLE_SIZE,
    };
    cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eHost, {}, {}, to_host,
                           {});
    thumbnail.pending = frame->present_done;
}

void Presenter::ReadThumbnail() {
    if (!thumbnail.pending ||
        instance.GetDevice().getFenceStatus(thumbnail.pending) != vk::Result::eSuccess) {
        return;
    }
    thumbnail.pending = vk::Fence{};
    vmaInvalidateAllocation(instance.GetAllocator(), thumbnail.buffer_allocation, 0, VK_WHOLE_SIZE);
    BbThumbnail::Store(static_cast<const unsigned char*>(thumbnail.mapped));
}

// bbport: a screenshot (bbport_shot.h). The swapchain image is in PresentSrcKHR after the frame's last draw (the
// blit, the overlay); it is copied to a host buffer made for this picture and goes back to PresentSrcKHR. `done`
// (the frame's present_done) tells when the copy can be read.
void Presenter::CaptureShot(vk::CommandBuffer cmdbuf, vk::Image swapchain_image, vk::Extent2D extent,
                            vk::Fence done) {
    BbShot::Format format;
    u32 texel = 4;
    switch (swapchain.ImageFormat()) {
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eB8G8R8A8Srgb:
        format = BbShot::Format::Bgra8;
        break;
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eR8G8B8A8Srgb:
        format = BbShot::Format::Rgba8;
        break;
    case vk::Format::eA2B10G10R10UnormPack32:
        format = BbShot::Format::A2b10g10r10;
        break;
    case vk::Format::eA2R10G10B10UnormPack32:
        format = BbShot::Format::A2r10g10b10;
        break;
    case vk::Format::eR16G16B16A16Sfloat:
        format = BbShot::Format::Rgba16f;
        texel = 8;
        break;
    default:
        std::printf("GPU: screenshot not taken: swapchain format %s\n",
                    vk::to_string(swapchain.ImageFormat()).c_str());
        return;
    }
    const VkBufferCreateInfo buffer_info{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = VkDeviceSize(extent.width) * extent.height * texel,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    };
    const VmaAllocationCreateInfo buffer_alloc{
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO,
    };
    VkBuffer buffer{};
    VmaAllocationInfo buffer_out{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_info, &buffer_alloc, &buffer, &shot.allocation,
                        &buffer_out) != VK_SUCCESS ||
        !buffer_out.pMappedData) {
        if (buffer) {
            vmaDestroyBuffer(instance.GetAllocator(), buffer, shot.allocation);
        }
        std::printf("GPU: screenshot not taken: no host buffer (%ux%u)\n", extent.width, extent.height);
        return;
    }
    shot.buffer = vk::Buffer{buffer};
    shot.mapped = buffer_out.pMappedData;
    shot.width = extent.width;
    shot.height = extent.height;
    shot.pitch = extent.width * texel;
    shot.format = int(format);
    shot.hdr10 = swapchain.GetHDR();
    const vk::ImageSubresourceRange range{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    const vk::ImageMemoryBarrier to_src{
        .srcAccessMask = vk::AccessFlagBits::eTransferWrite | vk::AccessFlagBits::eColorAttachmentWrite,
        .dstAccessMask = vk::AccessFlagBits::eTransferRead,
        .oldLayout = vk::ImageLayout::ePresentSrcKHR,
        .newLayout = vk::ImageLayout::eTransferSrcOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = swapchain_image,
        .subresourceRange = range,
    };
    cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eTransfer, {}, {},
                           {}, to_src);
    const vk::BufferImageCopy copy{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = MakeImageSubresourceLayers(),
        .imageOffset = {0, 0, 0},
        .imageExtent = {extent.width, extent.height, 1},
    };
    cmdbuf.copyImageToBuffer(swapchain_image, vk::ImageLayout::eTransferSrcOptimal, shot.buffer, copy);
    const vk::ImageMemoryBarrier to_present{
        .srcAccessMask = vk::AccessFlagBits::eTransferRead,
        .dstAccessMask = vk::AccessFlagBits::eNone,
        .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
        .newLayout = vk::ImageLayout::ePresentSrcKHR,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = swapchain_image,
        .subresourceRange = range,
    };
    const vk::BufferMemoryBarrier to_host{
        .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
        .dstAccessMask = vk::AccessFlagBits::eHostRead,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = shot.buffer,
        .offset = 0,
        .size = VK_WHOLE_SIZE,
    };
    cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                           vk::PipelineStageFlagBits::eHost | vk::PipelineStageFlagBits::eBottomOfPipe, {}, {},
                           to_host, to_present);
    shot.pending = done;
}

// `wait`: the copy's fence is about to be reset (its frame is presented again): wait for it first.
void Presenter::ReadShot(bool wait) {
    if (!shot.pending) {
        return;
    }
    const vk::Device device = instance.GetDevice();
    if (wait) {
        (void)device.waitForFences(shot.pending, false, 2'000'000'000ull);
    }
    if (device.getFenceStatus(shot.pending) != vk::Result::eSuccess) {
        if (wait) { // not done in 2 s: dropped
            std::printf("GPU: screenshot not taken (%s): its frame did not finish\n", shot.path.c_str());
            shot.pending = vk::Fence{};
            vmaDestroyBuffer(instance.GetAllocator(), shot.buffer, shot.allocation);
            shot.buffer = vk::Buffer{};
            shot.mapped = nullptr;
        }
        return;
    }
    shot.pending = vk::Fence{};
    vmaInvalidateAllocation(instance.GetAllocator(), shot.allocation, 0, VK_WHOLE_SIZE);
    BbShot::Store(shot.mapped, shot.width, shot.height, shot.pitch, BbShot::Format(shot.format), shot.hdr10,
                  std::move(shot.path));
    vmaDestroyBuffer(instance.GetAllocator(), shot.buffer, shot.allocation);
    shot.buffer = vk::Buffer{};
    shot.mapped = nullptr;
}

void Presenter::Present(Frame* frame, bool is_reusing_frame, bool is_game_frame, s64 flip_arg) {
    // bbport: a finished save picture copy is read before any present_done fence is reset.
    ReadThumbnail();
    ReadShot(shot.pending && shot.pending == frame->present_done);
    if (thumbnail.pending == frame->present_done) {
        thumbnail.pending = vk::Fence{}; // its fence is reset below: that copy is dropped
    }
    // bbport: a new game frame ends the menu's pause: the frame shown again goes back to the free list. A blank frame
    // (the preparation page over the paused game) keeps it: the menu goes on over it when the page ends.
    if (!is_reusing_frame && is_game_frame) {
        ReleasePausedFrame();
    }
    // Free the frame for reuse
    const auto free_frame = [&] {
        if (!is_reusing_frame) {
            // bbport: the frame to show again is the last game frame (PreparePausedFrame), never a blank one drawn
            // since (the menu sat over black after the page); one drawn into that frame leaves none
            if (is_game_frame) {
                last_submit_frame = frame;
            } else if (last_submit_frame == frame) {
                last_submit_frame = nullptr;
            }
            std::scoped_lock fl{free_mutex};
            free_queue.push(frame);
            free_cv.notify_one();
        }
    };

    // bbport: a minimized window has no pixels on Windows (0x0); keep the swapchain and skip
    // presenting until the window is restored.
    if (window.GetWidth() == 0 || window.GetHeight() == 0) {
        if (!is_reusing_frame && is_game_frame) {
            LowLatency::GatePostSubmitted(flip_arg); // nothing is shown: the gate opens
        }
        free_frame();
        return;
    }

    // Recreate the swapchain if the window was resized (bbport: or another Presentation was chosen in the in-game
    // menu: between two presents, where a new size is taken too).
    if (window.GetWidth() != swapchain.GetWidth() || window.GetHeight() != swapchain.GetHeight() ||
        swapchain.PresentModeChanged()) {
        swapchain.Recreate(window.GetWidth(), window.GetHeight());
    }

    // bbport: frame generation: the generated frames first, then the game's own, evenly
    // spaced over the interval between the game's frames (the generated ones belong to the
    // time before this frame). A frame shown again has none.
    // bbport even presents (vk_low_latency.h): a paced game frame waits until the GPU has drawn it
    // (its ready time, which the offset learns from) and then until its target; its upscaling /
    // post-processing and present follow at once, on a GPU the gate keeps idle meanwhile.
    // With GPU holds (vk_present_release.h) nothing waits here: the present work is queued at once
    // behind a hold to the target, and the times the GPU took come back a frame or two later.
    const s64 even_target =
        !is_reusing_frame && is_game_frame ? LowLatency::PresentTarget(flip_arg) : 0;
    const bool even_frame = even_target != 0;
    const bool gpu_hold = even_frame && release && release->Ready();
    if (release) {
        release->Poll([](s64 flip, s64 ready, s64 released) {
            LowLatency::PresentGpuTimes(flip, ready, released);
        });
        // The holds' safety net (vk_present_release.h): holds the device clock failed (ended by
        // their turn count after their targets, three times): even presents off for the session.
        if (release->TakeClockFault()) {
            LowLatency::EvenPresentsOff("the GPU's clock failed three holds, which their safety stop ended");
        }
        // Smoothest with a GPU that does not fit its frames for long: Balanced for the session.
        if (LowLatency::TakeStepDown() && release->StepDownToShortSpin()) {
            LowLatency::SetGpuHolds(4);
            std::printf("Frame pacing: Smoothest costs this GPU frames (GPU-bound for long): Balanced for the rest "
                        "of the session\n");
            std::fflush(stdout);
        }
    }
    if (even_frame && !gpu_hold) {
        const vk::SemaphoreWaitInfo ready{.semaphoreCount = 1,
                                          .pSemaphores = &frame->ready_semaphore,
                                          .pValues = &frame->ready_tick};
        (void)instance.GetDevice().waitSemaphores(ready, 100'000'000);
        LowLatency::PresentReadyAndWait(flip_arg);
    }
    u32 generated = is_reusing_frame ? 0 : frame->generated_count;
    // A held frame's times are its hold's end (its target, or the next frame's slot when that is
    // sooner; LowLatency::PresentHoldEnd), the CPU's are only when it was queued. 0: not held while
    // the GPU does not fit its frames in a period: its present work only takes its ready time.
    const s64 hold_end = gpu_hold ? LowLatency::PresentHoldEnd(flip_arg) : 0;
    const auto start = gpu_hold ? std::chrono::steady_clock::time_point(
                                      std::chrono::nanoseconds(hold_end ? hold_end : even_target))
                                : std::chrono::steady_clock::now();
    if (!is_reusing_frame && is_game_frame) {
        const double ms =
            std::chrono::duration<double, std::milli>(start - last_game_present).count();
        if (ms > 1.0 && ms < 100.0) {
            game_frame_ms = game_frame_ms + (ms - game_frame_ms) * 0.1;
        }
        last_game_present = start;
        BbOverlay::NoteGameFrame();
        BbPerfMon::GameFrame(
            std::chrono::duration_cast<std::chrono::nanoseconds>(start.time_since_epoch()).count());
        // bbport: the benchmark's frames (BB_BENCHMARK), the same times
        BbBench::GameFrame(
            std::chrono::duration_cast<std::chrono::nanoseconds>(start.time_since_epoch()).count());
    }
    const auto step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double, std::milli>(game_frame_ms / (generated + 1)));
    // The game must never wait for generated frames: when every frame is in use (the GPU
    // thread would block on the next one, and the game on its GPU work: Uncharted 3 asserts
    // in FrameBegin) they are dropped and the game's frame goes out at once.
    const auto behind = [this] {
        std::scoped_lock lock{free_mutex};
        return free_queue.empty();
    };
    if (generated && behind()) {
        generated = 0;
    }
    const auto wait_until = [](std::chrono::steady_clock::time_point at) {
        // The system sleep is coarse: sleep most of the way, then spin.
        constexpr auto spin = std::chrono::microseconds(1500);
        const auto now = std::chrono::steady_clock::now();
        if (at - now > spin) {
            std::this_thread::sleep_for(at - now - spin);
        }
        while (std::chrono::steady_clock::now() < at) {
            std::this_thread::yield();
        }
    };
    // GPU holds: each image is held to its own time on the GPU (the first, which carries the
    // frame's times, to the target), none on this thread. A frame that is not held (the GPU-bound
    // step-aside: no hold end; or its target passed by now) is spaced from now on this thread, as
    // without holds: else its images went out back to back (shown for almost no time under VRR,
    // FIFO Relaxed or Mailbox, then a gap). Its images only take their ready times on the GPU
    // (1: a time long passed, so PresentImage holds nothing).
    const bool gpu_spaced =
        gpu_hold && hold_end > std::chrono::steady_clock::now().time_since_epoch().count();
    const auto space_from = gpu_spaced ? start : std::chrono::steady_clock::now();
    const auto hold_at = [&](u32 index) -> s64 {
        return !gpu_hold ? 0 : gpu_spaced ? (space_from + step * index).time_since_epoch().count() : 1;
    };
    u32 shown = 0;
    for (; shown < generated; ++shown) {
        if (shown > 0) {
            if (behind()) {
                break;
            }
            if (!gpu_spaced) {
                wait_until(space_from + step * shown);
            }
        }
        PresentImage(frame, frame->generated[shown].image, false, 0, hold_at(shown),
                     shown == 0 ? flip_arg : -1);
        if (shown == 0 && gpu_hold && !gpu_spaced && !is_reusing_frame && is_game_frame) {
            // not held: its times are in (the first image); the next frame's GPU work need not wait
            // at the gate while this thread spaces the rest
            LowLatency::GatePostSubmitted(flip_arg);
        }
    }
    if (shown && !behind() && !gpu_spaced) {
        wait_until(space_from + step * shown);
    }
    // bbport: low latency mode: the game's own frame carries its frame id, from the game's frame
    // number (its flip argument; vk_low_latency.h).
    const bool game_frame = !is_reusing_frame && is_game_frame;
    const u64 latency_id = game_frame ? LowLatency::PresentId(flip_arg) : 0;
    thumbnail_game_frame = game_frame;
    even_flip = game_frame ? flip_arg : -1;
    const bool presented = PresentImage(frame, frame->image, true, latency_id, hold_at(shown),
                                        shown == 0 ? flip_arg : -1);
    even_flip = -1;
    thumbnail_game_frame = false;
    if (game_frame) {
        LowLatency::GatePostSubmitted(flip_arg); // also when PresentImage gave up early
    }
    if (!presented) {
        free_frame();
        return;
    }

    free_frame();
    if (game_frame) {
        DebugState.IncFlipFrameNum();
        static bool first_shown = false; // bbport: the test scripts time their screenshots from it
        if (!first_shown) {
            first_shown = true;
            std::printf("GPU: first game frame presented\n");
            std::fflush(stdout);
        }
    }
}

bool Presenter::PresentImage(Frame* frame, vk::Image image, bool last, u64 latency_id,
                             s64 hold_until, s64 hold_flip) {
    if (!swapchain.AcquireNextImage()) {
        swapchain.Recreate(window.GetWidth(), window.GetHeight());
        if (!swapchain.AcquireNextImage()) {
            // User resizes the window too fast and GPU can't keep up. Skip this frame. (bbport: a minimised window
            // the window thread has not reported yet skips its frames quietly: Swapchain::NoPixels.)
            if (!swapchain.NoPixels()) {
                LOG_WARNING(Render_Vulkan, "Skipping frame!");
            }
            return false;
        }
    }

    // Reset fence for queue submission. Do it here instead of GetRenderFrame() because we may
    // skip frame because of slow swapchain recreation. If a frame skip occurs, we skip signal
    // the frame's present fence and future GetRenderFrame() call will hang waiting for this frame.
    if (last) {
        const auto reset_result = instance.GetDevice().resetFences(frame->present_done);
        ASSERT_MSG(reset_result == vk::Result::eSuccess,
                   "Unexpected error resetting present done fence: {}",
                   vk::to_string(reset_result));
    }

    // bbport: the frame is blitted (letterboxed) straight into the swapchain image.
    const vk::Image swapchain_image = swapchain.Image();
    auto& scheduler = present_scheduler;
    // bbport even presents: this submission needs only the frame's own draw work submitted; the
    // next frame's first draw flush waits for it at the gate (LowLatency::GateBeforeSubmit).
    const u64 async_up_to = frame->ready_semaphore == draw_scheduler.GetWorkSemaphore()->Handle()
                                ? frame->ready_tick
                                : ~u64{0};

    // bbport even presents: this image's present waits for a hold to its time on the release
    // queue (vk_present_release.h), after its blit here; nothing here waits for it.
    // With the release queue every present goes there, a paced one after its hold there; else a
    // paced frame's blit is held on this queue (the hold first, the next frame's work after it).
    const bool gpu_holds = release && release->Ready();
    const bool via_release = gpu_holds && swapchain.UsesReleaseQueue();
    const bool held = gpu_holds && hold_until != 0;
    // A paced frame whose target has passed by now is not held (its hold would end at once): no
    // hold commands and nothing after it waits for its blit; only its ready time is taken.
    bool hold_recorded = false;
    u64 host_release = 0; ///< host-timed: the release value the blit's submission waits for
    u32 spin_slot = ~0u;  ///< short spin: the hold whose submission waits for its time here
    if (held && !via_release) {
        const s64 now = std::chrono::steady_clock::now().time_since_epoch().count();
        if (hold_until > now) {
            const s64 period = std::max<s64>(Libraries::VideoOut::FrameCapPeriodNs(), 1'000'000);
            const s64 limit = std::clamp<s64>(hold_until - now + period, 0, 100'000'000);
            if (release->HostTimed()) {
                // Host-timed (BB_EVEN_RELEASE=3): the frame's ready time in a submission of its
                // own (it waits for the frame), then this one (the blit) waits idle for our
                // thread's release at the target. Both are queued now.
                const u32 slot = release->RecordHostReady(scheduler.CommandBuffer(), hold_flip, hold_until);
                SubmitInfo ready_info{};
                ready_info.AddWait(frame->ready_semaphore, frame->ready_tick);
                ready_info.async_up_to = async_up_to;
                scheduler.Flush(ready_info);
                host_release = release->QueueRelease(slot, hold_until, limit);
                release->RecordHostRelease(scheduler.CommandBuffer(), slot);
                hold_recorded = host_release != 0; // 0: released for the exit, not held
            } else if (release->ShortSpin()) {
                // Short spin (BB_EVEN_RELEASE=4): the frame's ready time in a submission of its
                // own, queued now (it waits for the frame), so it is when the frame's work ends;
                // then this one (the spin to the target, the blit) is queued only W before the
                // target (SubmitWait below).
                const u32 slot = release->RecordSpinReady(scheduler.CommandBuffer(), hold_flip, hold_until);
                if (slot < PresentRelease::Slots) {
                    SubmitInfo ready_info{};
                    ready_info.AddWait(frame->ready_semaphore, frame->ready_tick);
                    ready_info.async_up_to = async_up_to;
                    scheduler.Flush(ready_info);
                    release->RecordSpin(scheduler.CommandBuffer(), slot, hold_until, limit);
                    spin_slot = slot;
                }
                hold_recorded = true;
            } else {
                const u32 slot = release->RecordHold(scheduler.CommandBuffer(), hold_flip, hold_until, limit);
                hold_recorded = true;
                if (release->ShortSpin()) {
                    spin_slot = slot; // short spin (BB_EVEN_RELEASE=4): submitted just before the target
                }
            }
        } else {
            release->RecordLate(scheduler.CommandBuffer(), hold_flip);
        }
    }
    const auto cmdbuf = scheduler.CommandBuffer();

    if (EmulatorSettings.IsVkHostMarkersEnabled()) {
        cmdbuf.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
            .pLabelName = "Present",
        });
    }

    {
        const vk::Extent2D extent = swapchain.GetExtent();
        // The next frames at the output size (the window's; a fullscreen picture below the screen's: scaled below).
        const vk::Extent2D output = OutputSize(extent);
        BbPerfMon::SetOutputSize(output.width, output.height, extent.width, extent.height); // the performance display's Picture
        SetExpectedGameSize(s32(output.width), s32(output.height));
        const vk::Rect2D output_area = OutputRect(extent);
        if (last) {
            NoteChain(frame, extent);
        }
        const vk::ImageSubresourceRange color_range{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = VK_REMAINING_ARRAY_LAYERS,
        };
        const std::array pre_barriers{
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eNone,
                .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eTransferDstOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            },
            vk::ImageMemoryBarrier{
                .srcAccessMask =
                    vk::AccessFlagBits::eColorAttachmentWrite | vk::AccessFlagBits::eShaderWrite,
                .dstAccessMask = vk::AccessFlagBits::eTransferRead,
                .oldLayout = vk::ImageLayout::eGeneral,
                .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = image,
                .subresourceRange = color_range,
            },
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                               vk::PipelineStageFlagBits::eTransfer, vk::DependencyFlagBits::eByRegion,
                               {}, {}, pre_barriers);
        const vk::ClearColorValue black{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}};
        cmdbuf.clearColorImage(swapchain_image, vk::ImageLayout::eTransferDstOptimal, black, color_range);
        const vk::MemoryBarrier clear_done{
            .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
            .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer,
                               vk::DependencyFlagBits::eByRegion, clear_done, {}, {});
        cmdbuf.blitImage(image, vk::ImageLayout::eTransferSrcOptimal, swapchain_image,
                         vk::ImageLayout::eTransferDstOptimal,
                         MakeImageBlitFitIn(frame->width, frame->height, output_area, frame->fill),
                         vk::Filter::eLinear);
        if (last) {
            // the menu mouse's view of this frame (g_presented_fill)
            const vk::Rect2D place = FitImage(s32(frame->width), s32(frame->height), s32(output_area.extent.width),
                                              s32(output_area.extent.height), frame->fill);
            const float aw = float(std::max(1u, output_area.extent.width));
            const float ah = float(std::max(1u, output_area.extent.height));
            g_presented_fill_x0.store(float(place.offset.x) / aw, std::memory_order_relaxed);
            g_presented_fill_y0.store(float(place.offset.y) / ah, std::memory_order_relaxed);
            g_presented_fill_w.store(float(place.extent.width) / aw, std::memory_order_relaxed);
            g_presented_fill_h.store(float(place.extent.height) / ah, std::memory_order_relaxed);
            g_presented_fill.store(!frame->fill ? 0 : frame->ui_squeezed ? 1 : 2, std::memory_order_release);
        }
        if (last && thumbnail_game_frame && image == frame->image && !frame->is_hdr && !thumbnail.failed &&
            !thumbnail.pending && BbThumbnail::Wanted()) {
            CaptureThumbnail(cmdbuf, frame);
        }
        // bbport: the settings menu / FPS counter over the frame, at display resolution.
        BbOverlay::NotePresent();
        BbPerfMon::Present(); // the performance display: follows its setting, counts the pictures
        // (HDR10 output and HDR overlay only while the swapchain is HDR10: Swapchain::FollowHdrFormat)
        const bool hdr_out = own_hdr && swapchain.GetHDR();
        if (hdr_out) {
            BbHdr::PollTuneFile(); // the HDR tune file, at most a stat every 250 ms
        }
        const bool overlay = BbOverlay::Visible();
        const std::array post_barriers{
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                .dstAccessMask = overlay ? vk::AccessFlagBits::eColorAttachmentRead |
                                               vk::AccessFlagBits::eColorAttachmentWrite
                                         : vk::AccessFlagBits::eNone,
                .oldLayout = vk::ImageLayout::eTransferDstOptimal,
                .newLayout = overlay ? vk::ImageLayout::eColorAttachmentOptimal
                                     : vk::ImageLayout::ePresentSrcKHR,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            },
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eTransferRead,
                .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
                .newLayout = vk::ImageLayout::eGeneral,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = image,
                .subresourceRange = color_range,
            },
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                               vk::PipelineStageFlagBits::eAllCommands,
                               vk::DependencyFlagBits::eByRegion, {}, {}, post_barriers);
        if (overlay) {
            if (hdr_out) {
                RenderOverlayHdr(cmdbuf, extent);
            } else {
                BbOverlay::Render(cmdbuf, swapchain.ImageView(), extent);
            }
            const vk::ImageMemoryBarrier to_present{
                .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .dstAccessMask = vk::AccessFlagBits::eNone,
                .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
                .newLayout = vk::ImageLayout::ePresentSrcKHR,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                                   vk::PipelineStageFlagBits::eBottomOfPipe,
                                   vk::DependencyFlagBits::eByRegion, {}, {}, to_present);
        }
        // bbport: a screenshot asked for (bbport_shot.h): the picture as presented, overlay included.
        if (last && !shot.pending && !shot.buffer && BbShot::Take(shot.path)) {
            CaptureShot(cmdbuf, swapchain_image, extent, frame->present_done);
        }
    }
    // The frame's ready time for the hold's offset: when this blit is done, on this queue (the
    // release queue runs its holds in order, so its own start follows the last hold).
    const s32 hold_slot = held && via_release ? release->RecordReady(cmdbuf) : -1;
    if (hold_recorded) {
        PresentRelease::RecordFence(cmdbuf); // the next frame's GPU work waits for this blit
    }
    if (EmulatorSettings.IsVkHostMarkersEnabled()) {
        cmdbuf.endDebugUtilsLabelEXT();
    }

    // Flush vulkan commands.

    SubmitInfo info{};
    info.AddWait(swapchain.GetImageAcquiredSemaphore());
    info.AddWait(frame->ready_semaphore, frame->ready_tick);
    if (host_release) {
        info.AddWait(release->HostTimeline(), host_release); // the host-timed hold: idle until our release
    }
    info.AddSignal(swapchain.GetPresentReadySemaphore());
    if (last) {
        // Also covers the generated frames' submissions before it on this queue.
        info.AddSignal(frame->present_done);
    }
    info.async_up_to = async_up_to;
    if (spin_slot != ~0u) {
        // Short spin (BB_EVEN_RELEASE=4): the ready time's submission is in; this one (the spin to
        // the target, then the blit) goes to the GPU only W before the target, so the GPU spins for
        // about W. The next frame's GPU work stays behind it as in mode 1: the gate holds that
        // frame's first draw submission until GatePostSubmitted below (deadline: target + a period).
        release->SubmitWait(spin_slot, hold_until, [&] {
            u64 value = 0;
            return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetSemaphoreCounterValue(
                       static_cast<VkDevice>(instance.GetDevice()), static_cast<VkSemaphore>(frame->ready_semaphore),
                       &value) == VK_SUCCESS &&
                   value >= frame->ready_tick;
        });
    }
    scheduler.Flush(info);
    const u64 present_tick = scheduler.CurrentTick() - 1; // what this submission signals
    if (release && PresentRelease::Probing()) {
        // BB_HOLD_PROBE: when this submission (a held one: its hold and blit) really ends
        release->ProbeNote(scheduler.GetWorkSemaphore()->Handle(), scheduler.CurrentTick() - 1,
                           hold_flip, held ? hold_until : 0);
    }
    if (last && even_flip >= 0) {
        LowLatency::GatePostSubmitted(even_flip); // the gate opens: this frame's post work is queued
    }
    bool released = false;
    if (held && via_release) {
        // The hold on the release queue (it ends by itself at the latest one cap period after its
        // time); the present waits for it.
        const s64 now = std::chrono::steady_clock::now().time_since_epoch().count();
        const s64 period = std::max<s64>(Libraries::VideoOut::FrameCapPeriodNs(), 1'000'000);
        released = release->Submit(hold_slot, swapchain.GetPresentReadySemaphore(),
                                   swapchain.GetPresentReleaseSemaphore(), hold_flip, hold_until,
                                   std::clamp<s64>(hold_until - now + period, 0, 100'000'000));
    }
    if (release) {
        // the hold slots recorded into this submission: their times are read once it has run
        release->Submitted(scheduler.GetWorkSemaphore()->Handle(), present_tick);
    }

    // bbport (hitch diagnosis, BB_HITCH_MS): a present slower than the hitch threshold prints where its time went.
    // BB_PRESENT_GPU_WAIT=1 (experiment): wait for the GPU to finish this frame before taking the submit lock, which
    // every scheduler's submissions share (a present that blocks while holding it stalls the draw recording thread),
    // and log that wait too.
    static const double slow_ms = [] {
        const char* env = std::getenv("BB_HITCH_MS");
        return env ? std::atof(env) : 0.0;
    }();
    static const bool gpu_wait = [] {
        const char* env = std::getenv("BB_PRESENT_GPU_WAIT");
        return env && env[0] == '1';
    }();
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };
    const auto t0 = Clock::now();
    if (gpu_wait) {
        scheduler.Wait(scheduler.CurrentTick() - 1);
    }
    const auto t1 = Clock::now();

    // Present to swapchain.
    bool presented = true;
    {
        std::scoped_lock submit_lock{Scheduler::submit_mutex};
        const auto t2 = Clock::now();
        presented = swapchain.Present(latency_id, released, async_up_to);
        const auto t3 = Clock::now();
        if (slow_ms > 0 && ms(t0, t3) > slow_ms) {
            char gpu_done[32] = "(not waited)";
            if (gpu_wait) {
                std::snprintf(gpu_done, sizeof(gpu_done), "%.1f ms", ms(t0, t1));
            }
            std::printf("Present slow: %.1f ms: GPU done after %s, submit lock %.1f ms, async submits %.1f ms, "
                        "queue lock %.1f ms, present call %.1f ms\n",
                        ms(t0, t3), gpu_done,
                        ms(t1, t2), swapchain.last_async_ms, swapchain.last_queue_lock_ms,
                        swapchain.last_present_call_ms);
        }
    }
    // bbport: the window (made hidden at its final size and mode) is shown with its first picture.
    window.NotePresented();
    // Recreate (its Destroy) waits for the device under the submit lock: after releasing it.
    if (!presented && window.GetWidth() != 0 && window.GetHeight() != 0) {
        swapchain.Recreate(window.GetWidth(), window.GetHeight());
    }
    return true;
}

Frame* Presenter::GetRenderFrame(bool fill, bool wait_free) {
    // Wait for free presentation frames
    Frame* frame;
    {
        std::unique_lock lock{free_mutex};
        if (!wait_free && free_queue.empty()) {
            return nullptr;
        }
        free_cv.wait(lock, [this] { return !free_queue.empty(); });
        LOG_DEBUG(Render_Vulkan, "Got render frame, remaining {}", free_queue.size() - 1);

        // Take the frame from the queue
        frame = free_queue.front();
        free_queue.pop();
    }

    const vk::Device device = instance.GetDevice();
    vk::Result result{};

    const auto wait = [&]() {
        result = device.waitForFences(frame->present_done, false, std::numeric_limits<u64>::max());
        return result;
    };

    // Wait for the presentation to be finished so all frame resources are free
    while (wait() != vk::Result::eSuccess) {
        // bbport: the device-lost report (DeviceLost), not an assertion that ends the game first
        if (result == vk::Result::eErrorDeviceLost) {
            DeviceLost(instance.GetDevice());
        }
        // Retry if the waiting times out
        if (result == vk::Result::eTimeout) {
            continue;
        }
    }

    const u32 want_width = fill ? window_frame_width : expected_frame_width;
    const u32 want_height = fill ? window_frame_height : expected_frame_height;
    if (frame->width != want_width || frame->height != want_height ||
        frame->is_hdr != swapchain.GetHDR()) {
        RecreateFrame(frame, want_width, want_height);
    }
    // bbport: the other frame size made ahead (at the title, not when gameplay starts).
    if (window_frame_width != expected_frame_width || window_frame_height != expected_frame_height) {
        const bool other_fill = !fill;
        const u32 other_width = other_fill ? window_frame_width : expected_frame_width;
        const u32 other_height = other_fill ? window_frame_height : expected_frame_height;
        PrewarmFrame(frame, other_width, other_height);
    }
    frame->fill = fill;

    return frame;
}

vk::Extent2D Presenter::OutputSize(vk::Extent2D extent) const {
    // (one snapshot of the window's and the output's sizes: GetSizes)
    const Frontend::WindowSDL::Sizes sizes = window.GetSizes();
    const s32 w = sizes.output_width, h = sizes.output_height;
    // The picture is the window's size (every case but a lower Fullscreen resolution): the swapchain's, as before.
    if (w <= 0 || h <= 0 || (w == sizes.width && h == sizes.height)) {
        return extent;
    }
    return {u32(w), u32(h)};
}

vk::Rect2D Presenter::OutputRect(vk::Extent2D extent) const {
    const vk::Extent2D output = OutputSize(extent);
    if (output == extent || !output.width || !output.height || !extent.width || !extent.height) {
        return {{0, 0}, extent};
    }
    // (any output fits: also one of another size for a frame while the window thread changes the size)
    const double scale = std::min(double(extent.width) / output.width, double(extent.height) / output.height);
    const u32 w = std::min<u32>(extent.width, u32(std::lround(output.width * scale)));
    const u32 h = std::min<u32>(extent.height, u32(std::lround(output.height * scale)));
    return {{s32((extent.width - w) / 2), s32((extent.height - h) / 2)}, {w, h}};
}

void Presenter::NoteChain(const Frame* frame, vk::Extent2D extent) {
    static u32 seen[5]{};
    static int lines = 0; // (menus and gameplay switch the frame's shape on wide screens: the first 40 changes)
    const vk::Extent2D output = OutputSize(extent);
    const u32 now[5] = {frame->width, frame->height, output.width, extent.width, extent.height};
    if (std::equal(std::begin(now), std::end(now), std::begin(seen)) || lines >= 40) {
        return;
    }
    ++lines;
    std::copy(std::begin(now), std::end(now), std::begin(seen));
    const char* scene = std::getenv("BB_SCENE_SIZE");
    const char* render = scene && scene[0] ? scene : std::getenv("BB_RENDER_RES");
    const char* upscaled = std::getenv("BB_OUTPUT_RES");
    const vk::Rect2D area = OutputRect(extent);
    std::printf("Picture: render %s -> output %s -> frame %ux%u%s -> screen %ux%u (swapchain; the output %ux%u%s)\n",
                render && render[0] ? render : "1920x1080 (the game's own)",
                upscaled && upscaled[0] ? upscaled : render && render[0] ? render : "1920x1080",
                frame->width, frame->height, frame->fill ? " (fills the output)" : " (16:9 in the output)",
                extent.width, extent.height, area.extent.width, area.extent.height,
                output == extent ? "" : ", a fullscreen resolution below the screen's, scaled by the GPU");
    std::fflush(stdout);
}

void Presenter::SetExpectedGameSize(s32 width, s32 height) {
    if (width <= 0 || height <= 0) {
        return; // no surface (minimized window): keep the last frame size
    }
    const float ratio = (float)width / (float)height;

    // A frame that fills the window is scaled to its whole size (FSR 1 scales each axis), at the shape the view was
    // widened for (review W3: an output of another shape, a resized window or another monitor, shows it letterboxed,
    // FitImage, not stretched).
    window_frame_width = width;
    window_frame_height = height;
    if (const float start = runtime_ultrawide_aspect; start > 0.0f) {
        const float now = ratio;
        if (std::abs(now / start - 1.0f) > 0.005f) {
            if (now > start) {
                window_frame_width = std::max<s32>(2, s32(std::lround(height * start)) & ~1);
            } else {
                window_frame_height = std::max<s32>(2, s32(std::lround(width / start)) & ~1);
            }
        }
    }
    expected_frame_height = height;
    expected_frame_width = width;
    if (ratio > expected_ratio) {
        expected_frame_width = static_cast<s32>(height * expected_ratio);
    } else {
        expected_frame_height = static_cast<s32>(width / expected_ratio);
    }
}

void PrepareShadersWithoutWindow(AmdGpu::Liverpool* liverpool) {
    // The renderer as the presenter builds it, on a device with no surface: the rasterizer starts the pipeline
    // cache's warm-up, which prepares the list and marks the end. They are left alive (the process ends next).
    auto* instance = new Instance(EmulatorSettings.GetGpuId(), EmulatorSettings.IsVkValidationEnabled());
    auto* scheduler = new Scheduler(*instance, true);
    auto* runtime = new Runtime(*instance, *scheduler);
    new Rasterizer(*instance, *scheduler, *runtime, liverpool);
    while (!BbOverlay::PreparationFinished()) {
        BbOverlay::PrintPreparationProgress();
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    BbOverlay::PrintPreparationProgress();
    // Every prepared shader and pipeline must reach the disk before the process ends (the exit flush waits at most
    // 3 s: a first preparation's ~20,000 writes were mostly lost and the next start built them again): for as long
    // as saving goes on (0.3.6.57: at most 2 minutes), until none has been saved for 10 s.
    const auto t_flush = std::chrono::steady_clock::now();
    auto& db = Storage::DataBase::Instance();
    const u32 to_write = std::max<u32>(1, db.PendingWrites());
    db.SetUnthrottled(true);
    db.WaitForWrites(10.0, [&](u32 left) {
        BbOverlay::SetShaderPreparation(4, to_write - std::min(to_write, left), to_write);
        BbOverlay::PrintPreparationProgress();
        return true;
    });
    db.SetUnthrottled(false);
    BbOverlay::SetShaderPreparation(0, 0, 0);
    // Only a complete cache gets the "prepared" marker (else the next start prepares again); the exit flush writes
    // it once nothing is pending.
    FlushPipelineCacheForExit();
    const bool marked = DeferredPreparedMarkerWritten();
    std::printf("Preparation only: cache written in %.1f s (%u writes left; prepared marker %s)\n",
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t_flush).count(),
                db.PendingWrites(), marked ? "written" : "not written");
}

} // namespace Vulkan
