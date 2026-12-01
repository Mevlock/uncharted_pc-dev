// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// bbport: the performance display's numbers (bbport_perfmon.h). The frame times come from the presenter (only while
// the display is on); the engine's timings from counters the engine keeps anyway or only while the panel's Engine
// part is shown; the machine's numbers are sampled twice a second on a thread of their own (some calls take
// milliseconds), which runs only while the panel shows one of them and asks only for those. Temperature, power and
// clock come from the GPU vendor's driver library, loaded at run time from the
// system folder: NVML on NVIDIA, ADL's PM log on AMD; load and video memory from Windows' own counters (PDH: every
// vendor, Intel included). None of them is required and none needs administrator rights: what a machine does not
// give stays negative (the display shows a dash).
//
// Adapted from the Tears of the Kingdom PC recompilation's runtime/perfmon.c and runtime/platform/win32.c (the
// machine load section): the frame ring and its one-second summary, the lows' histogram, the NVML and ADL calls,
// the PDH queries and the sampler loop. That file is itself adapted from SavageWindRecomp's runtime/perfmon.c
// (https://github.com/Revivedx/SavageWindRecomp @ 575ad88e02f9a89a9a885d90039d48af33c982f4). Both are MIT:
//
//   Copyright (c) 2026 Valiantsin Dzerakh
//   Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors
//   Copyright (c) 2026 Peiikai
//
// The ADL declarations (AdapterInfo, ADLSingleSensorData, ADLPMLogDataOutput, the ADL_PMLOG_* sensor numbers and
// the ADL2_* signatures) are copied from AMD's display-library include/adl_structures.h, adl_defines.h and adl_sdk.h
// (https://github.com/GPUOpen-LibrariesAndSDKs/display-library @ 84c881cb2136f04287eb3af12de00a9e2867aa9e, MIT):
//
//   Copyright (c) 2016 - 2022 Advanced Micro Devices, Inc.
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
//   documentation files (the "Software"), to deal in the Software without restriction, including without limitation
//   the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
//   and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all copies or substantial portions
//   of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED
//   TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
//   THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
//   CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
//   DEALINGS IN THE SOFTWARE.

#include "bbport_perfmon.h"
#include "bbport_benchmark.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iterator>
#include <mutex>
#include <thread>
#include <utility>
#include <cpuid.h>
#include <x86intrin.h>
#ifdef _WIN32
#include <cwchar>
#include <cwctype>
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#include <filesystem>
#include <fstream>
#include <string>
#endif

#include "bbport_settings.h"
#include "common/thread.h"
#include "video_core/renderer_vulkan/vk_gpu_timer.h"
#include "video_core/renderer_vulkan/vk_vram.h"

namespace Vulkan {
extern std::atomic<u32> g_bb_compiles_total, g_bb_worker_compiles_total; // vk_pipeline_cache.cpp
extern std::atomic<u64> g_bb_compile_ns_total;
} // namespace Vulkan

namespace BbPerfMon {

namespace {

s64 NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// ---- the frames (the present thread only) -------------------------------------------------------------------------
constexpr int RingFrames = 512; // a second of frames up to 512 fps
float ring_ms[RingFrames];
s64 ring_at[RingFrames]; // when each frame was shown
int ring_count = 0, ring_next = 0;
s64 last_frame_ns = 0;

// The lows: a histogram of the frame times (0.25 ms bins) over the last LowSlices seconds, one slice per second, so
// the oldest second drops out whole. Per frame: one increment. The percentiles are read twice a second.
constexpr int LowBins = 1024, LowSlices = 10;
u16 low_hist[LowSlices][LowBins];
int low_slice = 0;
s64 low_slice_ns = 0;

Config config;            // the settings Present() last took
Stats stats{};            // the frame and engine numbers; the machine's are copied in from `machine`
s64 numbers_ns = 0;       // when the frame numbers were last made (twice a second: readable)
u64 numbers_presents = 0; // the presents counted then

// The engine's counters at the start of the half-second window.
struct Window {
    s64 start_ns = 0;
    u64 tsc = 0, frames = 0;
    u64 compile_ns = 0, limiter_ns = 0, stage_a = 0, stage_b = 0;
} window;
u64 frames_total = 0, presents_total = 0;

std::atomic<const std::atomic<u64>*> stage_a_wait{nullptr}, stage_b_busy{nullptr};
std::atomic<const char*> present_mode{nullptr};
std::atomic<u32> output_width{0}, output_height{0}, screen_width{0}, screen_height{0};

// Compiles in play: the totals when the shader preparation finished, and the GPU-thread total over the last ten
// seconds (one entry per half second).
std::atomic<u32> play_compiles{0}, play_workers{0};
std::atomic<u64> play_compile_ns{0};
std::deque<std::pair<s64, u32>> compile_history;
u32 compiles_seen = 0;
s64 compile_new_ns = 0;

void FrameNumbers(s64 now) {
    double sum = 0.0, slowest = 0.0;
    int n = 0;
    for (int i = 0; i < ring_count; ++i) {
        const int k = (ring_next - 1 - i + RingFrames) % RingFrames;
        if (now - ring_at[k] > 1'000'000'000) {
            break; // the last second
        }
        sum += ring_ms[k];
        slowest = std::max<double>(slowest, ring_ms[k]);
        ++n;
    }
    stats.fps = n && sum > 0.0 ? float(n * 1000.0 / sum) : 0.0f;
    stats.frame_ms_avg = n ? float(sum / n) : 0.0f;
    stats.frame_ms_max = float(slowest);
}

/// The frame rate of the slowest 1% and 0.1% of the frames in the window (the bin's upper edge); -1 when the window
/// holds too few frames.
void LowNumbers() {
    u32 total = 0;
    for (int k = 0; k < LowSlices; ++k) {
        for (int b = 0; b < LowBins; ++b) {
            total += low_hist[k][b];
        }
    }
    stats.low1_fps = stats.low01_fps = -1.0f;
    if (total < 100) {
        return;
    }
    const u32 cut1 = (total + 99) / 100, cut01 = (total + 999) / 1000;
    u32 slower = 0;
    for (int b = LowBins - 1; b >= 0 && stats.low1_fps < 0.0f; --b) {
        for (int k = 0; k < LowSlices; ++k) {
            slower += low_hist[k][b];
        }
        const float fps = 1000.0f / (float(b + 1) * 0.25f);
        if (stats.low01_fps < 0.0f && slower >= cut01) {
            stats.low01_fps = fps;
        }
        if (slower >= cut1) {
            stats.low1_fps = fps;
        }
    }
}

void EngineClear() {
    stats.gpu_ms = stats.gpu_busy_pct = stats.compile_ms = stats.limiter_ms = -1.0f;
    stats.stage_a_wait_pct = stats.stage_b_busy_pct = -1.0f;
}

/// Every half second: the window's sums as per-frame averages and shares of the time, and a new window.
void EngineNumbers(s64 now) {
    if (now - window.start_ns < 500'000'000) {
        return;
    }
    Window next;
    next.start_ns = now;
    next.tsc = __rdtsc();
    next.frames = frames_total;
    next.compile_ns = Vulkan::g_bb_compile_ns_total.load(std::memory_order_relaxed);
    next.limiter_ns = g_frame_start_wait_ns.load(std::memory_order_relaxed);
    const auto* stage_a = stage_a_wait.load(std::memory_order_acquire);
    const auto* stage_b = stage_b_busy.load(std::memory_order_acquire);
    next.stage_a = stage_a ? stage_a->load(std::memory_order_relaxed) : 0;
    next.stage_b = stage_b ? stage_b->load(std::memory_order_relaxed) : 0;
    const double gpu_busy_ns = Vulkan::GpuTimer::TakeBusyNs(); // also when the window is not used: starts anew
    if (window.start_ns) {
        const double span_ns = double(now - window.start_ns);
        const double cycles = double(next.tsc - window.tsc);
        const double frames = double(next.frames - window.frames);
        if (frames > 0.0) {
            // no GPU time over a window of frames: no timestamps on this device
            stats.gpu_ms = gpu_busy_ns > 0.0 ? float(gpu_busy_ns / 1e6 / frames) : -1.0f;
            stats.compile_ms = float(double(next.compile_ns - window.compile_ns) / 1e6 / frames);
            stats.limiter_ms = float(double(next.limiter_ns - window.limiter_ns) / 1e6 / frames);
        }
        stats.gpu_busy_pct = gpu_busy_ns > 0.0 ? float(std::min(100.0, 100.0 * gpu_busy_ns / span_ns)) : -1.0f;
        if (stage_a && stage_b && cycles > 0.0) {
            stats.stage_a_wait_pct = float(std::min(100.0, 100.0 * double(next.stage_a - window.stage_a) / cycles));
            stats.stage_b_busy_pct = float(std::min(100.0, 100.0 * double(next.stage_b - window.stage_b) / cycles));
        }
    }
    window = next;

    const u32 total = Vulkan::g_bb_compiles_total.load(std::memory_order_relaxed);
    if (total != compiles_seen) {
        compiles_seen = total;
        compile_new_ns = now;
    }
    compile_history.emplace_back(now, total);
    while (compile_history.size() > 1 && now - compile_history.front().first > 10'000'000'000) {
        compile_history.pop_front();
    }
    const u32 base = play_compiles.load(std::memory_order_relaxed);
    stats.compiles_play = total - base;
    stats.compiles_10s = total - std::max(compile_history.front().second, base);
    stats.compiles_workers = Vulkan::g_bb_worker_compiles_total.load(std::memory_order_relaxed) -
                             play_workers.load(std::memory_order_relaxed);
    stats.compiles_play_ms =
        float(double(next.compile_ns - play_compile_ns.load(std::memory_order_relaxed)) / 1e6);
    stats.compile_fresh = stats.compiles_play && now - compile_new_ns < 2'000'000'000;
}

// ---- the machine (the sampler thread) -------------------------------------------------------------------------------
struct Machine {
    float cpu_total_pct, cpu_game_pct, cpu_temp_c;
    float ram_used_mb, ram_total_mb, ram_game_mb;
    float gpu_pct, gpu_temp_c, gpu_power_w, gpu_clock_mhz, vram_used_mb, vram_total_mb, vram_game_mb;
    float tex_evicted_s, tex_remade_s, tex_stalls_s; ///< feature/low-vram (Stats)
    bool vram_simulated;

