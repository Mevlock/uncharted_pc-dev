// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the GPU's busy time for the performance display (vk_gpu_timer.h).

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

#include "bbport_perfmon.h"
#include "video_core/renderer_vulkan/vk_gpu_timer.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

namespace Vulkan {

namespace {
// The finished command buffers' spans of every scheduler, in nanoseconds of the device's clock.
std::mutex spans_mutex;
std::vector<std::pair<u64, u64>> spans; // [start, end)
u64 counted_until = 0;                  // the end of the time Advance has counted
u64 busy_total = 0;                     // every nanosecond counted so far (Advance)
u64 busy_taken = 0;                     // busy_total at the performance display's last TakeBusyNs

// Counts the settled spans into busy_total (spans_mutex held).
void Advance() {
    constexpr u64 SettleNs = 100'000'000;
    if (spans.empty()) {
        return;
    }
    std::ranges::sort(spans);
    // Spans that began in the newest tenth of a second stay for the next call: another scheduler's earlier
    // ones may still come.
    u64 newest = 0;
    for (const auto& [start, end] : spans) {
        newest = std::max(newest, end);
    }
    const u64 horizon = newest > SettleNs ? newest - SettleNs : 0;
    size_t used = 0;
    for (; used < spans.size() && spans[used].first < horizon; ++used) {
        const auto [start, end] = spans[used];
        if (end > counted_until) {
            busy_total += end - std::max(start, counted_until);
            counted_until = end;
        }
    }
    spans.erase(spans.begin(), spans.begin() + used);
}
} // namespace

std::atomic<bool> GpuTimer::g_dynres_timing{false};

GpuTimer::GpuTimer(const Instance& instance_) : instance{instance_} {
    const auto physical = instance.GetPhysicalDevice();
    const auto families = physical.getQueueFamilyProperties();
    const u32 family = instance.GetGraphicsQueueFamilyIndex();
    period_ns = physical.getProperties().limits.timestampPeriod;
    // 64-bit stamps only: a narrower counter wraps between two readings
    usable = period_ns > 0.0 && family < families.size() && families[family].timestampValidBits >= 64;
}

GpuTimer::~GpuTimer() {
    if (pool) {
        instance.GetDevice().destroyQueryPool(pool);
    }
}

void GpuTimer::Begin(vk::CommandBuffer cmdbuf) {
    open = -1;
    if (!usable || pending.size() >= Slots ||
        (!BbPerfMon::g_engine_timing.load(std::memory_order_relaxed) &&
         !g_dynres_timing.load(std::memory_order_relaxed))) {
        return;
    }
    if (!pool) {
        const auto [result, created] = instance.GetDevice().createQueryPool({
            .queryType = vk::QueryType::eTimestamp,
            .queryCount = Slots * 2,
        });
        if (result != vk::Result::eSuccess) {
            usable = false;
            return;
        }
        pool = created;
    }
    // The next slot not in flight: the pending ones are the last pending.size() handed out, in order.
    const u32 slot = next++ % Slots;
    cmdbuf.resetQueryPool(pool, slot * 2, 2);
    cmdbuf.writeTimestamp(vk::PipelineStageFlagBits::eTopOfPipe, pool, slot * 2);
    open = s32(slot);
}

void GpuTimer::End(vk::CommandBuffer cmdbuf, u64 tick) {
    if (open < 0) {
        return;
    }
    cmdbuf.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, pool, u32(open) * 2 + 1);
    pending.push_back({u32(open), tick});
    open = -1;
}

void GpuTimer::Collect(const Semaphore& semaphore) {
    if (pending.empty()) {
        return;
    }
    std::pair<u64, u64> done[16];
    u32 count = 0;
    while (!pending.empty() && count < std::size(done) && semaphore.IsFree(pending.front().tick)) {
        u64 stamps[2]{};
        if (instance.GetDevice().getQueryPoolResults(pool, pending.front().slot * 2, 2, sizeof(stamps), stamps,
                                                     sizeof(u64), vk::QueryResultFlagBits::e64) ==
                vk::Result::eSuccess &&
            stamps[1] > stamps[0]) {
            done[count++] = {u64(double(stamps[0]) * period_ns), u64(double(stamps[1]) * period_ns)};
        }
        pending.pop_front();
    }
    if (count) {
        std::scoped_lock lock{spans_mutex};
        spans.insert(spans.end(), done, done + count);
    }
}

double GpuTimer::TakeBusyNs() {
    std::scoped_lock lock{spans_mutex};
    Advance();
    const u64 busy = busy_total - busy_taken;
    busy_taken = busy_total;
    return double(busy);
}

u64 GpuTimer::TotalBusyNs() {
    std::scoped_lock lock{spans_mutex};
    Advance();
    return busy_total;
}

} // namespace Vulkan
