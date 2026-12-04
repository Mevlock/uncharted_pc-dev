// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <chrono>
#include <limits>
#include <string>
#include <thread>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "bbport_hdr.h"
#include "bbport_live.h"
#include "bbport_perfmon.h"
#include "bbport_settings.h"
#include "common/assert.h"
#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "imgui/renderer/imgui_core.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_low_latency.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_present_release.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#ifdef _WIN32
#include <windows.h>
#undef MemoryBarrier // winnt.h's macro, not vk::MemoryBarrier
#endif

// bbport: the crash report's recent events (shim/bbport_crash_events.cpp)
extern "C" void bb_crash_event(const char* what, unsigned long long a, unsigned long long b);

namespace Vulkan {

static constexpr vk::SurfaceFormatKHR SURFACE_FORMAT_HDR = {
    .format = vk::Format::eA2B10G10R10UnormPack32,
    .colorSpace = vk::ColorSpaceKHR::eHdr10St2084EXT,
};

Swapchain::Swapchain(const Instance& instance_, const Frontend::WindowSDL& window_)
    : instance{instance_}, window{window_}, surface{CreateSurface(instance.GetInstance(), window)} {
    // bbport: frame pacing on this card or not (off: the swapchain is made as with the Off setting).
    PresentRelease::DecideForDevice(instance);
    // bbport even presents (vk_present_release.h): the release queue must present to this surface.
    if (PresentRelease::Wanted(instance)) {
        const auto [result, supported] = instance.GetPhysicalDevice().getSurfaceSupportKHR(
            instance.GetReleaseQueueFamilyIndex(), surface);
        use_release = result == vk::Result::eSuccess && supported;
        if (!use_release) {
            std::printf("Even presents: the release queue (family %u) cannot present to the window; "
                        "the GPU holds are off\n",
                        instance.GetReleaseQueueFamilyIndex());
        }
    }
    FindPresentFormat();
    FindPresentMode();

    Create(window.GetWidth(), window.GetHeight());
    ImGui::Core::Initialize(instance, window, image_count, surface_format.format);
}

Swapchain::~Swapchain() {
    Destroy();
    instance.GetInstance().destroySurfaceKHR(surface);
}

bool Swapchain::Create(u32 width_, u32 height_) {
    // bbport (review 2026-11-27b window C1): a window minimised between the presenter's size check and the acquire
    // has a 0x0 surface on Windows while the window thread still reports its old size: a swapchain of that extent is
    // invalid (the create failed, an assert). The old one is kept until the surface has pixels again (its acquires
    // answer out of date, so nothing is shown; the size stays the old one, so a restore to another size recreates).
    if (swapchain && SurfaceHasNoPixels()) {
        needs_recreation = true;
        no_pixels = true;
        return false;
    }
    no_pixels = false;
    width = width_;
    height = height_;
    needs_recreation = false;

    Destroy();
    // bbport (review M5): a lost surface (a display unplugged, a TV's HDMI re-handshake, a driver reset of the
    // display) is made again for the same window before the swapchain.
    if (surface_lost) {
        surface_lost = false;
        instance.GetInstance().destroySurfaceKHR(surface);
        surface = CreateSurface(instance.GetInstance(), window);
        std::printf("Swapchain: the window's surface was lost; made again\n");
        std::fflush(stdout);
    }
    // RefreshSemaphores sizes the semaphores to the new image count: a smaller count left
    // frame_index past their end (from BilalReloaded's port 0.8.0).
    image_index = frame_index = 0;

    SetSurfaceProperties();

    // bbport even presents: the release queue's family presents the images (and may hold them).
    const std::array queue_family_indices = {
        instance.GetGraphicsQueueFamilyIndex(),
        use_release && !instance.GetReleasePresentQueue() ? instance.GetReleaseQueueFamilyIndex()
                                                          : instance.GetPresentQueueFamilyIndex(),
    };

    const bool exclusive = queue_family_indices[0] == queue_family_indices[1];
    const u32 queue_family_indices_count = exclusive ? 1u : 2u;
    const vk::SharingMode sharing_mode =
        exclusive ? vk::SharingMode::eExclusive : vk::SharingMode::eConcurrent;
    const auto format = needs_hdr ? hdr_format : surface_format;
    const vk::SwapchainCreateInfoKHR swapchain_info = {
        .pNext = LowLatency::SwapchainNext(),
        .surface = surface,
        .minImageCount = image_count,
        .imageFormat = format.format,
        .imageColorSpace = format.colorSpace,
        .imageExtent = extent,
        .imageArrayLayers = 1,
        .imageUsage = vk::ImageUsageFlagBits::eColorAttachment |
                      vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        .imageSharingMode = sharing_mode,
        .queueFamilyIndexCount = queue_family_indices_count,
        .pQueueFamilyIndices = queue_family_indices.data(),
        .preTransform = transform,
        .compositeAlpha = composite_alpha,
        .presentMode = present_mode,
        .clipped = true,
        .oldSwapchain = nullptr,
    };

    auto [swapchain_result, chain] = instance.GetDevice().createSwapchainKHR(swapchain_info);
    ASSERT_MSG(swapchain_result == vk::Result::eSuccess, "Failed to create swapchain: {}",
               vk::to_string(swapchain_result));
    swapchain = chain;
    LowLatency::OnSwapchain(swapchain);
    metadata_peak = 0.0f; // a new swapchain has no metadata yet
    UpdateHdrMetadata();

    SetupImages();
    RefreshSemaphores();
    return true;
}

bool Swapchain::SurfaceHasNoPixels() {
    const auto [result, capabilities] = instance.GetPhysicalDevice().getSurfaceCapabilitiesKHR(surface);
    if (result == vk::Result::eErrorSurfaceLostKHR) {
        surface_lost = true; // made again in Create
        return false;
    }
    if (result != vk::Result::eSuccess) {
        return false; // SetSurfaceProperties reports it
    }
    const vk::Extent2D current = capabilities.currentExtent;
    return current.width != std::numeric_limits<u32>::max() && (current.width == 0 || current.height == 0);
}

void Swapchain::UpdateHdrMetadata() {
    static const bool enabled = [] {
        const char* value = std::getenv("BB_HDR_METADATA");
        return !(value && value[0] == '0');
    }();
    if (!enabled || !needs_hdr || !BbHdr::Output() || !instance.IsHdrMetadataSupported() || !swapchain) {
        return;
    }
    const BbHdr::Tuning tuning = BbHdr::Current();
    if (tuning.peak_nits == metadata_peak && tuning.paper_white == metadata_paper) {
        return;
    }
    const bool first = metadata_peak == 0.0f;
    metadata_peak = tuning.peak_nits;
    metadata_paper = tuning.paper_white;
    // Rec. 2020 primaries, D65; mastering peak and MaxCLL the peak, MaxFALL paper white.
    const vk::HdrMetadataEXT metadata{
        .displayPrimaryRed = {0.708f, 0.292f},
        .displayPrimaryGreen = {0.170f, 0.797f},
        .displayPrimaryBlue = {0.131f, 0.046f},
        .whitePoint = {0.3127f, 0.3290f},
        .maxLuminance = metadata_peak,
        .minLuminance = 0.0f,
        .maxContentLightLevel = metadata_peak,
        .maxFrameAverageLightLevel = metadata_paper,
    };
    instance.GetDevice().setHdrMetadataEXT(1, &swapchain, &metadata);
    if (first) {
        std::printf("HDR: metadata sent (mastering peak and MaxCLL %.0f nits, MaxFALL %.0f nits)\n",
                    metadata_peak, metadata_paper);
        std::fflush(stdout);
    }
}

void Swapchain::Recreate(u32 width_, u32 height_) {
    LOG_DEBUG(Render_Vulkan, "Recreate the swapchain: width={} height={} HDR={}", width_, height_,
              needs_hdr.load());
    // bbport: each remake in the log (the first 20, then every 100th): a remake during play is
    // when queue-wide waits run, so a crash report can be matched against them.
    static u32 remakes = 0;
    if (++remakes <= 20 || remakes % 100 == 0) {
        std::printf("Swapchain: remade (%u so far), %ux%u%s\n", remakes, width_, height_,
                    needs_hdr.load() ? ", HDR" : "");
    }
    bb_crash_event("swapchain remade %llux%llu", width_, height_);
    if (PresentModeChanged() || present_modes_unknown) {
        // bbport: the Presentation chosen in the in-game menu since the swapchain was made (or
        // the modes could not be queried last time: FIFO meanwhile).
        FindPresentMode();
        std::printf("Swapchain: presentation mode %s from here\n", vk::to_string(present_mode).c_str());
    }
    FollowHdrFormat();
    Create(width_, height_);
}

void Swapchain::FollowHdrFormat() {
    // bbport (review 2026-11-27b window C2): the HDR10 format was chosen once, at start, and every recreate made the
    // swapchain in it again. When the display stops offering it (Windows HDR turned off, the window moved to an SDR
    // monitor, a display or driver leaving HDR when the window loses focus) that create is invalid: an assert, or a
    // PQ signal shown as SDR. The formats are asked again here (only at a recreate): the swapchain is SDR while
    // HDR10 is gone (the presenter skips its HDR10 encode and HDR overlay then: GetHDR) and HDR10 again when it
    // comes back (Create sends the metadata again). A session that started in SDR stays SDR (its pipelines are SDR).
    if (!hdr_session || surface_lost) {
        return;
    }
    const auto [result, formats] = instance.GetPhysicalDevice().getSurfaceFormatsKHR(surface);
    if (result != vk::Result::eSuccess) {
        if (result == vk::Result::eErrorSurfaceLostKHR) {
            surface_lost = true; // made again in Create; asked again at the next recreate
        }
        return;
    }
    const bool offered = std::ranges::find(formats, hdr_format) != formats.end();
    if (offered == needs_hdr.load(std::memory_order_relaxed)) {
        return;
    }
    needs_hdr.store(offered, std::memory_order_release);
    std::printf(offered ? "HDR: the display offers HDR10 again: the swapchain is %s, %s from here\n"
                        : "HDR: the display no longer offers %s, %s (Windows HDR off, an SDR display?): SDR output "
                          "from here, HDR10 again once it is offered\n",
                vk::to_string(hdr_format.format).c_str(), vk::to_string(hdr_format.colorSpace).c_str());
    std::fflush(stdout);
}

bool Swapchain::PresentModeChanged() const {
    return BbLive::Present().present_mode != requested_present_mode;
}

void Swapchain::SetHDR(bool hdr) {
    if (needs_hdr == hdr) {
        return;
    }

    needs_hdr = hdr;
    // Recreate's Destroy waits for the device under the submit lock.
    Recreate(width, height);
    ImGui::Core::OnSurfaceFormatChange(needs_hdr ? hdr_format.format
                                                 : surface_format.format);
}

namespace {
/// bbport: the wait between two tries of a polled acquire (AcquireNextImage): ~0.2 ms (a
/// high-resolution timer wakes within ~0.1-0.5 ms of its time; Windows 10 1803 on).
void AcquirePollWait() {
#ifdef _WIN32
    static const HANDLE timer = [] {
        HANDLE t = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* HIGH_RESOLUTION */,
                                          TIMER_ALL_ACCESS);
        return t ? t : CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    }();
    LARGE_INTEGER due;
    due.QuadPart = -2'000; // 100 ns units, relative
    if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(timer, INFINITE);
        return;
    }
#endif
    std::this_thread::sleep_for(std::chrono::microseconds(200));
}
} // namespace