    void Clear() {
        cpu_total_pct = cpu_game_pct = cpu_temp_c = -1.0f;
        ram_used_mb = ram_total_mb = ram_game_mb = -1.0f;
        gpu_pct = gpu_temp_c = gpu_power_w = gpu_clock_mhz = vram_used_mb = vram_total_mb = vram_game_mb = -1.0f;
        tex_evicted_s = tex_remade_s = tex_stalls_s = -1.0f;
        vram_simulated = false;
    }
};

std::mutex machine_mutex; // `machine`, `sampler_*` and `gpu`
Machine machine{};
u32 sampler_needs = 0; // the Need bits the sampler measures; 0: it ends
bool sampler_alive = false;
std::condition_variable sampler_wake;

struct Gpu {
    vk::PhysicalDevice device{};
    bool memory_budget = false;
    char name[96] = "";
    u32 vendor = 0;
    bool has_luid = false;
    u8 luid[8]{};
} gpu;

void CpuName(char* out, size_t size) {
    out[0] = 0;
    unsigned r[12];
    if (__get_cpuid_max(0x80000000, nullptr) < 0x80000004) {
        return;
    }
    for (unsigned i = 0; i < 3; ++i) {
        __get_cpuid(0x80000002 + i, &r[i * 4], &r[i * 4 + 1], &r[i * 4 + 2], &r[i * 4 + 3]);
    }
    char brand[49];
    std::memcpy(brand, r, 48);
    brand[48] = 0;
    const char* p = brand;
    while (*p == ' ') {
        ++p;
    }
    std::snprintf(out, size, "%s", p);
    for (char* end = out + std::strlen(out); end > out && end[-1] == ' '; --end) {
        end[-1] = 0;
    }
}

/// A driver or system library by name, from the system folder only (never from the game's folder).
void* OpenSystemLibrary(const char* name) {
#ifdef _WIN32
    return LoadLibraryExA(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
#else
    return dlopen(name, RTLD_NOW | RTLD_LOCAL);
#endif
}
template <typename T>
T Symbol(void* library, const char* name) {
#ifdef _WIN32
    return reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name)));
#else
    return reinterpret_cast<T>(dlsym(library, name));
#endif
}

bool NamesMatch(const char* a, const char* b) {
    return a[0] && b[0] && (std::strstr(a, b) || std::strstr(b, a));
}

// ---- NVML (NVIDIA): loaded once on the sampler thread, kept for the process
struct NvmlUtil {
    unsigned gpu, memory;
};
struct NvmlMem {
    unsigned long long total, free, used;
};
struct {
    bool tried = false, ok = false;
    void* device = nullptr;
    int (*util)(void*, NvmlUtil*) = nullptr;
    int (*temp)(void*, int, unsigned*) = nullptr;
    int (*mem)(void*, NvmlMem*) = nullptr;
    int (*power)(void*, unsigned*) = nullptr;
    int (*clock)(void*, int, unsigned*) = nullptr;
} nvml;

