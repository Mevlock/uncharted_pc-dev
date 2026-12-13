// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the GPU's busy time for the performance display (bbport_perfmon.h, full mode only). Each scheduler stamps
// the start and the end of every command buffer it submits while BbPerfMon::g_engine_timing is set; the spans of
// all schedulers, joined (they follow each other on the queue; overlaps count once), are the time the GPU worked.
// Off: one relaxed load per command buffer. Unlike BB_GPU_BUSY (vk_scheduler.cpp, a diagnosis with per-queue marks)
// it leaves the submissions as they are (the recording thread's own submits included).

#pragma once

#include <atomic>
#include <deque>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Semaphore;

class GpuTimer {
public:
    explicit GpuTimer(const Instance& instance);
    ~GpuTimer();

    /// The thread that records into `cmdbuf`, right after its begin.
    void Begin(vk::CommandBuffer cmdbuf);
    /// The same thread, before the command buffer's end; `tick`: the scheduler's value its submission signals.
    void End(vk::CommandBuffer cmdbuf, u64 tick);
    /// After a submission: reads the stamps of the command buffers the GPU has finished (`semaphore`: the
    /// scheduler's, refreshed).
    void Collect(const Semaphore& semaphore);

    /// The performance display, every half second: the nanoseconds the GPU was busy since the last call, as far
    /// as the stamps are in (the newest tenth of a second waits for the next call: schedulers report at their
    /// own submissions). 0: nothing timed.
    static double TakeBusyNs();
    /// Dynamic resolution (vk_dynres.h): every nanosecond the GPU was busy so far, as far as the stamps are in
    /// (the same lag as TakeBusyNs; the two do not disturb each other).
    static u64 TotalBusyNs();
    /// Set by dynamic resolution: the command buffers are timed also without the performance display.
    static std::atomic<bool> g_dynres_timing;

private:
    static constexpr u32 Slots = 512; ///< command buffers in flight at most (more: not timed)

    const Instance& instance;
    bool usable = false;
    double period_ns = 1.0;
    vk::QueryPool pool{};
    u32 next = 0;
    s32 open = -1; ///< the slot of the command buffer being recorded
    struct Pending {
        u32 slot;
        u64 tick;
    };
    std::deque<Pending> pending;
};

} // namespace Vulkan
