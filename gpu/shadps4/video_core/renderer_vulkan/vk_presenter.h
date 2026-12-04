// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <mutex>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <memory>
#include <string>

#include <condition_variable>

#include "core/libraries/videoout/buffer.h"
#include "video_core/renderer_vulkan/host_passes/fsr_pass.h"
#include "video_core/renderer_vulkan/host_passes/pp_pass.h"
#include "video_core/renderer_vulkan/vk_frame_generation.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_present_release.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "video_core/texture_cache/texture_cache.h"

namespace Frontend {
class WindowSDL;
}

namespace AmdGpu {
struct Liverpool;
}

namespace Vulkan {

struct Frame {
    u32 width;
    u32 height;
    VmaAllocation allocation;
    vk::Image image;
    vk::ImageView image_view;
    vk::Fence present_done;
    vk::Semaphore ready_semaphore;
    u64 ready_tick;
    bool is_hdr{false};
    /// bbport: fills the window instead of being letterboxed (a widened gameplay frame).
    bool fill{false};
    /// bbport: a filling frame whose UI was squeezed back to 16:9 (gameplay; not Always fill's menus): the menu mouse.
    bool ui_squeezed{false};
    u8 id{};

    /// bbport: frame generation: frames between the previous game frame and this one,
    /// presented before it (FrameGenerator), the first `generated_count` of them.
    struct Generated {
        VmaAllocation allocation{};
        vk::Image image{};
        vk::ImageView view{};
    };
    std::array<Generated, FrameGenerator::MaxGenerated> generated{};
    u32 generated_count{};
    /// bbport: the image of the presenter's other frame size (16:9 / filling the window), kept
    /// for a switch back and made ahead (Presenter::RecreateFrame, GetRenderFrame).
    struct Other {
        u32 width{};
        u32 height{};
        bool is_hdr{};
        VmaAllocation allocation{};
        vk::Image image{};
        vk::ImageView image_view{};
    } other{};
};

enum SchedulerType {
    Draw,
    Present,
    CpuFlip,
};

class Rasterizer;

class Presenter {
public:
    Presenter(Frontend::WindowSDL& window, AmdGpu::Liverpool* liverpool);
    ~Presenter();

    HostPasses::PostProcessingPass::Settings& GetPPSettingsRef() {
        return pp_settings;
    }

    HostPasses::FsrPass::Settings& GetFsrSettingsRef() {
        return fsr_settings;
    }

    Frontend::WindowSDL& GetWindow() const {
        return window;
    }

    Rasterizer& GetRasterizer() const {
        return *rasterizer.get();
    }

    bool IsHDRSupported() const {
        return swapchain.HasHDR();
    }

    void SetHDR(bool enable) {
        // bbport: the port's own HDR10 output (BbHdr::Output) stays on for the session.
        if (!IsHDRSupported() || own_hdr) {
            return;
        }
        swapchain.SetHDR(enable);
        pp_settings.hdr = enable ? 1 : 0;
    }

    VideoCore::Image& RegisterVideoOutSurface(
        const Libraries::VideoOut::BufferAttributeGroup& attribute, VAddr cpu_address) {
        {
            std::scoped_lock lock{vo_buffers_mutex};
            vo_buffers_addr.emplace_back(cpu_address);
        }
        auto desc = VideoCore::TextureCache::ImageDesc{attribute, cpu_address};
        const auto image_id = texture_cache.FindImage(desc);
        auto& image = texture_cache.GetImage(image_id);
        image.usage.vo_surface = 1u;
        return image;
    }

    bool IsVideoOutSurface(const AmdGpu::ColorBuffer& color_buffer) const;

    Frame* PrepareFrame(const Libraries::VideoOut::BufferAttributeGroup& attribute,
                        VAddr cpu_address);

    /// bbport: nullptr on the present thread while it holds the paused frame (PreparePausedFrame) and no other frame
    /// is free: only that thread gives frames back, so it must not wait for one then (the next tick tries again).
    Frame* PrepareBlankFrame(bool present_thread);