void NvmlOpen(const char* gpu_name) {
    nvml.tried = true;
#ifdef _WIN32
    void* library = OpenSystemLibrary("nvml.dll");
#else
    void* library = OpenSystemLibrary("libnvidia-ml.so.1");
#endif
    if (!library) {
        return;
    }
    const auto init = Symbol<int (*)()>(library, "nvmlInit_v2");
    const auto count = Symbol<int (*)(unsigned*)>(library, "nvmlDeviceGetCount_v2");
    const auto handle = Symbol<int (*)(unsigned, void**)>(library, "nvmlDeviceGetHandleByIndex_v2");
    const auto name = Symbol<int (*)(void*, char*, unsigned)>(library, "nvmlDeviceGetName");
    nvml.util = Symbol<int (*)(void*, NvmlUtil*)>(library, "nvmlDeviceGetUtilizationRates");
    nvml.temp = Symbol<int (*)(void*, int, unsigned*)>(library, "nvmlDeviceGetTemperature");
    nvml.mem = Symbol<int (*)(void*, NvmlMem*)>(library, "nvmlDeviceGetMemoryInfo");
    nvml.power = Symbol<int (*)(void*, unsigned*)>(library, "nvmlDeviceGetPowerUsage");
    nvml.clock = Symbol<int (*)(void*, int, unsigned*)>(library, "nvmlDeviceGetClockInfo");
    unsigned devices = 0;
    if (!init || !count || !handle || init() != 0 || count(&devices) != 0 || !devices) {
        return;
    }
    // The device Vulkan renders on, by name; the only NVIDIA GPU of the machine also without a name match. With
    // several and no match: none (the numbers would belong to the wrong card).
    void* only = nullptr;
    for (unsigned i = 0; i < devices && !nvml.device; ++i) {
        void* device = nullptr;
        char device_name[96] = "";
        if (handle(i, &device) != 0) {
            continue;
        }
        only = device;
        if (name && name(device, device_name, sizeof(device_name)) == 0 && NamesMatch(gpu_name, device_name)) {
            nvml.device = device;
        }
    }
    if (!nvml.device && devices == 1) {
        nvml.device = only;
    }
    nvml.ok = nvml.device != nullptr;
    std::printf("Performance display: NVML %s\n",
                nvml.ok ? "found the rendering GPU" : "has no device matching the rendering GPU");
}

/// `needs`: NeedGpuLoad (only where the system's counters give none), NeedVram, NeedGpuSensors.
void NvmlSample(Machine& m, u32 needs) {
    if (!nvml.ok) {
        return;
    }
    NvmlUtil util;
    NvmlMem mem;
    unsigned value;
    if ((needs & NeedGpuLoad) && m.gpu_pct < 0.0f && nvml.util && nvml.util(nvml.device, &util) == 0) {
        m.gpu_pct = float(util.gpu);
    }
    if ((needs & NeedVram) && nvml.mem && nvml.mem(nvml.device, &mem) == 0) {
        if (m.vram_used_mb < 0.0f) {
            m.vram_used_mb = float(mem.used >> 20);
        }
        m.vram_total_mb = float(mem.total >> 20);
    }
    if (!(needs & NeedGpuSensors)) {
        return;
    }
    if (nvml.temp && nvml.temp(nvml.device, 0 /* NVML_TEMPERATURE_GPU */, &value) == 0) {
        m.gpu_temp_c = float(value);
    }
    if (nvml.power && nvml.power(nvml.device, &value) == 0) {
        m.gpu_power_w = float(value) / 1000.0f;
    }
    if (nvml.clock && nvml.clock(nvml.device, 0 /* NVML_CLOCK_GRAPHICS */, &value) == 0) {
        m.gpu_clock_mhz = float(value);
    }
}

// ---- ADL (AMD, Windows): loaded once on the sampler thread, kept for the process. ADL2_New_QueryPMLogData_Get reads
// the PM log the driver keeps for Radeon RX 5000 and later (the numbers Adrenalin's overlay shows); older GPUs answer
// with an error and their numbers stay negative.
#ifdef _WIN32
constexpr int AdlMaxPath = 256;
constexpr int AdlPmlogMaxSensors = 256;
enum {
    ADL_PMLOG_CLK_GFXCLK = 1,
    ADL_PMLOG_TEMPERATURE_EDGE = 8,
    ADL_PMLOG_INFO_ACTIVITY_GFX = 19,
    ADL_PMLOG_ASIC_POWER = 23,
    ADL_PMLOG_TEMPERATURE_HOTSPOT = 27,
    ADL_PMLOG_BOARD_POWER = 73,
};
struct AdlAdapterInfo { // AdapterInfo, the Windows layout
    int iSize, iAdapterIndex;
    char strUDID[AdlMaxPath];
    int iBusNumber, iDeviceNumber, iFunctionNumber, iVendorID;
    char strAdapterName[AdlMaxPath], strDisplayName[AdlMaxPath];
    int iPresent, iExist;
    char strDriverPath[AdlMaxPath], strDriverPathExt[AdlMaxPath], strPNPString[AdlMaxPath];
    int iOSDisplayIndex;
};
struct AdlSensor {
    int supported, value;
};
struct AdlPmLog {
    int size;
    AdlSensor sensors[AdlPmlogMaxSensors];
};
using AdlAlloc = void*(__stdcall*)(int);

struct {
    bool tried = false, ok = false;
    int index = 0;
    void* context = nullptr;
    int (*pmlog)(void*, int, AdlPmLog*) = nullptr;
    AdlPmLog log; // the sampler thread's buffer
} adl;

void* __stdcall AdlAllocate(int size) {
    return std::malloc(size_t(size));
}

bool AdlAnswers(int index) {
    std::memset(&adl.log, 0, sizeof(adl.log));
    adl.log.size = sizeof(adl.log);
    return adl.pmlog(adl.context, index, &adl.log) == 0;
}

