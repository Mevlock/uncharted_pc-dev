// SPDX-License-Identifier: GPL-2.0-or-later
// bbport present log: see vk_present_log.h. The extension calls follow vk_present_timing.cpp of
// feature/present-timing (b2e90d22), without its targets.

#include "video_core/renderer_vulkan/vk_present_log.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "video_core/renderer_vulkan/vk_low_latency.h"

namespace Vulkan::PresentLog {

#ifdef VK_EXT_present_timing

namespace {

constexpr u32 QueueSize = 64;
constexpr u32 Ring = 256; ///< the presents whose reports are outstanding (by id)

#ifdef _WIN32
constexpr VkTimeDomainKHR HostDomain = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR;
#else
constexpr VkTimeDomainKHR HostDomain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
#endif

bool device_on = false;
std::FILE* csv = nullptr;
VkPhysicalDevicePresentId2FeaturesKHR id2_features{
    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR};
VkPhysicalDevicePresentTimingFeaturesEXT timing_features{
    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT};

VkDevice device = VK_NULL_HANDLE;
PFN_vkSetSwapchainPresentTimingQueueSizeEXT set_queue_size = nullptr;
PFN_vkGetSwapchainTimingPropertiesEXT get_timing_properties = nullptr;
PFN_vkGetSwapchainTimeDomainPropertiesEXT get_time_domains = nullptr;
PFN_vkGetPastPresentationTimingEXT get_past_timing = nullptr;

// The current swapchain (presenter thread).
VkSwapchainKHR chain = VK_NULL_HANDLE;
bool active = false;
VkPresentStageFlagsEXT stage = 0;
const char* stage_name = "";
VkTimeDomainKHR domain = VK_TIME_DOMAIN_DEVICE_KHR;
u64 domain_id = 0;
u64 domains_counter = 0, properties_counter = ~u64{0};
double refresh_ms = 0.0;
u64 next_id = 0;
u32 outstanding = 0;
struct Pending {
    u64 id = 0;
    s64 call_ns = 0;        ///< steady clock at the present call
    double between_ms = 0;  ///< since the previous present call (0: the first)
};
std::array<Pending, Ring> pending{};

s64 SteadyNs() {
    return std::chrono::steady_clock::now().time_since_epoch().count();
}
s64 start_ns = 0;          ///< the first present (the CSV's zero)
s64 last_call_ns = 0;      ///< the previous present call
u64 first_shown_raw = 0;   ///< a domain that is not the host's: times relative to the first shown
s64 last_shown_ns = 0;     ///< the previous shown image (CSV time base)
u64 last_shown_id = 0;

/// A reported time on the CSV's base (ms from start_ns where the domain is the host's steady clock, else from the
/// first shown image: intervals are right either way).
double ShownMs(VkTimeDomainKHR d, u64 time) {
    if (d == HostDomain) {
#ifdef _WIN32
        return 0.0; // (Windows has PresentMon; the host domain's units are not worked out here)
#else
        return double(s64(time) - start_ns) / 1e6;
#endif
    }
    if (first_shown_raw == 0) {
        first_shown_raw = time;
    }
    return double(s64(time - first_shown_raw)) / 1e6;
}

// The 5 s summary.
struct Window {
    s64 since = 0;
    std::vector<float> shown_ms, call_ms;
    u32 presents = 0, not_shown = 0;
} window;

struct Spread {
    double mean = 0, sd = 0, p50 = 0, p95 = 0, p99 = 0, max = 0;
};
Spread SpreadOf(std::vector<float>& v) {
    Spread s;
    if (v.empty()) {
        return s;
    }
    double sum = 0;
    for (const float x : v) {
        sum += x;
    }
    s.mean = sum / double(v.size());
    double sq = 0;
    for (const float x : v) {
        sq += (x - s.mean) * (x - s.mean);
    }
    s.sd = std::sqrt(sq / double(v.size()));
    std::sort(v.begin(), v.end());
    const auto at = [&](double q) { return double(v[std::min<size_t>(v.size() - 1, size_t(q * double(v.size())))]); };
    s.p50 = at(0.50);
    s.p95 = at(0.95);
    s.p99 = at(0.99);
    s.max = v.back();
    return s;
}

void Summary(s64 now) {
    if (window.since == 0) {
        window.since = now;
        return;
    }
    if (now - window.since < 5'000'000'000) {
        return;
    }
    const double seconds = double(now - window.since) / 1e9;
    // the refresh period: as reported, else the shortest interval between shown images (a fixed refresh rate shows
    // whole periods only; NVIDIA on KDE Wayland reports 0)
    double period = refresh_ms;
    if (period <= 0) {
        for (const float x : window.shown_ms) {
            if (x > 1.0f && (period <= 0 || x < period)) {
                period = x;
            }
        }
    }
    u32 long_shown = 0;
    for (const float x : window.shown_ms) {
        long_shown += period > 0 && x > 1.5 * period;
    }
    const u32 shown = u32(window.shown_ms.size());
    const Spread d = SpreadOf(window.shown_ms), c = SpreadOf(window.call_ms);
    std::printf("Present log, %.1f s: %u presents, %u shown, %u not shown (replaced) | shown every ms: mean %.3f sd %.3f "
                "p50 %.3f p95 %.3f p99 %.3f max %.3f, %u over 1.5 refresh periods (%.3f ms%s) | present calls every ms: "
                "mean %.3f sd %.3f p99 %.3f max %.3f\n",
                seconds, window.presents, shown, window.not_shown, d.mean, d.sd, d.p50, d.p95, d.p99, d.max, long_shown,
                period, refresh_ms > 0 ? "" : ", the shortest interval", c.mean, c.sd, c.p99, c.max);
    std::fflush(stdout);
    if (csv) {
        std::fflush(csv);
    }
    window = {};
    window.since = now;
}

void TimingProperties() {
    VkSwapchainTimingPropertiesEXT props{.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_TIMING_PROPERTIES_EXT};
    u64 counter = 0;
    if (get_timing_properties(device, chain, &props, &counter) != VK_SUCCESS) {
        return; // not known before a present or two
    }
    properties_counter = counter;
    refresh_ms = double(props.refreshDuration) / 1e6;
    std::printf("Present log: the display refreshes every %.3f ms%s\n", refresh_ms,
                props.refreshInterval == UINT64_MAX ? " at least (variable refresh rate)"
                : props.refreshInterval == 0       ? " (variable refresh rate not known)"
                                                   : " (fixed refresh rate)");
    std::fflush(stdout);
}

/// Any time domain will do for intervals; the host's (the steady clock on Linux) also places them against the calls.
bool PickDomain() {
    VkSwapchainTimeDomainPropertiesEXT props{.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_TIME_DOMAIN_PROPERTIES_EXT};
    if (get_time_domains(device, chain, &props, nullptr) < 0 || props.timeDomainCount == 0) {
        return false;
    }
    std::array<VkTimeDomainKHR, 16> domains{};
    std::array<u64, 16> ids{};
    props.timeDomainCount = std::min<u32>(props.timeDomainCount, 16);
    props.pTimeDomains = domains.data();
    props.pTimeDomainIds = ids.data();
    if (get_time_domains(device, chain, &props, &domains_counter) < 0 || props.timeDomainCount == 0) {
        return false;
    }
    domain = domains[0];
    domain_id = ids[0];
    for (u32 i = 0; i < props.timeDomainCount; ++i) {
        if (domains[i] == HostDomain) {
            domain = domains[i];
            domain_id = ids[i];
            break;
        }
    }
    first_shown_raw = 0;
    return true;
}

void Drain() {
    std::array<VkPresentStageTimeEXT, QueueSize> stage_times{};
    std::array<VkPastPresentationTimingEXT, QueueSize> timings{};
    for (int round = 0; round < 4; ++round) {
        for (u32 i = 0; i < QueueSize; ++i) {
            timings[i] = {.sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_EXT,
                          .presentStageCount = 1,
                          .pPresentStages = &stage_times[i]};
            stage_times[i] = {};
        }
        VkPastPresentationTimingPropertiesEXT props{.sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_PROPERTIES_EXT,
                                                    .presentationTimingCount = QueueSize,
                                                    .pPresentationTimings = timings.data()};
        const VkPastPresentationTimingInfoEXT info{.sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_INFO_EXT,
                                                   .swapchain = chain};
        const VkResult result = get_past_timing(device, &info, &props);
        if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
            return;
        }
        if (props.timingPropertiesCounter != properties_counter) {
            TimingProperties();
        }
        if (props.timeDomainsCounter != domains_counter && !PickDomain()) {
            active = false;
            std::printf("Present log: the swapchain's time domains went away: off\n");
            return;
        }
        const u32 n = std::min<u32>(props.presentationTimingCount, QueueSize);
        for (u32 i = 0; i < n; ++i) {
            const VkPastPresentationTimingEXT& t = timings[i];
            if (!t.reportComplete) {
                continue;
            }
            outstanding -= outstanding > 0;
            u64 time = 0;
            for (u32 s = 0; s < std::min<u32>(t.presentStageCount, 1); ++s) {
                if (t.pPresentStages[s].stage & stage) {
                    time = t.pPresentStages[s].time;
                }
            }
            const Pending& p = pending[t.presentId % Ring];
            const bool ours = p.id == t.presentId;
            const double call_ms = ours ? double(p.call_ns - start_ns) / 1e6 : 0.0;
            const double presents_ms = ours ? p.between_ms : 0.0;
            if (time == 0) {
                ++window.not_shown;
                if (csv) {
                    std::fprintf(csv, "%llu,%.4f,0,%.4f,\n", static_cast<unsigned long long>(t.presentId), call_ms,
                                 presents_ms);
                }
                continue;
            }
            const double shown_ms = ShownMs(t.timeDomain, time);
            const s64 shown_ns = s64(shown_ms * 1e6);
            double between = 0.0;
            if (last_shown_id != 0 && t.presentId > last_shown_id) {
                between = double(shown_ns - last_shown_ns) / 1e6;
                window.shown_ms.push_back(float(between));
            }
            if (t.presentId > last_shown_id) {
                last_shown_id = t.presentId;
                last_shown_ns = shown_ns;
            }
            if (csv) {
                std::fprintf(csv, "%llu,%.4f,%.4f,%.4f,%.4f\n", static_cast<unsigned long long>(t.presentId), call_ms,
                             shown_ms, presents_ms, between);
            }
        }
        if (result != VK_INCOMPLETE) {
            return;
        }
    }
}

u64 present_id_value = 0;
VkPresentTimingInfoEXT timing_info{.sType = VK_STRUCTURE_TYPE_PRESENT_TIMING_INFO_EXT};
VkPresentTimingsInfoEXT timings_info{.sType = VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT};
VkPresentId2KHR id2_info{.sType = VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR};

} // namespace