bool Swapchain::AcquireNextImage() {
    vk::Device device = instance.GetDevice();
    vk::Result result;
    {
        auto reflex_lk = LowLatency::LockSwapchain(); // Reflex uses the swapchain too
        // BB_REFLEX_ACQUIRE=block (A/B only): the blocking acquire under the lock, as before.
        static const bool block = [] {
            const char* env = std::getenv("BB_REFLEX_ACQUIRE");
            return env && !std::strcmp(env, "block");
        }();
        if (!reflex_lk.owns_lock() || block) {
            const auto call = std::chrono::steady_clock::now();
            result = device.acquireNextImageKHR(swapchain, std::numeric_limits<u64>::max(),
                                                image_acquired[frame_index], VK_NULL_HANDLE,
                                                &image_index);
            if (reflex_lk.owns_lock()) {
                LowLatency::NoteSwapchainHold(LowLatency::HoldSite::Acquire,
                                              u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                      std::chrono::steady_clock::now() - call)
                                                      .count()));
            }
        } else {
            // bbport: with Reflex the swapchain lock is not held across a blocking acquire (up to a
            // refresh with FIFO or a full swapchain): the game's frame start and flip take it for
            // their sleep and markers, and would wait for the display. No image yet: the lock is
            // let go and the acquire tried again (timeout 0 never blocks).
            u32 tries = 0;
            for (;;) {
                const auto call = std::chrono::steady_clock::now();
                result = device.acquireNextImageKHR(swapchain, 0, image_acquired[frame_index],
                                                    VK_NULL_HANDLE, &image_index);
                LowLatency::NoteSwapchainHold(LowLatency::HoldSite::Acquire,
                                              u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                      std::chrono::steady_clock::now() - call)
                                                      .count()));
                if (result != vk::Result::eNotReady && result != vk::Result::eTimeout) {
                    break;
                }
                ++tries;
                reflex_lk.unlock();
                AcquirePollWait();
                reflex_lk.lock();
            }
            if (tries) {
                static bool noted = false;
                if (!noted) {
                    noted = true;
                    std::printf("Swapchain: an acquire waited for an image (Reflex: tried again without "
                                "the swapchain lock, %u tries)\n",
                                tries);
                    std::fflush(stdout);
                }
            }
        }
    }

    switch (result) {
    case vk::Result::eSuccess:
        break;
    case vk::Result::eErrorSurfaceLostKHR:
        surface_lost = true; // Create makes the surface again
        needs_recreation = true;
        break;
    case vk::Result::eSuboptimalKHR:
    case vk::Result::eErrorOutOfDateKHR:
    case vk::Result::eErrorUnknown:
        needs_recreation = true;
        break;
    default:
        LOG_CRITICAL(Render_Vulkan, "Swapchain acquire returned unknown result {}",
                     vk::to_string(result));
        UNREACHABLE();
        break;
    }

    return !needs_recreation;
}