/// The adapter Vulkan renders on, by name, else the first AMD adapter with a PM log (ADL lists one index per display
/// output of a GPU; a machine with two Radeons of one name is not told apart).
void AdlOpen(const char* gpu_name) {
    adl.tried = true;
    void* library = OpenSystemLibrary("atiadlxx.dll");
    if (!library) {
        return;
    }
    const auto create = Symbol<int (*)(AdlAlloc, int, void**)>(library, "ADL2_Main_Control_Create");
    const auto count = Symbol<int (*)(void*, int*)>(library, "ADL2_Adapter_NumberOfAdapters_Get");
    const auto info = Symbol<int (*)(void*, AdlAdapterInfo*, int)>(library, "ADL2_Adapter_AdapterInfo_Get");
    adl.pmlog = Symbol<int (*)(void*, int, AdlPmLog*)>(library, "ADL2_New_QueryPMLogData_Get");
    int adapters = 0;
    if (!create || !count || !info || !adl.pmlog || create(AdlAllocate, 1, &adl.context) != 0 ||
        count(adl.context, &adapters) != 0 || adapters <= 0 || adapters > 256) {
        return;
    }
    auto* list = static_cast<AdlAdapterInfo*>(std::calloc(size_t(adapters), sizeof(AdlAdapterInfo)));
    if (list) {
        for (int i = 0; i < adapters; ++i) {
            list[i].iSize = sizeof(AdlAdapterInfo);
        }
        if (info(adl.context, list, adapters * int(sizeof(AdlAdapterInfo))) == 0) {
            for (int pass = 0; pass < 2 && !adl.ok; ++pass) { // 0: the name matches, 1: any Radeon
                for (int i = 0; i < adapters && !adl.ok; ++i) {
                    if (list[i].iVendorID != 1002) { // ADL writes the PCI vendor id 0x1002 as decimal 1002
                        continue;
                    }
                    if (pass == 0 && !NamesMatch(gpu_name, list[i].strAdapterName)) {
                        continue;
                    }
                    if (AdlAnswers(list[i].iAdapterIndex)) {
                        adl.index = list[i].iAdapterIndex;
                        adl.ok = true;
                    }
                }
            }
        }
        std::free(list);
    }
    std::printf("Performance display: ADL %s\n",
                adl.ok ? "found the rendering GPU" : "has no PM log for the rendering GPU");
}

/// `needs`: NeedGpuLoad (only where the system's counters give none), NeedGpuSensors.
void AdlSample(Machine& m, u32 needs) {
    if (!adl.ok || !AdlAnswers(adl.index)) {
        return;
    }
    const AdlSensor* v = adl.log.sensors;
    if ((needs & NeedGpuLoad) && m.gpu_pct < 0.0f && v[ADL_PMLOG_INFO_ACTIVITY_GFX].supported) {
        m.gpu_pct = float(v[ADL_PMLOG_INFO_ACTIVITY_GFX].value);
    }
    if (!(needs & NeedGpuSensors)) {
        return;
    }
    if (v[ADL_PMLOG_TEMPERATURE_EDGE].supported) {
        m.gpu_temp_c = float(v[ADL_PMLOG_TEMPERATURE_EDGE].value);
    } else if (v[ADL_PMLOG_TEMPERATURE_HOTSPOT].supported) {
        m.gpu_temp_c = float(v[ADL_PMLOG_TEMPERATURE_HOTSPOT].value);
    }
    // the whole card's draw where the driver reports it (RDNA 4 reports no ASIC power), else the GPU chip's
    if (v[ADL_PMLOG_BOARD_POWER].supported) {
        m.gpu_power_w = float(v[ADL_PMLOG_BOARD_POWER].value);
    } else if (v[ADL_PMLOG_ASIC_POWER].supported) {
        m.gpu_power_w = float(v[ADL_PMLOG_ASIC_POWER].value);
    }
    if (v[ADL_PMLOG_CLK_GFXCLK].supported) {
        m.gpu_clock_mhz = float(v[ADL_PMLOG_CLK_GFXCLK].value);
    }
}
#else
struct {
    bool tried = false, ok = false;
} adl;
void AdlOpen(const char*) {
    adl.tried = true;
}
void AdlSample(Machine&, u32) {}
#endif

// ---- the system's counters -----------------------------------------------------------------------------------------
#ifdef _WIN32
// GetSystemTimes for the CPU, PDH (pdh.dll, loaded on first use) for the thermal zones and the GPU engine and
// adapter memory counters Task Manager reads.
struct {
    bool tried = false;
    PDH_STATUS(WINAPI* open)(LPCWSTR, DWORD_PTR, PDH_HQUERY*) = nullptr;
    PDH_STATUS(WINAPI* add)(PDH_HQUERY, LPCWSTR, DWORD_PTR, PDH_HCOUNTER*) = nullptr;
    PDH_STATUS(WINAPI* collect)(PDH_HQUERY) = nullptr;
    PDH_STATUS(WINAPI* get)(PDH_HCOUNTER, DWORD, LPDWORD, LPDWORD, PPDH_FMT_COUNTERVALUE_ITEM_W) = nullptr;
    PDH_STATUS(WINAPI* close)(PDH_HQUERY) = nullptr;
} pdh;

void PdhLoad() {
    if (pdh.tried) {
        return;
    }
    pdh.tried = true;
    void* library = OpenSystemLibrary("pdh.dll");
    if (!library) {
        return;
    }
    pdh.add = Symbol<decltype(pdh.add)>(library, "PdhAddEnglishCounterW");
    pdh.collect = Symbol<decltype(pdh.collect)>(library, "PdhCollectQueryData");
    pdh.get = Symbol<decltype(pdh.get)>(library, "PdhGetFormattedCounterArrayW");
    pdh.close = Symbol<decltype(pdh.close)>(library, "PdhCloseQuery");
    if (pdh.add && pdh.collect && pdh.get && pdh.close) {
        pdh.open = Symbol<decltype(pdh.open)>(library, "PdhOpenQueryW"); // open set: all of them are there
    }
}

/// One PDH query with one wildcard counter ("\Object(*)\Counter"), opened the first time it is collected (a part of
/// the panel that is never shown never opens its query). A query whose open failed stays null.
struct PdhQuery {
    const wchar_t* path;
    bool tried = false;
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER counter = nullptr;

    /// Opens the query if this is its first use and collects it: true when the counter can be read.
    bool Collect() {
        if (!tried) {
            tried = true;
            PdhLoad();
            if (!pdh.open || pdh.open(nullptr, 0, &query) != ERROR_SUCCESS) {
                query = nullptr;
            } else if (pdh.add(query, path, 0, &counter) != ERROR_SUCCESS) {
                Close();
            }
        }
        return query && pdh.collect(query) == ERROR_SUCCESS;
    }
    /// False once its open has failed: the system gives this number on no path.
    bool Usable() const {
        return !tried || query;
    }
    void Close() {
        if (query) {
            pdh.close(query);
            query = nullptr;
            counter = nullptr;
        }
    }
};

/// The counter's instances as a malloc'd array (free it), `count` of them; null when there is no valid data yet (a
/// rate counter needs two collections).
PDH_FMT_COUNTERVALUE_ITEM_W* PdhItems(PDH_HCOUNTER counter, DWORD& count) {
    DWORD size = 0;
    count = 0;
    if (!counter ||
        pdh.get(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, nullptr) != PDH_STATUS(PDH_MORE_DATA) ||
        !size) {
        return nullptr;
    }
    auto* items = static_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(std::malloc(size));
    if (items && pdh.get(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, items) == ERROR_SUCCESS) {
        return items;
    }
    std::free(items);
    count = 0;
    return nullptr;
}

