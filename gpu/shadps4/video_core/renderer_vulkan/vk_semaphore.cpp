// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <iterator>
#include <limits>
#include <vector>
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

#include "common/assert.h"
#include "core/libraries/videoout/game_frame.h"
#ifdef _WIN32
// windows.h would clash with WAIT_TIMEOUT below.
extern "C" __declspec(dllimport) int __stdcall TerminateProcess(void* process, unsigned int code);
extern "C" void runtime_output_flush(void); // src/probe.c
extern "C" void runtime_crash_dump_now(void); // src/probe.c: user/crash.dmp, every thread's stack
extern "C" __declspec(dllimport) void* __stdcall GetCurrentProcess();
#endif

namespace Vulkan {

constexpr u64 WAIT_TIMEOUT = std::numeric_limits<u64>::max();
// bbport: called once by a GPU wait that has blocked for 5 seconds (the scheduler prints what
// the queue is waiting for).
void (*g_gpu_stall_report)() = nullptr;
// bbport: more context for a GPU crash (the buffer cache's address ranges).
void (*g_gpu_crash_context)() = nullptr;
// bbport (device-loss build): each fault address below 4 GiB, checked as a cut BDA address (the
// buffer cache's arenas, LOW32 lines).
void (*g_gpu_crash_address)(u64) = nullptr;
// bbport (device-loss build): the buffer cache's report at a stall (no walks of its trees: the
// game is still running).
void (*g_gpu_stall_context)() = nullptr;
void DumpScalarCopies(); // vk_shader_hle.cpp
// bbport: the draws and dispatches the GPU last reached (BB_GPU_CHECKPOINTS=1).
void (*g_gpu_checkpoint_report)() = nullptr;
extern bool g_device_fault_ext;
} // namespace Vulkan
namespace VideoCore {
void DumpBuffersNear(u64 address);
void DumpImageFrees(); // buffer.cpp
}
void BbCrashEventsPrint(); // shim/bbport_crash_events.cpp
void BbSavesCrashWhere();  // shim/bbport_saves.cpp: the checkpoint the game saved last
namespace BbGpuShaders {
void Print(); // shim/bbport_gpu_shaders.cpp: the shaders in the unfinished work
}
namespace Vulkan {

// bbport: a device-lost report is being written (DeviceLost); other threads that see the loss,
// and assertions (assert_fail_impl), wait for it instead of ending the game first.
std::atomic<bool> g_device_lost_reporting{false};
thread_local bool device_lost_reporter = false;

void WaitForDeviceLostReport() {
    if (!g_device_lost_reporting.load() || device_lost_reporter) {
        return;
    }
    // The reporter ends the game when done; 20 s at most (a report that hangs does not hang the
    // game for ever).
    for (int i = 0; i < 200; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    std::fflush(stdout);
#ifdef _WIN32
    runtime_output_flush();
#endif
}

// bbport: the GPU crashed (device lost). The driver's description of the fault is printed and
// the game ends: every later GPU wait would fail the same way (it used to wait forever).
// Also called where a submission or present reports the loss (vk_semaphore.h).
[[noreturn]] void DeviceLost(vk::Device device) {
    // Every thread with GPU work sees the loss: the first one reports and ends the game, the
    // others wait for that (their reports would interleave with it).
    if (g_device_lost_reporting.exchange(true)) {
        WaitForDeviceLostReport();
        std::_Exit(5); // (the report never finished: end without it)
    }
    device_lost_reporter = true;
    char game_frame[96];
    std::printf("GPU crash: the graphics device was lost (%s)\n",
                Libraries::VideoOut::GameFrameText(game_frame, sizeof(game_frame), true));
    BbSavesCrashWhere();
    if (g_device_fault_ext && VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceFaultInfoEXT) {
        const auto get = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceFaultInfoEXT;
        VkDeviceFaultCountsEXT counts{.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
        get(device, &counts, nullptr);
        std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
        std::vector<VkDeviceFaultVendorInfoEXT> vendor(counts.vendorInfoCount);
        counts.vendorBinarySize = 0;
        VkDeviceFaultInfoEXT info{.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT,
                                  .pAddressInfos = addresses.data(),
                                  .pVendorInfos = vendor.data()};
        get(device, &counts, &info);
        std::printf("GPU crash: %s\n", info.description);
        static constexpr const char* kinds[] = {"none", "read of an invalid address",
                                                "write to an invalid address",
                                                "execution of an invalid address",
                                                "instruction pointer (unknown)",
                                                "instruction pointer (invalid)",
                                                "instruction pointer (fault)"};
        for (const auto& a : addresses) {
            std::printf("GPU crash: %s at 0x%llx (+- 0x%llx)\n",
                        a.addressType < std::size(kinds) ? kinds[a.addressType] : "?",
                        static_cast<unsigned long long>(a.reportedAddress),
                        static_cast<unsigned long long>(a.addressPrecision));
        }
        for (const auto& a : addresses) {
            if (a.addressType >= VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT &&
                a.addressType <= VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT) {
                VideoCore::DumpBuffersNear(a.reportedAddress);
                if (g_gpu_crash_address && a.addressType != VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT &&
                    a.reportedAddress < (u64{1} << 32)) {
                    g_gpu_crash_address(a.reportedAddress);
                }
                if (AddressReportEnabled()) {
                    DumpAddressBindings(a.reportedAddress);
                }
            }
        }
        for (const auto& v : vendor) {
            std::printf("GPU crash: vendor 0x%llx/0x%llx %s\n",
                        static_cast<unsigned long long>(v.vendorFaultCode),
                        static_cast<unsigned long long>(v.vendorFaultData), v.description);
        }
    } else {
        std::printf("GPU crash: the driver gives no details (VK_EXT_device_fault unavailable)\n");
    }
    if (g_gpu_checkpoint_report) {
        g_gpu_checkpoint_report();
    }
    BbCrashEventsPrint();
    BbGpuShaders::Print();
    if (g_gpu_crash_context) {
        g_gpu_crash_context();
    }
    VideoCore::DumpImageFrees();
    DumpScalarCopies();
    if (g_gpu_stall_report) {
        g_gpu_stall_report();
    }
    std::fflush(stdout);
#ifdef _WIN32
    // The CPU side at the loss (which thread submitted or waited where): a dump like a fault's, for the
    // report zip. After the report, so a dump that fails or times out (15 s) costs nothing of it.
    runtime_crash_dump_now();
    std::fflush(stdout);
    // bbport: no DLL detach code (ExitProcess could hang in libsrt's; see runtime_quit).
    runtime_output_flush();
    TerminateProcess(GetCurrentProcess(), 5);
#endif
    std::_Exit(5);
}

Semaphore::Semaphore(const Instance& instance_) : instance{instance_} {
    const vk::StructureChain semaphore_chain = {
        vk::SemaphoreCreateInfo{},
        vk::SemaphoreTypeCreateInfo{
            .semaphoreType = vk::SemaphoreType::eTimeline,
            .initialValue = 0,
        },
    };
    auto [semaphore_result, sem] =
        instance.GetDevice().createSemaphoreUnique(semaphore_chain.get());
    ASSERT_MSG(semaphore_result == vk::Result::eSuccess, "Failed to create master semaphore: {}",
               vk::to_string(semaphore_result));
    semaphore = std::move(sem);
}

Semaphore::~Semaphore() = default;

void Semaphore::Refresh() {
    u64 this_tick{};
    u64 counter{};
    do {
        this_tick = gpu_tick.load(std::memory_order_acquire);
        auto [counter_result, cntr] = instance.GetDevice().getSemaphoreCounterValue(*semaphore);
        // bbport: a lost device ends through DeviceLost (the driver's fault report, the stall
        // report); the assertion below printed only "ErrorDeviceLost" (batch A start-up loss,
        // 2026-11-01).
        if (counter_result == vk::Result::eErrorDeviceLost) {
            DeviceLost(instance.GetDevice());
        }
        ASSERT_MSG(counter_result == vk::Result::eSuccess,
                   "Failed to get master semaphore value: {}", vk::to_string(counter_result));
        counter = cntr;
        if (counter < this_tick) {
            return;
        }
    } while (!gpu_tick.compare_exchange_weak(this_tick, counter, std::memory_order_release,
                                             std::memory_order_relaxed));
}

void Semaphore::Wait(u64 tick) {
    // No need to wait if the GPU is ahead of the tick
    if (IsFree(tick)) {
        return;
    }
    // Update the GPU tick and try again
    Refresh();
    if (IsFree(tick)) {
        return;
    }

    // If none of the above is hit, fallback to a regular wait
    const vk::SemaphoreWaitInfo wait_info = {
        .semaphoreCount = 1,
        .pSemaphores = &semaphore.get(),
        .pValues = &tick,
    };

    constexpr u64 StallReport = 5'000'000'000ull;
    bool reported = false;
    vk::Result result;
    while ((result = instance.GetDevice().waitSemaphores(
                &wait_info, reported ? WAIT_TIMEOUT : StallReport)) != vk::Result::eSuccess) {
        if (result == vk::Result::eErrorDeviceLost) {
            DeviceLost(instance.GetDevice());
        }
        if (!reported && g_gpu_stall_report) {
            char game_frame[96];
            std::printf("GPU stall: waiting 5 s for tick %llu of timeline %p (%s)\n",
                        static_cast<unsigned long long>(tick),
                        reinterpret_cast<void*>(static_cast<VkSemaphore>(Handle())),
                        Libraries::VideoOut::GameFrameText(game_frame, sizeof(game_frame), true));
            g_gpu_stall_report();
            // bbport (device-loss build): a hang that ends in a driver reset may leave no fault
            // details: the rest of the loss report is written now, once, while the CPU side is
            // still as it was. Up to 3 per process (each for a stall of 5 s or more), so a
            // harmless early stall does not use it up.
            static std::atomic<u32> stall_dumps{0};
            if (stall_dumps.fetch_add(1) < 3) {
                std::printf("GPU stall: report (as at a device loss; no fault address yet):\n");
                BbSavesCrashWhere();
                BbCrashEventsPrint();
                BbGpuShaders::Print();
                if (g_gpu_stall_context) {
                    g_gpu_stall_context();
                }
                VideoCore::DumpImageFrees();
                DumpScalarCopies();
                std::fflush(stdout);
            }
#ifndef _WIN32
            // bbport (BB_GPU_CHECKPOINTS=1): the draws the GPU last reached, on a stall too.
            // NVIDIA on Linux hangs the channel after a shader MMU fault (Xid 13, then 109)
            // without ever reporting the device lost, so DeviceLost's report never comes.
            // (Not on Windows: there a hang ends in a device lost (TDR), whose report has them,
            // and Vulkan allows reading checkpoints only from a lost device.)
            if (g_gpu_checkpoint_report) {
                g_gpu_checkpoint_report();
                std::fflush(stdout);
            }
#endif
        }
        reported = true;
    }
    Refresh();
}

} // namespace Vulkan