bool Swapchain::Present(u64 latency_id, bool released, u64 async_up_to) {
    UpdateHdrMetadata();
    // bbport: low latency mode (vk_low_latency.h): the game's frame carries its frame id.
    const vk::PresentIdKHR present_id{
        .swapchainCount = 1,
        .pPresentIds = &latency_id,
    };
    const vk::PresentInfoKHR present_info = {
        .pNext = LowLatency::UsesPresentId() ? &present_id : nullptr,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = released && use_release ? &present_release[image_index] : &present_ready[image_index],
        .swapchainCount = 1,
        .pSwapchains = &swapchain,
        .pImageIndices = &image_index,
    };

    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };
    const auto t0 = Clock::now();
    WaitAsyncSubmits(async_up_to);
    const auto t1 = Clock::now();
    LowLatency::PresentStart(latency_id); // bbport: low latency mode (vk_low_latency.h)
    vk::Result result;
    {
        // bbport even presents: on the release queue (vk_present_release.h), its own lock.
        std::scoped_lock queue_lk{use_release ? g_release_queue_mutex : g_graphics_queue_mutex};
        const auto t2 = Clock::now();
        // the graphics family's present-only queue when there is one (the hold signals from the
        // release queue), else the release queue itself
        const vk::Queue queue = !use_release                         ? instance.GetPresentQueue()
                                : instance.GetReleasePresentQueue() ? instance.GetReleasePresentQueue()
                                                                    : instance.GetReleaseQueue();
        {
            const auto reflex_lk = LowLatency::LockSwapchain(); // Reflex uses the swapchain too
            const auto call = Clock::now();
            result = queue.presentKHR(present_info);
            if (reflex_lk.owns_lock()) {
                LowLatency::NoteSwapchainHold(
                    LowLatency::HoldSite::Present,
                    u64(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - call).count()));
            }
        }
        const auto t3 = Clock::now();
        last_async_ms = ms(t0, t1);
        last_queue_lock_ms = ms(t1, t2);
        last_present_call_ms = ms(t2, t3);
    }
    LowLatency::PresentEnd(latency_id);
    if (result == vk::Result::eErrorOutOfDateKHR || result == vk::Result::eSuboptimalKHR) {
        needs_recreation = true;
    } else if (result == vk::Result::eErrorSurfaceLostKHR) {
        // bbport (review M5): as the acquire treats it: the surface and the swapchain are made again (it ended the
        // game before).
        surface_lost = true;
        needs_recreation = true;
    } else {
        ASSERT_MSG(result == vk::Result::eSuccess, "Swapchain presentation failed: {}",
                   vk::to_string(result));
    }

    frame_index = (frame_index + 1) % image_count;

    return !needs_recreation;
}