u64 FileTime(const FILETIME& t) {
    return (u64(t.dwHighDateTime) << 32) | t.dwLowDateTime;
}

struct SystemLoad {
    u64 idle = 0, kernel = 0, user = 0, process = 0; // the previous call's times; kernel 0 before the first
    PdhQuery thermal{L"\\Thermal Zone Information(*)\\Temperature"};
    PdhQuery gpu_engine{L"\\GPU Engine(*)\\Utilization Percentage"};
    PdhQuery gpu_memory{L"\\GPU Adapter Memory(*)\\Dedicated Usage"};
    wchar_t luid[40]{};                              // "luid_0x<high>_0x<low>" of the adapter, lower case; empty: any

    explicit SystemLoad(const u8* gpu_luid) {
        if (gpu_luid) { // Vulkan's deviceLUID is the LUID struct's memory: LowPart, then HighPart
            u32 low, high;
            std::memcpy(&low, gpu_luid, 4);
            std::memcpy(&high, gpu_luid + 4, 4);
            swprintf(luid, std::size(luid), L"luid_0x%08x_0x%08x", high, low);
        }
    }
    ~SystemLoad() {
        thermal.Close();
        gpu_engine.Close();
        gpu_memory.Close();
    }

    void Cpu(Machine& m) {
        FILETIME idle_t, kernel_t, user_t, created, exited, process_kernel, process_user;
        if (GetSystemTimes(&idle_t, &kernel_t, &user_t) &&
            GetProcessTimes(GetCurrentProcess(), &created, &exited, &process_kernel, &process_user)) {
            const u64 i = FileTime(idle_t), k = FileTime(kernel_t), u = FileTime(user_t);
            const u64 p = FileTime(process_kernel) + FileTime(process_user);
            const u64 total = (k - kernel) + (u - user); // kernel time includes idle time
            if (kernel && total) {
                m.cpu_total_pct = 100.0f * float(total - (i - idle)) / float(total);
                m.cpu_game_pct = 100.0f * float(p - process) / float(total);
            }
            idle = i, kernel = k, user = u, process = p;
        }
    }

    /// The processor's load was not asked for a while: its next number starts from new times.
    void CpuRest() {
        kernel = 0;
    }

    void CpuTemperature(Machine& m) {
        // The firmware's ACPI zones, near the CPU on most boards (many desktop boards have none: a dash); the exact
        // package temperature needs a kernel driver.
        DWORD count;
        PDH_FMT_COUNTERVALUE_ITEM_W* items;
        if (thermal.Collect() && (items = PdhItems(thermal.counter, count))) {
            for (DWORD n = 0; n < count; ++n) { // the hottest zone, in kelvin
                const double celsius = items[n].FmtValue.doubleValue - 273.15;
                if (items[n].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA && celsius > m.cpu_temp_c && celsius < 150.0) {
                    m.cpu_temp_c = float(celsius);
                }
            }
            std::free(items);
        }
    }

    /// The adapter part of an instance name, "luid_0x..._0x...", lower case.
    static void InstanceLuid(const wchar_t* name, wchar_t (&out)[40]) {
        const wchar_t* p = std::wcsstr(name, L"luid_");
        size_t n = 0;
        while (p && p[n] && n < 26) { // luid_0x%08x_0x%08x: 26
            out[n] = wchar_t(std::towlower(p[n]));
            ++n;
        }
        out[n] = 0;
    }

    /// False: the system's counters give no GPU load here (the vendor's library is asked instead).
    bool HasGpuLoad() const {
        return gpu_engine.Usable();
    }

    void GpuLoad(Machine& m) {
        if (!gpu_engine.Collect()) {
            return;
        }
        // Engine instances: "pid_<n>_luid_0x.._0x.._phys_<n>_eng_<n>_engtype_<type>". Per adapter and engine type
        // the processes' shares add up; the load is the busiest engine type.
        constexpr int Types = 32;
        struct {
            wchar_t luid[40], type[32];
            double sum;
        } types[Types];
        int type_count = 0;
        DWORD count;
        PDH_FMT_COUNTERVALUE_ITEM_W* items = PdhItems(gpu_engine.counter, count);
        for (DWORD i = 0; items && i < count; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) {
                continue;
            }
            wchar_t instance[40];
            InstanceLuid(items[i].szName, instance);
            if (luid[0] && std::wcscmp(instance, luid) != 0) {
                continue;
            }
            const wchar_t* type = std::wcsstr(items[i].szName, L"engtype_");
            type = type ? type + 8 : L"";
            int k = 0;
            while (k < type_count && (std::wcscmp(types[k].luid, instance) || std::wcsncmp(types[k].type, type, 31))) {
                ++k;
            }
            if (k == type_count) {
                if (type_count == Types) {
                    continue;
                }
                std::wcscpy(types[k].luid, instance);
                std::wcsncpy(types[k].type, type, 31);
                types[k].type[31] = 0;
                types[k].sum = 0.0;
                ++type_count;
            }
            types[k].sum += items[i].FmtValue.doubleValue;
        }
        std::free(items);
        for (int k = 0; k < type_count; ++k) {
            if (types[k].sum > m.gpu_pct) {
                m.gpu_pct = float(std::min(types[k].sum, 100.0));
            }
        }
    }

    void GpuMemory(Machine& m) {
        if (!gpu_memory.Collect()) {
            return;
        }
        // Adapter memory instances: "luid_0x.._0x.._phys_<n>", bytes. Without a LUID: the adapter that uses the most.
        DWORD count;
        PDH_FMT_COUNTERVALUE_ITEM_W* items = PdhItems(gpu_memory.counter, count);
        double sum = 0.0, most = -1.0;
        for (DWORD i = 0; items && i < count; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) {
                continue;
            }
            wchar_t instance[40];
            InstanceLuid(items[i].szName, instance);
            if (luid[0] && std::wcscmp(instance, luid) == 0) {
                sum += items[i].FmtValue.doubleValue;
            }
            most = std::max(most, items[i].FmtValue.doubleValue);
        }
        if (items && (luid[0] ? sum > 0.0 : most >= 0.0)) {
            m.vram_used_mb = float((luid[0] ? sum : most) / 1048576.0);
        }
        std::free(items);
    }

    void Memory(Machine& m) {
        MEMORYSTATUSEX status{};
        status.dwLength = sizeof(status);
        if (GlobalMemoryStatusEx(&status)) {
            m.ram_total_mb = float(status.ullTotalPhys >> 20);
            m.ram_used_mb = float((status.ullTotalPhys - status.ullAvailPhys) >> 20);
        }
        // from kernel32 by name (psapi.h maps the call to psapi.dll or kernel32 by the SDK's version macro)
        using GetInfo = BOOL(WINAPI*)(HANDLE, PROCESS_MEMORY_COUNTERS*, DWORD);
        static const auto get_info = Symbol<GetInfo>(GetModuleHandleA("kernel32.dll"), "K32GetProcessMemoryInfo");
        PROCESS_MEMORY_COUNTERS counters{};
        if (get_info && get_info(GetCurrentProcess(), &counters, sizeof(counters))) {
            m.ram_game_mb = float(counters.WorkingSetSize >> 20);
        }
    }
};
#elif defined(__linux__)
// Linux: the kernel's own numbers. CPU as Windows counts it (the whole machine's busy share and the game's share of
// all cores, between two calls): /proc/stat and /proc/self/stat, both in clock ticks. RAM: /proc/meminfo (used =
// total - available) and the game's resident pages (/proc/self/statm, Windows' working set). CPU temperature: the
// CPU's own sensor driver (k10temp Tctl on AMD, coretemp package on Intel, zenpower), not ACPI zones. GPU load and
// the system's VRAM use come from the vendor's library (NVML) as before.
struct SystemLoad {
    u64 busy = 0, total = 0, process = 0; // the previous call's ticks; total 0 before the first
    std::string cpu_temp_path;            // temp*_input of the CPU sensor; empty: none found
    bool temp_searched = false;

