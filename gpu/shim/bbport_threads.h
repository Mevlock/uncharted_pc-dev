// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: helper thread sizing. Counts follow the hardware threads this process may run on
// (the affinity mask, so `taskset` can emulate a Steam Deck), and speculative helpers run as
// SCHED_IDLE: they use cores the game leaves idle and never take time from its threads.

#pragma once

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <thread>
#ifdef _WIN32
#include <bit>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>
#include <windows.h>
#else
#include <cerrno>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace BbThreads {
/// Set on the helper threads (draw preparation, preload): they are not the GPU thread.
inline thread_local bool background_thread = false;
inline bool IsBackground() {
    return background_thread;
}
#ifdef _WIN32
/// Hardware threads available to the process (its affinity mask).
inline unsigned Available() {
    DWORD_PTR process = 0, system = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &process, &system) && process) {
        return std::max(1, std::popcount(static_cast<unsigned long long>(process)));
    }
    return std::max(1u, std::thread::hardware_concurrency());
}

/// The calling thread only runs when cores are otherwise idle (lowest Windows priority).
inline void MakeBackground() {
    background_thread = true;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
}

/// bbport: hybrid CPUs (Intel 12th gen and later, Core Ultra: performance and efficiency cores).
/// Windows may move a busy thread onto an efficiency core and leave it there; a player's frame
/// rate (i5-13600K) fell from 60 to 12 after an area change until the game was restarted. The
/// CPU sets of the highest efficiency class (the performance cores), empty where every core is of
/// one class. BB_PCORES=0: none; BB_PCORES=test: the lower half of the CPU sets stand in for
/// performance cores (tests on a CPU without efficiency cores).
inline const std::vector<ULONG>& PerformanceCpuSets() {
    static const std::vector<ULONG> ids = [] {
        std::vector<ULONG> result;
        const char* env = std::getenv("BB_PCORES");
        if (env && env[0] == '0') {
            std::printf("Performance cores: off (BB_PCORES=0)\n");
            return result;
        }
        const bool test = env && std::strcmp(env, "test") == 0;
        ULONG length = 0;
        GetSystemCpuSetInformation(nullptr, 0, &length, GetCurrentProcess(), 0);
        std::vector<unsigned char> buffer(length);
        auto* info = reinterpret_cast<SYSTEM_CPU_SET_INFORMATION*>(buffer.data());
        if (!length || !GetSystemCpuSetInformation(info, length, &length, GetCurrentProcess(), 0)) {
            return result;
        }
        std::vector<std::pair<ULONG, BYTE>> sets; // id, efficiency class
        for (ULONG at = 0; at < length;) {
            const auto* entry = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buffer.data() + at);
            if (entry->Type == CpuSetInformation) {
                sets.emplace_back(entry->CpuSet.Id, entry->CpuSet.EfficiencyClass);
            }
            at += entry->Size;
        }
        BYTE lowest = 0xff, highest = 0;
        for (const auto& [id, cls] : sets) {
            lowest = std::min(lowest, cls);
            highest = std::max(highest, cls);
        }
        for (size_t i = 0; i < sets.size(); ++i) {
            if (test ? i < sets.size() / 2 : (lowest != highest && sets[i].second == highest)) {
                result.push_back(sets[i].first);
            }
        }
        if (result.empty()) {
            std::printf("Performance cores: all %zu cores are of one class, threads left to "
                        "Windows\n", sets.size());
        } else {
            std::printf("Performance cores: %zu of %zu CPU sets%s; the GPU command, draw "
                        "recording, Vulkan recording and present threads stay on them\n",
                        result.size(), sets.size(), test ? " (BB_PCORES=test)" : "");
        }
        return result;
    }();
    return ids;
}