    /// flip_arg: the game's flip argument of this frame (low latency mode; -1: none).
    void Present(Frame* frame, bool is_reusing_frame = false, bool is_game_frame = true,
                 s64 flip_arg = -1);
    Frame* PrepareLastFrame();
    /// bbport: the present thread, while the game stands still behind the port's menu: the last frame shown, to be
    /// shown again as it is (Present with is_reusing_frame), kept out of the free list until ReleasePausedFrame (or
    /// the next frame presented) so the GPU thread cannot prepare a frame in it meanwhile. nullptr: none to show
    /// (none yet, or the GPU thread already took it for a new frame). The last game frame: frames presented without
    /// the game (the preparation page's blank frames) neither replace it nor end the pause's hold on it.
    Frame* PreparePausedFrame();
    /// bbport: a game frame to show again is known (none yet, or a blank frame was drawn into it).
    bool HasLastGameFrame() const {
        return last_submit_frame != nullptr;
    }
    void ReleasePausedFrame();

private:
    /// wait false (bbport): nullptr when none is free.
    Frame* GetRenderFrame(bool fill = false, bool wait = true);

    void RecreateFrame(Frame* frame, u32 width, u32 height);
    /// bbport: makes the other frame size's image of `frame` ahead (kept aside).
    void PrewarmFrame(Frame* frame, u32 width, u32 height);
    [[nodiscard]] bool KeepFrameSizes() const;
    /// bbport: makes `frame`'s image at width x height (its view, size and HDR mode set). `ahead`
    /// (the other size, made ahead): only within the live budget, false and nothing made when it
    /// does not fit. Otherwise it never fails: past the budget, then system memory, then a clean stop.
    bool MakeFrameImage(Frame* frame, u32 width, u32 height, bool ahead);
    void DestroyOther(Frame* frame);
    /// bbport: whether `bytes` more video memory fit the live budget with room to spare.
    [[nodiscard]] bool FitsBudget(u64 bytes) const;
    /// bbport: stops keeping both frame sizes for the session (an image found no room).
    void DropFrameSizes(const char* why);
    /// bbport: the images frame generation writes for `frame` (its size, made once).
    void EnsureGenerated(Frame* frame);
    void DestroyGenerated(Frame* frame);
    /// bbport: blits `image` (General layout) into a swapchain image with the overlay and
    /// presents it. `last`: the game frame itself, which also signals the frame's fence.
    /// False when the swapchain could not give an image.
    /// `hold_until` (steady clock ns; 0: none): the GPU holds the image's blit to that time
    /// (vk_present_release.h); `hold_flip`: the game flip whose times that hold reports (-1: none).
    bool PresentImage(Frame* frame, vk::Image image, bool last, u64 latency_id = 0,
                      s64 hold_until = 0, s64 hold_flip = -1);

    void SetExpectedGameSize(s32 width, s32 height);
    /// bbport (bbport_sizes.h): the size the frames are made at, the window's output size (a fullscreen picture below
    /// the screen's: BB_FULLSCREEN_RES); `extent` (the swapchain's) when it gives none.
    vk::Extent2D OutputSize(vk::Extent2D extent) const;
    /// Where in a swapchain image of `extent` the output is shown: all of it, or the output scaled to fit it, shape
    /// kept, centred (borderless fullscreen below the screen's size).
    vk::Rect2D OutputRect(vk::Extent2D extent) const;
    /// Logs the picture's chain (render -> output -> frame -> screen) when it changes.
    void NoteChain(const Frame* frame, vk::Extent2D extent);

    /// bbport (HDR10 output): the overlay drawn into `overlay_image` (the swapchain's SDR format,
    /// cleared) and blended onto the swapchain image (ColorAttachmentOptimal) at the overlay's
    /// own white (BbHdr::UiNits).
    void RenderOverlayHdr(vk::CommandBuffer cmdbuf, vk::Extent2D extent);

private:
    bool own_hdr = false; ///< bbport: BbHdr::Output at start
    vk::Image overlay_image{};
    VmaAllocation overlay_allocation{};
    vk::ImageView overlay_view{};
    vk::Extent2D overlay_extent{};

    float expected_ratio{1920.0 / 1080.0f};
    /// bbport: the window's size, for frames that fill it (widened gameplay frames).
    u32 window_frame_width{1920}, window_frame_height{1080};
    /// bbport: both frame sizes no longer kept (KeepFrameSizes): an image found no room.
    std::atomic<bool> frame_sizes_dropped{false};
    u32 expected_frame_width{1920};
    u32 expected_frame_height{1080};