    explicit SystemLoad(const u8*) {}

    static bool SystemTicks(u64& busy_out, u64& total_out) {
        std::FILE* f = std::fopen("/proc/stat", "r");
        if (!f) {
            return false;
        }
        unsigned long long v[8]{};
        const int n = std::fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4],
                                  &v[5], &v[6], &v[7]);
        std::fclose(f);
        if (n < 4) {
            return false;
        }
        u64 sum = 0;
        for (const auto x : v) {
            sum += x;
        }
        total_out = sum;
        busy_out = sum - v[3] - v[4]; // idle and iowait
        return true;
    }

    static bool ProcessTicks(u64& out) {
        std::FILE* f = std::fopen("/proc/self/stat", "r");
        if (!f) {
            return false;
        }
        char line[1024];
        const bool got = std::fgets(line, sizeof(line), f) != nullptr;
        std::fclose(f);
        // after "pid (comm) ": state is field 3; utime and stime are fields 14 and 15
        const char* p = got ? std::strrchr(line, ')') : nullptr;
        unsigned long long utime = 0, stime = 0;
        if (!p || std::sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &utime, &stime) != 2) {
            return false;
        }
        out = utime + stime;
        return true;
    }

    void Cpu(Machine& m) {
        u64 b, t, p;
        if (SystemTicks(b, t) && ProcessTicks(p)) {
            if (total && t > total) {
                const float span = float(t - total);
                m.cpu_total_pct = std::clamp(100.0f * float(b - busy) / span, 0.0f, 100.0f);
                m.cpu_game_pct = std::clamp(100.0f * float(p - process) / span, 0.0f, 100.0f);
            }
            busy = b, total = t, process = p;
        }
    }

    /// The processor's load was not asked for a while: its next number starts from new times.
    void CpuRest() {
        total = 0;
    }

    void CpuTemperature(Machine& m) {
        if (!temp_searched) {
            temp_searched = true;
            std::error_code ec;
            for (const auto& hw : std::filesystem::directory_iterator("/sys/class/hwmon", ec)) {
                std::ifstream name_file(hw.path() / "name");
                std::string name;
                name_file >> name;
                // k10temp/zenpower: temp1 is Tctl (the control temperature, Tdie on current Ryzen); coretemp: temp1
                // is the package
                if (name == "k10temp" || name == "zenpower" || name == "coretemp") {
                    cpu_temp_path = (hw.path() / "temp1_input").string();
                    break;
                }
            }
        }
        if (cpu_temp_path.empty()) {
            return;
        }
        std::ifstream file(cpu_temp_path);
        long milli = 0;
        if (file >> milli && milli > 0 && milli < 150000) {
            m.cpu_temp_c = float(milli) / 1000.0f;
        }
    }

    bool HasGpuLoad() const {
        return false;
    }
    void GpuLoad(Machine&) {}
    void GpuMemory(Machine&) {}

    void Memory(Machine& m) {
        if (std::FILE* f = std::fopen("/proc/meminfo", "r")) {
            char key[64];
            unsigned long long kib, total_kib = 0, avail_kib = 0;
            while (std::fscanf(f, "%63s %llu kB", key, &kib) == 2) {
                if (!std::strcmp(key, "MemTotal:")) {
                    total_kib = kib;
                } else if (!std::strcmp(key, "MemAvailable:")) {
                    avail_kib = kib;
                }
            }
            std::fclose(f);
            if (total_kib) {
                m.ram_total_mb = float(total_kib >> 10);
                m.ram_used_mb = float((total_kib - std::min(avail_kib, total_kib)) >> 10);
            }
        }
        if (std::FILE* f = std::fopen("/proc/self/statm", "r")) {
            unsigned long long size, resident;
            if (std::fscanf(f, "%llu %llu", &size, &resident) == 2) {
                m.ram_game_mb = float((resident * u64(sysconf(_SC_PAGESIZE))) >> 20);
            }
            std::fclose(f);
        }
    }
};
#else
struct SystemLoad {
    explicit SystemLoad(const u8*) {}
    void Cpu(Machine&) {}
    void CpuRest() {}
    void CpuTemperature(Machine&) {}
    bool HasGpuLoad() const {
        return false;
    }
    void GpuLoad(Machine&) {}
    void GpuMemory(Machine&) {}
    void Memory(Machine&) {}
};
#endif

/// The device-local heaps: their size, and with VK_EXT_memory_budget what the driver counts for the game.
void VulkanMemory(const Gpu& g, Machine& m) {
    if (!g.device) {
        return;
    }
    vk::PhysicalDeviceMemoryBudgetPropertiesEXT budget{};
    vk::PhysicalDeviceMemoryProperties2 props{.pNext = g.memory_budget ? &budget : nullptr};
    g.device.getMemoryProperties2(&props);
    u64 used = 0, total = 0;
    for (u32 i = 0; i < props.memoryProperties.memoryHeapCount; ++i) {
        if (props.memoryProperties.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal) {
            total += props.memoryProperties.memoryHeaps[i].size;
            used += g.memory_budget ? budget.heapUsage[i] : 0;
        }
    }
    if (total) {
        m.vram_total_mb = float(total >> 20);
    }
    if (g.memory_budget) {
        m.vram_game_mb = float(used >> 20);
    }
}