bool Requested() {
    static const bool on = [] {
        const char* path = std::getenv("BB_PRESENT_LOG");
        return path && path[0];
    }();
    return on;
}

void AppendInstanceExtensions(std::vector<const char*>& extensions) {
    if (!Requested()) {
        return;
    }
    const std::string_view wanted = VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME;
    if (std::any_of(extensions.begin(), extensions.end(), [&](const char* e) { return wanted == e; })) {
        return;
    }
    const auto [result, available] = vk::enumerateInstanceExtensionProperties();
    if (result == vk::Result::eSuccess &&
        std::any_of(available.begin(), available.end(),
                    [&](const vk::ExtensionProperties& e) { return wanted == e.extensionName.data(); })) {
        extensions.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    }
}

void* PrepareDevice(vk::PhysicalDevice physical, const std::vector<std::string>& available,
                    std::vector<const char*>& extensions) {
    if (!Requested()) {
        return nullptr;
    }
    const auto has = [&](const char* name) {
        return std::find(available.begin(), available.end(), name) != available.end();
    };
    if (!has(VK_EXT_PRESENT_TIMING_EXTENSION_NAME) || !has(VK_KHR_PRESENT_ID_2_EXTENSION_NAME) ||
        !VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceSurfaceCapabilities2KHR) {
        std::printf("Present log: off (the driver or loader lacks VK_EXT_present_timing, VK_KHR_present_id2 or "
                    "VK_KHR_get_surface_capabilities2)\n");
        return nullptr;
    }
    VkPhysicalDevicePresentTimingFeaturesEXT timing_query{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT};
    VkPhysicalDevicePresentId2FeaturesKHR id2_query{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR,
                                                    .pNext = &timing_query};
    VkPhysicalDeviceFeatures2 features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &id2_query};
    VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceFeatures2(physical, &features);
    if (!id2_query.presentId2 || !timing_query.presentTiming) {
        std::printf("Present log: off (the device lacks presentId2 or presentTiming)\n");
        return nullptr;
    }
    extensions.push_back(VK_KHR_PRESENT_ID_2_EXTENSION_NAME);
    extensions.push_back(VK_EXT_PRESENT_TIMING_EXTENSION_NAME);
    id2_features.presentId2 = VK_TRUE;
    timing_features.presentTiming = VK_TRUE;
    id2_features.pNext = &timing_features;
    timing_features.pNext = nullptr;
    device_on = true;
    return &id2_features;
}