/// bbport diagnosis (frame stats): which kind of core each render thread runs on. Each thread
/// notes its current logical processor about once a millisecond (SampleCore); the counts are
/// printed and cleared with the frame stats on hybrid CPUs (and with BB_PCORES=test).
enum CoreRole : int { CoreGpuCommand, CoreDrawRecording, CoreVulkanRecording, CorePresent, CoreRoles };
inline std::atomic<unsigned> core_samples[CoreRoles][2]{}; // [role][on a performance core]

/// Efficiency class per logical processor (group * 64 + index): 1 = performance core. Empty
/// where every core is of one class (BB_PCORES=0 does not turn this off).
inline const std::vector<unsigned char>& PerformanceProcessors() {
    static const std::vector<unsigned char> table = [] {
        std::vector<unsigned char> result;
        const char* env = std::getenv("BB_PCORES");
        const bool test = env && std::strcmp(env, "test") == 0;
        ULONG length = 0;
        GetSystemCpuSetInformation(nullptr, 0, &length, GetCurrentProcess(), 0);
        std::vector<unsigned char> buffer(length);
        if (!length || !GetSystemCpuSetInformation(
                           reinterpret_cast<SYSTEM_CPU_SET_INFORMATION*>(buffer.data()), length,
                           &length, GetCurrentProcess(), 0)) {
            return result;
        }
        struct Cpu { unsigned slot; BYTE cls; };
        std::vector<Cpu> cpus;
        BYTE lowest = 0xff, highest = 0;
        for (ULONG at = 0; at < length;) {
            const auto* e = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buffer.data() + at);
            if (e->Type == CpuSetInformation) {
                cpus.push_back({e->CpuSet.Group * 64u + e->CpuSet.LogicalProcessorIndex,
                                e->CpuSet.EfficiencyClass});
                lowest = std::min(lowest, e->CpuSet.EfficiencyClass);
                highest = std::max(highest, e->CpuSet.EfficiencyClass);
            }
            at += e->Size;
        }
        if (lowest == highest && !test) {
            return result;
        }
        for (size_t i = 0; i < cpus.size(); ++i) {
            if (cpus[i].slot >= result.size()) {
                result.resize(cpus[i].slot + 1);
            }
            result[cpus[i].slot] = test ? i < cpus.size() / 2 : cpus[i].cls == highest;
        }
        return result;
    }();
    return table;
}

inline void SampleCore(CoreRole role) {
    thread_local ULONGLONG last = 0;
    const ULONGLONG now = GetTickCount64();
    if (now == last) {
        return;
    }
    last = now;
    const auto& table = PerformanceProcessors();
    if (table.empty()) {
        return;
    }
    PROCESSOR_NUMBER number{};
    GetCurrentProcessorNumberEx(&number);
    const unsigned slot = number.Group * 64u + number.Number;
    core_samples[role][slot < table.size() && table[slot]].fetch_add(1, std::memory_order_relaxed);
}

/// The calling thread prefers the performance cores of a hybrid CPU and is never
/// power-throttled (see PerformanceCpuSets). Nothing changes on other CPUs.
inline void PreferPerformanceCores() {
    const auto& ids = PerformanceCpuSets();
    if (ids.empty()) {
        return;
    }
    SetThreadSelectedCpuSets(GetCurrentThread(), ids.data(), static_cast<ULONG>(ids.size()));
    THREAD_POWER_THROTTLING_STATE state{};
    state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = 0;
    SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &state, sizeof(state));
}

/// bbport (from the Bloodborne PC port, BB_GPU_THREAD_PRIORITY): the GPU command, draw
/// recording and Vulkan recording threads above the game's ~60 threads, so a busy CPU does not
/// preempt the thread that sets the frame rate. BB_GPU_THREAD_PRIORITY=0: normal priority.
/// On hybrid CPUs they also stay on the performance cores (PreferPerformanceCores).
inline void MakeRenderThread() {
    static const bool raise = [] {
        const char* env = std::getenv("BB_GPU_THREAD_PRIORITY");
        return !(env && env[0] == '0');
    }();
    if (raise) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    }
    PreferPerformanceCores();
}