void Swapchain::FindPresentFormat() {
    const auto [formats_result, formats] =
        instance.GetPhysicalDevice().getSurfaceFormatsKHR(surface);
    ASSERT_MSG(formats_result == vk::Result::eSuccess, "Failed to query surface formats: {}",
               vk::to_string(formats_result));

    // Check if the device supports HDR formats. Here we care of Rec.2020 PQ only as it is expected
    // game output. Other variants as e.g. linear Rec.2020 will require additional color space
    // rotation
    supports_hdr =
        std::find_if(formats.begin(), formats.end(), [](const vk::SurfaceFormatKHR& format) {
            return format == SURFACE_FORMAT_HDR;
        }) != formats.end();
    // Also make sure that user allowed us to use HDR
    supports_hdr &= EmulatorSettings.IsHdrAllowed();
    // bbport: the port's own HDR10 output (BB_HDR=1, the launcher's Display > HDR): an HDR10
    // (Rec. 2020 PQ) format, 10-bit first, chosen at start; without one the output stays SDR.
    if (BbHdr::Requested()) {
        constexpr std::array candidates{vk::Format::eA2B10G10R10UnormPack32,
                                        vk::Format::eA2R10G10B10UnormPack32,
                                        vk::Format::eR16G16B16A16Sfloat};
        const vk::SurfaceFormatKHR* found = nullptr;
        for (const vk::Format candidate : candidates) {
            for (const vk::SurfaceFormatKHR& sformat : formats) {
                if (!found && sformat.format == candidate &&
                    sformat.colorSpace == vk::ColorSpaceKHR::eHdr10St2084EXT) {
                    found = &sformat;
                }
            }
        }
        if (found) {
            hdr_format = *found;
            supports_hdr = true;
            needs_hdr = true; // the swapchain is HDR10 from its creation on
            hdr_session = true;
            std::printf("HDR: swapchain %s, %s\n", vk::to_string(hdr_format.format).c_str(),
                        vk::to_string(hdr_format.colorSpace).c_str());
            BbHdr::SetOutput(true);
        } else {
            std::string offered;
            for (const vk::SurfaceFormatKHR& sformat : formats) {
                offered += " " + vk::to_string(sformat.format) + "/" +
                           vk::to_string(sformat.colorSpace);
            }
            std::printf("HDR: the display offers no HDR10 format (turn on 'Use HDR' in Windows "
                        "display settings, or the display has no HDR): SDR output. Offered:%s\n",
                        offered.c_str());
        }
        std::fflush(stdout);
    }

    // If there is a single undefined surface format, the device doesn't care, so we'll just use
    // RGBA sRGB.
    if (formats[0].format == vk::Format::eUndefined) {
        surface_format.format = vk::Format::eR8G8B8A8Unorm;
        surface_format.colorSpace = vk::ColorSpaceKHR::eSrgbNonlinear;
        return;
    }

    // Try to find a suitable format.
    for (const vk::SurfaceFormatKHR& sformat : formats) {
        vk::Format format = sformat.format;
        if (format != vk::Format::eR8G8B8A8Unorm && format != vk::Format::eB8G8R8A8Unorm) {
            continue;
        }

        surface_format.format = format;
        surface_format.colorSpace = sformat.colorSpace;
        return;
    }

    UNREACHABLE_MSG("Unable to find required swapchain format!");
}