void OnDevice(vk::Device dev) {
    if (!device_on) {
        return;
    }
    device = dev;
    const auto load = [&](const char* name) { return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr(device, name); };
    set_queue_size = reinterpret_cast<PFN_vkSetSwapchainPresentTimingQueueSizeEXT>(
        load("vkSetSwapchainPresentTimingQueueSizeEXT"));
    get_timing_properties =
        reinterpret_cast<PFN_vkGetSwapchainTimingPropertiesEXT>(load("vkGetSwapchainTimingPropertiesEXT"));
    get_time_domains =
        reinterpret_cast<PFN_vkGetSwapchainTimeDomainPropertiesEXT>(load("vkGetSwapchainTimeDomainPropertiesEXT"));
    get_past_timing = reinterpret_cast<PFN_vkGetPastPresentationTimingEXT>(load("vkGetPastPresentationTimingEXT"));
    if (!set_queue_size || !get_timing_properties || !get_time_domains || !get_past_timing) {
        std::printf("Present log: off (present timing's functions are missing)\n");
        device_on = false;
        return;
    }
    csv = std::fopen(std::getenv("BB_PRESENT_LOG"), "w");
    if (!csv) {
        std::printf("Present log: off (%s cannot be written)\n", std::getenv("BB_PRESENT_LOG"));
        device_on = false;
        return;
    }
    std::fprintf(csv, "PresentId,PresentCallMs,ShownMs,MsBetweenPresents,MsBetweenDisplayChange\n");
}

