// SPDX-License-Identifier: GPL-2.0-or-later
// bbport present log (BB_PRESENT_LOG=<csv file>; diagnosis, off by default): when each frame was shown on the display,
// as PresentMon's display columns on Windows, from the presentation engine's own reports (VK_EXT_present_timing,
// "first pixel out", else "first pixel visible"). Watch only: every present asks for a report and carries no target, so
// frames are presented exactly as without it (any present mode). Linux has no PresentMon; this is the pacing measure.
//
// The CSV has one row per present: its id, when the present call was made and when the image was shown (ms on the
// steady clock from the first present; "shown" 0: replaced or not shown), and the intervals PresentMon reports
// (MsBetweenPresents, MsBetweenDisplayChange). Every 5 s a summary line goes to the log: the shown intervals' mean,
// standard deviation, percentiles and the count longer than 1.5 refresh periods, and the same for the present calls.
// With Reflex (VK_NV_low_latency2 and VK_KHR_present_id), each present's report goes by Reflex's own present id.
// Stands aside where the device or the window leave no room for it.
#pragma once
#include <string>
#include <vector>
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan::PresentLog {
/// BB_PRESENT_LOG is set.
bool Requested();
/// Instance creation: the surface capability query it needs (VK_KHR_get_surface_capabilities2).
void AppendInstanceExtensions(std::vector<const char*>& extensions);
/// Before the device: adds its extensions and returns its feature structures to chain at the end (nullptr: not used).
void* PrepareDevice(vk::PhysicalDevice physical, const std::vector<std::string>& available,
                    std::vector<const char*>& extensions);
/// After the device is made.
void OnDevice(vk::Device device);
/// Swapchain creation: the flags that let its presents report (none: not used for this surface).
vk::SwapchainCreateFlagsKHR SwapchainFlags(vk::PhysicalDevice physical, vk::SurfaceKHR surface);
/// Once made (with or without those flags).
void OnSwapchain(vk::SwapchainKHR swapchain, bool flagged);
/// Before the swapchain goes.
void OnSwapchainDestroy();
/// Swapchain::Present, right before the present call: the structures to chain in front of `next` (`next` itself when
/// not logging). `reflex_id`: the present's id when Reflex's VkPresentIdKHR is chained in `next` (0: none); the
/// report then goes by that id, given to VkPresentId2KHR too. Reads the reports that came back first.
const void* PresentNext(const void* next, u64 reflex_id = 0);
/// After that present call, with its result.
void Presented(vk::Result result);
} // namespace Vulkan::PresentLog