void Swapchain::FindPresentMode() {
    const auto [modes_result, modes] =
        instance.GetPhysicalDevice().getSurfacePresentModesKHR(surface);
    if (modes_result != vk::Result::eSuccess) {
        LOG_ERROR(Render, "Failed to query available present modes, falling back to Fifo as "
                          "guaranteed supported option.");
        present_mode = vk::PresentModeKHR::eFifo;
        // bbport: the mode it was chosen for all the same (as a mode the GPU lacks): else
        // PresentModeChanged() stayed true and every present made the swapchain again (a device
        // wait each). The next Recreate (a resize, a mode change) asks again.
        requested_present_mode = BbLive::Present().present_mode;
        present_modes_unknown = true;
        BbPerfMon::SetPresentMode("FIFO");
        return;
    }
    present_modes_unknown = false;

    // bbport: the Presentation of the launcher and the in-game menu (BbLive: BB_PRESENT_MODE at start, Mailbox when
    // it is not set or not a mode). "FIFO Relaxed" from spacepepperoni's Linux port (fd92c745); a GPU without it
    // falls back to Fifo.
    requested_present_mode = BbLive::Present().present_mode;
    present_mode = requested_present_mode == BbLive::PresentFifo          ? vk::PresentModeKHR::eFifo
                   : requested_present_mode == BbLive::PresentFifoRelaxed ? vk::PresentModeKHR::eFifoRelaxed
                   : requested_present_mode == BbLive::PresentImmediate   ? vk::PresentModeKHR::eImmediate
                                                                           : vk::PresentModeKHR::eMailbox;

    if (std::ranges::find(modes, present_mode) == modes.cend()) {
        // FIFO is guaranteed to be supported by the Vulkan spec.
        constexpr auto fallback = vk::PresentModeKHR::eFifo;
        LOG_WARNING(Render, "Requested present mode {} is not supported, falling back to {}.",
                    vk::to_string(present_mode), vk::to_string(fallback));
        present_mode = fallback;
    }
    // bbport: the performance display names the mode in use.
    BbPerfMon::SetPresentMode(present_mode == vk::PresentModeKHR::eMailbox        ? "Mailbox"
                              : present_mode == vk::PresentModeKHR::eFifoRelaxed ? "FIFO Relaxed"
                              : present_mode == vk::PresentModeKHR::eImmediate   ? "Immediate"
                                                                                 : "FIFO");
}