    Frontend::WindowSDL& window;
    Instance instance;
    HostPasses::FsrPass fsr_pass;
    HostPasses::FsrPass::Settings fsr_settings{};
    HostPasses::PostProcessingPass::Settings pp_settings{};
    HostPasses::PostProcessingPass pp_pass;
    AmdGpu::Liverpool* liverpool;
    Scheduler draw_scheduler;
    std::deque<u64> recent_frame_ticks; ///< bbport: BB_FRAMES_AHEAD bound (PrepareFrame)
    Scheduler present_scheduler;
    Scheduler flip_scheduler;
    Swapchain swapchain;
    Runtime runtime;
    std::unique_ptr<Rasterizer> rasterizer;
    VideoCore::TextureCache& texture_cache;
    vk::UniqueCommandPool command_pool;
    std::vector<Frame> present_frames;
    std::queue<Frame*> free_queue;
    Frame* last_submit_frame = nullptr; ///< (the present thread) the last game frame presented
    Frame* paused_frame = nullptr; ///< (the present thread) PreparePausedFrame's, out of the free list
    std::mutex free_mutex;
    std::condition_variable free_cv;
    std::condition_variable_any frame_cv;
    std::vector<VAddr> vo_buffers_addr;
    /// bbport (Dragon's Crown port cede9d6, saulo benigno, GPL-2.0): the guest registers buffers while the GPU thread
    /// looks them up (IsVideoOutSurface): a vector growing under a reader.
    mutable std::mutex vo_buffers_mutex;
    /// bbport: frame generation, and the interval of the game's frames its frames are paced
    /// in (present thread).
    std::unique_ptr<FrameGenerator> frame_generator;
    /// The game's picture before its UI, through the same passes as the frame.
    Frame hudless_frame{};
    std::chrono::steady_clock::time_point last_game_present{};
    std::atomic<double> game_frame_ms{16.7}; ///< written by the present thread

    /// bbport: the save list's picture of the game (bbport_thumbnail.h; from BilalReloaded's port, PR #349 by
    /// the-best-is-best): a game frame scaled down into `image`, copied to the mapped `buffer` and read once that
    /// frame's present has finished.
    struct Thumbnail {
        vk::Image image{};
        VmaAllocation image_allocation{};
        vk::Buffer buffer{};
        VmaAllocation buffer_allocation{};
        void* mapped = nullptr;
        vk::Fence pending{}; ///< present_done of the frame that copied it; null: nothing to read
        bool failed = false; ///< not supported or not created: no pictures
    } thumbnail;
    bool thumbnail_game_frame = false; ///< the image PresentImage shows is the game's own new frame
    s64 even_flip = -1; ///< bbport even presents: the game flip PresentImage shows (-1: none)
    std::unique_ptr<PresentRelease> release; ///< bbport even presents: GPU holds (null: not used)
    void CaptureThumbnail(vk::CommandBuffer cmdbuf, const Frame* frame);
    void ReadThumbnail();
    /// bbport: a screenshot of the presented picture (bbport_shot.h): the swapchain image after the overlay, copied
    /// to a host buffer made for it and read (then freed) once that frame's present has finished. Nothing exists
    /// while no screenshot is asked for.
    struct Shot {
        vk::Buffer buffer{};
        VmaAllocation allocation{};
        void* mapped = nullptr;
        vk::Fence pending{};
        u32 width = 0, height = 0, pitch = 0;
        int format = 0; ///< BbShot::Format
        bool hdr10 = false;
        std::string path;
    } shot;
    void CaptureShot(vk::CommandBuffer cmdbuf, vk::Image swapchain_image, vk::Extent2D extent, vk::Fence done);
    void ReadShot(bool drop);
};

/// bbport (BB_PREPARE_ONLY, the launcher's Prepare shaders button): prepares the shader list without a window and
/// without the game, printing the progress for the launcher; returns once the cache is saved.
void PrepareShadersWithoutWindow(AmdGpu::Liverpool* liverpool);

} // namespace Vulkan