/// The calling thread yields to the game's own threads but is not starved by them.
inline void MakeBelowNormal() {
    background_thread = true;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
}

/// Normal priority while in scope (a background helper that holds something the GPU thread may
/// wait for must not be starved by busy game threads).
struct ScopedNormalPriority {
    int previous = GetThreadPriority(GetCurrentThread());
    ScopedNormalPriority() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    }
    ~ScopedNormalPriority() {
        SetThreadPriority(GetCurrentThread(), previous);
    }
};
#else

/// Hardware threads available to the process.
inline unsigned Available() {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
        return std::max(1, CPU_COUNT(&set));
    }
    return std::max(1u, std::thread::hardware_concurrency());
}

/// Linux (2026-11-30): the helper threads' nice level. SCHED_IDLE (weight 3 against a normal thread's 1024) starved
/// them under load: with every core busy the draw preparation workers made 40,062 of 689,152 U1 pipelines (823,096 of
/// 829,440 idle), the GPU thread prepared the rest itself and waited for submissions 32% of the time instead of 11%,
/// and frames reached 394 ms. Nice 10 (weight 110) still yields to the game's threads without starving. Windows'
/// idle priority has the system's starvation boost and ScopedNormalPriority behind it.
constexpr int BackgroundNice = 10;
/// The calling thread yields to the game's threads (nice 10; it was SCHED_IDLE, see BackgroundNice).
inline void MakeBackground() {
    background_thread = true;
    setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), BackgroundNice);
}

/// Windows only (see above).
/// Linux (2026-11-30): the GPU command and Vulkan recording threads one step above the game's (nice -5; Windows:
/// THREAD_PRIORITY_ABOVE_NORMAL), BB_GPU_THREAD_PRIORITY=0: off. Needs RLIMIT_NICE >= 25 (gaming setups such as
/// CachyOS have it; without it the call fails and the threads stay at nice 0, as before). With every core busy U1's
/// GPU thread otherwise waited for submissions 39% of the time. No performance-core placement: Linux's scheduler
/// places threads on hybrid CPUs itself.
inline void MakeRenderThread() {
    static const bool raise = [] {
        const char* env = std::getenv("BB_GPU_THREAD_PRIORITY");
        return !(env && env[0] == '0');
    }();
    if (raise) {
        setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), -5);
    }
}
inline void PreferPerformanceCores() {}
enum CoreRole : int { CoreGpuCommand, CoreDrawRecording, CoreVulkanRecording, CorePresent, CoreRoles };
inline void SampleCore(CoreRole) {}

/// The calling thread yields to the game's own threads but is not starved by them.
inline void MakeBelowNormal() {
    background_thread = true;
    setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), 5);
}

/// While the GPU thread may wait for this helper (a claim it holds): back to nice 0, as Windows lifts it to normal
/// priority. Lowering the nice value needs RLIMIT_NICE >= 20 (gaming setups such as CachyOS have it; stock
/// distributions have 0): without it this does nothing and the helper stays at its nice level, which no longer starves
/// (BackgroundNice). Only threads above nice 0 are raised; the previous level comes back at the end.
struct ScopedNormalPriority {
    ScopedNormalPriority() {
        static const bool allowed = [] {
            rlimit limit{};
            return getrlimit(RLIMIT_NICE, &limit) == 0 && limit.rlim_cur >= 20;
        }();
        if (!allowed) {
            return;
        }
        errno = 0;
        const int current = getpriority(PRIO_PROCESS, static_cast<id_t>(gettid()));
        if (errno == 0 && current > 0 && setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), 0) == 0) {
            previous = current;
        }
    }
    ~ScopedNormalPriority() {
        if (previous > 0) {
            setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), previous);
        }
    }
    ScopedNormalPriority(const ScopedNormalPriority&) = delete;
    ScopedNormalPriority& operator=(const ScopedNormalPriority&) = delete;

private:
    int previous = 0;
};
#endif

} // namespace BbThreads