/// feature/low-vram: BB_VRAM_SIMULATE_MIB's ballast is not the game's (the display showed 13.3 GB "game" on a 16 GB
/// card simulating 6 GB: 9.8 GB of it ballast); and the texture cache's counters (vk_vram.h) as rates.
void VramAdjust(Machine& m) {
    const float ballast = float(Vulkan::Vram::sim_ballast_bytes.load(std::memory_order_relaxed) >> 20);
    if (ballast > 0.0f) {
        m.vram_simulated = true;
        if (m.vram_used_mb >= 0.0f) {
            m.vram_used_mb = std::max(0.0f, m.vram_used_mb - ballast);
        }
        if (m.vram_game_mb >= 0.0f) {
            m.vram_game_mb = std::max(0.0f, m.vram_game_mb - ballast);
        }
        m.vram_total_mb = float(Vulkan::Vram::sim_size_bytes.load(std::memory_order_relaxed) >> 20);
    }
    static auto last = std::chrono::steady_clock::now();
    static u64 evictions = 0, remade = 0, stalls = 0;
    static bool seen = false;
    const auto now = std::chrono::steady_clock::now();
    const u64 e = Vulkan::Vram::evictions.load(std::memory_order_relaxed);
    const u64 r = Vulkan::Vram::recreated.load(std::memory_order_relaxed);
    const u64 st = Vulkan::Vram::stalls.load(std::memory_order_relaxed);
    const double seconds = std::chrono::duration<double>(now - last).count();
    static float rates[3] = {0.0f, 0.0f, 0.0f};
    if (seen && seconds >= 0.25) {
        rates[0] = float(double(e - evictions) / seconds);
        rates[1] = float(double(r - remade) / seconds);
        rates[2] = float(double(st - stalls) / seconds);
    }
    if (!seen || seconds >= 0.25) {
        evictions = e;
        remade = r;
        stalls = st;
        last = now;
        seen = true;
    }
    m.tex_evicted_s = rates[0];
    m.tex_remade_s = rates[1];
    m.tex_stalls_s = rates[2];
}

void Sampler() {
    Common::SetCurrentThreadName("bb:perfmon");
    // (review 2026-11-27b hotpath B2) below the game's threads: on a 4-core processor its samples (the system's GPU
    // engine counters cost milliseconds) wait for them, not the other way round
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#endif
    Machine m{};
    Gpu g;
    {
        std::scoped_lock lock{machine_mutex};
        g = gpu;
    }
    SystemLoad load{g.has_luid ? g.luid : nullptr};
    std::unique_lock lock{machine_mutex};
    // Only what the panel shows is asked for (`sampler_needs`, taken anew every round): each of the system's
    // counters, and the GPU vendor's library (loaded the first time it is needed) for the card's sensors, its memory,
    // or its load where the system's counters give none.
    while (const u32 needs = sampler_needs) {
        lock.unlock();
        m.Clear();
        if (needs & NeedCpu) {
            load.Cpu(m);
        } else {
            load.CpuRest();
        }
        if (needs & NeedCpuTemp) {
            load.CpuTemperature(m);
        }
        if (needs & NeedRam) {
            load.Memory(m);
        }
        if (needs & NeedVram) {
            load.GpuMemory(m);
            VulkanMemory(g, m);
        }
        // The GPU's load from the vendor's library first (NVML, ADL: microseconds), the system's GPU engine
        // counters (every process's engines: 5-40 ms of processor time a sample) only where it gives none (review
        // 2026-11-27b hotpath B2; they came first before).
        const u32 vendor = needs & (NeedVram | NeedGpuSensors | NeedGpuLoad);
        if (vendor && g.vendor == 0x10de) {
            if (!nvml.tried) {
                NvmlOpen(g.name);
            }
            NvmlSample(m, vendor);
        }
        if ((vendor & (NeedGpuLoad | NeedGpuSensors)) && g.vendor == 0x1002) {
            if (!adl.tried) {
                AdlOpen(g.name);
            }
            AdlSample(m, vendor);
        }
        if ((needs & NeedGpuLoad) && m.gpu_pct < 0.0f) {
            load.GpuLoad(m);
        }
        if (needs & NeedVram) {
            VramAdjust(m);
        }
        lock.lock();
        machine = m;
        if (sampler_needs) {
            sampler_wake.wait_for(lock, std::chrono::milliseconds(500));
        }
    }
    sampler_alive = false; // in the same locked section as the last check: a new need starts a new thread
}

/// The settings of this present, as one set, and what they need measured.
Config TakeConfig() {
    const auto& v = BbSettings::Get();
    Config c;
    c.mode = Mode(BbSettings::PerfDisplayMode());
    c.corner = v.perf_corner.load(std::memory_order_relaxed);
    c.size = v.perf_size.load(std::memory_order_relaxed);
    c.opacity = v.perf_opacity.load(std::memory_order_relaxed);
    c.graph_height = v.perf_graph_height.load(std::memory_order_relaxed);
    c.graph_frames = std::clamp(v.perf_graph_frames.load(std::memory_order_relaxed), 2, GraphFrames);
    c.look = v.perf_look.load(std::memory_order_relaxed);
    c.sepia = v.perf_sepia.load(std::memory_order_relaxed);
    // (the Minimal look shows the frame rate and time alone: no part is shown, so none is measured)
    if (c.mode != Full || c.look == BbSettings::PerfLookMinimal) {
        return c;
    }
    c.show = v.perf_show.load(std::memory_order_relaxed);
    const auto shown = [&](u32 part) { return (c.show & part) != 0; };
    const bool sensors = shown(BbSettings::PerfShowSensors);
    c.needs = (shown(BbSettings::PerfShowLows) ? u32(NeedLows) : 0u) |
              (shown(BbSettings::PerfShowGpu) ? NeedGpuLoad | (sensors ? u32(NeedGpuSensors) : 0u) : 0u) |
              (shown(BbSettings::PerfShowVram) ? u32(NeedVram) : 0u) |
              (shown(BbSettings::PerfShowCpu) ? NeedCpu | (sensors ? u32(NeedCpuTemp) : 0u) : 0u) |
              (shown(BbSettings::PerfShowRam) ? u32(NeedRam) : 0u) |
              (shown(BbSettings::PerfShowEngine) ? u32(NeedEngine) : 0u) |
              // (the card's clock stands beside its name)
              (shown(BbSettings::PerfShowHardware) ? NeedNames | (sensors ? u32(NeedGpuSensors) : 0u) : 0u);
    return c;
}