vk::SwapchainCreateFlagsKHR SwapchainFlags(vk::PhysicalDevice physical, vk::SurfaceKHR surface) {
    if (!device_on || LowLatency::UsesPresentId()) {
        if (device_on) {
            std::printf("Present log: off for this swapchain (Reflex's present ids are in use)\n");
        }
        return {};
    }
    VkPresentTimingSurfaceCapabilitiesEXT timing{.sType = VK_STRUCTURE_TYPE_PRESENT_TIMING_SURFACE_CAPABILITIES_EXT};
    VkSurfaceCapabilitiesPresentId2KHR id2{.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR,
                                           .pNext = &timing};
    VkSurfaceCapabilities2KHR caps{.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR, .pNext = &id2};
    const VkPhysicalDeviceSurfaceInfo2KHR info{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR,
                                               .surface = static_cast<VkSurfaceKHR>(surface)};
    if (VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceSurfaceCapabilities2KHR(static_cast<VkPhysicalDevice>(physical),
                                                                              &info, &caps) != VK_SUCCESS ||
        !id2.presentId2Supported || !timing.presentTimingSupported) {
        std::printf("Present log: off for this swapchain (the window's surface has no present timing: id2 %u, "
                    "timing %u)\n",
                    id2.presentId2Supported, timing.presentTimingSupported);
        return {};
    }
    if (timing.presentStageQueries & VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT) {
        stage = VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT;
        stage_name = "first pixel out";
    } else if (timing.presentStageQueries & VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT) {
        stage = VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT;
        stage_name = "first pixel visible";
    } else {
        std::printf("Present log: off for this swapchain (no report of when an image is shown; stages %u)\n",
                    timing.presentStageQueries);
        return {};
    }
    return vk::SwapchainCreateFlagsKHR(VK_SWAPCHAIN_CREATE_PRESENT_TIMING_BIT_EXT |
                                       VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR);
}