void Swapchain::SetSurfaceProperties() {
    const auto [capabilities_result, capabilities] =
        instance.GetPhysicalDevice().getSurfaceCapabilitiesKHR(surface);
    ASSERT_MSG(capabilities_result == vk::Result::eSuccess,
               "Failed to query surface capabilities: {}", vk::to_string(capabilities_result));

    extent = capabilities.currentExtent;
    if (capabilities.currentExtent.width == std::numeric_limits<u32>::max()) {
        extent.width = std::max(capabilities.minImageExtent.width,
                                std::min(capabilities.maxImageExtent.width, width));
        extent.height = std::max(capabilities.minImageExtent.height,
                                 std::min(capabilities.maxImageExtent.height, height));
    }

    // Select number of images in swap chain, we prefer one buffer in the background to work on
    // (bbport: two with frame generation, which presents several images per game frame).
    // bbport even presents: five more for the presents that wait for their targets (the slack:
    // up to about three frames at 144) while the next frames are drawn.
    image_count = capabilities.minImageCount +
                  (BbSettings::Get().frame_gen != BbSettings::FrameGenOff ? 2 : 1) +
                  (use_release ? 5 : LowLatency::EvenPresents() ? 1 : 0); // capped by maxImageCount
    if (capabilities.maxImageCount > 0) {
        image_count = std::min(image_count, capabilities.maxImageCount);
    }

    // Prefer identity transform if possible
    transform = vk::SurfaceTransformFlagBitsKHR::eIdentity;
    if (!(capabilities.supportedTransforms & transform)) {
        transform = capabilities.currentTransform;
    }

    // Opaque is not supported everywhere.
    composite_alpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
    if (!(capabilities.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::eOpaque)) {
        composite_alpha = vk::CompositeAlphaFlagBitsKHR::eInherit;
    }
}