/// The mode or the needs changed: starts and stops what is measured.
void Apply(const Config& next) {
    g_engine_timing.store((next.needs & NeedEngine) != 0, std::memory_order_relaxed);
    {
        std::scoped_lock lock{machine_mutex};
        sampler_needs = next.needs & NeedMachine;
        if (sampler_needs && !sampler_alive) {
            machine.Clear(); // dashes until the first sample, not the numbers of the last time
            sampler_alive = true;
            std::thread(Sampler).detach();
        }
        sampler_wake.notify_all(); // the new needs at once (or the thread ends)
    }
    if (next.mode != config.mode) {
        if (next.mode == Off) { // the next start begins a new graph
            ring_count = ring_next = 0;
            last_frame_ns = 0;
            std::memset(low_hist, 0, sizeof(low_hist));
            low_slice_ns = 0;
        }
        stats.shown_fps = 0.0f;
        numbers_ns = 0;
    }
    // what starts being measured starts with new windows (dashes until they fill)
    const u32 started = next.needs & ~config.needs;
    if (started & NeedEngine) {
        window = {};
        compile_history.clear();
        EngineClear();
    }
    if (started & NeedLows) {
        stats.low1_fps = stats.low01_fps = -1.0f;
        numbers_ns = 0; // the percentiles with the next numbers, not half a second later
    }
}

} // namespace

void SetGpu(vk::PhysicalDevice device, bool memory_budget) {
    Gpu g;
    g.device = device;
    g.memory_budget = memory_budget;
    vk::PhysicalDeviceIDProperties id{};
    vk::PhysicalDeviceProperties2 props{.pNext = &id};
    device.getProperties2(&props);
    std::snprintf(g.name, sizeof(g.name), "%s", props.properties.deviceName.data());
    g.vendor = props.properties.vendorID;
    g.has_luid = id.deviceLUIDValid;
    std::memcpy(g.luid, id.deviceLUID.data(), sizeof(g.luid));
    std::scoped_lock lock{machine_mutex};
    gpu = g;
    BbBench::SetGpu(device); // the benchmark's results name the card and its driver
}

void SetPresentMode(const char* name) {
    present_mode.store(name, std::memory_order_relaxed);
    BbBench::SetPresentMode(name);
}

void SetOutputSize(u32 width, u32 height, u32 screen_w, u32 screen_h) {
    output_width.store(width, std::memory_order_relaxed);
    output_height.store(height, std::memory_order_relaxed);
    screen_width.store(screen_w, std::memory_order_relaxed);
    screen_height.store(screen_h, std::memory_order_relaxed);
}

void SetPipeCounters(const std::atomic<u64>* stage_a_wait_cycles, const std::atomic<u64>* stage_b_busy_cycles) {
    stage_a_wait.store(stage_a_wait_cycles, std::memory_order_release);
    stage_b_busy.store(stage_b_busy_cycles, std::memory_order_release);
}

void PlayStarts() {
    play_compiles.store(Vulkan::g_bb_compiles_total.load(std::memory_order_relaxed), std::memory_order_relaxed);
    play_workers.store(Vulkan::g_bb_worker_compiles_total.load(std::memory_order_relaxed),
                       std::memory_order_relaxed);
    play_compile_ns.store(Vulkan::g_bb_compile_ns_total.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

void Present() {
    const Config next = TakeConfig();
    if (next.mode != config.mode || next.needs != config.needs) {
        Apply(next);
    }
    config = next;
    presents_total += config.mode != Off;
}

void GameFrame(s64 at_ns) {
    if (config.mode == Off) {
        return;
    }
    ++frames_total;
    const s64 interval = last_frame_ns ? at_ns - last_frame_ns : 0;
    last_frame_ns = at_ns;
    // Pauses of a second and more (loading, the window in the background) are not frames.
    if (interval <= 0 || interval >= 1'000'000'000) {
        return;
    }
    ring_ms[ring_next] = float(double(interval) / 1e6);
    ring_at[ring_next] = at_ns;
    ring_next = (ring_next + 1) % RingFrames;
    ring_count = std::min(ring_count + 1, RingFrames);
    if (at_ns - low_slice_ns >= 1'000'000'000) { // the next second: its slice starts empty
        low_slice = (low_slice + 1) % LowSlices;
        std::memset(low_hist[low_slice], 0, sizeof(low_hist[0]));
        low_slice_ns = at_ns;
    }
    u16& bin = low_hist[low_slice][std::min<s64>(interval / 250'000, LowBins - 1)];
    bin += bin < 65535;
}

const Config& Current() {
    return config;
}

void Snapshot(Stats& out) {
    const s64 now = NowNs();
    if (now - numbers_ns >= 500'000'000) {
        if (numbers_ns) {
            stats.shown_fps = float(double(presents_total - numbers_presents) * 1e9 / double(now - numbers_ns));
        }
        numbers_ns = now;
        numbers_presents = presents_total;
        FrameNumbers(now);
        if (config.needs & NeedLows) {
            LowNumbers();
        }
    }
    if (config.needs & NeedEngine) {
        EngineNumbers(now);
    }
    if (config.needs & NeedNames) {
        static const bool named = (CpuName(stats.cpu_name, sizeof(stats.cpu_name)), true); // once: it never changes
        (void)named;
        std::scoped_lock lock{machine_mutex};
        std::memcpy(stats.gpu_name, gpu.name, sizeof(stats.gpu_name));
    }
    if (config.needs & NeedMachine) {
        std::scoped_lock lock{machine_mutex};
        stats.cpu_total_pct = machine.cpu_total_pct;
        stats.cpu_game_pct = machine.cpu_game_pct;
        stats.cpu_temp_c = machine.cpu_temp_c;
        stats.ram_used_mb = machine.ram_used_mb;
        stats.ram_total_mb = machine.ram_total_mb;
        stats.ram_game_mb = machine.ram_game_mb;
        stats.gpu_pct = machine.gpu_pct;
        stats.gpu_temp_c = machine.gpu_temp_c;
        stats.gpu_power_w = machine.gpu_power_w;
        stats.gpu_clock_mhz = machine.gpu_clock_mhz;
        stats.vram_used_mb = machine.vram_used_mb;
        stats.vram_total_mb = machine.vram_total_mb;
        stats.vram_game_mb = machine.vram_game_mb;
        stats.tex_evicted_s = machine.tex_evicted_s;
        stats.tex_remade_s = machine.tex_remade_s;
        stats.tex_stalls_s = machine.tex_stalls_s;
        stats.vram_simulated = machine.vram_simulated;
    }
    const int graph_frames = config.graph_frames;
    for (int i = 0; i < graph_frames; ++i) { // oldest first; frames not seen yet read 0
        const int age = graph_frames - 1 - i;
        stats.frame_ms[i] = age < ring_count ? ring_ms[(ring_next - 1 - age + 2 * RingFrames) % RingFrames] : 0.0f;
    }
    stats.present_mode = present_mode.load(std::memory_order_relaxed);
    stats.output_width = output_width.load(std::memory_order_relaxed);
    stats.output_height = output_height.load(std::memory_order_relaxed);
    stats.screen_width = screen_width.load(std::memory_order_relaxed);
    stats.screen_height = screen_height.load(std::memory_order_relaxed);
    out = stats;
}

} // namespace BbPerfMon