void OnSwapchain(vk::SwapchainKHR swapchain, bool flagged) {
    active = false;
    if (!device_on || !flagged) {
        return;
    }
    chain = static_cast<VkSwapchainKHR>(swapchain);
    next_id = 0;
    outstanding = 0;
    pending = {};
    properties_counter = ~u64{0};
    last_shown_id = 0;
    window = {};
    if (set_queue_size(device, chain, QueueSize) != VK_SUCCESS || !PickDomain()) {
        std::printf("Present log: off for this swapchain (no report queue or time domain)\n");
        chain = VK_NULL_HANDLE;
        return;
    }
    active = true;
    std::printf("Present log: on (%s), reports of the %s in the %s time domain, to %s\n",
                "VK_EXT_present_timing, watch only", stage_name,
                domain == HostDomain ? "host clock's" : "swapchain's own", std::getenv("BB_PRESENT_LOG"));
    std::fflush(stdout);
}

void OnSwapchainDestroy() {
    active = false;
    chain = VK_NULL_HANDLE;
    if (csv) {
        std::fflush(csv);
    }
}

const void* PresentNext(const void* next) {
    if (!active) {
        return next;
    }
    Drain();
    if (!active) {
        return next;
    }
    const s64 now = SteadyNs();
    if (start_ns == 0) {
        start_ns = now;
    }
    Summary(now);
    ++window.presents;
    const double between_calls = last_call_ns != 0 ? double(now - last_call_ns) / 1e6 : 0.0;
    if (last_call_ns != 0) {
        window.call_ms.push_back(float(between_calls));
    }
    last_call_ns = now;
    present_id_value = ++next_id;
    const bool report = outstanding + 2 < QueueSize;
    timing_info.flags = 0;
    timing_info.targetTime = 0; // no target: shown as without the log
    timing_info.timeDomainId = domain_id;
    timing_info.presentStageQueries = report ? stage : 0;
    timing_info.targetTimeDomainPresentStage = stage;
    timings_info.pNext = next;
    timings_info.swapchainCount = 1;
    timings_info.pTimingInfos = &timing_info;
    id2_info.pNext = &timings_info;
    id2_info.swapchainCount = 1;
    id2_info.pPresentIds = &present_id_value;
    if (report) {
        ++outstanding;
        pending[present_id_value % Ring] = {.id = present_id_value, .call_ns = now, .between_ms = between_calls};
    }
    return &id2_info;
}

void Presented(vk::Result result) {
    if (!active) {
        return;
    }
    if (result != vk::Result::eSuccess && result != vk::Result::eSuboptimalKHR &&
        timing_info.presentStageQueries != 0) {
        outstanding -= outstanding > 0;
        pending[present_id_value % Ring] = {};
    }
}

#else // headers without VK_EXT_present_timing

bool Requested() {
    return false;
}
void AppendInstanceExtensions(std::vector<const char*>&) {}
void* PrepareDevice(vk::PhysicalDevice, const std::vector<std::string>&, std::vector<const char*>&) {
    return nullptr;
}
void OnDevice(vk::Device) {}
vk::SwapchainCreateFlagsKHR SwapchainFlags(vk::PhysicalDevice, vk::SurfaceKHR) {
    return {};
}
void OnSwapchain(vk::SwapchainKHR, bool) {}
void OnSwapchainDestroy() {}
const void* PresentNext(const void* next) {
    return next;
}
void Presented(vk::Result) {}

#endif

} // namespace Vulkan::PresentLog