void Swapchain::Destroy() {
    LowLatency::OnSwapchainDestroy();
    vk::Device device = instance.GetDevice();
    // bbport: vkDeviceWaitIdle needs every queue externally synchronized while the presenter
    // recreates the swapchain (a window resize, Alt+Enter, a display mode change); the submit
    // lock alone (moistman7's PR #156 to BilalReloaded's port) left the recording thread's
    // submissions free. Callers must hold no submit or queue lock.
    const auto wait_result = Scheduler::WaitDeviceIdle(device);
    if (wait_result != vk::Result::eSuccess) {
        LOG_WARNING(Render_Vulkan, "Failed to wait for device to become idle: {}",
                    vk::to_string(wait_result));
    }

    for (auto& image_view : images_view) {
        device.destroyImageView(image_view);
    }
    images_view.clear();

    if (swapchain) {
        device.destroySwapchainKHR(swapchain);
    }

    for (const auto& sem : image_acquired) {
        device.destroySemaphore(sem);
    }
    for (const auto& sem : present_ready) {
        device.destroySemaphore(sem);
    }
    for (const auto& sem : present_release) {
        device.destroySemaphore(sem);
    }

    image_acquired.clear();
    present_ready.clear();
    present_release.clear();
}

void Swapchain::RefreshSemaphores() {
    const vk::Device device = instance.GetDevice();
    image_acquired.resize(image_count);
    present_ready.resize(image_count);

    for (vk::Semaphore& semaphore : image_acquired) {
        auto [semaphore_result, sem] = device.createSemaphore({});
        ASSERT_MSG(semaphore_result == vk::Result::eSuccess,
                   "Failed to create image acquired semaphore: {}",
                   vk::to_string(semaphore_result));
        semaphore = sem;
    }
    for (vk::Semaphore& semaphore : present_ready) {
        auto [semaphore_result, sem] = device.createSemaphore({});
        ASSERT_MSG(semaphore_result == vk::Result::eSuccess,
                   "Failed to create present ready semaphore: {}", vk::to_string(semaphore_result));
        semaphore = sem;
    }
    if (use_release) {
        present_release.resize(image_count);
        for (vk::Semaphore& semaphore : present_release) {
            auto [semaphore_result, sem] = device.createSemaphore({});
            ASSERT_MSG(semaphore_result == vk::Result::eSuccess,
                       "Failed to create present release semaphore: {}", vk::to_string(semaphore_result));
            semaphore = sem;
        }
    }

    for (u32 i = 0; i < image_count; ++i) {
        SetObjectName(device, image_acquired[i], "Swapchain Semaphore: image_acquired {}", i);
        SetObjectName(device, present_ready[i], "Swapchain Semaphore: present_ready {}", i);
    }
}

void Swapchain::SetupImages() {
    vk::Device device = instance.GetDevice();
    auto [images_result, imgs] = device.getSwapchainImagesKHR(swapchain);
    ASSERT_MSG(images_result == vk::Result::eSuccess, "Failed to create swapchain images: {}",
               vk::to_string(images_result));
    images = std::move(imgs);
    image_count = static_cast<u32>(images.size());
    images_view.resize(image_count);
    for (u32 i = 0; i < image_count; ++i) {
        if (images_view[i]) {
            device.destroyImageView(images_view[i]);
        }
        auto [im_view_result, im_view] = device.createImageView(vk::ImageViewCreateInfo{
            .image = images[i],
            .viewType = vk::ImageViewType::e2D,
            .format = needs_hdr ? hdr_format.format : surface_format.format,
            .subresourceRange =
                {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .levelCount = 1,
                    .layerCount = 1,
                },
        });
        ASSERT_MSG(im_view_result == vk::Result::eSuccess, "Failed to create image view: {}",
                   vk::to_string(im_view_result));
        images_view[i] = im_view;
    }

    for (u32 i = 0; i < image_count; ++i) {
        SetObjectName(device, images[i], "Swapchain Image {}", i);
        SetObjectName(device, images_view[i], "Swapchain ImageView {}", i);
    }
}

} // namespace Vulkan
