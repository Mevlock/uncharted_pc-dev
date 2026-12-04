// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the shaders in the GPU work that never finished, printed in the device-lost report (vk_semaphore.cpp
// DeviceLost). Every draw and dispatch notes its pipeline's shader programs (Pipeline::BindResources) into the set of
// the submission being recorded, once per pipeline and submission; each submission of the draw scheduler files that
// set under its GPU tick (the last KeptSets kept). At a loss the sets of the ticks the GPU had not completed are
// printed: a hang or a fault is in one of their shaders, and the player's report names them. Always on, lock-free and
// allocation-free; log-only. The idea is the Alienation port's gpu_trace NoteShaders (saulo benigno, GPL-2.0); written
// anew for this renderer.
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>

namespace BbGpuShaders {
namespace {
using u64 = std::uint64_t;
using u32 = std::uint32_t;

constexpr u32 ComputePerSet = 256;
constexpr u32 GraphicsPerSet = 128;
constexpr u32 GraphicsPrinted = 24;
constexpr u32 KeptSets = 4;

struct GraphicsUse {
    std::atomic<u64> vs{}, gs{}, ps{};
};
// One submission's shaders: every distinct compute program (a hung dispatch is usually one of them) and the first
// graphics pipelines.
struct ShaderSet {
    std::atomic<u64> tick{};
    std::atomic<u32> compute_count{}, graphics_count{};
    std::array<std::atomic<u64>, ComputePerSet> compute{};
    std::array<GraphicsUse, GraphicsPerSet> graphics{};
};

ShaderSet recording;
std::array<ShaderSet, KeptSets> kept;
std::atomic<u64> generation{1};
std::atomic<u64> last_submitted{0};
std::atomic<const std::atomic<u64>*> completed_tick{nullptr};

template <typename T>
void Copy(std::atomic<T>& to, const std::atomic<T>& from) {
    to.store(from.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

void PrintSet(const ShaderSet& set) {
    const u32 compute = set.compute_count.load(std::memory_order_relaxed);
    const u32 compute_kept = std::min(compute, ComputePerSet);
    for (u32 i = 0; i < compute_kept; i += 8) {
        char line[200];
        int used = std::snprintf(line, sizeof(line), "GPU crash:     cs");
        for (u32 j = i; j < std::min(i + 8, compute_kept); ++j) {
            used += std::snprintf(line + used, sizeof(line) - size_t(used), " %016llx",
                                  static_cast<unsigned long long>(set.compute[j].load(std::memory_order_relaxed)));
        }
        std::printf("%s\n", line);
    }
    if (compute > compute_kept) {
        std::printf("GPU crash:     and %u more compute programs\n", compute - compute_kept);
    }
    const u32 graphics = set.graphics_count.load(std::memory_order_relaxed);
    const u32 shown = std::min({graphics, GraphicsPerSet, GraphicsPrinted});
    for (u32 i = 0; i < shown; ++i) {
        const GraphicsUse& g = set.graphics[i];
        std::printf("GPU crash:     vs %016llx gs %016llx ps %016llx\n",
                    static_cast<unsigned long long>(g.vs.load(std::memory_order_relaxed)),
                    static_cast<unsigned long long>(g.gs.load(std::memory_order_relaxed)),
                    static_cast<unsigned long long>(g.ps.load(std::memory_order_relaxed)));
    }
    if (graphics > shown) {
        std::printf("GPU crash:     and %u more graphics pipelines\n", graphics - shown);
    }
}
} // namespace

u64 Generation() {
    return generation.load(std::memory_order_relaxed);
}

void NoteCompute(u64 cs) {
    const u32 i = recording.compute_count.fetch_add(1, std::memory_order_relaxed);
    if (i < ComputePerSet) {
        recording.compute[i].store(cs, std::memory_order_relaxed);
    }
}

void NoteGraphics(u64 vs, u64 gs, u64 ps) {
    const u32 i = recording.graphics_count.fetch_add(1, std::memory_order_relaxed);
    if (i < GraphicsPerSet) {
        recording.graphics[i].vs.store(vs, std::memory_order_relaxed);
        recording.graphics[i].gs.store(gs, std::memory_order_relaxed);
        recording.graphics[i].ps.store(ps, std::memory_order_relaxed);
    }
}

// The draw scheduler submitted the recorded work as `tick` (its timeline); `gpu_tick`: that timeline's known completed
// tick (kept for the report).
void Submitted(u64 tick, const std::atomic<u64>* gpu_tick) {
    ShaderSet& set = kept[tick % KeptSets];
    set.tick.store(0, std::memory_order_relaxed);
    const u32 compute = recording.compute_count.load(std::memory_order_relaxed);
    for (u32 i = 0; i < std::min(compute, ComputePerSet); ++i) {
        Copy(set.compute[i], recording.compute[i]);
    }
    const u32 graphics = recording.graphics_count.load(std::memory_order_relaxed);
    for (u32 i = 0; i < std::min(graphics, GraphicsPerSet); ++i) {
        Copy(set.graphics[i].vs, recording.graphics[i].vs);
        Copy(set.graphics[i].gs, recording.graphics[i].gs);
        Copy(set.graphics[i].ps, recording.graphics[i].ps);
    }
    set.compute_count.store(compute, std::memory_order_relaxed);
    set.graphics_count.store(graphics, std::memory_order_relaxed);
    set.tick.store(tick, std::memory_order_release);
    recording.compute_count.store(0, std::memory_order_relaxed);
    recording.graphics_count.store(0, std::memory_order_relaxed);
    generation.fetch_add(1, std::memory_order_relaxed);
    last_submitted.store(tick, std::memory_order_relaxed);
    completed_tick.store(gpu_tick, std::memory_order_relaxed);
}

// The report's lines: the submissions the GPU had not completed (oldest first), then the work recorded since.
void Print() {
    const auto* done = completed_tick.load(std::memory_order_relaxed);
    const u64 completed = done ? done->load(std::memory_order_acquire) : 0;
    const u64 submitted = last_submitted.load(std::memory_order_relaxed);
    std::array<u64, KeptSets> ticks{};
    u32 found = 0;
    for (const ShaderSet& set : kept) {
        const u64 tick = set.tick.load(std::memory_order_acquire);
        if (tick > completed && tick <= submitted) {
            ticks[found++] = tick;
        }
    }
    std::sort(ticks.begin(), ticks.begin() + found);
    std::printf("GPU crash: shaders in the unfinished work (draw timeline: submitted %llu, completed %llu as last "
                "seen; programs by their hash, as in the shader dumps):\n",
                static_cast<unsigned long long>(submitted), static_cast<unsigned long long>(completed));
    for (u32 i = 0; i < found; ++i) {
        const ShaderSet& set = kept[ticks[i] % KeptSets];
        std::printf("GPU crash:   tick %llu: %u compute programs, %u graphics pipelines\n",
                    static_cast<unsigned long long>(ticks[i]), set.compute_count.load(std::memory_order_relaxed),
                    set.graphics_count.load(std::memory_order_relaxed));
        PrintSet(set);
    }
    std::printf("GPU crash:   recorded since the last submission: %u compute programs, %u graphics pipelines\n",
                recording.compute_count.load(std::memory_order_relaxed),
                recording.graphics_count.load(std::memory_order_relaxed));
    PrintSet(recording);
}
} // namespace BbGpuShaders
