// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "bbport_causal.h"
#include <map>
#include <deque>
#include <set>
#include <tuple>
#include <cmath>
#include <chrono>
#include <ctime>
#include <fmt/format.h>
#include <filesystem>
#include "core/libraries/videoout/driver.h"
#include <xxhash.h>
#include "video_core/renderer_vulkan/ui_composition.h"
#include "bbport_perfmon.h"
#include "bbport_settings.h"
#include "bbport_toggles.h"
#include "bbport_trace.h"
#include "bbport_keyicons.h"
#include "bbport_live.h"
#include "bbport_nan_guard.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"
#include "common/debug.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "shader_recompiler/cta_split.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "bbport_hdr.h"
#include "video_core/renderer_vulkan/vk_guest_sync_stats.h"
#include "video_core/renderer_vulkan/vk_frame_generation.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "bbport_threads.h"
#include <vulkan/vulkan_format_traits.hpp>
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_vram.h"
#include "video_core/renderer_vulkan/vk_shader_hle.h"
#include "video_core/texture_cache/button_prompts.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/texture_cache.h"
#include <vk_mem_alloc.h>

// bbport: the render size BB_RENDER_RES patched in (runtime_ultrawide.c), 0 without it.
#include <immintrin.h>
extern "C" unsigned runtime_render_width, runtime_render_height;
// bbport (BB_SCENE_OWN_SIZE=1, runtime_scenesize.c): the game creates its scene targets at the render size while it
// runs at the output size: the size of a full-size scene target then (0: the game's own size, above).
extern "C" unsigned runtime_scene_own_width, runtime_scene_own_height;
namespace {
u32 SceneTargetWidth() {
    return runtime_scene_own_width ? runtime_scene_own_width : runtime_render_width;
}
u32 SceneTargetHeight() {
    return runtime_scene_own_height ? runtime_scene_own_height : runtime_render_height;
}
} // namespace
extern "C" int runtime_ultrawide_fill;
extern "C" float runtime_ultrawide_scale; // runtime_ultrawide.c: the UI squeeze (< 0: Vert+, vertical)
extern "C" int runtime_uncharted_game; // runtime_ultrawide.c: 1, 2, 3 once the game code is patched
// src/runtime_file.c: movie streams (.bsf) opened so far.
extern "C" volatile int runtime_movie_opens;
// src/probe.c patch_movie_start: calls of the movie manager's Start so far.
extern "C" volatile int runtime_movie_starts;
extern "C" int runtime_memory_read_backing(uintptr_t address, void* out, uint64_t size);

extern "C" int runtime_gpu_nvidia; // runtime_ultrawide.c: which driver runs (projection jitter is on with every GPU)

namespace Vulkan {
bool BbMovieShaderSize(u64 pgm_hash, u32& width, u32& height); // vk_pipeline_cache.cpp

// bbport diagnosis: BB_CONST_CHECK=<shader hash>: the constants of that shader's draws as they
// were packed for recording (user data, the flattened resource table read through it, constant
// ring copies), compared again before the next fence the guest can see: changes are printed.
namespace {
struct ConstSnapshot {
    std::vector<u32> user_data, flat;
    Shader::PFN_SrtWalker walker;
    std::vector<std::pair<VAddr, std::vector<u8>>> rings;
};
std::mutex const_mutex;
std::vector<ConstSnapshot> const_pending;
u64 const_checked = 0, const_changed = 0, const_printed = 0;
u32 ConstCheckHash() {
    static const u32 hash = [] {
        const char* env = std::getenv("BB_CONST_CHECK");
        return env ? static_cast<u32>(std::strtoull(env, nullptr, 16)) : 0u;
    }();
    return hash;
}
} // namespace

extern bool (*g_draw_pipe_busy)();
extern void (*g_drain_draw_pipe)();
extern bool g_gpu_checkpoints;
extern VkQueue g_crash_queues[4];
extern const char* g_crash_queue_names[4];
extern void (*g_gpu_checkpoint_report)();
} // namespace Vulkan
namespace VideoCore {
void EnableFaultHistory();
void PrintFaultHistory(VAddr address, u64 size);
} // namespace VideoCore
namespace Vulkan {

extern std::atomic<u32> g_frame_scene_draws; // bbport: TakeSceneFrame
extern std::atomic<u32> g_frame_menu_draws;
bool MenuBackdropShader(u64 ps_hash);

// bbport diagnosis: BB_SUBMIT_CHECK=<hex address>:<hex size> (U3's bone pool:
// 11a1c0ab00:ffff0). Each graphics submission fingerprints the range's pages as the guest hands
// the commands over; vertex shader reads of the range while that submission is processed compare
// each page once with its fingerprint. Pages the guest changed in between mean it reused data
// the GPU had yet to read (needs BB_DRAW_PIPE=0: draws then run with their submission).
namespace SubmitCheck {
struct Snapshot {
    std::vector<u64> hashes;
    std::vector<bool> compared;
};
std::mutex mutex;
std::deque<Snapshot> snapshots;
u64 compared = 0, changed = 0, submits = 0;
auto window = std::chrono::steady_clock::now();

std::pair<VAddr, u64> Range() {
    static const std::pair<VAddr, u64> range = [] {
        std::pair<VAddr, u64> r{};
        if (const char* env = std::getenv("BB_SUBMIT_CHECK")) {
            char* end;
            r.first = std::strtoull(env, &end, 16) & ~VAddr{4095};
            if (*end == ':') {
                r.second = Common::AlignUp(std::strtoull(end + 1, nullptr, 16), 4_KB);
            }
        }
        return r;
    }();
    return range;
}

u64 PageHash(VAddr page) {
    return XXH3_64bits(reinterpret_cast<const void*>(page), 4_KB);
}
} // namespace SubmitCheck

void SubmitCheckPush() {
    const auto [base, size] = SubmitCheck::Range();
    if (!size) {
        return;
    }
    SubmitCheck::Snapshot s;
    for (VAddr page = base; page < base + size; page += 4_KB) {
        s.hashes.push_back(SubmitCheck::PageHash(page));
    }
    s.compared.assign(s.hashes.size(), false);
    std::scoped_lock lk{SubmitCheck::mutex};
    SubmitCheck::snapshots.push_back(std::move(s));
    ++SubmitCheck::submits;
}

void SubmitCheckPop() {
    if (!SubmitCheck::Range().second) {
        return;
    }
    std::scoped_lock lk{SubmitCheck::mutex};
    if (!SubmitCheck::snapshots.empty()) {
        SubmitCheck::snapshots.pop_front();
    }
}

static void SubmitCheckRead(VAddr address, u64 size) {
    const auto [base, range_size] = SubmitCheck::Range();
    if (!range_size || address + size <= base || address >= base + range_size) {
        return;
    }
    using namespace SubmitCheck;
    std::scoped_lock lk{mutex};
    if (snapshots.empty()) {
        return;
    }
    auto& s = snapshots.front();
    const VAddr first = std::max(Common::AlignDown(address, 4_KB), base);
    const VAddr last = std::min(address + size, base + range_size);
    for (VAddr page = first; page < last; page += 4_KB) {
        const size_t i = (page - base) / 4_KB;
        if (s.compared[i]) {
            continue;
        }
        s.compared[i] = true;
        ++compared;
        if (PageHash(page) != s.hashes[i]) {
            if (changed++ < 40) {
                std::printf("Submit check: page %#llx (+%#llx) changed after its submission "
                            "(%zu submissions queued)\n",
                            static_cast<unsigned long long>(page),
                            static_cast<unsigned long long>(page - base), snapshots.size());
            }
        }
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - window >= std::chrono::seconds(5)) {
        std::printf("Submit check: %llu of %llu pages changed after submission, %llu submissions "
                    "(5 s)\n",
                    static_cast<unsigned long long>(changed),
                    static_cast<unsigned long long>(compared),
                    static_cast<unsigned long long>(submits));
        compared = changed = submits = 0;
        window = now;
    }
}

// bbport diagnosis: BB_DEFORM_CHECK=<vs hash>,...: the deformed-vertex bindings (guest
// 0x1100000000-0x1104000000) of those vertex shaders are read back from the GPU right where the
// draw reads them and scanned for impossible floats (non-finite or beyond 1e5), per vertex at the
// binding's stride. Tells data that is already garbage when drawn from a vertex shader that
// computes garbage (BB_VS_CHECK). Flip numbers as in the VS check.
std::atomic<u64> g_flips{0};
namespace DeformCheck {
struct Pending {
    VAddr address;
    u64 size;
    u32 stride;
    u32 vs;
    u64 flip;
    StagingBufferRef ref;
    u64 tick;
};
std::mutex mutex;
std::vector<Pending> pending;
u64 last_flip = ~0ull;
u32 copies_this_flip = 0;
u64 checked = 0, bad_bindings = 0;

const std::vector<u32>& Shaders() {
    static const std::vector<u32> list = [] {
        std::vector<u32> v;
        if (const char* env = std::getenv("BB_DEFORM_CHECK")) {
            for (const char* p = env; *p;) {
                char* end;
                const u32 h = static_cast<u32>(std::strtoul(p, &end, 16));
                if (end == p) {
                    break;
                }
                v.push_back(h);
                p = *end == ',' ? end + 1 : end;
            }
        }
        return v;
    }();
    return list;
}

bool Wanted(u64 hash, VAddr address) {
    const auto& list = Shaders();
    return !list.empty() && address >= 0x1100000000ull && address < 0x1104000000ull &&
           std::find(list.begin(), list.end(), u32(hash)) != list.end();
}

void Process(Scheduler& scheduler, StagingBufferPool& staging) {
    for (auto it = pending.begin(); it != pending.end();) {
        if (!scheduler.IsFree(it->tick)) {
            ++it;
            continue;
        }
        it->ref.buffer->Invalidate(it->ref.offset, it->size);
        const u8* data = it->ref.mapped;
        const u32 stride = it->stride ? it->stride : 12;
        u32 bad = 0, first = ~0u, count = 0;
        float sample[3]{};
        for (u64 off = 0; off + 12 <= it->size; off += stride, ++count) {
            float f[3];
            std::memcpy(f, data + off, sizeof(f));
            const bool wrong = !(std::fabs(f[0]) < 1e5f && std::fabs(f[1]) < 1e5f &&
                                 std::fabs(f[2]) < 1e5f);
            if (wrong && first == ~0u) {
                first = count;
                std::memcpy(sample, f, sizeof(sample));
            }
            bad += wrong;
        }
        ++checked;
        if (bad) {
            ++bad_bindings;
            static u32 reports = 0;
            if (reports++ < 500) {
                std::printf("Deform check: flip %llu vs %08x binding %#llx (%llu bytes, stride %u): "
                            "%u of %u vertices impossible, first v%u (%g %g %g)\n",
                            static_cast<unsigned long long>(it->flip), it->vs,
                            static_cast<unsigned long long>(it->address),
                            static_cast<unsigned long long>(it->size), stride, bad, count, first,
                            sample[0], sample[1], sample[2]);
            }
        }
        staging.FreeDeferred(it->ref);
        it = pending.erase(it);
    }
}

void Record(Runtime& runtime, Scheduler& scheduler, VAddr address, u64 size, u32 stride, u64 vs,
            const VideoCore::Buffer* buffer, u64 offset) {
    std::scoped_lock lk{mutex};
    auto& staging = runtime.GetStagingPool();
    Process(scheduler, staging);
    const u64 flip = g_flips.load(std::memory_order_relaxed);
    if (flip != last_flip) {
        last_flip = flip;
        copies_this_flip = 0;
        if (flip % 600 == 0) {
            std::printf("Deform check: %llu bindings checked, %llu with impossible vertices\n",
                        static_cast<unsigned long long>(checked),
                        static_cast<unsigned long long>(bad_bindings));
        }
    }
    if (copies_this_flip >= 96 || size > 8_MB) {
        return;
    }
    ++copies_this_flip;
    Pending p{.address = address, .size = size, .stride = stride, .vs = u32(vs), .flip = flip + 1};
    p.ref = staging.Request(size, VideoCore::MemoryType::HostCached, 0, true);
    const vk::BufferCopy copy{.srcOffset = offset, .dstOffset = p.ref.offset, .size = size};
    runtime.CopyBuffer(buffer, p.ref.buffer, std::span{&copy, 1});
    p.tick = scheduler.CurrentTick();
    pending.push_back(std::move(p));
}
} // namespace DeformCheck

// bbport diagnosis: BB_POOL_CHECK_TRIGGER=<file>: when the file exists it is removed and for the
// next BB_POOL_CHECK_FRAMES (60) guest frames, the first use per frame of each read-only vertex
// shader buffer of 16 KiB to 4 MiB is read back from the GPU right where the draw reads it and
// compared with the guest bytes at that moment, on the pages the tracker holds clean (neither
// CPU- nor GPU-modified: there both must match). Differences are printed.
namespace PoolCheck {
struct Pending {
    VAddr address;
    u64 size;
    StagingBufferRef ref;
    u64 tick;
    u32 frame;
    std::vector<u8> guest;
    std::vector<u8> clean; ///< per 4 KiB page from the page of `address`
};
std::mutex mutex;
std::atomic<int> frames_left{0};
std::atomic<u32> frame{0};
std::vector<Pending> pending;
std::set<std::pair<u32, VAddr>> seen;
u64 checked = 0, differing = 0;

void Flip() {
    static const char* trigger = std::getenv("BB_POOL_CHECK_TRIGGER");
    if (!trigger) {
        return;
    }
    if (frames_left.load() > 0) {
        frame.fetch_add(1);
        if (frames_left.fetch_sub(1) == 1) {
            std::printf("Pool check: done, %llu buffers checked, %llu differ\n",
                        static_cast<unsigned long long>(checked),
                        static_cast<unsigned long long>(differing));
        }
        return;
    }
    if (std::filesystem::exists(trigger)) {
        std::error_code ec;
        std::filesystem::remove(trigger, ec);
        const char* env = std::getenv("BB_POOL_CHECK_FRAMES");
        frames_left = env ? std::atoi(env) : 60;
        std::printf("Pool check: recording %d frames\n", frames_left.load());
    }
}

void Process(Scheduler& scheduler, StagingBufferPool& staging) {
    for (auto it = pending.begin(); it != pending.end();) {
        if (!scheduler.IsFree(it->tick)) {
            ++it;
            continue;
        }
        it->ref.buffer->Invalidate(it->ref.offset, it->size);
        const u8* gpu = it->ref.mapped;
        const VAddr first_page = Common::AlignDown(it->address, 4_KB);
        u32 pages = 0, bad_pages = 0;
        u64 first_bad = ~0ull, bad_bytes = 0;
        for (u64 i = 0; i < it->size;) {
            const VAddr at = it->address + i;
            const u64 page = (at - first_page) / 4_KB;
            const u64 page_end = std::min<u64>(first_page + (page + 1) * 4_KB - it->address, it->size);
            if (it->clean[page]) {
                ++pages;
                bool bad = false;
                for (u64 j = i; j < page_end; ++j) {
                    if (gpu[j] != it->guest[j]) {
                        bad = true;
                        ++bad_bytes;
                        first_bad = std::min(first_bad, j);
                    }
                }
                bad_pages += bad;
            }
            i = page_end;
        }
        ++checked;
        if (bad_pages) {
            ++differing;
            const u64 o = first_bad & ~u64(15);
            const auto word = [](const u8* p, u64 k) {
                u32 w;
                std::memcpy(&w, p + k, 4);
                return w;
            };
            std::printf("Pool check: f%u %#llx (%llu bytes): %u of %u clean pages differ (%llu "
                        "bytes), first at +%#llx: guest %08x %08x %08x %08x gpu %08x %08x %08x "
                        "%08x\n",
                        it->frame, static_cast<unsigned long long>(it->address),
                        static_cast<unsigned long long>(it->size), bad_pages, pages,
                        static_cast<unsigned long long>(bad_bytes),
                        static_cast<unsigned long long>(first_bad), word(it->guest.data(), o),
                        word(it->guest.data(), o + 4), word(it->guest.data(), o + 8),
                        word(it->guest.data(), o + 12), word(gpu, o), word(gpu, o + 4),
                        word(gpu, o + 8), word(gpu, o + 12));
        }
        staging.FreeDeferred(it->ref);
        it = pending.erase(it);
    }
}

void Record(Runtime& runtime, Scheduler& scheduler, VideoCore::BufferCache& buffer_cache,
            VAddr address, u64 size, const VideoCore::Buffer* buffer, u64 offset) {
    std::scoped_lock lk{mutex};
    auto& staging = runtime.GetStagingPool();
    Process(scheduler, staging);
    if (frames_left.load() <= 0 || !seen.emplace(frame.load(), address).second) {
        return;
    }
    Pending p{.address = address, .size = size, .frame = frame.load()};
    p.guest.resize(size);
    std::memcpy(p.guest.data(), reinterpret_cast<const void*>(address), size);
    for (VAddr page = Common::AlignDown(address, 4_KB); page < address + size; page += 4_KB) {
        p.clean.push_back(!buffer_cache.IsRegionCpuModified(page, 4_KB) &&
                          !buffer_cache.IsRegionGpuModified(page, 4_KB));
    }
    p.ref = staging.Request(size, VideoCore::MemoryType::HostCached, 0, true);
    const vk::BufferCopy copy{.srcOffset = offset, .dstOffset = p.ref.offset, .size = size};
    runtime.CopyBuffer(buffer, p.ref.buffer, std::span{&copy, 1});
    p.tick = scheduler.CurrentTick();
    pending.push_back(std::move(p));
}
} // namespace PoolCheck

// bbport diagnosis: BB_DRAWLOG_TRIGGER=<file>: when the file exists it is removed and the next
// BB_DRAWLOG_FRAMES (20) guest frames are logged draw by draw (shaders, counts, offsets, every
// buffer binding with its address, size and impossible floats in its first 64 KiB) to
// BB_CAPTURE_DIR (default .) as drawlog_<time>.txt. Single-frame glitches show as a draw whose
// bindings differ from the same draw in the frames around it.
namespace DrawLog {
std::mutex mutex;
std::atomic<int> frames_left{0};
std::vector<std::string> lines;
std::string pending;
u32 frame = 0, draw = 0;
// The draw's vertex stream 0 and index buffer, for BB_DRAWLOG_VS vertex dumps.
VAddr vertex_base = 0, index_base = 0;
u32 vertex_stride = 0, index_size = 0, index_count = 0;

bool Active() {
    return frames_left.load(std::memory_order_relaxed) > 0;
}

void Buffer(char kind, u32 slot, VAddr address, u64 size, u32 stride, bool written) {
    if (!Active()) {
        return;
    }
    u32 bad = 0;
    auto* memory = Core::Memory::Instance();
    const u64 bytes = std::min<u64>(size, 64_KB) & ~u64(3);
    if (address && bytes && memory->IsValidGpuMapping(address, bytes)) {
        const auto* f = reinterpret_cast<const float*>(address);
        for (u64 i = 0; i < bytes / 4; ++i) {
            bad += !(std::fabs(f[i]) < 1e6f); // NaN fails the comparison too
        }
    }
    std::scoped_lock lk{mutex};
    pending += fmt::format(" {}{}:{:x}+{:x}/{}{}", kind, slot, address, size, stride,
                           written ? "w" : "");
    if (bad) {
        pending += fmt::format("!{}", bad);
    }
}

// BB_DRAWLOG_VS=<hash>: that vertex shader's draws also log their constants (the flattened
// resource-table data and the first floats of its buffers up to 1 KiB).
bool LogValues(u64 hash) {
    static const u64 vs = [] {
        const char* env = std::getenv("BB_DRAWLOG_VS");
        return env ? std::strtoull(env, nullptr, 16) : 0ull;
    }();
    return vs && u32(hash) == u32(vs);
}

void Values(const char* name, const u32* words, size_t count) {
    if (!Active()) {
        return;
    }
    std::string out = fmt::format(" {}[", name);
    for (size_t i = 0; i < count; ++i) {
        float f;
        std::memcpy(&f, &words[i], 4);
        if (i) {
            out += ' ';
        }
        out += fmt::format("{:.4g}", f);
    }
    out += "]";
    std::scoped_lock lk{mutex};
    pending += out;
}

void Text(const std::string& text) {
    if (!Active()) {
        return;
    }
    std::scoped_lock lk{mutex};
    pending += text;
}

void Draw(u64 vs, u64 ps, u32 indices, u32 instances, u32 vertex_offset, u32 instance_offset) {
    if (!Active()) {
        return;
    }
    std::scoped_lock lk{mutex};
    lines.push_back(fmt::format("f{} d{} vs {:08x} ps {:08x} n {} i {} vo {} io {} |{}", frame,
                                draw++, u32(vs), u32(ps), indices, instances, vertex_offset,
                                instance_offset, pending));
    pending.clear();
}

void Dispatch(u64 cs, u32 x, u32 y, u32 z) {
    if (!Active()) {
        return;
    }
    std::scoped_lock lk{mutex};
    lines.push_back(fmt::format("f{} d{} cs {:08x} groups {}x{}x{} |{}", frame, draw++, u32(cs), x,
                                y, z, pending));
    pending.clear();
}

void Flip(u64 flip) {
    static const char* trigger = std::getenv("BB_DRAWLOG_TRIGGER");
    if (!trigger) {
        return;
    }
    if (!Active()) {
        if (!std::filesystem::exists(trigger)) {
            return;
        }
        std::error_code ec;
        std::filesystem::remove(trigger, ec);
        const char* env = std::getenv("BB_DRAWLOG_FRAMES");
        std::scoped_lock lk{mutex};
        lines.clear();
        pending.clear();
        frame = draw = 0;
        frames_left = env ? std::atoi(env) : 20;
        // Frame f<k> of the log is reported by the VS check (BB_VS_CHECK) as flip <flip+1+k>.
        std::printf("Draw log: recording %d frames from flip %llu\n", frames_left.load(),
                    static_cast<unsigned long long>(flip + 1));
        return;
    }
    std::scoped_lock lk{mutex};
    ++frame;
    draw = 0;
    if (--frames_left > 0) {
        return;
    }
    const char* dir = std::getenv("BB_CAPTURE_DIR");
    const std::string path = fmt::format("{}/drawlog_{}.txt", dir ? dir : ".",
                                         static_cast<long long>(std::time(nullptr)));
    if (FILE* f = std::fopen(path.c_str(), "w")) {
        for (const auto& line : lines) {
            std::fputs(line.c_str(), f);
            std::fputc('\n', f);
        }
        std::fclose(f);
        std::printf("Draw log: %zu lines written to %s\n", lines.size(), path.c_str());
    }
    lines.clear();
}
} // namespace DrawLog

// For the upscaler: a note in the draw log at the next draw.
void BbDrawLogNote(const char* text) {
    DrawLog::Text(text);
}


// bbport diagnosis: BB_GPU_CHECKPOINTS=1 — a checkpoint (VK_NV_device_diagnostic_checkpoints)
// before every draw and dispatch; a GPU crash prints the last one each pipeline stage reached,
// with the commands after it (the one the GPU was running when it hung or faulted).
namespace {
struct CheckpointRecord {
    u64 seq;
    const char* kind;
    u64 hashes[2];
    u32 counts[3];
    VAddr args;
    struct Range {
        VAddr address;
        u32 size;
        bool written;
    } buffers[8];
    u32 num_buffers;
};
// The buffers of the command being recorded (Rasterizer::bound_buffers as guest ranges).
thread_local CheckpointRecord::Range checkpoint_buffers[8];
thread_local u32 num_checkpoint_buffers = 0;
constexpr u64 CheckpointRingSize = 1u << 16;
std::unique_ptr<CheckpointRecord[]> checkpoint_ring;
std::atomic<u64> checkpoint_seq{0};

const void* NoteCheckpoint(const char* kind, u64 hash0, u64 hash1, u32 a, u32 b, u32 c,
                           VAddr args) {
    if (!g_gpu_checkpoints) {
        return nullptr;
    }
    const u64 seq = checkpoint_seq.fetch_add(1, std::memory_order_relaxed) + 1;
    auto& record = checkpoint_ring[seq % CheckpointRingSize];
    record = {seq, kind, {hash0, hash1}, {a, b, c}, args};
    record.num_buffers = num_checkpoint_buffers;
    std::copy_n(checkpoint_buffers, num_checkpoint_buffers, record.buffers);
    return reinterpret_cast<const void*>(static_cast<uintptr_t>(seq));
}

void PrintCheckpoint(u64 seq) {
    const auto& r = checkpoint_ring[seq % CheckpointRingSize];
    if (r.seq != seq) {
        std::printf("GPU crash:   #%llu (overwritten)\n", static_cast<unsigned long long>(seq));
        return;
    }
    std::printf("GPU crash:   #%llu %s %016llx %016llx counts %u %u %u",
                static_cast<unsigned long long>(seq), r.kind,
                static_cast<unsigned long long>(r.hashes[0]),
                static_cast<unsigned long long>(r.hashes[1]), r.counts[0], r.counts[1],
                r.counts[2]);
    if (r.args) {
        const auto* words = reinterpret_cast<const u32*>(r.args);
        std::printf(" args 0x%llx = %08x %08x %08x %08x %08x (guest copy)",
                    static_cast<unsigned long long>(r.args), words[0], words[1], words[2],
                    words[3], words[4]);
    }
    std::printf("\n");
    for (u32 i = 0; i < r.num_buffers; ++i) {
        const auto& b = r.buffers[i];
        std::printf("GPU crash:     buffer 0x%llx size 0x%x%s\n",
                    static_cast<unsigned long long>(b.address), b.size,
                    b.written ? " (written)" : "");
        VideoCore::PrintFaultHistory(b.address, b.size);
    }
    if (r.args) {
        VideoCore::PrintFaultHistory(r.args, 64);
    }
}

// One queue's checkpoints: the last each pipeline stage reached, then every command between the
// earliest and the latest of them (one of them faulted or hung) plus the 3 after; at most 96.
void ReportQueueCheckpoints(VkQueue queue, const char* name, u64 latest) {
    const auto get = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetQueueCheckpointDataNV;
    u32 count = 0;
    get(queue, &count, nullptr);
    std::vector<VkCheckpointDataNV> data(count, {VK_STRUCTURE_TYPE_CHECKPOINT_DATA_NV});
    get(queue, &count, data.data());
    std::printf("GPU crash: %s queue: %u checkpoints reached\n", name, count);
    u64 lowest = ~u64{0};
    u64 highest = 0;
    for (u32 i = 0; i < count; ++i) {
        const u64 seq = reinterpret_cast<uintptr_t>(data[i].pCheckpointMarker);
        // (the stage reached this checkpoint and none after it: the GPU was in the command that
        // follows it; for our own passes, between a pass's checkpoint and its "done" one)
        const auto& r = checkpoint_ring[seq % CheckpointRingSize];
        std::printf("GPU crash: %s queue: stage 0x%x (%s) reached #%llu %s\n", name, data[i].stage,
                    data[i].stage == VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT      ? "top of pipe"
                    : data[i].stage == VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT ? "bottom of pipe"
                                                                            : "stage",
                    static_cast<unsigned long long>(seq), seq && r.seq == seq ? r.kind : "?");
        if (seq) {
            lowest = std::min(lowest, seq);
            highest = std::max(highest, seq);
        }
    }
    if (!highest) {
        return;
    }
    const u64 last = std::min({highest + 3, latest, lowest + 95});
    std::printf("GPU crash: %s queue: in flight #%llu-#%llu:\n", name,
                static_cast<unsigned long long>(lowest), static_cast<unsigned long long>(last));
    for (u64 s = lowest; s <= last; ++s) {
        PrintCheckpoint(s);
    }
}

void ReportCheckpoints() {
    if (!g_crash_queues[0] || !VULKAN_HPP_DEFAULT_DISPATCHER.vkGetQueueCheckpointDataNV) {
        return;
    }
    // (one numbering for all queues: a queue's "in flight" list can hold another queue's commands
    // recorded in between; each record names its kind)
    const u64 latest = checkpoint_seq.load();
    std::printf("GPU crash: the latest checkpoint recorded is #%llu\n",
                static_cast<unsigned long long>(latest));
    for (u32 i = 0; i < std::size(g_crash_queues) && g_crash_queues[i]; ++i) {
        ReportQueueCheckpoints(g_crash_queues[i], g_crash_queue_names[i], latest);
    }
}
} // namespace

// BB_GPU_CHECKPOINTS: a checkpoint outside the rasterizer (frame generation in the presenter).
void BbGpuCheckpoint(vk::CommandBuffer cmd, const char* kind, u32 a, u32 b) {
    if (!g_gpu_checkpoints || !checkpoint_ring) {
        return;
    }
    cmd.setCheckpointNV(NoteCheckpoint(kind, 0, 0, a, b, 0, 0));
}

static Shader::PushData MakeUserData(const AmdGpu::Regs& regs) {
    // TODO(roamic): Add support for multiple viewports and geometry shaders when ViewportIndex
    // is encountered and implemented in the recompiler.
    Shader::PushData push_data{};
    push_data.xoffset = regs.viewport_control.xoffset_enable ? regs.viewports[0].xoffset : 0.f;
    push_data.xscale = regs.viewport_control.xscale_enable ? regs.viewports[0].xscale : 1.f;
    push_data.yoffset = regs.viewport_control.yoffset_enable ? regs.viewports[0].yoffset : 0.f;
    push_data.yscale = regs.viewport_control.yscale_enable ? regs.viewports[0].yscale : 1.f;
    return push_data;
}

Rasterizer::Rasterizer(const Instance& instance_, Scheduler& scheduler_, Runtime& runtime_,
                       AmdGpu::Liverpool* liverpool_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, page_manager{this},
      buffer_cache{instance, scheduler, runtime, liverpool_, texture_cache, page_manager},
      texture_cache{instance, scheduler, runtime, liverpool_, buffer_cache, page_manager},
      liverpool{liverpool_}, memory{Core::Memory::Instance()},
      pipeline_cache{instance, scheduler, liverpool, buffer_cache.GetSparsePageShift()},
      host_markers_enabled{EmulatorSettings.IsVkHostMarkersEnabled()},
      guest_markers_enabled{EmulatorSettings.IsVkGuestMarkersEnabled()} {
    // Before the rasterizer is bound: Liverpool enqueues buffers only once it sees it.
    draw_prep = std::make_unique<DrawPreparation>(pipeline_cache);
    compute_prep = std::make_unique<ComputePreparation>(pipeline_cache);
    scene_targets = std::make_unique<SceneTargets>(instance, scheduler, runtime, texture_cache);
    // bbport (from BilalReloaded's Uncharted port, #84): the characters' own motion vectors with Uncharted's
    // velocity-pass camera (vk_camera_motion.cpp): the setting "Character motion vectors" (launcher and in-game
    // menu, bbport.ini character_motion; off by default; BB_CHARACTER_MOTION=0/1 overrides it), with an upscaler.
    // Fixed before the warm-up, which loads the G-buffer pipelines' motion twins only when they are on, and (feature/low-vram)
    // before the object motion buffers, whose position history only they use.
    {
        const char* upscaler = std::getenv("BB_UPSCALER");
        const char* velocity = std::getenv("BB_VELOCITY_PS");
        Shader::MotionVectors::characters = !(upscaler && std::strcmp(upscaler, "none") == 0) && velocity &&
                                            *velocity && BbSettings::Get().character_motion.load();
    }
    // Object motion first: it fixes the buffer addresses the motion shader variants embed.
    object_motion = std::make_unique<ObjectMotion>(instance, scheduler);
    // bbport: the upscaler jitter in the vertex shaders (runtime_info.h, ClipJitter) on every driver but NVIDIA's,
    // whose shader variants (and the players' prepared caches) stay as they were; fixed before any shader is
    // translated. BB_CLIP_JITTER=0 / 1: off / on everywhere.
    {
        const char* env = std::getenv("BB_CLIP_JITTER");
        Shader::ClipJitter::enabled = env && *env ? env[0] != '0'
                                                  : instance.GetDriverID() != vk::DriverId::eNvidiaProprietary;
        std::printf("Upscaler jitter: %s\n", Shader::ClipJitter::enabled ? "in the vertex shaders" : "viewport offset");
        // The driver, for the game-side patches (projection jitter itself is on with every GPU).
        runtime_gpu_nvidia = instance.GetDriverID() == vk::DriverId::eNvidiaProprietary ? 1 : 0;
    }
    // bbport: from here the stored pipelines load on background threads (the motion shaders
    // among them need the buffer addresses fixed just above).
    pipeline_cache.StartWarmUp();
    camera_motion = std::make_unique<CameraMotion>(instance, scheduler, texture_cache, runtime);
    camera_motion->SetObjectMotion(object_motion.get());
    upscaler = std::make_unique<TemporalUpscaler>(instance, scheduler, texture_cache, runtime,
                                                  *camera_motion, *scene_targets);
    if (!EmulatorSettings.IsNullGPU()) {
        liverpool->BindRasterizer(this);
    }
    memory->SetRasterizer(this);

    GpuProfiler::Init(instance, scheduler);
    if (g_gpu_checkpoints) {
        checkpoint_ring = std::make_unique<CheckpointRecord[]>(CheckpointRingSize);
        g_gpu_checkpoint_report = &ReportCheckpoints;
        VideoCore::EnableFaultHistory();
    }
    if (DrawPipeWanted()) {
        constant_ring = std::make_unique<ConstantRing>(instance, scheduler);
        // The collector's bindings live until their packet is recorded: only BindBuffers reads
        // them, for that packet (native batches stream their inputs at append).
        if (RingCollector::Enabled()) {
            ring_collector = std::make_unique<RingCollector>();
            ring_collector->Start(&RingCollectOne, this);
            if (const char* env = std::getenv("BB_COLLECT_AFTER_B"); env && env[0] == '1') {
                ring_collector->SetReached(
                    [](void* context, u64 position) {
                        return static_cast<Rasterizer*>(context)->DrawPipeReached(position);
                    },
                    [](void* context, VAddr address, u8* out, u64 size) {
                        static_cast<Rasterizer*>(context)->memory->CopySparseMemory(address, out,
                                                                                     size);
                    },
                    [](void* context, VAddr address, u64 size) {
                        auto& self = *static_cast<Rasterizer*>(context);
                        size = self.memory->ClampRangeSize(address, size);
                        return size ? int(self.buffer_cache.IsRegionGpuModified(address, size)) : -1;
                    });
            }
        } else if (ConstantRing::CopierEnabled()) {
            constant_ring->StartCopier(
                [](void* context, u64 source, u8* destination, u64 size) {
                    static_cast<Core::MemoryManager*>(context)->CopySparseMemory(
                        VAddr(source), destination, size);
                },
                memory);
        }
        draw_pipe = std::make_unique<DrawPipe>(&RunDrawPacket, this);
        BbPerfMon::SetPipeCounters(&draw_pipe->drain_cycles, &draw_pipe->busy_cycles);
        draw_pipe->idle_context = this;
        draw_pipe->on_idle = [](void* self) {
            auto& r = *static_cast<Rasterizer*>(self);
            r.scheduler.FlushOpenBatch(); // stage B ran dry: an open run of batched draws goes
            r.scheduler.KickOwed();
        };
        scheduler.batch_flush = &FlushDrawBatchHook;
        scheduler.batch_flush_context = this;
    }
    // bbport: this thread joins the texture binding helper before it changes image state.
    runtime.SetImageAccessHook(&JoinBindHelper, this);
    scheduler.SetSubmitCallback([this](Vulkan::SubmitInfo& info) {
        object_motion->FlushPairing(); // the motion parameters this submission's draws read
        runtime.FlushBarriers(GuestSync::SiteSubmit);
        buffer_cache.SubmitPendingArenaBinds(info);
    });
    static Rasterizer* busy_check;
    busy_check = this;
    g_draw_pipe_busy = [] { return busy_check->OnStageA() && !busy_check->DrawPipeIdle(); };
    g_drain_draw_pipe = [] { busy_check->DrainDrawPipe(); };
    // bbport (U2 chapter 1 train flash, 2026-11-03; from ffc0de23): copy shaders run on the CPU are pipelined to the
    // recording thread, their destination a pending write until it has run them. The SRT walker waits for those
    // (SyncSrtReads), but descriptors read through a table pointer elsewhere (Info::ReadUdRegDirect: the vertex
    // attribute V#s the pipeline is selected by) did not: the GPU thread took the V#s of the draw before, and the
    // train's platform was drawn with them for a frame. Such a read of a pending write waits for it (drain).
    // BB_UD_READ_SYNC=0: as before.
    static const bool ud_read_sync = [] {
        const char* env = std::getenv("BB_UD_READ_SYNC");
        return !(env && env[0] == '0');
    }();
    // The same reads on a draw-preparation worker are recorded with the prepared draw and checked again before it
    // is used (PipelineCache::TryPreparedPipeline).
    g_prepared_read_pending = [](VAddr address, u64 size) {
        return busy_check->OnStageA() && !busy_check->DrawPipeIdle() && busy_check->PendingWriteOverlaps(address, size);
    };
    // bbport (still draws): the workers' still keys take in the write counts of the regions a draw's buffers lie in.
    g_guest_write_epoch = [](VAddr address, u64 size) { return busy_check->buffer_cache.WriteEpoch(address, size); };
    if (ud_read_sync) {
        Shader::g_ud_table_read = [](u64 address, u64 size) {
            if (CaptureDirectRead(address, size)) {
                return;
            }
            if (busy_check->OnStageA() && !busy_check->DrawPipeIdle() &&
                busy_check->PendingWriteOverlaps(address, size)) {
                static std::atomic<u64> drains{0};
                const u64 n = drains.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n <= 4 || !(n & (n - 1))) {
                    std::printf("Descriptor read: %#llx (%llu bytes) waits for a pending write (%llu so far)\n",
                                static_cast<unsigned long long>(address), static_cast<unsigned long long>(size),
                                static_cast<unsigned long long>(n));
                }
                busy_check->DrainDrawPipe();
            }
        };
    }
    Shader::g_srt_read_check = [](const Shader::SrtReadLog& log) {
        return busy_check->SyncSrtReads(log);
    };
    // bbport (U3 chapter 14 red deck trim, 2026-11-13): where the recording thread was when a walk began. A copy it
    // finished after the walk read the tables (U3's ship matrices, copied every frame) was no longer pending when the
    // walk was checked, and the walk kept the old bytes: the depth pass drew the ship where it was a frame before and
    // the colour pass's equal depth test failed over the deck (red). BB_SRT_WALK_SNAPSHOT=0: as before.
    static const bool walk_snapshot = [] {
        const char* env = std::getenv("BB_SRT_WALK_SNAPSHOT");
        return !(env && env[0] == '0');
    }();
    if (walk_snapshot) {
        Shader::g_srt_walk_begin = [] {
            if (busy_check->draw_pipe && busy_check->OnStageA()) {
                busy_check->srt_walk_start = busy_check->draw_pipe->Consumed();
            }
        };
    }
}

extern "C" void BbLateWriteNoteKind(u64 address, u64 size, u32 kind); // diagnosis, below
extern "C" void BbHleReadCheck(u64 address, u64 size, const char* what); // diagnosis, below
extern "C" std::FILE* HlePairLogFile();                                      // diagnosis, below

bool Rasterizer::SyncSrtReads(const Shader::SrtReadLog& log) {
    // Only the GPU thread reads back: the walks ahead of it (prepared draws) are walked again
    // there before they are used.
    if (!OnStageA()) {
        for (u32 i = 0; i < std::min(log.count, Shader::SrtReadLogCapacity); ++i) {
            BbHleReadCheck(log.reads[i].address, log.reads[i].bytes, "a table walk off the command thread");
        }
        return false;
    }
    const u32 count = std::min(log.count, Shader::SrtReadLogCapacity);
    for (u32 i = 0; i < count; ++i) {
        if (log.reads[i].address) {
            BbLateWriteNoteKind(log.reads[i].address, log.reads[i].bytes, 2); // BB_LATE_WRITE_CHECK: table walks
        }
    }
    // Writes stage B finished after the walk began count as pending here (the walk may have read before them).
    struct CapScope {
        Rasterizer& r;
        ~CapScope() {
            r.pending_done_cap = ~0ull;
        }
    } cap_scope{*this};
    if (Shader::g_srt_walk_begin) {
        pending_done_cap = srt_walk_start;
    }
    // Stale pointers in the tables log addresses outside guest memory: the range set check
    // below is safe for any address (the page tracker is not).
    // One lock for all the reads (each took and released the set's lock: ~4% of stage A).
    const bool written = buffer_cache.IsAnyRangeGpuWritten(count, [&log](u32 i) {
        return std::pair<VAddr, u64>{log.reads[i].address, log.reads[i].bytes};
    });
    bool pending = false;
    for (u32 i = 0; i < count && !pending; ++i) {
        const auto& read = log.reads[i];
        // A write still queued for the recording thread (a copy shader run there on the CPU
        // writes guest memory): the walk waits for it.
        pending = read.address && PendingWriteOverlaps(read.address, read.bytes);
    }
    // bbport (U2 chapter 1 train flash, 2026-11-03): the log holds 64 reads and a full one stops counting (the walker
    // code is in players' shader caches, so it stays as it is): reads past the 64th were never checked. A full log
    // waits as well when any write is still pending. BB_SRT_FULL_LOG_SYNC=0: as before.
    static const bool full_log_sync = [] {
        const char* env = std::getenv("BB_SRT_FULL_LOG_SYNC");
        return !(env && env[0] == '0');
    }();
    if (!pending && full_log_sync && log.count >= Shader::SrtReadLogCapacity &&
        PendingWriteOverlaps(0x10'0000'0000ull, 0xEC'0000'0000ull)) {
        pending = true;
        static std::atomic<u64> full_waits{0};
        const u64 n = full_waits.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 4 || !(n & (n - 1))) {
            std::printf("Resource tables: a walk filled its read log (64 reads) while writes were pending: it waits "
                        "(%llu so far)\n",
                        static_cast<unsigned long long>(n));
        }
    }
    if (!written) {
        if (pending) {
            DrainDrawPipe();
            for (u32 i = 0; i < count; ++i) {
                const auto& read = log.reads[i];
                if (read.address && buffer_cache.IsRangeGpuWritten(read.address, read.bytes)) {
                    buffer_cache.ReadMemory(read.address, read.bytes, false, true);
                }
            }
            return true;
        }
        // Diagnosis (BB_HLE_PAIR_LOG): a walk used as it is: "R <stage A head> <address> <size> <us>".
        if (auto* f = HlePairLogFile()) {
            const long long us = std::chrono::duration_cast<std::chrono::microseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count();
            for (u32 i = 0; i < count; ++i) {
                if (log.reads[i].address) {
                    std::fprintf(f, "R %llu %llx %llu %lld\n", static_cast<unsigned long long>(draw_pipe->Head()),
                                 static_cast<unsigned long long>(log.reads[i].address),
                                 static_cast<unsigned long long>(log.reads[i].bytes), us);
                }
            }
        }
        return false;
    }
    static const bool sync = [] {
        const char* env = std::getenv("BB_SRT_SYNC");
        return !(env && env[0] == '0');
    }();
    static u32 reports = 0;
    if (++reports <= 8 || (reports & 1023) == 0) {
        for (u32 i = 0; i < count; ++i) {
            const auto& read = log.reads[i];
            if (read.address && buffer_cache.IsRangeGpuWritten(read.address, read.bytes)) {
                std::printf("Resource tables: %#llx (%llu bytes) read by a shader holds GPU data%s "
                            "(%u so far)\n",
                            static_cast<unsigned long long>(read.address),
                            static_cast<unsigned long long>(read.bytes),
                            sync ? ": read back" : "", reports);
                break;
            }
        }
    }
    if (!sync) {
        return false;
    }
    DrainDrawPipe();
    for (u32 i = 0; i < count; ++i) {
        const auto& read = log.reads[i];
        if (read.address && buffer_cache.IsRangeGpuWritten(read.address, read.bytes)) {
            buffer_cache.ReadMemory(read.address, read.bytes, false, true);
        }
    }
    return true;
}

Rasterizer::~Rasterizer() {
    if (hdr_settings_buffer) {
        vmaDestroyBuffer(instance.GetAllocator(), hdr_settings_buffer, hdr_settings_allocation);
    }
}

// bbport: scene HDR (TemporalUpscaler::HdrScene, gpu/hdr/README.md). The tone pass is drawn again
// with its HDR replacement into the Tone shadow (the peak and paper-white nits in a buffer at the
// replacement's settings binding); the pass after it again with the Tone shadow in place of its
// input (binding 2) into the Scene shadow, through its RGBA16F variant: the game's own math
// (distortion, overlays, the 2.2 power) on the HDR values. Same constants, buffers and render
// area; the game's own draws are untouched. From moistman7's PR #156 to BilalReloaded's port.
void Rasterizer::RecordHdrShadow(const GraphicsPipeline& pipeline, const RenderState& state,
                                 bool is_indexed, u32 num_indices, u32 num_instances,
                                 u32 first_vertex, u32 first_instance) {
    using Shadow = TemporalUpscaler::HdrShadow;
    const vk::Pipeline handle = pipeline.HdrHandle();
    const auto* ps = pipeline.GetStages()[u32(Shader::SwStage::Fragment)];
    if (!handle || !ps || !upscaler->HdrScene() || state.num_color_attachments != 1 ||
        pipeline.SplitSets()) {
        return;
    }
    Pipeline::DescriptorWrites writes = set_writes;
    vk::DescriptorBufferInfo settings_info{};
    vk::DescriptorImageInfo tone_info{};
    vk::DescriptorImageInfo blur_info{};
    Shadow which{};
    if (pipeline.GetHdrRole() == GraphicsPipeline::HdrRole::Tone) {
        // The menu's HDR settings (BbHdr::Tuning) change live: each change takes the next slot
        // of a ring, so frames still in flight keep reading the values they were recorded with.
        constexpr u32 slots = 64;
        if (!hdr_settings_buffer) {
            const u32 align = u32(std::max<vk::DeviceSize>(instance.StorageMinAlignment(), 256));
            hdr_settings_stride = u32((sizeof(BbHdr::Tuning) + align - 1) / align * align);
            const VkBufferCreateInfo buffer_info = static_cast<VkBufferCreateInfo>(
                vk::BufferCreateInfo{.size = vk::DeviceSize(hdr_settings_stride) * slots,
                                     .usage = vk::BufferUsageFlagBits::eStorageBuffer});
            const VmaAllocationCreateInfo alloc_info{
                .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                         VMA_ALLOCATION_CREATE_MAPPED_BIT,
                .usage = VMA_MEMORY_USAGE_AUTO,
            };
            VkBuffer buffer{};
            VmaAllocationInfo mapped{};
            if (vmaCreateBuffer(instance.GetAllocator(), &buffer_info, &alloc_info, &buffer,
                                &hdr_settings_allocation, &mapped) != VK_SUCCESS ||
                !mapped.pMappedData) {
                return;
            }
            hdr_settings_buffer = vk::Buffer{buffer};
            hdr_settings_mapped = mapped.pMappedData;
            hdr_settings_slot = slots - 1;
        }
        const BbHdr::Tuning tuning = BbHdr::Current();
        if (!hdr_settings_written ||
            std::memcmp(&tuning, &hdr_settings_last, sizeof(tuning)) != 0) {
            hdr_settings_slot = (hdr_settings_slot + 1) % slots;
            const vk::DeviceSize offset = vk::DeviceSize(hdr_settings_slot) * hdr_settings_stride;
            std::memcpy(static_cast<u8*>(hdr_settings_mapped) + offset, &tuning, sizeof(tuning));
            vmaFlushAllocation(instance.GetAllocator(), hdr_settings_allocation, offset,
                               sizeof(tuning));
            hdr_settings_last = tuning;
            hdr_settings_written = true;
        }
        settings_info = {hdr_settings_buffer,
                         vk::DeviceSize(hdr_settings_slot) * hdr_settings_stride,
                         sizeof(BbHdr::Tuning)};
        writes.push_back({.dstBinding = pipeline.HdrSettingsBinding(),
                          .descriptorCount = 1,
                          .descriptorType = vk::DescriptorType::eStorageBuffer,
                          .pBufferInfo = &settings_info});
        which = Shadow::Tone;
    } else if (upscaler->HdrPostPass(ps->pgm_hash)) {
        tone_info = {.imageView = upscaler->ToneShadowView(),
                     .imageLayout = vk::ImageLayout::eGeneral};
        // The game's motion blur of this frame run again on the HDR values (RecordHdrBlurShadow):
        // its result in place of the 8-bit one at binding 3, which the pass adds where things
        // move (else that part of the picture was the SDR frame, clipped at paper white).
        const bool blur = upscaler->HdrShadowWasDrawn(Shadow::Blur2);
        blur_info = {.imageView = blur ? upscaler->HdrShadowView(Shadow::Blur2) : vk::ImageView{},
                     .imageLayout = vk::ImageLayout::eGeneral};
        bool swapped = false;
        for (auto& write : writes) {
            if (write.dstBinding == 2 && write.descriptorCount == 1 &&
                write.descriptorType == vk::DescriptorType::eSampledImage) {
                write.pImageInfo = &tone_info;
                swapped = true;
            }
            if (blur && write.dstBinding == 3 && write.descriptorCount == 1 &&
                write.descriptorType == vk::DescriptorType::eSampledImage) {
                write.pImageInfo = &blur_info;
            }
        }
        if (!swapped) {
            static bool noted = false;
            if (!noted) {
                noted = true;
                std::printf("HDR: the pass after the tone pass reads no image at binding 2: no "
                            "scene HDR\n");
            }
            return;
        }
        which = Shadow::Scene;
    } else {
        return;
    }
    const auto target = upscaler->HdrShadowTarget(which, state.width, state.height);
    scheduler.EndRendering();
    const auto shadow_barrier = [&](vk::ImageLayout old_layout, vk::PipelineStageFlags2 src,
                                    vk::AccessFlags2 src_access, vk::PipelineStageFlags2 dst,
                                    vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = src,
            .srcAccessMask = src_access,
            .dstStageMask = dst,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = target.image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        scheduler.Record([b](vk::CommandBuffer cmdbuf) {
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
        });
    };
    shadow_barrier(vk::ImageLayout::eUndefined, vk::PipelineStageFlagBits2::eAllCommands,
                   vk::AccessFlagBits2::eMemoryRead,
                   vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                   vk::AccessFlagBits2::eColorAttachmentWrite);
    RenderState shadow = state;
    shadow.color_attachments[0].image_view = target.view;
    shadow.color_attachments[0].image_layout = vk::ImageLayout::eGeneral;
    shadow.color_attachments[0].is_clear = 0;
    shadow.depth_stencil_attachment.depth_clear = false;
    shadow.depth_stencil_attachment.stencil_clear = false;
    scheduler.BeginRendering(shadow);
    pipeline.BindResources(writes, push_data);
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, handle);
        if (is_indexed) {
            cmdbuf.drawIndexed(num_indices, num_instances, 0, s32(first_vertex), first_instance);
        } else {
            cmdbuf.draw(num_indices, num_instances, first_vertex, first_instance);
        }
    });
    scheduler.EndRendering();
    shadow_barrier(vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                   vk::AccessFlagBits2::eColorAttachmentWrite,
                   vk::PipelineStageFlagBits2::eAllCommands,
                   vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderStorageRead |
                       vk::AccessFlagBits2::eTransferRead);
    upscaler->HdrShadowDrawn(which);
}

// bbport: NVIDIA's DLSS-FG Programming Guide (p.17): with frame generation the game's motion blur
// is shortened by the multiplier (1/2 for 2x, 1/4 for 4x): a game frame then stands for 1/n of
// the time it did, and at full length the generated frames interpolate smeared pixels with the
// sharp geometry's motion vectors (faces smeared in fast turns, Native before the
// post-processing, where no accumulation softens the blur any more). The blur (compute
// 19367542, all three games; the setup pass before it only marks where things move) steps along
// each pixel's motion v (pixels: its velocity times constants 4 and 5) for a length of
// max(0, c12 |v|^2 + c13) / |v| pixels, at most 18, if above a threshold (constants 8, 15):
// constants 12 and 13 times the factor make that length, and with it the steps, the factor
// times as long; nothing else reads them. The dispatch binds a copy of its constants with the
// two scaled (from the constant ring's copy, or guest memory as the buffer cache reads it),
// laid out as bound (the same offset before them); the HDR shadow's run of it uses the same.
// Frame generation off, paused (above ~165 FPS) or not generating: the game's own constants.
// BB_FG_MOTION_BLUR_SCALE=0: the blur at full length with frame generation (comparison).
__attribute__((target("sse4.1"))) static void StreamLoad(__m128i* out, __m128i* from, u32 blocks);
void Rasterizer::ScaleMotionBlur(const Shader::Info& cs) {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_FG_MOTION_BLUR_SCALE");
        return !(env && env[0] == '0');
    }();
    const u32 generated = g_frame_gen_shown.load(std::memory_order_relaxed);
    const u32 multiplier = enabled ? generated + 1 : 1;
    static u32 told_multiplier = 1;
    static int tells = 0;
    if (multiplier != told_multiplier && tells < 12) {
        ++tells;
        told_multiplier = multiplier;
        if (multiplier > 1) {
            std::printf("Frame generation: the game's motion blur at 1/%u (NVIDIA's rule)\n",
                        multiplier);
        } else {
            std::printf("Frame generation: the game's motion blur at full length (no frames "
                        "generated)\n");
        }
        std::fflush(stdout);
    }
    if (!enabled && generated) {
        static bool noted = false;
        if (!noted) {
            noted = true;
            std::printf("Frame generation: the game's motion blur at full length "
                        "(BB_FG_MOTION_BLUR_SCALE=0)\n");
            std::fflush(stdout);
        }
    }
    if (multiplier == 1) {
        return;
    }
    const auto skip = [](const char* why) {
        static int noted = 0;
        if (noted++ < 3) {
            std::printf("Frame generation: motion blur left at full length (%s)\n", why);
            std::fflush(stdout);
        }
    };
    if (cs.buffers.empty() || cs.buffers[0].IsSpecial() || cs.buffers[0].is_written) {
        skip("other constant binding");
        return;
    }
    vk::WriteDescriptorSet* write = nullptr;
    for (auto& candidate : set_writes) {
        if (candidate.dstBinding == 0 && candidate.descriptorCount == 1 &&
            candidate.descriptorType == vk::DescriptorType::eStorageBuffer &&
            candidate.pBufferInfo) {
            write = &candidate;
            break;
        }
    }
    // Constants read: 4..15 (the blur), at the shader's offset into its binding.
    constexpr u32 ScaledFirst = 12, ScaledLast = 13, MaxBytes = 1024;
    const u32 adjust = push_data.buf_offsets[0];
    std::array<u8, MaxBytes + 256> bytes{};
    u32 size = 0;
    if (const RingBinding* ring = num_ring_stages ? FindRingBinding(cs, 0) : nullptr) {
        // The constant ring is write-combined memory: streaming loads.
        size = std::min<u32>(ring->size, MaxBytes) & ~15u;
        if (adjust == 0 && size >= 16 && (ring->offset & 15) == 0) {
            StreamLoad(reinterpret_cast<__m128i*>(bytes.data()),
                       reinterpret_cast<__m128i*>(constant_ring->Data(ring->offset)), size / 16);
        } else {
            size = 0;
        }
    } else {
        const auto sharp = ComputeSharp(cs, 0);
        size = u32(std::min<u64>(sharp.GetSize(), MaxBytes));
        if (!sharp.base_address || size == 0 ||
            buffer_cache.IsRegionGpuModified(sharp.base_address, size) ||
            !runtime_memory_read_backing(sharp.base_address, bytes.data() + adjust, size)) {
            size = 0;
        } else {
            size += adjust;
        }
    }
    if (!write || size < adjust + (ScaledLast + 1) * 4) {
        skip("constants not readable");
        return;
    }
    const float factor = 1.0f / float(multiplier);
    for (u32 k = ScaledFirst; k <= ScaledLast; ++k) {
        float value;
        std::memcpy(&value, bytes.data() + adjust + k * 4, 4);
        value *= factor;
        std::memcpy(bytes.data() + adjust + k * 4, &value, 4);
    }
    static int shown = 0;
    if (shown++ < 2) {
        float c12, c13;
        std::memcpy(&c12, bytes.data() + adjust + 48, 4);
        std::memcpy(&c13, bytes.data() + adjust + 52, 4);
        std::printf("Frame generation: motion blur constants 12/13 now %g %g (x%g)\n", c12, c13,
                    factor);
        std::fflush(stdout);
    }
    auto& stream = buffer_cache.GetStreamBuffer();
    const u64 offset = stream.Copy(bytes.data(), size, instance.StorageMinAlignment());
    blur_scale_info = vk::DescriptorBufferInfo{stream.Handle(), offset, size};
    write->pBufferInfo = &blur_scale_info;
}

// bbport (scene HDR): the game's motion blur between the tone pass and the pass after it, in all
// three games: compute 006d71bb (8x8 groups) reads the tone pass output (binding 3) and writes the
// half-size colour with a blur weight from the motion vectors (binding 4); 19367542 blurs that
// (reads binding 2, writes binding 3); the pass after the tone pass adds the result. Each is
// recorded again right after the game's own, with the HDR shadows in place of its 8-bit images:
// Tone -> Blur1 -> Blur2, which that pass's HDR copy reads (RecordHdrShadow). Same constants,
// buffers and groups; the game's dispatches are untouched.
void Rasterizer::RecordHdrBlurShadow(const ComputePipeline& pipeline, u64 cs_hash, u32 groups_x,
                                     u32 groups_y, u32 groups_z) {
    using Shadow = TemporalUpscaler::HdrShadow;
    Shadow out{}, in{};
    if (!upscaler->HdrBlurPass(cs_hash, out, in)) {
        return;
    }
    const bool first = out == Shadow::Blur1;
    const u32 in_binding = first ? 3 : 2, out_binding = first ? 4 : 3;
    const auto [tone_w, tone_h] = upscaler->HdrShadowSize(Shadow::Tone);
    const u32 w = (tone_w + 1) / 2, h = (tone_h + 1) / 2;
    Pipeline::DescriptorWrites writes = set_writes;
    const vk::DescriptorImageInfo in_info{.imageView = upscaler->HdrShadowView(in),
                                          .imageLayout = vk::ImageLayout::eGeneral};
    const auto target = upscaler->HdrShadowTarget(out, w, h);
    const vk::DescriptorImageInfo out_info{.imageView = target.view,
                                           .imageLayout = vk::ImageLayout::eGeneral};
    u32 found = 0;
    for (auto& write : writes) {
        if (write.descriptorCount != 1) {
            continue;
        }
        if (write.dstBinding == in_binding &&
            write.descriptorType == vk::DescriptorType::eSampledImage) {
            write.pImageInfo = &in_info;
            found |= 1;
        } else if (write.dstBinding == out_binding &&
                   write.descriptorType == vk::DescriptorType::eStorageImage) {
            write.pImageInfo = &out_info;
            found |= 2;
        }
    }
    if (found != 3) {
        static bool noted = false;
        if (!noted) {
            noted = true;
            std::printf("HDR: motion blur pass %08x has other bindings: the blur stays 8-bit\n",
                        u32(cs_hash));
        }
        return;
    }
    const vk::Image image = target.image;
    const auto barrier = [&](vk::ImageLayout old_layout, vk::PipelineStageFlags2 src,
                             vk::AccessFlags2 src_access, vk::PipelineStageFlags2 dst,
                             vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = src,
            .srcAccessMask = src_access,
            .dstStageMask = dst,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        scheduler.Record([b](vk::CommandBuffer cmdbuf) {
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
        });
    };
    barrier(vk::ImageLayout::eUndefined, vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eMemoryRead, vk::PipelineStageFlagBits2::eComputeShader,
            vk::AccessFlagBits2::eShaderStorageWrite);
    pipeline.BindResources(writes, push_data);
    const vk::Pipeline handle = pipeline.Handle();
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, handle);
        cmdbuf.dispatch(groups_x, groups_y, groups_z);
    });
    barrier(vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
            vk::AccessFlagBits2::eShaderStorageWrite, vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderSampledRead);
    upscaler->HdrShadowDrawn(out);
    static bool told = false;
    if (!told && out == Shadow::Blur2) {
        told = true;
        std::printf("HDR: the motion blur runs on the HDR scene too (%ux%u)\n", w, h);
        std::fflush(stdout);
    }
}

inline const AmdGpu::Regs& Rasterizer::Regs() const {
    return stage_regs ? *stage_regs : liverpool->regs;
}

inline AmdGpu::CbDbExtent Rasterizer::CbExtent(u32 index) const {
    return stage_regs ? pipe_cb_extent[index] : liverpool->last_cb_extent[index];
}

inline const AmdGpu::ComputeProgram& Rasterizer::CsRegs() const {
    return stage_cs ? *stage_cs : liverpool->GetCsRegs();
}

inline AmdGpu::CbDbExtent Rasterizer::DbExtent() const {
    return stage_regs ? pipe_db_extent : liverpool->last_db_extent;
}

namespace {
/// A tile mode the GPU has (0-26, 31): a T# with another (27-30) is garbage, a resource table read before the
/// game filled it (it reached GetArrayMode's unreachable and stopped the game: tile mode 28, 2026-11-11).
bool IsKnownTileMode(AmdGpu::TileMode mode) {
    const u32 value = static_cast<u32>(mode);
    return value <= static_cast<u32>(AmdGpu::TileMode::Thick3DXThick) ||
           mode == AmdGpu::TileMode::DisplayLinearGeneral;
}
/// magic_enum::enum_contains, from a table: it scans every enumerator (per texture per draw).
bool IsKnownFormat(AmdGpu::DataFormat data_fmt, AmdGpu::NumberFormat num_fmt) {
    static const auto tables = [] {
        std::pair<std::array<bool, 256>, std::array<bool, 256>> t{};
        for (const auto value : magic_enum::enum_values<AmdGpu::DataFormat>()) {
            if (static_cast<u32>(value) < 256) {
                t.first[static_cast<u32>(value)] = true;
            }
        }
        for (const auto value : magic_enum::enum_values<AmdGpu::NumberFormat>()) {
            if (static_cast<u32>(value) < 256) {
                t.second[static_cast<u32>(value)] = true;
            }
        }
        return t;
    }();
    const u32 d = static_cast<u32>(data_fmt), n = static_cast<u32>(num_fmt);
    return d < 256 && n < 256 && tables.first[d] && tables.second[n];
}
} // namespace

bool Rasterizer::FilterDraw() {
    const auto& regs = Regs();
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::EliminateFastClear) {
        // Clears the render target if FCE is launched before any draws
        EliminateFastClear();
        return false;
    }
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::FmaskDecompress) {
        // TODO: check for a valid MRT1 to promote the draw to the resolve pass.
        LOG_TRACE(Render_Vulkan, "FMask decompression pass skipped");
        ScopedMarkerInsert("FmaskDecompress");
        return false;
    }
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Resolve) {
        LOG_TRACE(Render_Vulkan, "Resolve pass");
        Resolve();
        return false;
    }
    if (regs.primitive_type == AmdGpu::PrimitiveType::None) {
        LOG_TRACE(Render_Vulkan, "Primitive type 'None' skipped");
        ScopedMarkerInsert("PrimitiveTypeNone");
        return false;
    }

    const bool cb_disabled =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;
    const auto depth_copy =
        regs.depth_render_override.force_z_dirty && regs.depth_render_override.force_z_valid &&
        regs.depth_buffer.DepthValid() && regs.depth_buffer.DepthWriteValid() &&
        regs.depth_buffer.DepthAddress() != regs.depth_buffer.DepthWriteAddress();
    const auto stencil_copy =
        regs.depth_render_override.force_stencil_dirty &&
        regs.depth_render_override.force_stencil_valid && regs.depth_buffer.StencilValid() &&
        regs.depth_buffer.StencilWriteValid() &&
        regs.depth_buffer.StencilAddress() != regs.depth_buffer.StencilWriteAddress();
    if (cb_disabled && (depth_copy || stencil_copy)) {
        // Games may disable color buffer and enable force depth/stencil dirty and valid to
        // do a copy from one depth-stencil surface to another, without a pixel shader.
        // We need to detect this case and perform the copy, otherwise it will have no effect.
        LOG_TRACE(Render_Vulkan, "Performing depth-stencil override copy");
        DepthStencilCopy(depth_copy, stencil_copy);
        return false;
    }

    return true;
}

template <typename... Parts>
VideoCore::ImageId Rasterizer::FindTargetMemoized(VideoCore::TextureCache::ImageDesc& desc,
                                                  LastTarget& last, auto&& make_desc,
                                                  const Parts&... parts) {
    static_assert((sizeof(Parts) + ...) <= 256, "target memo key too large");
    std::array<u8, 256> key{};
    u32 key_size = 0;
    const auto append = [&](const auto& part) {
        std::memcpy(key.data() + key_size, &part, sizeof(part));
        key_size += sizeof(part);
    };
    (append(parts), ...);
    const u64 generation = texture_cache.RegistryGeneration();
    const bool memo_enabled = !BbToggle::Disabled(BbToggle::TextureBindingMemo);
    if (memo_enabled && last.generation == generation && last.key_size == key_size &&
        std::memcmp(last.key.data(), key.data(), key_size) == 0) {
        texture_cache.MarkFound(last.image_id);
        return last.image_id;
    }
    const auto remember = [&](VideoCore::ImageId image_id) {
        last.key = key;
        last.key_size = key_size;
        last.generation = generation;
        last.image_id = image_id;
    };
    u64 hash = 0xCBF29CE484222325ull;
    for (u32 i = 0; i < key_size; i += 8) {
        u64 word;
        std::memcpy(&word, key.data() + i, 8);
        hash = (hash ^ word) * 0x100000001B3ull;
        hash ^= hash >> 29;
    }
    auto& memo = target_memo[hash % target_memo.size()];
    if (memo.generation == generation && memo.key_size == key_size &&
        std::memcmp(memo.key.data(), key.data(), key_size) == 0 && memo_enabled) {
        desc = memo.desc;
        texture_cache.MarkFound(memo.image_id);
        remember(memo.image_id);
        return memo.image_id;
    }
    make_desc();
    const VideoCore::ImageId image_id = texture_cache.FindImage(desc);
    if (generation == texture_cache.RegistryGeneration()) {
        memo.key = key;
        memo.key_size = key_size;
        memo.generation = generation;
        memo.image_id = image_id;
        memo.desc = desc;
        remember(image_id);
    } else {
        last.generation = ~0ULL;
    }
    return image_id;
}

void Rasterizer::PrepareRenderState(const GraphicsPipeline* pipeline) {
    // Prefetch render targets to handle overlaps with bound textures (e.g. mipgen)
    const auto& key = pipeline->GetGraphicsKey();
    const auto& regs = Regs();
    if (regs.color_control.degamma_enable) {
        LOG_WARNING(Render_Vulkan, "Color buffers require gamma correction");
    }

    const bool skip_cb_binding =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;
    for (s32 cb = 0; cb < std::bit_width(key.mrt_mask); ++cb) {
        auto& [image_id, desc] = cb_descs[cb];
        const auto& col_buf = regs.color_buffers[cb];
        const u32 target_mask = regs.color_target_mask.GetMask(cb);
        if (skip_cb_binding || !col_buf || !target_mask || (key.mrt_mask & (1 << cb)) == 0) {
            image_id = {};
            continue;
        }
        const auto& hint = CbExtent(cb);
        const u32 tag = 1;
        image_id = bound_images.emplace_back(FindTargetMemoized(
            desc, last_targets[cb], [&] { std::construct_at(&desc, col_buf, hint); }, tag,
            col_buf, hint));
        auto& image = texture_cache.GetImage(image_id);
        image.binding.is_target = 1u;
    }

    // bbport: depth-tested draws on a full-size depth buffer: the 3D scene; a menu's backdrop
    // into the display buffer: a menu over it (TakeSceneFrame). Under BB_RENDER_RES a
    // full-size depth buffer is nearly the render size: half-resolution passes (particles at
    // 1720x720 for 3440x1440) do not count. (Review 2026-11-27b window W2: the 1280x720 floor is the game's own
    // 1920x1080 only, where it keeps out its 960x540 passes; with a patched size 7/8 of it does, and the floor kept
    // render sizes under 720 rows, 2560x1080 Balanced or 1920x1200 Performance, from ever counting as gameplay.)
    const u32 scene_w = SceneTargetWidth(), scene_h = SceneTargetHeight();
    if (regs.depth_control.depth_enable && regs.depth_buffer.DepthValid() &&
        regs.depth_buffer.Pitch() >= (scene_w ? scene_w * 7 / 8 : 1280u) &&
        regs.depth_buffer.Height() >= (scene_h ? scene_h * 7 / 8 : 720u)) {
        g_frame_scene_draws.fetch_add(1, std::memory_order_relaxed);
    } else if (regs.color_buffers[0] &&
               FrameCapture::IsDisplayBuffer(regs.color_buffers[0].Address())) {
        const auto* ps = pipeline->GetStages()[static_cast<u32>(Shader::SwStage::Fragment)];
        if (ps && MenuBackdropShader(ps->pgm_hash)) {
            g_frame_menu_draws.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if ((regs.depth_control.depth_enable && regs.depth_buffer.DepthValid()) ||
        (regs.depth_control.stencil_enable && regs.depth_buffer.StencilValid())) {
        const auto htile_address = regs.depth_htile_data_base.GetAddress();
        const auto& hint = DbExtent();
        auto& [image_id, desc] = db_desc;
        const u32 tag = 2;
        image_id = bound_images.emplace_back(FindTargetMemoized(
            desc, last_targets[AmdGpu::NUM_COLOR_BUFFERS],
            [&] {
                std::construct_at(&desc, regs.depth_buffer, regs.depth_view, regs.depth_control,
                                  htile_address, hint);
            },
            tag, regs.depth_buffer, regs.depth_view, regs.depth_control, htile_address, hint));
        auto& image = texture_cache.GetImage(image_id);
        image.binding.is_target = 1u;
    } else {
        db_desc.first = {};
    }
    // bbport: the G-buffer pass (5+ color targets) holds the scene depth, and its constants the
    // main camera (shadow passes bind the same layout with the light's camera).
    gbuffer_draw = camera_motion->Enabled() && std::popcount(key.mrt_mask) >= 5 && db_desc.first;
    if (gbuffer_draw) {
        camera_motion->OnGBufferPass(db_desc.first);
    } else if (camera_motion->VelocityMode() && db_desc.first && !camera_motion->Depth()) {
        // Uncharted: no G-buffer of 5 targets. The frame's first pass at the display size that
        // is depth-only (U1's prepass) or draws RGBA16F color (U2's first scene pass) holds the
        // scene depth. The display size: 1920x1080, or the size BB_RENDER_RES patched in.
        const u32 display_w = SceneTargetWidth() ? SceneTargetWidth() : 1920u;
        const u32 display_h = SceneTargetHeight() ? SceneTargetHeight() : 1080u;
        const auto& depth = texture_cache.GetImage(db_desc.first);
        bool scene_pass = !cb_descs[0].first;
        if (cb_descs[0].first) {
            const auto& color = texture_cache.GetImage(cb_descs[0].first);
            scene_pass = color.info.pixel_format == vk::Format::eR16G16B16A16Sfloat &&
                         color.info.size.width == display_w && color.info.size.height == display_h;
        }
        if (scene_pass && depth.info.size.width == display_w && depth.info.size.height == display_h &&
            (depth.info.pixel_format == vk::Format::eD32SfloatS8Uint ||
             depth.info.pixel_format == vk::Format::eD32Sfloat)) {
            camera_motion->OnGBufferPass(db_desc.first);
            upscaler->OnSceneStart(); // the last frame's output-size scene copies are over
        }
    }
    if (upscaler->Enabled() && cb_descs[0].first) {
        upscaler->OnColorTarget(cb_descs[0].first);
    }
    // bbport: scene color: a full-size RGBA16F target drawn with the scene depth.
    if (upscaler->Enabled() && db_desc.first && db_desc.first == camera_motion->Depth() &&
        cb_descs[0].first && std::popcount(key.mrt_mask) <= 2) {
        const auto& color = texture_cache.GetImage(cb_descs[0].first);
        const auto& depth = texture_cache.GetImage(db_desc.first);
        if (color.info.pixel_format == vk::Format::eR16G16B16A16Sfloat &&
            color.info.size.width == depth.info.size.width &&
            color.info.size.height == depth.info.size.height) {
            upscaler->OnSceneColor(cb_descs[0].first);
            // Blended geometry without depth writes (not full-screen passes): transparents and
            // effects start. Blended layers writing depth (decals, wet/blood ground) are
            // surfaces and stay in the history.
            if (regs.blend_control[0].enable && !regs.color_buffers[0].info.blend_bypass &&
                !regs.depth_control.depth_write_enable &&
                (regs.num_indices > 6 || regs.num_instances.NumInstances() > 1)) {
                upscaler->OnBlendedSceneDraw();
            } else if (regs.num_indices <= 6 && regs.num_instances.NumInstances() <= 1) {
                // A full-screen pass over the scene (the fog composite): the transparents are in.
                upscaler->OnSceneComposite();
            }
        }
    }
}

static std::pair<u32, u32> GetDrawOffsets(
    const AmdGpu::Regs& regs, const Shader::Info& info,
    const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader) {
    u32 vertex_offset = regs.index_offset;
    u32 instance_offset = 0;
    if (fetch_shader) {
        if (vertex_offset == 0 && fetch_shader->vertex_offset_sgpr != -1) {
            vertex_offset = info.UserData()[fetch_shader->vertex_offset_sgpr];
        }
        if (fetch_shader->instance_offset_sgpr != -1) {
            instance_offset = info.UserData()[fetch_shader->instance_offset_sgpr];
        }
    }
    return {vertex_offset, instance_offset};
}

void Rasterizer::EliminateFastClear() {
    auto& col_buf = Regs().color_buffers[0];
    if (!col_buf || !col_buf.info.fast_clear) {
        return;
    }
    VideoCore::TextureCache::ImageDesc desc(col_buf, CbExtent(0));
    const auto image_id = texture_cache.FindImage(desc);
    // fix/similar-uploads: not loaded when the CMASK marks it cleared (the clear below follows).
    texture_cache.UpdateColorTarget(image_id, desc, col_buf.CmaskAddress(),
                                    LiverpoolToVK::ColorBufferClearValue(col_buf));
    const auto& image_view = texture_cache.FindRenderTarget(image_id, desc);
    if (!texture_cache.IsMetaCleared(col_buf.CmaskAddress(), col_buf.view.slice_start)) {
        return;
    }
    for (u32 slice = col_buf.view.slice_start; slice <= col_buf.view.slice_max; ++slice) {
        texture_cache.TouchMeta(col_buf.CmaskAddress(), slice, false);
    }
    auto& image = texture_cache.GetImage(image_id);
    const auto clear_value = LiverpoolToVK::ColorBufferClearValue(col_buf);

    ScopeMarkerBegin(fmt::format("EliminateFastClear:MRT={:#x}:M={:#x}", col_buf.Address(),
                                 col_buf.CmaskAddress()));
    runtime.ClearImage(&image, desc.view_info.range, clear_value);
    ScopeMarkerEnd();
}

// bbport: two-stage draw pipeline (vk_draw_pipe.h). Packet layout, 8-byte aligned parts:
// DrawPacket, u16 block indices, u32 block words (RegDirty::BlockWords each), then per stage a
// PacketStage with its user data and flattened user data, then (verification) the full file.
namespace {
enum class PacketKind : u32 { Draw, Task, Dispatch, Special, Indirect, IndirectDispatch };
struct TaskPacket {
    PacketKind kind;
    u32 size;
    Rasterizer::OrderedTask task;
};
// Native batch: the end of a run (Rasterizer::EndNativeRun). The task does nothing; the recording
// thread flushes its open batch before it runs.
static void EndNativeRunTask(Rasterizer&, const u8*) {}
struct DrawPacket {
    PacketKind kind;
    const Pipeline* pipeline;
    const PreparedDraw* prepared;
    u32 index_offset;
    u8 is_indexed;
    u8 regs_reset;
    u16 num_blocks;
    u32 num_stages;
    u32 verify;
    std::array<AmdGpu::CbDbExtent, AmdGpu::NUM_COLOR_BUFFERS> cb_extent;
    AmdGpu::CbDbExtent db_extent;
    u64 ring_end; ///< constant ring position after this packet's copies
    u64 ring_copy_seq; ///< BB_RING_COPIER: the copier's sequence after this packet's copies
    u64 collect_seq;   ///< BB_RING_COLLECTOR: the packet's sequence (0: nothing collected)
};
struct PacketStage {
    const Shader::Info* info;
    VAddr pgm_base;
    u32 ud_size;
    u32 flat_size;
    u32 num_ring;
    u32 pad;
};
constexpr u32 AlignPacket(u32 size) {
    return (size + 7) & ~7u;
}
u32 VerifyInterval() {
    static const u32 interval = [] {
        const char* env = std::getenv("BB_PIPE_VERIFY");
        return env ? static_cast<u32>(std::strtoul(env, nullptr, 10)) : 0u;
    }();
    return interval;
}
} // namespace

bool Rasterizer::DrawPipeWanted() {
    const char* env = std::getenv("BB_DRAW_PIPE");
    if (env && env[0]) {
        return env[0] == '1';
    }
    // Stage B spins while draws flow. Measured ahead with 16 threads (+19%) and with 4 cores /
    // 8 threads (taskset, Steam Deck-like: +18%).
    return BbThreads::Available() >= 8;
}

bool Rasterizer::UseDrawPipe() const {
    return draw_pipe && !host_markers_enabled && !BbToggle::Disabled(BbToggle::DrawPipeline);
}

bool Rasterizer::OnStageA() const {
#ifdef _WIN32
    // bbport (Windows): libc++ compares std::thread::id through winpthreads' pthread_equal,
    // which asks the kernel (GetThreadId) for both threads: two system calls per check, many
    // per draw. The numeric thread id comes from the TEB.
    return static_cast<u32>(gettid()) == liverpool->GetGpuCommandProcessorThreadId();
#else
    return std::this_thread::get_id() == liverpool->GetGpuCommandProcessorThread();
#endif
}

namespace {
/// Stage A: cycles waited per drain site (BB_FRAME_STATS), keyed by function name and line.
std::unordered_map<const char*, std::unordered_map<u32, u64>> drain_sites;
// bbport diagnosis (BB_STAGEB_STATS=1): stage A's cycles per pipelined draw in the pipeline lookup
// (with the check against the prepared draw) and in PostDraw. Stage A only.
u64 g_a_draw_cycles[2]{};
u64 g_a_draws = 0;
} // namespace

void Rasterizer::DrainDrawPipe(u32 reason, u32 line, const char* function) {
    if (!draw_pipe || !OnStageA()) {
        return;
    }
    if (native_run_open) {
        EndNativeRun(); // the batch is recorded before stage A records on its own
    }
    static const bool stats = std::getenv("BB_FRAME_STATS") != nullptr;
    BbTrace::Record(BbTrace::DrainBegin, reason | u64(line) << 16);
    struct DrainEnd {
        ~DrainEnd() { BbTrace::Record(BbTrace::DrainEnd); }
    } drain_end;
    if (!stats) {
        draw_pipe->Drain(reason);
        return;
    }
    const u64 before = draw_pipe->drain_cycles;
    draw_pipe->Drain(reason);
    if (const u64 waited = draw_pipe->drain_cycles - before) {
        drain_sites[function][line] += waited;
    }
}

bool Rasterizer::IsGpuSideThread() const {
    return OnStageA() || DrawPipe::OnStageB();
}

bool Rasterizer::IsGpuSideThreadId(u32 tid) const {
    // The userfaultfd thread handles the fault while the faulting thread waits: without locks
    // only if that thread owns the caches. The GPU command thread does not while the draw
    // recording thread may be running, so its faults take the locked path of guest threads.
    if (draw_pipe) {
        return tid == draw_pipe->StageBThreadId();
    }
    return tid == liverpool->GetGpuCommandProcessorThreadId();
}

// BB_PENDING_FAST=0: the pending write list as before (every entry scanned on each note and each
// overlap check: ~1 M notes and ~0.8 M checks a second over ~100 entries in U3, ~9% of stage A).
static bool PendingFast() {
    static const bool on = [] {
        const char* env = std::getenv("BB_PENDING_FAST");
        return !(env && env[0] == '0');
    }();
    return on;
}

static bool PendingBigList() {
    static const bool on = [] {
        const char* env = std::getenv("BB_PENDING_BIG_LIST");
        return !(env && env[0] == '0');
    }();
    return on;
}

void Rasterizer::PrunePendingWrites() {
    // Stage B's position is a cache line it writes for every packet: read it now and then. An
    // older value only keeps entries a little longer.
    // (With only big writes pending the throttle holds too: they are checked against
    // pending_done, and Reached() decides a hit.)
    if ((pending_refresh++ & 15) == 0 ||
        (pending_first == pending_writes.size() && pending_big_writes.empty())) {
        pending_done = std::min(draw_pipe->Consumed(), pending_done_cap);
    }
    // Positions grow in note order (a merge below only raises a recent entry's: it then leaves
    // later, never too early).
    while (pending_first < pending_writes.size() &&
           pending_writes[pending_first].position <= pending_done) {
        ++pending_first;
    }
    if (pending_first == pending_writes.size()) {
        pending_writes.clear();
        pending_first = 0;
    } else if (pending_first >= 64 && pending_first * 2 >= pending_writes.size()) {
        pending_writes.erase(pending_writes.begin(), pending_writes.begin() + pending_first);
        pending_first = 0;
    }
}

void Rasterizer::NotePendingGpuWrite(VAddr address, u64 size) {
    if (!draw_pipe || !size) {
        return;
    }
    // Draws write the same buffers over and over: an entry for the range only moves on.
    // bbport (U2 chapter 1 train flash, 2026-11-02): Head() is where the packet being prepared
    // starts, and Reached(Head()) holds as soon as the packet before it has run. A write noted by
    // PostDraw before its packet is committed (a draw's or dispatch's written resources) counted
    // as done while that packet had not run: a copy shader the recording thread runs on the CPU
    // (ExecuteScalarCopyHLE) wrote a material constant (0 -> 1.0) after stage A had walked the
    // resource tables holding it into a later draw, and the train's platform flashed white for a
    // frame. Such notes are held and recorded when the packet is committed, at the position after it: done once this
    // packet has run. (One past Head() was not enough: a packet that does not fit at the end of the ring starts at the
    // next lap, so the note still expired early; 62 of 1.8 million copies in 90 s at the train, all at a 16 MiB
    // boundary, enough for a few flashes a minute.) BB_PENDING_NOTE_FIX=0: as before both.
    static const bool note_fix = [] {
        const char* env = std::getenv("BB_PENDING_NOTE_FIX");
        return !(env && env[0] == '0');
    }();
    if (note_fix && notes_before_commit) {
        notes_held.emplace_back(address, size);
        return;
    }
    const u64 position = draw_pipe->Head();
    const VAddr end = address + size;
    if (PendingFast()) {
        PrunePendingWrites();
        ++pending_stats[0];
        const VAddr first_block = address >> 16, last_block = (end - 1) >> 16;
        if (last_block - first_block >= 32 && PendingBigList()) {
            // Done entries go here too: with few overlap checks between notes the list grew.
            std::erase_if(pending_big_writes, [&](const PendingWrite& write) {
                return write.position <= pending_done;
            });
            for (auto& write : pending_big_writes) {
                if (address <= write.end && write.begin <= end) {
                    write.begin = std::min(write.begin, address);
                    write.end = std::max(write.end, end);
                    write.position = position;
                    return;
                }
            }
            pending_big_writes.push_back({address, end, position});
            return;
        }
        if (last_block - first_block >= 32) {
            pending_big = position;
        } else {
            for (VAddr block = first_block; block <= last_block; ++block) {
                pending_blocks[block & 4095] = position;
            }
        }
        // Only the newest entries: the ranges written again are the recent ones, and an older
        // overlapping entry stays correct beside a new one.
        const size_t live = pending_writes.size() - pending_first;
        for (size_t i = 0; i < std::min<size_t>(live, 8); ++i) {
            ++pending_stats[1];
            auto& write = pending_writes[pending_writes.size() - 1 - i];
            if (address <= write.end && write.begin <= end) {
                write.begin = std::min(write.begin, address);
                write.end = std::max(write.end, end);
                write.position = position;
                return;
            }
        }
        pending_writes.push_back({address, end, position});
        return;
    }
    // Entries the recording thread has done go once the list has doubled: PendingWriteOverlaps
    // drops them only when a lookup falls inside the bounds, and the list (scanned for every
    // written binding) grew long between.
    if (pending_writes.size() >= pending_prune_at) {
        std::erase_if(pending_writes, [&](const PendingWrite& write) {
            return draw_pipe->Reached(write.position);
        });
        pending_min = ~VAddr{0};
        pending_max = 0;
        for (const auto& write : pending_writes) {
            pending_min = std::min(pending_min, write.begin);
            pending_max = std::max(pending_max, write.end);
        }
        pending_prune_at = std::max<size_t>(32, pending_writes.size() * 2);
    }
    // Newest first: the recent ranges are the ones written again.
    ++pending_stats[0];
    for (auto it = pending_writes.rbegin(); it != pending_writes.rend(); ++it) {
        ++pending_stats[1];
        auto& write = *it;
        if (address <= write.end && write.begin <= end) {
            write.begin = std::min(write.begin, address);
            write.end = std::max(write.end, end);
            write.position = position;
            pending_min = std::min(pending_min, address);
            pending_max = std::max(pending_max, end);
            return;
        }
    }
    pending_writes.push_back({address, end, position});
    pending_min = std::min(pending_min, address);
    pending_max = std::max(pending_max, end);
}

bool Rasterizer::PendingWriteOverlaps(VAddr address, u64 size) {
    // Notes of the packet being prepared, not recorded yet (CommitHeldNotes).
    for (const auto& [held, held_size] : notes_held) {
        if (address < held + held_size && held < address + size) {
            return true;
        }
    }
    if (PendingFast()) {
        if (pending_writes.empty() && pending_big_writes.empty()) {
            return false;
        }
        PrunePendingWrites();
        const VAddr end = address + size;
        if (!pending_big_writes.empty()) {
            std::erase_if(pending_big_writes, [&](const PendingWrite& write) {
                return write.position <= pending_done;
            });
            for (const auto& write : pending_big_writes) {
                if (address < write.end && write.begin < end && !PendingReached(write.position)) {
                    return true;
                }
            }
        }
        if (pending_first == pending_writes.size()) {
            return false;
        }
        // The blocks first: no write still pending in any block of the range -> none overlaps.
        if (pending_big <= pending_done) {
            const VAddr first_block = address >> 16, last_block = (end - 1) >> 16;
            bool maybe = last_block - first_block >= 32;
            for (VAddr block = first_block; !maybe && block <= last_block; ++block) {
                maybe = pending_blocks[block & 4095] > pending_done;
            }
            if (!maybe) {
                return false;
            }
        }
        ++pending_stats[2];
        pending_stats[3] += pending_writes.size() - pending_first;
        for (size_t i = pending_first; i < pending_writes.size(); ++i) {
            const auto& write = pending_writes[i];
            if (address < write.end && write.begin < end && write.position > pending_done &&
                !PendingReached(write.position)) {
                return true;
            }
        }
        return false;
    }
    if (pending_writes.empty() || address >= pending_max || address + size <= pending_min) {
        return false;
    }
    // Now and then drop entries whose writes the recording thread has done: the bounds shrink.
    if ((++pending_checks & 63) == 0) {
        std::erase_if(pending_writes, [&](const PendingWrite& write) {
            return PendingReached(write.position);
        });
        pending_min = ~VAddr{0};
        pending_max = 0;
        for (const auto& write : pending_writes) {
            pending_min = std::min(pending_min, write.begin);
            pending_max = std::max(pending_max, write.end);
        }
    }
    const VAddr end = address + size;
    ++pending_stats[2];
    pending_stats[3] += pending_writes.size();
    for (const auto& write : pending_writes) {
        if (address < write.end && write.begin < end && !PendingReached(write.position)) {
            return true;
        }
    }
    return false;
}

bool Rasterizer::PendingReached(u64 position) const {
    return position <= std::min(draw_pipe->Consumed(), pending_done_cap);
}

bool Rasterizer::AppendDrawBatch(const GraphicsPipeline* pipeline,
                                 const GraphicsPipeline* variant) {
    auto& b = draw_batch;
    const auto& regs = Regs();
    const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
    const auto* fs = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
    const auto [vertex_offset, instance_offset] =
        GetDrawOffsets(regs, vs, pipeline->GetFetchShader());
    const auto brk = [&](u32 why) {
        ++b.breaks[std::min<u32>(why, 7)];
        return false;
    };
    if (!fs || instance_offset != 0) {
        FlushDrawBatch();
        return brk(0);
    }
    const u32 num_buffers = static_cast<u32>(buffer_infos.size());
    if (num_buffers != fs->buffers.size() + vs.buffers.size()) {
        FlushDrawBatch();
        return brk(1);
    }
    // Same objects: every buffer, image view, sampler, the index buffer and its type.
    u64 key = reinterpret_cast<u64>(pipeline);
    for (const auto& info : buffer_infos) {
        key = key * 0x100000001B3ull ^ reinterpret_cast<u64>(VkBuffer(info.buffer));
        if (info.buffer && info.range == VK_WHOLE_SIZE) {
            FlushDrawBatch();
            return brk(2);
        }
    }
    for (const auto& write : set_writes) {
        if (!write.pImageInfo) {
            continue;
        }
        for (u32 j = 0; j < write.descriptorCount; ++j) {
            const auto& info = write.pImageInfo[j];
            key = key * 0x100000001B3ull ^ reinterpret_cast<u64>(VkImageView(info.imageView)) ^
                  (reinterpret_cast<u64>(VkSampler(info.sampler)) << 1) ^ u64(info.imageLayout);
        }
    }
    // Which part differs from the open run (BB_DRAW_BATCH_DIAG): pipeline, buffers, images.
    const u64 key_images = key;
    key = key * 0x100000001B3ull ^ reinterpret_cast<u64>(VkBuffer(index_bind.handle)) ^
          (u64(index_bind.type) << 3);
    static u64 run_key_images = 0, run_index = 0;
    const u64 this_index = reinterpret_cast<u64>(VkBuffer(index_bind.handle));
    if (!b.commands.empty() && key != b.key) {
        static std::array<u64, 4> parts{};
        static auto window = std::chrono::steady_clock::now();
        parts[pipeline != b.base ? 0 : key_images != run_key_images ? 1 : this_index != run_index ? 2 : 3]++;
        if (const auto now = std::chrono::steady_clock::now(); now - window >= std::chrono::seconds(5)) {
            std::printf("Draw batch object breaks: pipeline %llu, buffers/images %llu, index buffer %llu, other %llu\n",
                        (unsigned long long)parts[0], (unsigned long long)parts[1],
                        (unsigned long long)parts[2], (unsigned long long)parts[3]);
            parts = {};
            window = now;
        }
    }
    if (b.commands.empty() || key != b.key) {
        run_key_images = key_images;
        run_index = this_index;
    }
    std::array<const Shader::Info*, 2> stages{fs, &vs};
    std::array<u32, 2> words{};
    for (u32 s = 0; s < 2; ++s) {
        words[s] = stages[s]->ud_mask.NumRegs() + u32(stages[s]->FlatUserData().size());
    }
    const bool same_push = push_data.xoffset == b.push.xoffset &&
                           push_data.yoffset == b.push.yoffset &&
                           push_data.xscale == b.push.xscale && push_data.yscale == b.push.yscale &&
                           push_data.motion_param == b.push.motion_param &&
                           push_data.scene_size == b.push.scene_size;
    if (!b.commands.empty()) {
        const u32 why = key != b.key            ? 3
                        : !same_push            ? 4
                        : words != b.stage_words ? 5
                        : b.commands.size() >= 512 ? 6
                                                  : 0;
        if (why) {
            ++b.breaks[why];
            FlushDrawBatch();
        }
    }
    if (b.commands.empty()) {
        b.base = pipeline;
        b.variant = variant;
        b.key = key;
        b.push = push_data;
        b.index_buffer = index_bind.handle;
        b.index_type = index_bind.type;
        b.index_size = index_bind.type == vk::IndexType::eUint16 ? 2 : 4;
        b.num_buffers = num_buffers;
        b.stage_buffers = {u32(fs->buffers.size()), u32(vs.buffers.size())};
        b.stage_first = {0, u32(fs->buffers.size())};
        b.stage_words = words;
        b.stage_ud = {fs->ud_mask.NumRegs(), vs.ud_mask.NumRegs()};
        b.fs_bindings = 0;
        for (const auto& write : set_writes) {
            (void)write;
        }
        // The normal variant's fragment bindings: its buffers, images (with their array sizes)
        // and samplers.
        b.fs_bindings = u32(fs->buffers.size()) + u32(fs->samplers.size());
        for (const auto& image : fs->images) {
            b.fs_bindings += image.NumBindings(*fs);
        }
        b.flat_buffer.assign(num_buffers, 0);
        for (u32 s = 0; s < 2; ++s) {
            for (u32 i = 0; i < stages[s]->buffers.size(); ++i) {
                b.flat_buffer[b.stage_first[s] + i] =
                    stages[s]->buffers[i].buffer_type == Shader::BufferType::Flatbuf;
            }
        }
        b.image_writes.clear();
        b.image_infos.clear();
        for (const auto& write : set_writes) {
            if (write.pImageInfo) {
                b.image_writes.push_back(write);
                b.image_infos.insert(b.image_infos.end(), write.pImageInfo,
                                     write.pImageInfo + write.descriptorCount);
            }
        }
        b.first_buffers.assign(buffer_infos.begin(), buffer_infos.end());
        b.first_writes.assign(set_writes.begin(), set_writes.end());
        b.buffers.clear();
        b.data[0].clear();
        b.data[1].clear();
        b.index_offsets.clear();
        ++b.runs;
    }
    for (u32 k = 0; k < num_buffers; ++k) {
        auto info = buffer_infos[k];
        if (info.buffer) {
            const u64 adjust = push_data.buf_offsets[k];
            info.offset += adjust;
            info.range -= adjust;
        }
        b.buffers.push_back(info);
    }
    for (u32 s = 0; s < 2; ++s) {
        const auto ud = stages[s]->UserData();
        for (u32 mask = stages[s]->ud_mask.mask; mask;) {
            const u32 index = std::countr_zero(mask);
            mask &= ~(1U << index);
            b.data[s].push_back(ud[index]);
        }
        const auto flat = stages[s]->FlatUserData();
        b.data[s].insert(b.data[s].end(), flat.begin(), flat.end());
    }
    b.commands.push_back({regs.num_indices, regs.num_instances.NumInstances(), 0,
                          s32(vertex_offset), 0});
    b.index_offsets.push_back(index_bind.offset);
    ++b.batched;
    scheduler.batch_open = true;
    return true;
}

void Rasterizer::FlushDrawBatchHook(void* self) {
    // BB_DRAW_BATCH_DIAG=1: what recorded a command into an open run (the run ends there), by
    // call stack (exe offsets), every 5 s.
    static const bool diag = [] {
        const char* env = std::getenv("BB_DRAW_BATCH_DIAG");
        return env && env[0] == '1';
    }();
    if (diag) {
        static std::map<std::array<u64, 4>, u64> callers;
        static auto window = std::chrono::steady_clock::now();
        void* frames[8]{};
        const u16 count = CaptureStackBackTrace(1, 8, frames, nullptr);
        const auto base = reinterpret_cast<u64>(GetModuleHandleA(nullptr));
        std::array<u64, 4> key{};
        for (u16 i = 0; i < count && i < 4; ++i) {
            key[i] = reinterpret_cast<u64>(frames[i]) - base;
        }
        ++callers[key];
        if (const auto now = std::chrono::steady_clock::now();
            now - window >= std::chrono::seconds(5)) {
            std::vector<std::pair<u64, std::array<u64, 4>>> top;
            for (const auto& [k, n] : callers) {
                top.emplace_back(n, k);
            }
            std::ranges::sort(top, std::greater{});
            for (size_t i = 0; i < top.size() && i < 10; ++i) {
                std::printf("Draw batch ended by: %llu x %llx %llx %llx %llx\n",
                            (unsigned long long)top[i].first, (unsigned long long)top[i].second[0],
                            (unsigned long long)top[i].second[1], (unsigned long long)top[i].second[2],
                            (unsigned long long)top[i].second[3]);
            }
            callers.clear();
            window = now;
        }
    }
    static_cast<Rasterizer*>(self)->FlushDrawBatch();
}

void Rasterizer::FlushDrawBatch() {
    auto& b = draw_batch;
    scheduler.batch_open = false;
    if (b.commands.empty()) {
        return;
    }
    const u32 n = static_cast<u32>(b.commands.size());
    b.run_draws += n;
    const u64 alignment = instance.StorageMinAlignment();
    const u32 nb = b.num_buffers;
    // Per buffer: one view from the lowest to the highest draw's data.
    // A run of one draw: as the normal variant draws it (no table, no indirect draw).
    if (n == 1) {
        size_t buffer_at = 0, image_at = 0;
        for (auto& write : b.first_writes) {
            if (write.pBufferInfo) {
                write.pBufferInfo = b.first_buffers.data() + buffer_at;
                buffer_at += write.descriptorCount;
            } else if (write.pImageInfo) {
                write.pImageInfo = b.image_infos.data() + image_at;
                image_at += write.descriptorCount;
            }
        }
        b.base->BindResources(b.first_writes, b.push);
        if (instance.IsVertexInputDynamicState()) {
            scheduler.Record([](vk::CommandBuffer cmdbuf) {
                cmdbuf.setVertexInputEXT({}, {});
            });
        }
        const auto& c = b.commands[0];
        scheduler.Record([index = b.index_buffer, offset = b.index_offsets[0], type = b.index_type,
                          handle = b.base->Handle(), c](vk::CommandBuffer cmdbuf) {
            cmdbuf.bindIndexBuffer(index, offset, type);
            cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, handle);
            cmdbuf.drawIndexed(c.indexCount, c.instanceCount, 0, c.vertexOffset, 0);
        });
        b.commands.clear();
        b.buffers.clear();
        b.data[0].clear();
        b.data[1].clear();
        b.index_offsets.clear();
        return;
    }
    auto& lo = b.lo;
    auto& hi = b.hi;
    lo.assign(nb, ~u64{0});
    hi.assign(nb, 0);
    for (u32 d = 0; d < n; ++d) {
        for (u32 k = 0; k < nb; ++k) {
            const auto& info = b.buffers[d * nb + k];
            if (!info.buffer || b.flat_buffer[k]) {
                continue;
            }
            lo[k] = std::min(lo[k], Common::AlignDown(info.offset, alignment));
            hi[k] = std::max(hi[k], info.offset + info.range);
        }
    }
    auto& stream = buffer_cache.GetStreamBuffer();
    std::array<u64, 2> table_offset{}, table_bytes{};
    auto& table = b.table;
    for (u32 s = 0; s < 2; ++s) {
        const bool added = b.variant->batch_added_flatbuf[s];
        const u32 nbv = b.stage_buffers[s] + (added ? 1 : 0);
        const u32 stride = nbv + b.stage_words[s];
        table.assign(1, stride);
        for (u32 d = 0; d < n; ++d) {
            for (u32 i = 0; i < b.stage_buffers[s]; ++i) {
                const u32 k = b.stage_first[s] + i;
                const auto& info = b.buffers[d * nb + k];
                table.push_back(info.buffer && !b.flat_buffer[k] ? u32(info.offset - lo[k]) : 0);
            }
            if (added) {
                table.push_back(0);
            }
            const u32* words = b.data[s].data() + size_t(d) * b.stage_words[s];
            table.insert(table.end(), words, words + b.stage_words[s]);
        }
        table_bytes[s] = table.size() * sizeof(u32);
        table_offset[s] = stream.Copy(table.data(), u32(table_bytes[s]), alignment);
    }
    // The variant's bindings: the normal ones, each stage's added flat buffer after its buffers.
    const u32 add0 = b.variant->batch_added_flatbuf[0] ? 1 : 0;
    const u32 add1 = b.variant->batch_added_flatbuf[1] ? 1 : 0;
    auto& infos = b.infos;
    infos.clear();
    infos.reserve(nb + 2); // pointers into it are kept: no reallocation below
    auto& writes = b.writes;
    writes.clear();
    writes.reserve(nb + 2 + b.image_writes.size());
    const auto buffer_write = [&](u32 binding, const vk::DescriptorBufferInfo& info) {
        infos.push_back(info);
        vk::WriteDescriptorSet write{};
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = vk::DescriptorType::eStorageBuffer;
        write.pBufferInfo = &infos.back();
        writes.push_back(write);
    };
    for (u32 s = 0; s < 2; ++s) {
        for (u32 i = 0; i < b.stage_buffers[s]; ++i) {
            const u32 k = b.stage_first[s] + i;
            const u32 binding = s == 0 ? i : b.fs_bindings + add0 + i;
            const auto& first = b.buffers[k];
            if (b.flat_buffer[k]) {
                buffer_write(binding, {stream.Handle(), table_offset[s], table_bytes[s]});
            } else if (!first.buffer) {
                buffer_write(binding, first);
            } else {
                buffer_write(binding, {first.buffer, lo[k], std::max<u64>(hi[k] - lo[k], 4)});
            }
        }
        if (s == 0 ? add0 : add1) {
            const u32 binding = s == 0 ? b.stage_buffers[0] : b.fs_bindings + add0 + b.stage_buffers[1];
            buffer_write(binding, {stream.Handle(), table_offset[s], table_bytes[s]});
        }
    }
    size_t image_at = 0;
    for (auto write : b.image_writes) {
        write.dstBinding += write.dstBinding < b.fs_bindings ? add0 : add0 + add1;
        write.pImageInfo = b.image_infos.data() + image_at;
        image_at += write.descriptorCount;
        writes.push_back(write);
    }
    b.variant->BindResources(writes, b.push);
    if (instance.IsVertexInputDynamicState()) {
        scheduler.Record([](vk::CommandBuffer cmdbuf) {
            cmdbuf.setVertexInputEXT({}, {});
        });
    }
    u64 index_base = ~u64{0};
    for (const u64 offset : b.index_offsets) {
        index_base = std::min(index_base, offset);
    }
    for (u32 d = 0; d < n; ++d) {
        b.commands[d].firstIndex = u32((b.index_offsets[d] - index_base) / b.index_size);
    }
    const u32 command_bytes = n * u32(sizeof(vk::DrawIndexedIndirectCommand));
    const u64 command_offset = stream.Copy(b.commands.data(), command_bytes, 16);
    scheduler.Record([index = b.index_buffer, index_base, type = b.index_type,
                      handle = b.variant->Handle(), indirect = stream.Handle(), command_offset,
                      n](vk::CommandBuffer cmdbuf) {
        cmdbuf.bindIndexBuffer(index, index_base, type);
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, handle);
        cmdbuf.drawIndexedIndirect(indirect, command_offset, n,
                                   sizeof(vk::DrawIndexedIndirectCommand));
    });
    b.commands.clear();
    b.buffers.clear();
    b.data[0].clear();
    b.data[1].clear();
    b.index_offsets.clear();
    static auto window = std::chrono::steady_clock::now();
    if (const auto now = std::chrono::steady_clock::now(); now - window >= std::chrono::seconds(5)) {
        std::printf("Draw batch (5 s): %llu candidates, %llu batched in %llu runs (%.1f each); "
                    "breaks: other %llu, buffers %llu, whole %llu, objects %llu, push %llu, "
                    "words %llu, full %llu\n",
                    (unsigned long long)b.candidates, (unsigned long long)b.batched,
                    (unsigned long long)b.runs,
                    b.runs ? double(b.run_draws) / double(b.runs) : 0.0,
                    (unsigned long long)b.breaks[0], (unsigned long long)b.breaks[1],
                    (unsigned long long)b.breaks[2], (unsigned long long)b.breaks[3],
                    (unsigned long long)b.breaks[4], (unsigned long long)b.breaks[5],
                    (unsigned long long)b.breaks[6]);
        b.candidates = b.batched = b.runs = b.run_draws = 0;
        b.breaks = {};
        window = now;
    }
}

// Diagnosis (U2 train flash, 2026-11-02): BB_NO_WRITE_NOTES=1: buffers a draw writes are not noted as
// pending GPU writes (as with the constant ring off); BB_NOTE_WRITES_RING_OFF=1: with the ring off they
// are noted all the same (NoteWrittenBuffers).
static bool NoWriteNotes() {
    static const bool on = [] {
        const char* env = std::getenv("BB_NO_WRITE_NOTES");
        return env && env[0] == '1';
    }();
    return on;
}
// bbport (U2 train flash, 2026-11-02): images a draw or dispatch writes (storage images) are pending
// GPU writes too: stage A's reads of that memory (resource tables walked ahead, constants) wait for
// them like for written buffers. The range is an over-estimate (pitch x height x depth x layers,
// doubled for mips and tile padding): a larger range only waits more. BB_NOTE_WRITTEN_IMAGES=0: off.
static bool NoteWrittenImagesOn() {
    static const bool on = [] {
        const char* env = std::getenv("BB_NOTE_WRITTEN_IMAGES");
        return !(env && env[0] == '0');
    }();
    return on;
}
static u64 WrittenImageBytes(const AmdGpu::Image& tsharp) {
    const u64 bpp = std::max<u32>(8, AmdGpu::NumBitsPerElement(tsharp.GetDataFmt())) / 8;
    const u64 pitch = std::max<u64>(tsharp.Pitch(), u64(tsharp.width) + 1);
    const u64 depth = tsharp.GetType() == AmdGpu::ImageType::Color3D ? u64(tsharp.depth) + 1 : 1;
    return 2 * pitch * (u64(tsharp.height) + 1) * depth * std::max<u32>(1, tsharp.NumLayers()) * bpp;
}

static bool NoteWritesRingOff() {
    static const bool on = [] {
        const char* env = std::getenv("BB_NOTE_WRITES_RING_OFF");
        return env && env[0] == '1';
    }();
    return on;
}

// Diagnosis (U2 train flash, 2026-11-02): BB_RING_IGNORE_PENDING=1: the constant ring copies a range
// even when a write still queued for the recording thread overlaps it (copied now, not late).
static bool RingIgnorePending() {
    static const bool on = [] {
        const char* env = std::getenv("BB_RING_IGNORE_PENDING");
        return env && env[0] == '1';
    }();
    return on;
}
// BB_RING_SKIP_PAGE=<hex address>: the ring leaves ranges touching that 4 KiB page to the late copy;
// BB_RING_SKIP_RANGE=<hex lo>-<hex hi>: the same for a whole range.
static bool RingSkipsPage(VAddr address, u64 size) {
    static const std::pair<VAddr, VAddr> range = [] {
        if (const char* env = std::getenv("BB_RING_SKIP_RANGE")) {
            char* end;
            const VAddr lo = std::strtoull(env, &end, 16);
            const VAddr hi = *end == '-' ? std::strtoull(end + 1, nullptr, 16) : lo;
            return std::pair<VAddr, VAddr>{lo, hi};
        }
        if (const char* env = std::getenv("BB_RING_SKIP_PAGE")) {
            const VAddr page = std::strtoull(env, nullptr, 16) & ~0xfffull;
            return std::pair<VAddr, VAddr>{page, page + 0x1000};
        }
        return std::pair<VAddr, VAddr>{0, 0};
    }();
    return range.second && address < range.second && range.first < address + size;
}

// Diagnosis (U2 train flicker, 2026-11-03; first bad commit ffc0de23): BB_HLE_READ_WATCH=1: the destinations of the
// copy shaders run on the CPU are registered while queued for the recording thread (until it has run them); reads of
// them from any other thread are printed with their call stack ("HLE read watch: ...", first 300).
namespace HleReadWatch {
struct Range {
    VAddr lo, hi;
    u64 position;
    u32 shader;
};
static std::mutex mutex;
static std::vector<Range> ranges;
static std::atomic<u32> count{0};
static DrawPipe* pipe = nullptr;
static bool Enabled() {
    static const bool on = [] {
        const char* env = std::getenv("BB_HLE_READ_WATCH");
        return env && env[0] == '1';
    }();
    return on;
}
// BB_HLE_PAIR_LOG=<file>: "N <packet> <shader> <address> <size>" per note, "W <packet> <shader> <address> <size>"
// per copy write (packet = the draw pipe position the packet starts at), to pair them offline.
static std::FILE* PairLog() {
    static std::FILE* f = [] {
        const char* path = std::getenv("BB_HLE_PAIR_LOG");
        return path && *path ? std::fopen(path, "w") : nullptr;
    }();
    return f;
}
static void Add(DrawPipe* p, VAddr lo, u64 size, u64 position, u32 shader) {
    std::scoped_lock lk{mutex};
    if (auto* f = PairLog()) {
        std::fprintf(f, "N %llu %08x %llx %llu\n", static_cast<unsigned long long>(position - 1), shader,
                     static_cast<unsigned long long>(lo), static_cast<unsigned long long>(size));
    }
    pipe = p;
    std::erase_if(ranges, [](const Range& r) { return pipe->Reached(r.position); });
    ranges.push_back({lo, lo + size, position, shader});
    count.store(u32(ranges.size()), std::memory_order_release);
}
} // namespace HleReadWatch

// Diagnosis (U2 train flicker, 2026-11-03): BB_HLE_SRC_CHECK=1: a copy shader's source is hashed when the command
// thread queues the copy and again when the recording thread runs it (through the backing view, at most 16 KiB);
// sources that changed in between print "S <packet> <src> <bytes> <dst> <pending at queue time> <us queued> <us run>"
// into BB_HLE_PAIR_LOG (the copy took newer data than the GPU would have).
namespace HleSrcCheck {
struct Entry {
    VAddr src;
    u64 bytes;
    u64 hash;
    bool pending;
    long long us;
};
static std::mutex mutex;
static std::map<u64, std::vector<Entry>> queued;
static std::atomic<u64> checked{0}, changed{0}, missing{0};
static bool Enabled() {
    static const bool on = [] {
        const char* env = std::getenv("BB_HLE_SRC_CHECK");
        return env && env[0] == '1';
    }();
    return on;
}
static long long NowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
static bool Hash(VAddr address, u64 bytes, u64& hash) {
    static thread_local std::vector<u8> buffer;
    buffer.resize(bytes);
    if (!runtime_memory_read_backing(address, buffer.data(), bytes)) {
        return false;
    }
    u64 h = 0xcbf29ce484222325ull;
    for (u64 i = 0; i < bytes; ++i) {
        h = (h ^ buffer[i]) * 0x100000001b3ull;
    }
    hash = h;
    return true;
}
static void Queue(u64 position, VAddr src, u64 bytes, bool pending) {
    bytes = std::min<u64>(bytes, 16384);
    u64 hash = 0;
    if (!Hash(src, bytes, hash)) {
        return;
    }
    std::scoped_lock lk{mutex};
    queued[position].push_back({src, bytes, hash, pending, NowUs()});
}
} // namespace HleSrcCheck

extern "C" void BbHleSrcCheck(unsigned long long src, unsigned long long dst) {
    if (!HleSrcCheck::Enabled() || !HleReadWatch::pipe) {
        return;
    }
    const u64 position = HleReadWatch::pipe->Consumed();
    HleSrcCheck::Entry entry{};
    bool found = false;
    {
        std::scoped_lock lk{HleSrcCheck::mutex};
        auto& q = HleSrcCheck::queued;
        q.erase(q.begin(), q.lower_bound(position));
        const auto it = q.find(position);
        if (it != q.end()) {
            for (auto e = it->second.begin(); e != it->second.end(); ++e) {
                if (e->src == src) {
                    entry = *e;
                    it->second.erase(e);
                    found = true;
                    break;
                }
            }
        }
    }
    if (!found) {
        HleSrcCheck::missing.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    u64 hash = 0;
    if (!HleSrcCheck::Hash(src, entry.bytes, hash)) {
        return;
    }
    const u64 n = HleSrcCheck::checked.fetch_add(1, std::memory_order_relaxed) + 1;
    if (hash != entry.hash) {
        const u64 c = HleSrcCheck::changed.fetch_add(1, std::memory_order_relaxed) + 1;
        if (auto* f = HleReadWatch::PairLog()) {
            std::scoped_lock lk{HleReadWatch::mutex};
            std::fprintf(f, "S %llu %llx %llu %llx %d %lld %lld\n", static_cast<unsigned long long>(position), src,
                         static_cast<unsigned long long>(entry.bytes), dst, entry.pending ? 1 : 0, entry.us,
                         HleSrcCheck::NowUs());
        }
        if (c <= 20 || (c & 1023) == 0) {
            std::printf("HLE source check: source %#llx changed between queue and run (%llu of %llu, %llu unmatched)\n",
                        src, static_cast<unsigned long long>(c), static_cast<unsigned long long>(n),
                        static_cast<unsigned long long>(HleSrcCheck::missing.load()));
        }
    } else if ((n & 65535) == 0) {
        std::printf("HLE source check: %llu checked, %llu changed, %llu unmatched\n", static_cast<unsigned long long>(n),
                    static_cast<unsigned long long>(HleSrcCheck::changed.load()),
                    static_cast<unsigned long long>(HleSrcCheck::missing.load()));
    }
}

/// perf11: whether BbHleReadCheck can do anything (BB_HLE_READ_WATCH=1), read once by its callers.
extern "C" bool BbHleReadWatchOn() {
    return HleReadWatch::Enabled();
}

extern "C" void BbHleReadCheck(u64 address, u64 size, const char* what) {
    if (!HleReadWatch::Enabled() || HleReadWatch::count.load(std::memory_order_acquire) == 0 || !address || !size ||
        DrawPipe::OnStageB()) {
        return;
    }
    u32 shader = 0;
    VAddr lo = 0, hi = 0;
    {
        std::scoped_lock lk{HleReadWatch::mutex};
        for (const auto& r : HleReadWatch::ranges) {
            if (address < r.hi && r.lo < address + size && !HleReadWatch::pipe->Reached(r.position)) {
                shader = r.shader;
                lo = r.lo;
                hi = r.hi;
                break;
            }
        }
    }
    if (!shader) {
        return;
    }
    static std::atomic<u32> printed{0};
    if (printed.fetch_add(1, std::memory_order_relaxed) >= 300) {
        return;
    }
    void* frames[10]{};
    const u16 n = CaptureStackBackTrace(1, 10, frames, nullptr);
    const auto base = reinterpret_cast<u64>(GetModuleHandleA(nullptr));
    std::string stack;
    for (u16 i = 0; i < n; ++i) {
        stack += fmt::format(" {:x}", reinterpret_cast<u64>(frames[i]) - base);
    }
    std::printf("HLE read watch: %s reads %#llx+%llu (thread '%s') while copy shader %08x's write to %#llx-%#llx "
                "is still queued; at%s\n",
                what, static_cast<unsigned long long>(address), static_cast<unsigned long long>(size),
                Common::GetCurrentThreadName().c_str(), shader, static_cast<unsigned long long>(lo),
                static_cast<unsigned long long>(hi), stack.c_str());
}

extern "C" std::FILE* HlePairLogFile() {
    return HleReadWatch::Enabled() ? HleReadWatch::PairLog() : nullptr;
}

/// Recording thread, at a copy shader's write: the range it writes should lie in one noted when the copy was queued.
extern "C" void BbHleWriteCheck(unsigned long long address, unsigned long long size, unsigned hash) {
    if (!HleReadWatch::Enabled()) {
        return;
    }
    static std::atomic<u64> writes{0}, unnoted{0};
    const u64 w = writes.fetch_add(1, std::memory_order_relaxed) + 1;
    bool covered = false;
    VAddr near_lo = 0, near_hi = 0;
    {
        std::scoped_lock lk{HleReadWatch::mutex};
        if (auto* f = HleReadWatch::PairLog(); f && HleReadWatch::pipe) {
            std::fprintf(f, "W %llu %08x %llx %llu %lld\n",
                         static_cast<unsigned long long>(HleReadWatch::pipe->Consumed()), hash, address, size,
                         static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                    std::chrono::steady_clock::now().time_since_epoch())
                                                    .count()));
        }
        for (const auto& r : HleReadWatch::ranges) {
            if (r.lo <= address && address + size <= r.hi) {
                covered = true;
                break;
            }
            if (r.shader == hash) {
                near_lo = r.lo;
                near_hi = r.hi;
            }
        }
    }
    if (!covered) {
        const u64 u = unnoted.fetch_add(1, std::memory_order_relaxed) + 1;
        if (u <= 200 || !(u & (u - 1))) {
            std::printf("HLE write check: copy shader %08x writes %#llx+%llu, NOT covered by a pending note (%llu of %llu "
                        "writes; a note of this shader: %#llx-%#llx)\n",
                        hash, address, size, static_cast<unsigned long long>(u), static_cast<unsigned long long>(w),
                        static_cast<unsigned long long>(near_lo), static_cast<unsigned long long>(near_hi));
        }
    }
}

void Rasterizer::QueueRingCandidates(const Shader::Info& stage, const PreparedDraw* prepared,
                                     u32 stage_index) {
    const PreparedStage* prepared_stage = nullptr;
    if (prepared && !BbToggle::Disabled(BbToggle::PreparedResources)) {
        for (u32 i = 0; i < prepared->num_stages; ++i) {
            const auto& candidate = prepared->stages[i];
            if (&candidate.program->info == &stage &&
                candidate.num_buffers == stage.buffers.size()) {
                prepared_stage = &candidate;
                break;
            }
        }
    }
    for (u32 index = 0; index < stage.buffers.size(); ++index) {
        const auto& desc = stage.buffers[index];
        if (desc.IsSpecial()) {
            if (desc.buffer_type == Shader::BufferType::Flatbuf &&
                !stage.flattened_ud_buf.empty()) {
                ring_collector->AddBytes(stage_index, index, stage.flattened_ud_buf.data(),
                                         stage.flattened_ud_buf.size() * sizeof(u32));
            }
            continue;
        }
        const auto vsharp = prepared_stage ? prepared_stage->buffer_sharps[index]
                                           : desc.GetSharp(stage);
        const VAddr address = vsharp.base_address;
        const u64 size = vsharp.GetSize();
        if (address == 0 || size == 0) {
            continue;
        }
        if (desc.is_written) {
            if (!NoWriteNotes()) {
                NotePendingGpuWrite(address, memory->ClampRangeSize(address, size));
            }
            if (HleReadWatch::Enabled() && IsGuestMemoryShaderHLE(stage.pgm_hash)) {
                // The copy runs from the tables as they are when the recording thread gets there; the address
                // registered is the one this thread sees (prepared or walked now).
                HleReadWatch::Add(draw_pipe.get(), address, memory->ClampRangeSize(address, size),
                                  draw_pipe->Head() + 1, u32(stage.pgm_hash));
            }
            continue;
        }
        if (HleSrcCheck::Enabled() && IsGuestMemoryShaderHLE(stage.pgm_hash)) {
            HleReadWatch::pipe = draw_pipe.get();
            HleSrcCheck::Queue(draw_pipe->Head(), address, memory->ClampRangeSize(address, size),
                               PendingWriteOverlaps(address, size));
        }
        // Unclamped here (the collector clamps): a larger range only skips more.
        if (size > VideoCore::BufferCache::STREAM_THRESHOLD || RingSkipsPage(address, size) ||
            (!RingIgnorePending() && PendingWriteOverlaps(address, size))) {
            continue;
        }
        // Diagnosis (U2 train flicker, 2026-11-02): BB_RING_EARLY_GPU=1 also skips GPU-modified ranges here, at
        // stage A's time, as the path without the collector does (the collector checks again when it copies).
        static const bool early_gpu = [] {
            const char* env = std::getenv("BB_RING_EARLY_GPU");
            return env && env[0] == '1';
        }();
        if (early_gpu && buffer_cache.IsRegionGpuModified(address, memory->ClampRangeSize(address, size))) {
            continue;
        }
        ring_collector->Add(stage_index, index, address, size, draw_pipe->Head());
    }
}

// Diagnosis (U2 train flicker, 2026-11-02): BB_LATE_WRITE_CHECK=<microseconds>: every guest range the ring collector
// copies is hashed there (address, size, time); a checker thread reads it again that long after the copy (through the
// backing view: no faults) and prints the ranges that changed since ("Late write: ..."), with steady-clock times to
// line them up with BB_FLASH_TIMES. BB_LATE_WRITE_RANGE=<hex lo>-<hex hi> limits the ranges checked.
namespace LateWriteCheck {
struct Entry {
    u64 address;
    u64 hash;
    s64 t_us;
    u32 size;
    u32 kind; ///< 0 ring copy, 1 deferred guest copy (texture upload or stream copy)
    u64 snapshot; ///< BB_LATE_WRITE_WATCH: index of its copy-time bytes
};
static std::mutex note_mutex;
static const bool watch = std::getenv("BB_LATE_WRITE_WATCH") != nullptr;
constexpr u64 SnapCount = 4096;
static std::vector<u8> snapshots;
static u64 snapshot_next = 0;
static s64 NowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
static const s64 delay_us = [] {
    const char* env = std::getenv("BB_LATE_WRITE_CHECK");
    return env ? std::strtoll(env, nullptr, 10) : 0ll;
}();
static const std::pair<u64, u64> range = [] {
    if (const char* env = std::getenv("BB_LATE_WRITE_RANGE")) {
        char* end;
        const u64 lo = std::strtoull(env, &end, 16);
        const u64 hi = *end == '-' ? std::strtoull(end + 1, nullptr, 16) : ~0ull;
        return std::pair{lo, hi};
    }
    return std::pair{0ull, ~0ull};
}();
constexpr u64 Size = 1u << 22;
static std::vector<Entry> entries;
static std::atomic<u64> head{0};
static bool Enabled() {
    return delay_us > 0;
}
static void Checker() {
    Common::SetCurrentThreadName("bb:LateWrite");
    u64 tail = 0, changed = 0, checked = 0, skipped = 0;
    std::vector<u8> bytes;
    for (;;) {
        const u64 h = head.load(std::memory_order_acquire);
        if (h - tail > Size / 2) {
            skipped += h - Size / 2 - tail;
            tail = h - Size / 2;
        }
        if (tail == h) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            continue;
        }
        const Entry e = entries[tail % Size];
        const s64 wait = e.t_us + delay_us - NowUs();
        if (wait > 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(std::min<s64>(wait, 1000)));
            continue;
        }
        ++tail;
        bytes.resize(e.size);
        if (!runtime_memory_read_backing(e.address, bytes.data(), e.size)) {
            continue;
        }
        ++checked;
        // BB_LATE_WRITE_LOG=<file>: every change, one line each ("copy time us, address, size"); else the first
        // 50000 to stdout.
        static std::FILE* out = [] {
            const char* path = std::getenv("BB_LATE_WRITE_LOG");
            return path && *path ? std::fopen(path, "w") : nullptr;
        }();
        if (XXH3_64bits(bytes.data(), e.size) != e.hash) {
            ++changed;
            // BB_LATE_WRITE_WATCH: ranges up to 4 KiB keep their copy-time bytes; the changed dwords are listed.
            if (out && watch && e.size <= 4096) {
                const u8* before = snapshots.data() + (e.snapshot % SnapCount) * 4096;
                std::string diff;
                u32 shown = 0;
                for (u32 b = 0; b + 4 <= e.size; b += 4) {
                    u32 was, is;
                    std::memcpy(&was, before + b, 4);
                    std::memcpy(&is, bytes.data() + b, 4);
                    if (was != is && shown++ < 24) {
                        diff += fmt::format(" +{:x}:{:08x}>{:08x}", b, was, is);
                    }
                }
                std::fprintf(out, "%lld %llx %u %u%s\n", static_cast<long long>(e.t_us),
                             static_cast<unsigned long long>(e.address), e.size, e.kind, diff.c_str());
                goto next;
            }
            if (out) {
                std::fprintf(out, "%lld %llx %u %u\n", static_cast<long long>(e.t_us),
                             static_cast<unsigned long long>(e.address), e.size, e.kind);
            } else if (changed <= 50000) {
                std::printf("Late write: %#llx size %u changed within %lld us of its ring copy (copied at %lld us)\n",
                            static_cast<unsigned long long>(e.address), e.size,
                            static_cast<long long>(delay_us), static_cast<long long>(e.t_us));
            }
        }
    next:
        if (!(checked & ((1u << 22) - 1))) {
            std::printf("Late write check: %llu checked, %llu changed, %llu skipped\n",
                        static_cast<unsigned long long>(checked), static_cast<unsigned long long>(changed),
                        static_cast<unsigned long long>(skipped));
        }
    }
}
// BB_LATE_WRITE_KINDS=<mask> (1 ring copies, 2 deferred guest copies; default both), BB_LATE_WRITE_MAX=<bytes>
// (largest range checked, default 1 MiB), BB_LATE_WRITE_SKIP=<hex page> (a page left out).
static const u32 kinds_mask = [] {
    const char* env = std::getenv("BB_LATE_WRITE_KINDS");
    return env ? u32(std::strtoul(env, nullptr, 0)) : 3u;
}();
static const u64 max_size = [] {
    const char* env = std::getenv("BB_LATE_WRITE_MAX");
    return env ? std::strtoull(env, nullptr, 0) : u64(1) << 20;
}();
static const u64 skip_page = [] {
    const char* env = std::getenv("BB_LATE_WRITE_SKIP");
    return env ? std::strtoull(env, nullptr, 16) & ~0xfffull : 0ull;
}();
// BB_LATE_WRITE_MIN=<bytes> (smallest range checked), BB_LATE_WRITE_SAMPLE=<n> (one copy in n is checked).
static const u64 min_size = [] {
    const char* env = std::getenv("BB_LATE_WRITE_MIN");
    return env ? std::strtoull(env, nullptr, 0) : 0ull;
}();
static const u64 sample = [] {
    const char* env = std::getenv("BB_LATE_WRITE_SAMPLE");
    return env ? std::max<u64>(1, std::strtoull(env, nullptr, 0)) : 1ull;
}();
static std::atomic<u64> sample_counter{0};
static void Note(VAddr address, u64 size, u32 kind = 0) {
    if (address < range.first || address >= range.second || size > max_size || size < min_size ||
        !(kinds_mask >> kind & 1) || (skip_page && address < skip_page + 0x1000 && skip_page < address + size)) {
        return;
    }
    if (sample > 1 && sample_counter.fetch_add(1, std::memory_order_relaxed) % sample != 0) {
        return;
    }
    std::scoped_lock lk{note_mutex};
    static const bool started = [] {
        entries.resize(Size);
        if (watch) {
            snapshots.resize(SnapCount * 4096);
        }
        std::thread(Checker).detach();
        return true;
    }();
    (void)started;
    const u64 h = head.load(std::memory_order_relaxed);
    u64 snapshot = 0;
    if (watch && size <= 4096) {
        snapshot = snapshot_next++;
        std::memcpy(snapshots.data() + (snapshot % SnapCount) * 4096, reinterpret_cast<const void*>(address), size);
    }
    entries[h % Size] = {address, XXH3_64bits(reinterpret_cast<const void*>(address), size), NowUs(),
                         static_cast<u32>(size), kind, snapshot};
    head.store(h + 1, std::memory_order_release);
}
} // namespace LateWriteCheck

/// Deferred guest copies (BufferCache::RunGuestCopy) report to the same check.
extern "C" void BbLateWriteNote(u64 address, u64 size) {
    if (LateWriteCheck::Enabled()) {
        LateWriteCheck::Note(address, size, 1);
    }
}
/// Kind 2: stage A's resource table walks (SyncSrtReads, needs the SRT read check on).
extern "C" void BbLateWriteNoteKind(u64 address, u64 size, u32 kind) {
    if (LateWriteCheck::Enabled()) {
        LateWriteCheck::Note(address, size, kind);
    }
}

__attribute__((target("sse4.1"))) static void StreamLoad(__m128i* out, __m128i* from, u32 blocks) {
    for (u32 k = 0; k < blocks; ++k) {
        out[k] = _mm_stream_load_si128(from + k);
    }
}

// BB_RING_CHECK (diagnosis): a host copy of the constant ring, at the same offsets.
static u8* RingCheckShadow() {
    static std::vector<u8> shadow = [] {
        std::vector<u8> bytes;
        // BB_RING_CHECK=2: the host copy (it slows the collector, which hid the train flicker);
        // 1: the check reads the ring with streaming loads instead.
        const char* env = std::getenv("BB_RING_CHECK");
        if (env && env[0] == '2') {
            bytes.resize(ConstantRing::Capacity);
        }
        return bytes;
    }();
    return shadow.empty() ? nullptr : shadow.data();
}

bool Rasterizer::RingCollectOne(void* context, VAddr address, u64& size, const u8* source,
                                u64& ring_offset, u64& ring_end) {
    auto& self = *static_cast<Rasterizer*>(context);
    if (!source) {
        size = self.memory->ClampRangeSize(address, size);
        if (size == 0 || self.buffer_cache.IsRegionGpuModified(address, size)) {
            return false;
        }
        // bbport (experiment; BB_RING_SELECT=1: on): only bytes the CPU wrote since their last
        // upload are copied into the ring. Unchanged ones are bound from the buffer cache: no
        // upload there, and the same binding draw after draw (U3: a full ring, failing ~170k
        // allocations/s, ran 5% faster than a ring big enough for all or no ring at all).
        static const bool select = [] {
            const char* env = std::getenv("BB_RING_SELECT");
            return env && env[0] == '1';
        }();
        if (select && !self.buffer_cache.IsRegionCpuModified(address, size)) {
            return false;
        }
        VideoCore::NoteAsyncAccess("constant ring copy", address, size, false, true);
    }
    static const u64 alignment = std::max<u64>(self.instance.StorageMinAlignment(),
                                               self.instance.UniformMinAlignment());
    const auto offset = self.constant_ring->Allocate(size, alignment);
    if (!offset) {
        return false;
    }
    u8* dst = self.constant_ring->Data(*offset);
    if (u8* shadow = RingCheckShadow()) {
        // BB_RING_CHECK: the bytes also go into a host copy of the ring (the ring itself is
        // write-combined memory: the check's reads of it ran the game at 1 fps).
        if (source) {
            std::memcpy(shadow + *offset, source, size);
        } else {
            self.memory->CopySparseMemory(address, shadow + *offset, size);
        }
        std::memcpy(dst, shadow + *offset, size);
    } else if (source) {
        std::memcpy(dst, source, size);
    } else {
        self.memory->CopySparseMemory(address, dst, size);
        if (LateWriteCheck::Enabled()) {
            LateWriteCheck::Note(address, size);
        }
    }
    self.constant_ring->Flush(*offset, size);
    ring_offset = *offset;
    ring_end = self.constant_ring->Position();
    return true;
}

void Rasterizer::CollectRingBindings(const Shader::Info& stage, const PreparedDraw* prepared,
                           boost::container::static_vector<RingBinding, Shader::NUM_BUFFERS>& out) {
    const PreparedStage* prepared_stage = nullptr;
    if (prepared && !BbToggle::Disabled(BbToggle::PreparedResources)) {
        for (u32 i = 0; i < prepared->num_stages; ++i) {
            const auto& candidate = prepared->stages[i];
            if (&candidate.program->info == &stage &&
                candidate.num_buffers == stage.buffers.size()) {
                prepared_stage = &candidate;
                break;
            }
        }
    }
    const u64 alignment = std::max<u64>(instance.StorageMinAlignment(),
                                        instance.UniformMinAlignment());
    const auto copy = [&](u32 index, const void* source, VAddr address, u64 size) {
        const auto offset = constant_ring->Allocate(size, alignment);
        if (!offset) {
            return;
        }
        u8* dst = constant_ring->Data(*offset);
        if (source) {
            std::memcpy(dst, source, size);
        } else if (ConstantRing::CopierEnabled()) {
            constant_ring->QueueCopy(address, dst, size); // flushed by the copier
            out.push_back({index, static_cast<u32>(size), *offset, address});
            return;
        } else {
            memory->CopySparseMemory(address, dst, size);
        }
        constant_ring->Flush(*offset, size);
        out.push_back({index, static_cast<u32>(size), *offset, address});
    };
    for (u32 index = 0; index < stage.buffers.size(); ++index) {
        const auto& desc = stage.buffers[index];
        if (desc.IsSpecial()) {
            if (desc.buffer_type == Shader::BufferType::Flatbuf &&
                !stage.flattened_ud_buf.empty()) {
                copy(index, stage.flattened_ud_buf.data(), 0,
                     stage.flattened_ud_buf.size() * sizeof(u32));
            }
            continue;
        }
        const auto vsharp = prepared_stage ? prepared_stage->buffer_sharps[index]
                                           : desc.GetSharp(stage);
        const VAddr address = vsharp.base_address;
        if (address == 0 || vsharp.GetSize() == 0) {
            continue;
        }
        const u64 size = memory->ClampRangeSize(address, vsharp.GetSize());
        if (desc.is_written) {
            NotePendingGpuWrite(address, size);
            continue;
        }
        // The stream path of BufferCache::ObtainBuffer, taken here: small, read-only, not
        // written by the GPU (now or by work still queued for the recording thread).
        if (size == 0 || size > VideoCore::BufferCache::STREAM_THRESHOLD ||
            buffer_cache.IsRegionGpuModified(address, size) || RingSkipsPage(address, size) ||
            (!RingIgnorePending() && PendingWriteOverlaps(address, size))) {
            continue;
        }
        VideoCore::NoteAsyncAccess("constant ring copy", address, size, false, true);
        copy(index, nullptr, address, size);
    }
}

/// bbport: the temporal upscaler's sub-pixel jitter for a draw with this depth buffer. The
/// upscaler takes the whole frame as jittered and shifts it back, so whatever is composited into
/// the scene must carry the jitter too: U3 draws particles and blowing sand into a depth buffer
/// of half the scene's size (856x352 at 1712x704), and without it that layer shook by the jitter
/// every frame around the rifle and dunes of the title screen (only ~17 of ~200 depth-tested
/// draws a frame were jittered). Half-size targets get half the shift (twice the pixel size);
/// shadow maps and other sizes none. Other depth buffers of the scene's size get the full shift:
/// U1 copies the scene depth to a second buffer and draws its decals against that (the soot on
/// the boat's hatch at the start), and unjittered they z-fought the jittered floor in it.
/// bbport (kj2223's fork, github.com/kj2223/uncharted_pc-fixes, GPL-2.0-or-later): full-screen
/// passes that rebuild positions from the scene depth through an interpolated texture coordinate
/// (BB_JITTER_PS=<pixel shader hash>,..., run.py: U1's sun shadow pass f614041e) get the scene's
/// jitter. Unjittered, they reconstructed each pixel from depth rendered a fraction of a pixel
/// away, so the shadows moved against the geometry with every jitter step and flickered under
/// DLSS, FSR and TAA.
static bool JitterFullScreenPass(u64 hash) {
    static const std::vector<u32> listed = [] {
        std::vector<u32> list;
        if (const char* env = std::getenv("BB_JITTER_PS")) {
            for (const char* p = env; *p;) {
                char* end;
                const u64 value = std::strtoull(p, &end, 16);
                if (end == p) {
                    break;
                }
                list.push_back(u32(value));
                p = *end == ',' ? end + 1 : end;
            }
        }
        return list;
    }();
    return std::find(listed.begin(), listed.end(), u32(hash)) != listed.end();
}

std::array<float, 2> Rasterizer::SceneJitterFor(VideoCore::ImageId depth) {
    const auto scene_depth = camera_motion->Depth();
    if (!scene_depth || !depth) {
        return {};
    }
    const auto jitter = upscaler->Jitter();
    if (depth == scene_depth) {
        return jitter;
    }
    const auto& scene = texture_cache.GetImage(scene_depth).info.size;
    const auto& size = texture_cache.GetImage(depth).info.size;
    if (size.width == scene.width && size.height == scene.height) {
        return jitter;
    }
    const bool half = size.width == scene.width / 2 && size.height == scene.height / 2;
    // Quarter size: U3's particles and smoke at a 4K game size (colour 73 with depth 13), half the render size at
    // DLSS Performance; unjittered, that layer shook by the jitter against the jittered scene. BB_JITTER_QUARTER=0: off.
    static const bool quarter_on = [] {
        const char* env = std::getenv("BB_JITTER_QUARTER");
        return !(env && env[0] == '0');
    }();
    const bool quarter = quarter_on && size.width == scene.width / 4 && size.height == scene.height / 4;
    if (!half && !quarter) {
        return {};
    }
    // The jitter is in the scene's drawn pixels (its stand-ins' while the scene is reduced); this pass's own are its
    // target's times target_scale (its stand-in's size while reduced, the native size otherwise: a half-size pass left
    // native beside a reduced scene has the scene's pixel size, not half of it).
    const auto native = scene_targets->Native();
    const bool scene_scaled = scene.width == native.width && scene.height == native.height;
    const auto drawn = scene_scaled ? scene_targets->Size() : SceneResolution::Size{scene.width, scene.height};
    return {jitter[0] * float(size.width) * target_scale[0] / float(std::max(1u, drawn.width)),
            jitter[1] * float(size.height) * target_scale[1] / float(std::max(1u, drawn.height))};
}

/// bbport: BB_ASYNC_PAUSE=2 — a draw or dispatch whose buffers overlap the window of an async
/// side queue read-back in flight waits for it here, before the recording thread gets it. The
/// guest thread that faulted there is about to write the data such work may read (with
/// synchronous read-backs the GPU thread waited too): one-frame geometry spikes otherwise.
void Rasterizer::WaitAsyncWindows(const Pipeline* pipeline, bool is_indexed, u32 index_offset,
                                  bool compute, const IndirectDraw* indirect) {
    boost::container::small_vector<std::pair<VAddr, u64>, 48> ranges;
    for (const auto* stage : pipeline->GetStages()) {
        if (!stage) {
            continue;
        }
        for (const auto& desc : stage->buffers) {
            if (desc.IsSpecial()) {
                continue;
            }
            const auto sharp = desc.GetSharp(*stage);
            if (sharp.base_address && sharp.GetSize()) {
                ranges.emplace_back(sharp.base_address, sharp.GetSize());
            }
        }
        // Images: the size is an upper bound (pitch x height x layers at 16 bytes a texel).
        for (const auto& desc : stage->images) {
            const auto image = desc.GetSharp(*stage);
            if (image.Address()) {
                const u64 size = u64(image.Pitch()) * (u64(image.height) + 1) *
                                 image.NumLayers() * 16;
                ranges.emplace_back(image.Address(), std::min<u64>(size, 64_MB));
            }
        }
    }
    const auto& regs = liverpool->regs;
    if (!compute) {
        const auto* graphics = static_cast<const GraphicsPipeline*>(pipeline);
        decltype(vertex_binds.attributes) attributes;
        decltype(vertex_binds.bindings) bindings;
        VertexInputs<vk::VertexInputBindingDivisorDescriptionEXT> divisors;
        VertexInputs<AmdGpu::Buffer> guest_buffers;
        if (graphics->GetFetchShader()) {
            graphics->GetVertexInputs(attributes, bindings, divisors, guest_buffers,
                                      regs.vgt_instance_step_rate_0, regs.vgt_instance_step_rate_1);
        }
        for (const auto& vb : guest_buffers) {
            if (vb.base_address && vb.GetSize()) {
                ranges.emplace_back(vb.base_address, vb.GetSize());
            }
        }
        if (is_indexed && !indirect) {
            const u32 index_size =
                regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16 ? 2 : 4;
            ranges.emplace_back(regs.index_base_address.Address<VAddr>() +
                                    u64(index_offset) * index_size,
                                u64(regs.num_indices) * index_size);
        }
    }
    if (indirect) {
        ranges.emplace_back(indirect->args, 64);
    }
    const auto overlaps = [&] {
        for (const auto& [address, size] : ranges) {
            if (VideoCore::AsyncWindowOverlaps(address, size)) {
                return true;
            }
        }
        return false;
    };
    if (!overlaps()) {
        return;
    }
    static std::atomic<u64> waits{0}, wait_ns{0};
    static auto window = std::chrono::steady_clock::now();
    const auto start = std::chrono::steady_clock::now();
    while (overlaps()) {
        liverpool->RunPendingCommands();
        std::this_thread::yield();
    }
    const auto now = std::chrono::steady_clock::now();
    waits.fetch_add(1, std::memory_order_relaxed);
    wait_ns.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(now - start).count(),
                      std::memory_order_relaxed);
    if (now - window >= std::chrono::seconds(5)) {
        std::printf("Async pause (5 s): %llu draws/dispatches waited, %.1f ms in all\n",
                    (unsigned long long)waits.exchange(0), wait_ns.exchange(0) / 1e6);
        window = now;
    }
}

} // namespace Vulkan
namespace AmdGpu {
extern std::atomic<int> g_decoding_queue; // liverpool.cpp
}
namespace Vulkan {

/// bbport diagnosis: BB_QUEUE_WATCH=<hex address>: which guest queue's work writes the 64 KiB
/// from there (and how much work each queue hands over, every 5 s).
static void NoteQueueWork(const Pipeline* pipeline, const AmdGpu::ComputeProgram* cs) {
    const bool compute = cs != nullptr;
    // BB_QUEUE_SHADERS=1: the compute queues' dispatches by shader (count, average groups,
    // buffers written), every 5 s.
    static const bool shaders = std::getenv("BB_QUEUE_SHADERS") != nullptr;
    if (shaders && compute && pipeline) {
        const int queue = AmdGpu::g_decoding_queue.load(std::memory_order_relaxed);
        struct Entry {
            u64 count = 0, groups = 0, written = 0, queues = 0;
        };
        static std::unordered_map<u64, Entry> table;
        static auto window = std::chrono::steady_clock::now();
        const auto* stage = pipeline->GetStages()[0];
        if (stage) {
            auto& e = table[stage->pgm_hash];
            ++e.count;
            e.groups += u64(cs->dim_x) * cs->dim_y * cs->dim_z;
            e.queues |= 1ull << std::clamp(queue, 0, 63);
            for (const auto& desc : stage->buffers) {
                e.written += !desc.IsSpecial() && desc.is_written;
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - window >= std::chrono::seconds(5)) {
            std::vector<std::pair<u64, Entry>> sorted(table.begin(), table.end());
            std::ranges::sort(sorted, std::greater{}, [](const auto& p) { return p.second.count; });
            for (size_t i = 0; i < std::min<size_t>(sorted.size(), 12); ++i) {
                const auto& [hash, e] = sorted[i];
                std::printf("Queue shaders (5 s): cs %016llx %llu dispatches, %.1f groups each, "
                            "%.1f buffers written, queues mask %llx\n",
                            (unsigned long long)hash, (unsigned long long)e.count,
                            double(e.groups) / e.count, double(e.written) / e.count,
                            (unsigned long long)e.queues);
            }
            table.clear();
            window = now;
        }
    }
    static const VAddr watch = [] {
        const char* env = std::getenv("BB_QUEUE_WATCH");
        return env ? VAddr(std::strtoull(env, nullptr, 16)) : VAddr{0};
    }();
    if (!watch) {
        return;
    }
    const int queue = AmdGpu::g_decoding_queue.load(std::memory_order_relaxed);
    static std::array<u64, 16> draws{}, dispatches{}, watched{};
    static std::atomic<u32> prints{0};
    static auto window = std::chrono::steady_clock::now();
    const int q = std::clamp(queue, 0, 15);
    (compute ? dispatches : draws)[q]++;
    if (pipeline) {
        for (const auto* stage : pipeline->GetStages()) {
            if (!stage) {
                continue;
            }
            for (const auto& desc : stage->buffers) {
                if (desc.IsSpecial() || !desc.is_written) {
                    continue;
                }
                const auto sharp = desc.GetSharp(*stage);
                const VAddr address = sharp.base_address;
                const u64 size = sharp.GetSize();
                if (address && address < watch + 0x10000 && watch < address + size) {
                    watched[q]++;
                    if (prints.fetch_add(1, std::memory_order_relaxed) < 40) {
                        std::printf("Queue watch: %s on queue %d (shader %llx) writes %#llx+%#llx\n",
                                    compute ? "dispatch" : "draw", queue,
                                    (unsigned long long)stage->pgm_hash,
                                    (unsigned long long)address, (unsigned long long)size);
                    }
                }
            }
        }
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - window >= std::chrono::seconds(5)) {
        for (int i = 0; i < 16; ++i) {
            if (draws[i] || dispatches[i]) {
                std::printf("Queue work (5 s): queue %d: %llu draws, %llu dispatches, %llu write "
                            "the watched range\n",
                            i, (unsigned long long)draws[i], (unsigned long long)dispatches[i],
                            (unsigned long long)watched[i]);
            }
        }
        draws = {};
        dispatches = {};
        watched = {};
        window = now;
    }
}

/// bbport (draw batching): BB_DRAW_BATCH=1 (needs BB_INLINE_FETCH=1: no vertex input state).
static bool DrawBatchEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_DRAW_BATCH");
        return env && env[0] == '1';
    }();
    return enabled;
}

/// bbport diagnosis (causal profiling): BB_SLOW_A_NS / BB_SLOW_B_DRAW_NS=<ns> spin that long per draw
/// or dispatch on stage A (PostDraw) / stage B (each draw or dispatch packet only). How much the frame
/// rate drops shows how much that stage limits it. BB_SLOW_B_NS (bbport_causal.h) is every stage B
/// packet in the draw pipe; until perf11 both read BB_SLOW_B_NS, so draws and dispatches got it twice.
static void SlowStage(const char* name) {
    static const u64 a_ns = [] {
        const char* env = std::getenv("BB_SLOW_A_NS");
        return env ? std::strtoull(env, nullptr, 10) : 0ull;
    }();
    static const u64 b_ns = [] {
        const char* env = std::getenv("BB_SLOW_B_DRAW_NS");
        return env ? std::strtoull(env, nullptr, 10) : 0ull;
    }();
    const u64 ns = name[0] == 'A' ? a_ns : b_ns;
    if (!ns) {
        return;
    }
    const auto until = std::chrono::steady_clock::now() + std::chrono::nanoseconds(ns);
    while (std::chrono::steady_clock::now() < until) {
        _mm_pause();
    }
}

void Rasterizer::PostDraw(const Pipeline* pipeline, const PreparedDraw* used_prepared,
                          bool is_indexed, u32 index_offset, const AmdGpu::ComputeProgram* cs,
                          const IndirectDraw* indirect) {
    SlowStage("A");
    NoteQueueWork(pipeline, cs);
    if (scheduler.SegmentsEnabled()) {
        // BB_GPU_BUSY: a timestamp on the recording thread where the guest queue changes.
        static int last_queue = -1;
        const int queue = AmdGpu::g_decoding_queue.load(std::memory_order_relaxed);
        if (queue != last_queue) {
            last_queue = queue;
            const u32 label = u32(queue);
            RunInOrder([](Rasterizer& self, const u8* data) {
                u32 l;
                std::memcpy(&l, data, sizeof(l));
                self.scheduler.MarkSegment(l);
            }, &label, sizeof(label));
        }
    }
    if (pipeline && VideoCore::AsyncPauseTargeted() && VideoCore::AsyncWindowsInFlight()) {
        WaitAsyncWindows(pipeline, is_indexed, index_offset, cs != nullptr, indirect);
    }
    auto& dirty = liverpool->pipe_dirty;
    if (!pipe_synced) {
        // Stage B has not run yet: its register copy starts as this one.
        pipe_regs = liverpool->regs;
        dirty.Clear();
        pipe_synced = true;
    }
    std::array<u16, AmdGpu::RegDirty::NumBlocks> blocks;
    u32 num_blocks = 0;
    dirty.blocks.ForEachSet([&](u32 block) { blocks[num_blocks++] = static_cast<u16>(block); });
    const auto stages =
        pipeline ? pipeline->GetStages() : std::span<const Shader::Info* const>{};
    // Constants: copied here into the ring, the recording thread only binds them.
    thread_local std::array<boost::container::static_vector<RingBinding, Shader::NUM_BUFFERS>,
                            Shader::MaxStageTypes>
        rings;
    u32 num_stages = 0;
    u32 size = sizeof(DrawPacket) + AlignPacket(num_blocks * sizeof(u16)) +
               num_blocks * AmdGpu::RegDirty::BlockWords * sizeof(u32);
    notes_before_commit = true;
    for (const auto* stage : stages) {
        if (stage) {
            auto& ring = rings[num_stages];
            ring.clear();
            if (constant_ring && !BbToggle::Disabled(BbToggle::ConstantRing)) {
                if (ring_collector) {
                    QueueRingCandidates(*stage, used_prepared, num_stages);
                } else {
                    CollectRingBindings(*stage, used_prepared, ring);
                }
            }
            if (NoteWrittenImagesOn() && !NoWriteNotes()) {
                for (const auto& image_desc : stage->images) {
                    if (!image_desc.is_written) {
                        continue;
                    }
                    const auto tsharp = image_desc.GetSharp(*stage);
                    if (tsharp.Address() != 0 &&
                        tsharp.GetDataFmt() != AmdGpu::DataFormat::FormatInvalid) {
                        NotePendingGpuWrite(tsharp.Address(),
                                            memory->ClampRangeSize(tsharp.Address(), WrittenImageBytes(tsharp)));
                    }
                }
            }
            if (!(constant_ring && !BbToggle::Disabled(BbToggle::ConstantRing)) && NoteWritesRingOff()) {
                for (u32 index = 0; index < stage->buffers.size(); ++index) {
                    const auto& desc = stage->buffers[index];
                    if (desc.IsSpecial() || !desc.is_written) {
                        continue;
                    }
                    const auto vsharp = desc.GetSharp(*stage);
                    if (vsharp.base_address && vsharp.GetSize()) {
                        NotePendingGpuWrite(vsharp.base_address,
                                            memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize()));
                    }
                }
            }
            ++num_stages;
            size += sizeof(PacketStage) +
                    AlignPacket(u32(stage->user_data.size() + stage->flattened_ud_buf.size()) *
                                sizeof(u32)) +
                    u32(ring.size() * sizeof(RingBinding));
        }
    }
    if (cs) {
        size += AlignPacket(sizeof(AmdGpu::ComputeProgram));
    }
    if (indirect) {
        size += AlignPacket(sizeof(IndirectDraw));
    }
    const u32 interval = VerifyInterval();
    const bool verify = interval && (draw_pipe->packets % interval) == 0;
    if (verify) {
        size += sizeof(AmdGpu::Regs);
    }

    const u64 collect_seq = ring_collector ? ring_collector->EndPacket() : 0;
    u8* out = draw_pipe->Begin(size);
    u8* const start = out;
    auto& packet = *reinterpret_cast<DrawPacket*>(out);
    packet.kind = cs         ? (indirect ? PacketKind::IndirectDispatch : PacketKind::Dispatch)
                  : indirect ? PacketKind::Indirect
                  : pipeline ? PacketKind::Draw
                             : PacketKind::Special;
    packet.pipeline = pipeline;
    packet.prepared = used_prepared;
    packet.index_offset = index_offset;
    packet.is_indexed = is_indexed;
    packet.regs_reset = dirty.reset;
    packet.num_blocks = static_cast<u16>(num_blocks);
    packet.num_stages = num_stages;
    packet.verify = verify;
    packet.cb_extent = liverpool->last_cb_extent;
    packet.db_extent = liverpool->last_db_extent;
    packet.ring_end = constant_ring ? constant_ring->Position() : 0;
    packet.ring_copy_seq = constant_ring ? constant_ring->CopySeq() : 0;
    packet.collect_seq = collect_seq;
    out += sizeof(DrawPacket);
    std::memcpy(out, blocks.data(), num_blocks * sizeof(u16));
    out += AlignPacket(num_blocks * sizeof(u16));
    for (u32 i = 0; i < num_blocks; ++i) {
        std::memcpy(out,
                    liverpool->regs.reg_array.data() + blocks[i] * AmdGpu::RegDirty::BlockWords,
                    AmdGpu::RegDirty::BlockWords * sizeof(u32));
        out += AmdGpu::RegDirty::BlockWords * sizeof(u32);
    }
    u32 stage_index = 0;
    for (const auto* stage : stages) {
        if (!stage) {
            continue;
        }
        const auto& ring = rings[stage_index++];
        auto& header = *reinterpret_cast<PacketStage*>(out);
        header = {stage,
                  stage->pgm_base,
                  static_cast<u32>(stage->user_data.size()),
                  static_cast<u32>(stage->flattened_ud_buf.size()),
                  static_cast<u32>(ring.size()),
                  0};
        out += sizeof(PacketStage);
        std::memcpy(out, ring.data(), ring.size() * sizeof(RingBinding));
        out += ring.size() * sizeof(RingBinding);
        std::memcpy(out, stage->user_data.data(), stage->user_data.size_bytes());
        std::memcpy(out + stage->user_data.size_bytes(), stage->flattened_ud_buf.data(),
                    stage->flattened_ud_buf.size() * sizeof(u32));
        if (ConstCheckHash() && u32(stage->pgm_hash) == ConstCheckHash()) {
            ConstSnapshot snapshot{
                {stage->user_data.begin(), stage->user_data.end()},
                stage->flattened_ud_buf,
                stage->srt_info.walker_func,
                {}};
            for (const auto& binding : ring) {
                if (binding.address && binding.size &&
                    memory->IsValidGpuMapping(binding.address, binding.size)) {
                    const auto* bytes = reinterpret_cast<const u8*>(binding.address);
                    snapshot.rings.emplace_back(binding.address,
                                                std::vector<u8>(bytes, bytes + binding.size));
                }
            }
            std::scoped_lock lk{const_mutex};
            const_pending.push_back(std::move(snapshot));
        }
        out += AlignPacket(u32(stage->user_data.size() + stage->flattened_ud_buf.size()) *
                           sizeof(u32));
    }
    if (cs) {
        std::memcpy(out, cs, sizeof(AmdGpu::ComputeProgram));
        out += AlignPacket(sizeof(AmdGpu::ComputeProgram));
    }
    if (indirect) {
        std::memcpy(out, indirect, sizeof(IndirectDraw));
        out += AlignPacket(sizeof(IndirectDraw));
    }
    if (verify) {
        std::memcpy(out, &liverpool->regs, sizeof(AmdGpu::Regs));
        out += sizeof(AmdGpu::Regs);
    }
    dirty.Clear();
    draw_pipe->Commit(static_cast<u32>(out - start));
    notes_before_commit = false;
    CommitHeldNotes();
    PrintPipeStats();
}

void Rasterizer::CommitHeldNotes() {
    // Head() is now the position after the packet just committed: Reached(Head()) once it has run.
    for (const auto& [address, size] : notes_held) {
        NotePendingGpuWrite(address, size);
    }
    notes_held.clear();
}

void Rasterizer::RetireSubmission() {
    if (!draw_pipe || !OnStageA()) {
        return;
    }
    while (!pipe_keepalive.empty() && draw_pipe->Reached(pipe_keepalive.front().first)) {
        pipe_keepalive.pop_front();
    }
    if (!draw_pipe->Idle()) {
        pipe_keepalive.emplace_back(draw_pipe->Head(), draw_prep->KeepCurrent());
    }
}

bool Rasterizer::RunInOrder(OrderedTask task, const void* data, u32 size, u64 toggle, bool drain) {
    if (!UseDrawPipe() || BbToggle::Disabled(toggle) || drain) {
        DrainDrawPipe(DrawPipe::ReasonRasterizer);
        task(*this, static_cast<const u8*>(data));
        return false;
    }
    const u32 total = sizeof(TaskPacket) + AlignPacket(size);
    u8* out = draw_pipe->Begin(total);
    *reinterpret_cast<TaskPacket*>(out) = {PacketKind::Task, size, task};
    std::memcpy(out + sizeof(TaskPacket), data, size);
    draw_pipe->Commit(total);
    return true;
}

void Rasterizer::RunNext(Common::UniqueFunction<void> task) {
    if (!UseDrawPipe()) {
        DrainDrawPipe(DrawPipe::ReasonRasterizer);
        task();
        return;
    }
    draw_pipe->RunNext(std::move(task));
}

// bbport diagnosis (BB_FRAME_STATS, draw pipe line): packets and stage B cycles by packet kind.
static std::array<std::atomic<u64>, 6> g_kind_packets{}, g_kind_cycles{};
// Dispatches (BB_DISPATCH_STATS=1): before binding, binding, barriers and descriptor set, recording.
static std::array<std::atomic<u64>, 4> g_dispatch_sections{};
/// bbport (BB_DISPATCH_STATS): a dispatch's binding by part: special-case checks (image copy,
/// metadata clear, image clear), buffers, textures and samplers, the rest.
static std::array<std::atomic<u64>, 4> g_dispatch_bind{};
static std::array<std::atomic<u64>, 4> g_draw_bind{}; ///< the same parts for draws
/// bbport (BB_DISPATCH_STATS): a dispatch's BindBuffers: read-only span pre-pass, written span
/// pre-pass, the per-buffer loop.
static std::array<std::atomic<u64>, 3> g_dispatch_buffers{};
/// bbport (BB_DISPATCH_STATS): the written span pre-pass: its ObtainBuffer and invalidation.
static std::array<std::atomic<u64>, 2> g_wspan_parts{};
/// bbport (BB_DISPATCH_STATS): a draw's recording by part: up to the binding (render state,
/// upscaler, motion), BindResources, up to BeginRendering (diagnostics), BeginRendering, the rest.
static std::array<std::atomic<u64>, 5> g_draw_parts{};
struct DrawPartTimer {
    bool on;
    u64 last;
    u32 part = 0;
    /// BB_MOTION_COST: the parts also by class (MotionCost::C0.. for G-buffer candidates, O0.. for the rest).
    int cost_base = -1;
    explicit DrawPartTimer(bool on_, int cost_base_ = -1)
        : on(on_ || cost_base_ >= 0), last(on ? __rdtsc() : 0), cost_base(cost_base_), stats(on_) {}
    bool stats;
    void Add(u64 cycles) {
        if (stats) {
            g_draw_parts[part].fetch_add(cycles, std::memory_order_relaxed);
        }
        if (cost_base >= 0) {
            MotionCost::Add(MotionCost::Counter(cost_base + part), cycles);
        }
    }
    void Next() {
        if (on) {
            const u64 now = __rdtsc();
            Add(now - last);
            last = now;
        }
        ++part;
    }
    ~DrawPartTimer() {
        if (on && part < g_draw_parts.size()) {
            Add(__rdtsc() - last);
        }
    }
};
bool MotionCost::GbufferCandidate(const AmdGpu::Regs& regs) {
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable) {
        return false;
    }
    u32 bound = 0;
    for (u32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        bound += (regs.color_buffers[cb] && regs.color_target_mask.GetMask(cb)) ? 1 : 0;
    }
    return bound >= 1 && regs.depth_control.stencil_enable && regs.depth_control.depth_write_enable &&
           !regs.color_buffers[Shader::MotionVectors::Output] && regs.depth_buffer.DepthValid() &&
           regs.depth_buffer.NumSamples() == 1 && !regs.IsClipDisabled() &&
           regs.stage_enable.raw == AmdGpu::ShaderStageEnable::VgtStages::Vs;
}
static bool DispatchStatsOn() {
    static const bool on = [] {
        const char* env = std::getenv("BB_DISPATCH_STATS");
        return env && env[0] == '1';
    }();
    return on;
}
// Draws on stage B by class (BB_FRAME_STATS): depth-only (no colour target), colour.
static std::array<std::atomic<u64>, 2> g_draw_class{}, g_draw_class_cycles{};
// Draws on stage B by pass (colour targets, depth, size): count, cycles.
static std::mutex g_pass_mutex;
static std::unordered_map<u64, std::pair<u64, u64>> g_pass_stats;
// The two above and the packet kinds cost every packet two clock reads and atomics, every draw a
// mutex and a map lookup: kept only with BB_STAGEB_STATS=1.
static bool StageBStats() {
    static const bool on = [] {
        const char* env = std::getenv("BB_STAGEB_STATS");
        return env && env[0] == '1';
    }();
    return on;
}
// bbport diagnosis (BB_BIND_MEMO_STATS=1): how often a stage binds exactly the buffers (V#s) it
// bound before, and whether the CPU wrote any read-only one since: the ceiling of a binding memo.
// Counts: clean repeat, repeat with CPU writes, new; stage B only.
static bool BindMemoStats() {
    static const bool on = [] {
        const char* env = std::getenv("BB_BIND_MEMO_STATS");
        return env && env[0] == '1';
    }();
    return on;
}
static std::array<u64, 1 << 16> g_bind_memo_keys{};
static std::array<std::atomic<u64>, 3> g_bind_memo_counts{};
// Native batch append (BB_FRAME_STATS): sharps, hazard check, groups + written obtain, inputs,
// table + pages.
static std::array<std::atomic<u64>, 5> g_append_cycles{};
// Binding (BB_FRAME_STATS): ObtainBuffer read-only, written; InvalidateMemoryFromGPU; barrier find.
static std::array<std::atomic<u64>, 4> g_bind_cycles{};
// Tasks by function (BB_FRAME_STATS): function, count, stage B cycles.
struct TaskSlot {
    std::atomic<u64> fn{0}, count{0}, cycles{0};
};
static std::array<TaskSlot, 12> g_task_slots{};
extern "C" char __ImageBase;

void Rasterizer::RunDrawPacket(void* context, const u8* data, u32 size) {
    const u32 kind = std::min<u32>(u32(*reinterpret_cast<const PacketKind*>(data)), 5);
    // Diagnosis (U2 train flicker, 2026-11-02): BB_STAGEB_DELAY_NS=<n>: stage B spins n ns before each packet.
    static const u64 stage_b_delay = [] {
        const char* env = std::getenv("BB_STAGEB_DELAY_NS");
        return env ? std::strtoull(env, nullptr, 10) : 0ull;
    }();
    // BB_STAGEB_DELAY_KINDS=<mask of PacketKind bits> (default all): which packets wait.
    static const u32 stage_b_kinds = [] {
        const char* env = std::getenv("BB_STAGEB_DELAY_KINDS");
        return env ? u32(std::strtoul(env, nullptr, 0)) : ~0u;
    }();
    if (stage_b_delay && (stage_b_kinds >> kind & 1)) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::nanoseconds(stage_b_delay);
        while (std::chrono::steady_clock::now() < until) {
            _mm_pause();
        }
    }
    // BB_FRAME_TRACE: a task's argument also names its function (exe offset).
    BbTrace::Record(BbTrace::PacketBegin,
                    kind == u32(PacketKind::Task)
                        ? kind | (reinterpret_cast<u64>(
                                      reinterpret_cast<const TaskPacket*>(data)->task) -
                                  reinterpret_cast<u64>(&__ImageBase))
                                     << 8
                        : kind);
    struct KindTimer {
        u32 kind;
        u64 start = StageBStats() ? __rdtsc() : 0;
        ~KindTimer() {
            BbTrace::Record(BbTrace::PacketEnd, kind);
            if (!start) {
                return;
            }
            g_kind_packets[kind].fetch_add(1, std::memory_order_relaxed);
            g_kind_cycles[kind].fetch_add(__rdtsc() - start, std::memory_order_relaxed);
        }
    } kind_timer{kind};
    auto& self = *static_cast<Rasterizer*>(context);
    if (*reinterpret_cast<const PacketKind*>(data) == PacketKind::Task) {
        const auto& task = *reinterpret_cast<const TaskPacket*>(data);
        // Native batch: the compute fences between batched dispatches wait for the batch.
        if (self.native_batch.count) {
            if (self.DeferToNativeBatch(task.task, data + sizeof(TaskPacket), task.size)) {
                return;
            }
            self.FlushNativeBatch(task.task == &EndNativeRunTask ? 0 : 1);
        }
        // perf10: the statistics by task function cost two TSC reads and two atomic adds per
        // task (~300k/s in U3's crowd): with BB_STAGEB_STATS=1 only.
        if (!StageBStats()) {
            task.task(self, data + sizeof(TaskPacket));
            return;
        }
        const u64 start = __rdtsc();
        task.task(self, data + sizeof(TaskPacket));
        // Statistics by task function (stage B only writes; the report reads approximately).
        for (auto& slot : g_task_slots) {
            const u64 fn = reinterpret_cast<u64>(task.task);
            u64 expected = 0;
            if (slot.fn.load(std::memory_order_relaxed) == fn ||
                slot.fn.compare_exchange_strong(expected, fn)) {
                slot.count.fetch_add(1, std::memory_order_relaxed);
                slot.cycles.fetch_add(__rdtsc() - start, std::memory_order_relaxed);
                break;
            }
        }
        return;
    }
    const auto& packet = *reinterpret_cast<const DrawPacket*>(data);
    SlowStage("B");
    if (packet.ring_copy_seq) {
        self.constant_ring->WaitCopies(packet.ring_copy_seq);
    }
    const u8* in = data + sizeof(DrawPacket);
    const auto* blocks = reinterpret_cast<const u16*>(in);
    in += AlignPacket(packet.num_blocks * sizeof(u16));
    auto& regs = self.pipe_regs;
    if (packet.regs_reset) {
        regs.SetDefaults();
    }
    for (u32 i = 0; i < packet.num_blocks; ++i) {
        std::memcpy(regs.reg_array.data() + blocks[i] * AmdGpu::RegDirty::BlockWords, in,
                    AmdGpu::RegDirty::BlockWords * sizeof(u32));
        in += AmdGpu::RegDirty::BlockWords * sizeof(u32);
    }
    ASSERT(packet.num_stages <= Shader::Info::MaxUdSnapshots);
    for (u32 i = 0; i < packet.num_stages; ++i) {
        const auto& stage = *reinterpret_cast<const PacketStage*>(in);
        in += sizeof(PacketStage);
        self.ring_stages[i] = {stage.info, reinterpret_cast<const RingBinding*>(in),
                               stage.num_ring};
        in += stage.num_ring * sizeof(RingBinding);
        const auto* words = reinterpret_cast<const u32*>(in);
        Shader::Info::ud_snapshots[i] = {stage.info, words, stage.ud_size, words + stage.ud_size,
                                         stage.flat_size, stage.pgm_base};
        in += AlignPacket((stage.ud_size + stage.flat_size) * sizeof(u32));
    }
    Shader::Info::num_ud_snapshots = packet.num_stages;
    self.num_ring_stages = packet.num_stages;
    u64 collected_end = packet.ring_end;
    if (packet.collect_seq) {
        const auto& result = self.ring_collector->Wait(packet.collect_seq);
        const auto* bindings =
            reinterpret_cast<const RingBinding*>(self.ring_collector->Bindings(result));
        u32 at = 0;
        for (u32 i = 0; i < packet.num_stages && i < RingCollector::MaxStages; ++i) {
            self.ring_stages[i].bindings = bindings + at;
            self.ring_stages[i].count = result.counts[i];
            at += result.counts[i];
        }
        collected_end = result.ring_end;
    }
    const AmdGpu::ComputeProgram* cs = nullptr;
    if (packet.kind == PacketKind::Dispatch || packet.kind == PacketKind::IndirectDispatch) {
        cs = reinterpret_cast<const AmdGpu::ComputeProgram*>(in);
        in += AlignPacket(sizeof(AmdGpu::ComputeProgram));
    }
    const IndirectDraw* indirect = nullptr;
    if (packet.kind == PacketKind::Indirect || packet.kind == PacketKind::IndirectDispatch) {
        indirect = reinterpret_cast<const IndirectDraw*>(in);
        in += AlignPacket(sizeof(IndirectDraw));
    }
    if (packet.verify) {
        // The resource tables the GPU thread walked must read the same now: else a write
        // still queued here (WriteData, DMA) changed them after that thread read them.
        static u32 flat_reports = 0;
        for (u32 i = 0; i < packet.num_stages && flat_reports < 400; ++i) {
            const auto& snapshot = Shader::Info::ud_snapshots[i];
            const auto& srt = snapshot.info->srt_info;
            // Stages the pipeline selection did not refresh (no user data) keep their tables.
            if (!srt.walker_func || snapshot.flat_size == 0 || snapshot.user_data_size == 0) {
                continue;
            }
            std::vector<u32> flat(snapshot.flat_size);
            std::memcpy(flat.data(), snapshot.user_data,
                        std::min(snapshot.user_data_size, snapshot.flat_size) * sizeof(u32));
            // Pointers in the tables may be stale by now: a fault only skips the check.
            sigjmp_buf recover;
            if (sigsetjmp(recover, 0)) {
                runtime_fault_recover = nullptr;
                continue;
            }
            runtime_fault_recover = &recover;
            // Diagnosis (U2 train flash): the guest addresses the walk reads, printed with a change.
            static thread_local Shader::SrtReadLog walk_log;
            walk_log.count = 0;
            Shader::SrtReadLog* previous_log = Shader::SwapSrtReadLog(&walk_log);
            srt.walker_func(snapshot.user_data, flat.data());
            Shader::SwapSrtReadLog(previous_log);
            runtime_fault_recover = nullptr;
            if (std::memcmp(flat.data(), snapshot.flat, snapshot.flat_size * sizeof(u32)) != 0) {
                std::printf("Draw pipe: table walk reads:");
                for (u32 r = 0; r < std::min(walk_log.count, Shader::SrtReadLogCapacity); ++r) {
                    std::printf(" %#llx+%llu", (unsigned long long)walk_log.reads[r].address,
                                (unsigned long long)walk_log.reads[r].bytes);
                }
                std::printf("\n");
                u32 first = 0, count = 0;
                for (u32 w = 0; w < snapshot.flat_size; ++w) {
                    if (flat[w] != snapshot.flat[w]) {
                        first = count++ ? first : w;
                    }
                }
                std::printf("Draw pipe: resource tables of shader %016llx changed after the GPU "
                            "thread read them (%u of %u words, first %u: %#x -> %#x, user data "
                            "%u words)\n",
                            static_cast<unsigned long long>(snapshot.info->pgm_hash), count,
                            snapshot.flat_size, first, snapshot.flat[first], flat[first],
                            snapshot.user_data_size);
                ++flat_reports;
            }
        }
        const auto* live = reinterpret_cast<const AmdGpu::Regs*>(in);
        in += sizeof(AmdGpu::Regs);
        static u32 reports = 0;
        for (u32 block = 0; block < AmdGpu::RegDirty::NumBlocks && reports < 32; ++block) {
            const u32 at = block * AmdGpu::RegDirty::BlockWords;
            if (std::memcmp(regs.reg_array.data() + at, live->reg_array.data() + at,
                            AmdGpu::RegDirty::BlockWords * sizeof(u32)) != 0) {
                for (u32 w = at; w < at + AmdGpu::RegDirty::BlockWords; ++w) {
                    if (regs.reg_array[w] != live->reg_array[w]) {
                        std::printf("Draw pipe: register copy differs at word %#x (%#x vs %#x)\n",
                                    w, regs.reg_array[w], live->reg_array[w]);
                        ++reports;
                        break;
                    }
                }
            }
        }
    }
    ASSERT(static_cast<u32>(in - data) == size);
    stage_regs = &regs;
    self.pipe_cb_extent = packet.cb_extent;
    self.pipe_db_extent = packet.db_extent;
    if (self.native_batch.count && !(cs && !indirect)) {
        self.FlushNativeBatch(2);
    }
    if (packet.kind == PacketKind::Special) {
        // A draw FilterDraw handles (fast clear elimination, resolve, depth copy, skip).
        FrameCapture::Poll();
        self.scheduler.PopPendingOperations();
        self.FilterDraw();
    } else if (cs) {
        stage_cs = cs;
        const auto* pipeline = static_cast<const ComputePipeline*>(packet.pipeline);
        // Diagnosis (U2 train flicker, 2026-11-02): BB_CS_DELAY_NS=<n> spins before dispatches of the compute
        // shaders in BB_CS_DELAY_HASHES (hex, comma separated; a leading '!' means all but those).
        static const u64 cs_delay = [] {
            const char* env = std::getenv("BB_CS_DELAY_NS");
            return env ? std::strtoull(env, nullptr, 10) : 0ull;
        }();
        if (cs_delay) {
            static const std::pair<bool, std::vector<u32>> filter = [] {
                std::vector<u32> list;
                const char* env = std::getenv("BB_CS_DELAY_HASHES");
                const bool invert = env && *env == '!';
                for (const char* p = env ? env + invert : ""; *p;) {
                    char* end;
                    const u32 value = u32(std::strtoul(p, &end, 16));
                    if (end == p) {
                        break;
                    }
                    list.push_back(value);
                    p = *end == ',' ? end + 1 : end;
                }
                return std::pair{invert, list};
            }();
            const u32 hash = u32(pipeline->GetStage(Shader::SwStage::Compute).pgm_hash);
            if ((std::ranges::find(filter.second, hash) != filter.second.end()) != filter.first) {
                const auto until = std::chrono::steady_clock::now() + std::chrono::nanoseconds(cs_delay);
                while (std::chrono::steady_clock::now() < until) {
                    _mm_pause();
                }
            }
        }
        // bbport diagnosis: BB_DISPATCH_STATS=1, how repetitive dispatches are (every 5 s).
        static const bool dispatch_stats = [] {
            const char* env = std::getenv("BB_DISPATCH_STATS");
            return env && env[0] == '1';
        }();
        if (dispatch_stats) {
            static const Pipeline* last_pipeline = nullptr;
            static u64 last_key = 0, last_full = 0, n = 0, same_pipe = 0, same_key = 0,
                       same_full = 0;
            static std::unordered_map<u64, u64> by_shader;
            static auto window = std::chrono::steady_clock::now();
            u64 key = reinterpret_cast<u64>(packet.pipeline);
            for (u32 i = 0; i < packet.num_stages; ++i) {
                const auto& s = Shader::Info::ud_snapshots[i];
                for (u32 w = 0; w < s.user_data_size; ++w) key = (key ^ s.user_data[w]) * 0x100000001B3ull;
                for (u32 w = 0; w < s.flat_size; ++w) key = (key ^ s.flat[w]) * 0x100000001B3ull;
            }
            const u64 full = (key ^ (u64(cs->dim_x) << 40 | u64(cs->dim_y) << 20 | cs->dim_z)) *
                             0x9E3779B97F4A7C15ull;
            ++n;
            same_pipe += packet.pipeline == last_pipeline;
            same_key += key == last_key;
            same_full += full == last_full;
            ++by_shader[pipeline->GetStage(Shader::SwStage::Compute).pgm_hash];
            last_pipeline = packet.pipeline;
            last_key = key;
            last_full = full;
            const auto now = std::chrono::steady_clock::now();
            if (now - window >= std::chrono::seconds(5)) {
                std::vector<std::pair<u64, u64>> top(by_shader.begin(), by_shader.end());
                std::ranges::sort(top, std::greater{}, &std::pair<u64, u64>::second);
                std::string list;
                for (size_t i = 0; i < top.size() && i < 8; ++i) {
                    list += fmt::format(" {:08x}={:.0f}%", u32(top[i].first),
                                        100.0 * top[i].second / n);
                }
                std::printf("Dispatch stats: %.0f/s, %zu shaders; as the previous dispatch: "
                            "pipeline %.0f%%, pipeline+resources %.0f%%, +groups %.0f%%; top:%s\n",
                            n / 5.0, top.size(), 100.0 * same_pipe / n, 100.0 * same_key / n,
                            100.0 * same_full / n, list.c_str());
                n = same_pipe = same_key = same_full = 0;
                by_shader.clear();
                window = now;
            }
        }
        if (indirect) {
            self.DispatchIndirectRecord(pipeline, indirect->args, indirect->stride);
        } else if (!NativeBatchEnabled() || !self.AppendNativeBatch(pipeline)) {
            self.FlushNativeBatch(3);
            self.DispatchRecord(pipeline);
        }
        stage_cs = nullptr;
    } else if (indirect) {
        self.DrawIndirectRecord(static_cast<const GraphicsPipeline*>(packet.pipeline),
                                packet.is_indexed, *indirect);
    } else {
        self.DrawRecord(static_cast<const GraphicsPipeline*>(packet.pipeline), packet.prepared,
                        packet.is_indexed, packet.index_offset);
    }
    Shader::Info::num_ud_snapshots = 0;
    self.num_ring_stages = 0;
    if (packet.collect_seq) {
        self.ring_collector->Release(packet.collect_seq);
    }
    if (self.constant_ring && (!self.ring_collector || packet.collect_seq)) {
        self.constant_ring->Stamp(collected_end);
    }
}

void Rasterizer::PrintPipeStats() {
    static const bool stats = std::getenv("BB_FRAME_STATS") != nullptr;
    if (!stats || (draw_pipe->packets & 1023) != 0) {
        return;
    }
    static auto window = std::chrono::steady_clock::now();
    static u64 last_packets = 0, last_drains = 0, last_drain_cycles = 0, last_busy = 0;
    static u64 last_tsc = __rdtsc();
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - window).count();
    if (seconds < 5.0) {
        return;
    }
    const u64 tsc = __rdtsc();
    const double cycles = double(tsc - last_tsc);
    const u64 busy = draw_pipe->busy_cycles.load(std::memory_order_relaxed);
    std::printf("Draw pipe: %.0f draws/s pipelined, %.0f drains/s that waited, stage A waited "
                "%.1f%%, stage B busy %.1f%%\n",
                (draw_pipe->packets - last_packets) / seconds,
                (draw_pipe->drains - last_drains) / seconds,
                100.0 * (draw_pipe->drain_cycles - last_drain_cycles) / cycles,
                100.0 * (busy - last_busy) / cycles);
    std::printf("  drains by reason/s:");
    for (u32 r = 0; r < DrawPipe::NumReasons; ++r) {
        if (const u64 n = draw_pipe->drains_by_reason[r]) {
            static constexpr const char* names[] = {"ConstRam", "commands", "compute",
                                                    "submission end", "draw", "rasterizer"};
            const double share = 100.0 * draw_pipe->cycles_by_reason[r] / cycles;
            draw_pipe->cycles_by_reason[r] = 0;
            if (r < 256) {
                std::printf(" %s=%.0f (%.1f%%)",
                            magic_enum::enum_name(AmdGpu::PM4ItOpcode(r)).data(), n / seconds,
                            share);
            } else {
                std::printf(" %s=%.0f (%.1f%%)", names[r - 256], n / seconds, share);
            }
        }
    }
    {
        static constexpr const char* kinds[] = {"draw", "task", "dispatch", "special", "indirect",
                                                "indirect dispatch"};
        {
            const u64 d0 = g_dispatch_sections[0].exchange(0), d1 = g_dispatch_sections[1].exchange(0),
                      d2 = g_dispatch_sections[2].exchange(0), d3 = g_dispatch_sections[3].exchange(0);
            if (d0 + d1 + d2 + d3) {
                std::printf("\n  dispatches in stage B: before binding %.1f%%, binding %.1f%%, "
                            "barriers+descriptor set %.1f%%, recording %.1f%%",
                            100.0 * d0 / cycles, 100.0 * d1 / cycles, 100.0 * d2 / cycles,
                            100.0 * d3 / cycles);
                const u64 e0 = g_dispatch_bind[0].exchange(0), e1 = g_dispatch_bind[1].exchange(0),
                          e2 = g_dispatch_bind[2].exchange(0), e3 = g_dispatch_bind[3].exchange(0);
                std::printf("\n  dispatch binding: special-case checks %.1f%%, buffers %.1f%%, "
                            "textures %.1f%%, rest %.1f%%",
                            100.0 * e0 / cycles, 100.0 * e1 / cycles, 100.0 * e2 / cycles,
                            100.0 * e3 / cycles);
                const u64 g0 = g_draw_parts[0].exchange(0), g1 = g_draw_parts[1].exchange(0),
                          g2 = g_draw_parts[2].exchange(0), g3 = g_draw_parts[3].exchange(0),
                          g4 = g_draw_parts[4].exchange(0);
                std::printf("\n  draw parts: to binding %.1f%%, binding %.1f%%, to rendering "
                            "%.1f%%, BeginRendering %.1f%%, rest %.1f%%",
                            100.0 * g0 / cycles, 100.0 * g1 / cycles, 100.0 * g2 / cycles,
                            100.0 * g3 / cycles, 100.0 * g4 / cycles);
                const u64 h0 = g_draw_bind[0].exchange(0), h1 = g_draw_bind[1].exchange(0),
                          h2 = g_draw_bind[2].exchange(0), h3 = g_draw_bind[3].exchange(0);
                std::printf("\n  draw binding: checks %.1f%%, buffers %.1f%%, textures %.1f%%, "
                            "rest %.1f%%",
                            100.0 * h0 / cycles, 100.0 * h1 / cycles, 100.0 * h2 / cycles,
                            100.0 * h3 / cycles);
                const u64 f0 = g_dispatch_buffers[0].exchange(0),
                          f1 = g_dispatch_buffers[1].exchange(0),
                          f2 = g_dispatch_buffers[2].exchange(0);
                std::printf("\n  dispatch buffers: read span pre-pass %.1f%%, written span pre-pass "
                            "%.1f%%, per-buffer loop %.1f%%",
                            100.0 * f0 / cycles, 100.0 * f1 / cycles, 100.0 * f2 / cycles);
                const u64 w0 = g_wspan_parts[0].exchange(0), w1 = g_wspan_parts[1].exchange(0);
                std::printf("\n  written span pre-pass: ObtainBuffer %.1f%%, invalidation %.1f%%",
                            100.0 * w0 / cycles, 100.0 * w1 / cycles);
            }
        }
        {
            const u64 b0 = g_bind_cycles[0].exchange(0), b1 = g_bind_cycles[1].exchange(0),
                      b2 = g_bind_cycles[2].exchange(0), b3 = g_bind_cycles[3].exchange(0);
            std::printf("\n  buffer binding in stage B: obtain read-only %.1f%%, obtain written "
                        "%.1f%%, image invalidation %.1f%%, barrier find %.1f%%",
                        100.0 * b0 / cycles, 100.0 * b1 / cycles, 100.0 * b2 / cycles,
                        100.0 * b3 / cycles);
        }
        {
            u64 a[5];
            for (u32 k = 0; k < 5; ++k) {
                a[k] = g_append_cycles[k].exchange(0);
            }
            if (a[0] + a[1] + a[2] + a[3] + a[4]) {
                std::printf("\n  native batch append in stage B: sharps %.1f%%, hazard %.1f%%, "
                            "groups+written %.1f%%, inputs %.1f%%, table+pages %.1f%%",
                            100.0 * a[0] / cycles, 100.0 * a[1] / cycles, 100.0 * a[2] / cycles,
                            100.0 * a[3] / cycles, 100.0 * a[4] / cycles);
            }
        }
        {
            const u64 n0 = g_draw_class[0].exchange(0), n1 = g_draw_class[1].exchange(0);
            const u64 c0 = g_draw_class_cycles[0].exchange(0), c1 = g_draw_class_cycles[1].exchange(0);
            std::printf("\n  draws in stage B: depth-only %.0f/s %.1f%%, colour %.0f/s %.1f%%",
                        n0 / seconds, 100.0 * c0 / cycles, n1 / seconds, 100.0 * c1 / cycles);
            std::vector<std::pair<u64, std::pair<u64, u64>>> passes;
            {
                std::scoped_lock lk{g_pass_mutex};
                passes.assign(g_pass_stats.begin(), g_pass_stats.end());
                g_pass_stats.clear();
            }
            std::ranges::sort(passes, [](const auto& a, const auto& b) {
                return a.second.second > b.second.second;
            });
            std::printf("\n  draw passes by stage B time (colours, depth, size):");
            for (size_t k = 0; k < passes.size() && k < 8; ++k) {
                const u64 key = passes[k].first;
                std::printf(" [%llu%s %llux%llu: %.0f/s %.1f%%]",
                            static_cast<unsigned long long>(key >> 48), (key >> 44 & 1) ? "+D" : "",
                            static_cast<unsigned long long>(key >> 22 & 0x3fffff),
                            static_cast<unsigned long long>(key & 0x3fffff),
                            passes[k].second.first / seconds,
                            100.0 * passes[k].second.second / cycles);
            }
        }
        std::printf("\n  tasks by function (exe offset):");
        for (auto& slot : g_task_slots) {
            const u64 fn = slot.fn.load(std::memory_order_relaxed);
            const u64 n = slot.count.exchange(0), c = slot.cycles.exchange(0);
            if (fn && n) {
                std::printf(" %#llx %.0f/s %.1f%%",
                            static_cast<unsigned long long>(
                                fn - reinterpret_cast<u64>(&__ImageBase)),
                            n / seconds, 100.0 * c / cycles);
            }
        }
        std::printf("\n  stage B by packet kind:");
        for (u32 k = 0; k < 6; ++k) {
            const u64 n = g_kind_packets[k].exchange(0);
            const u64 c = g_kind_cycles[k].exchange(0);
            if (n) {
                std::printf(" %s %.0f/s %.1f%% (%.2f us each)", kinds[k], n / seconds,
                            100.0 * c / cycles, c / (cycles / seconds / 1e6) / n);
            }
        }
    }
    if (g_a_draws) {
        const double us = cycles / seconds / 1e6;
        std::printf("\n  stage A per draw: %.0f/s, lookup %.2f us (%.1f%%), PostDraw %.2f us (%.1f%%)",
                    g_a_draws / seconds, g_a_draw_cycles[0] / us / g_a_draws,
                    100.0 * g_a_draw_cycles[0] / cycles, g_a_draw_cycles[1] / us / g_a_draws,
                    100.0 * g_a_draw_cycles[1] / cycles);
        g_a_draw_cycles[0] = g_a_draw_cycles[1] = 0;
        g_a_draws = 0;
    }
    if (const u64 gfx = AmdGpu::g_dispatches_gfx.exchange(0), asc = AmdGpu::g_dispatches_asc.exchange(0);
        gfx + asc) {
        std::printf("\n  dispatches: graphics queue %.0f/s, compute queues %.0f/s", gfx / seconds,
                    asc / seconds);
    }
    std::printf("\n  causal sites: compute dispatches %.0f/s, graphics draws %.0f/s, stage B packets %.0f/s, "
                "recorded commands %.0f/s",
                BbCausal::g_hits[0].exchange(0) / seconds, BbCausal::g_hits[1].exchange(0) / seconds,
                BbCausal::g_hits[2].exchange(0) / seconds, BbCausal::g_hits[3].exchange(0) / seconds);
    if (BindMemoStats()) {
        const u64 clean = g_bind_memo_counts[0].exchange(0), dirty = g_bind_memo_counts[1].exchange(0),
                  fresh = g_bind_memo_counts[2].exchange(0);
        const double all = std::max<u64>(1, clean + dirty + fresh);
        std::printf("\n  binding memo ceiling: %.0f stage bindings/s, same buffers %.1f%% (clean) + %.1f%% "
                    "(CPU wrote one since), new %.1f%%",
                    all / seconds, 100.0 * clean / all, 100.0 * dirty / all, 100.0 * fresh / all);
    }
    std::printf("\n  stage A waits over 0.5%%:");
    for (const auto& [function, lines] : drain_sites) {
        for (const auto& [line, waited] : lines) {
            if (waited * 200 > cycles) {
                std::printf(" %s:%u %.1f%%", function, line, 100.0 * waited / cycles);
            }
        }
    }
    std::printf("\n  pending GPU writes: notes %.0f/s (%.1f entries scanned), overlap checks past the "
                "bounds %.0f/s (%.1f entries), list %zu",
                pending_stats[0] / seconds,
                pending_stats[0] ? double(pending_stats[1]) / pending_stats[0] : 0.0,
                pending_stats[2] / seconds,
                pending_stats[2] ? double(pending_stats[3]) / pending_stats[2] : 0.0,
                pending_writes.size() + pending_big_writes.size());
    std::fill(std::begin(pending_stats), std::end(pending_stats), 0);
    {
        u64 total = 0;
        for (const u64 n : g_pass_runs) {
            total += n;
        }
        std::printf("\n  render passes: %.0f/s, %.1f draws each; draws by pass length 1/2-3/4-7/8-15/"
                    "16-31/32-63/64+:",
                    g_pass_count / seconds, g_pass_count ? double(total) / g_pass_count : 0.0);
        for (const u64 n : g_pass_runs) {
            std::printf(" %.0f%%", total ? 100.0 * n / total : 0.0);
        }
        g_pass_runs = {};
        g_pass_count = 0;
    }
    std::printf("\n");
    drain_sites.clear();
    draw_pipe->drains_by_reason = {};
    window = now;
    last_tsc = tsc;
    last_packets = draw_pipe->packets;
    last_drains = draw_pipe->drains;
    last_drain_cycles = draw_pipe->drain_cycles;
    last_busy = busy;
}

bool Rasterizer::FilterDrawPasses() const {
    // FilterDraw's checks without its side effects: false when it would skip the draw or run
    // a pass of its own (fast clear elimination, resolve, depth/stencil copy).
    const auto& regs = Regs();
    using Mode = AmdGpu::ColorControl::OperationMode;
    const auto mode = regs.color_control.mode;
    if (mode == Mode::EliminateFastClear || mode == Mode::FmaskDecompress ||
        mode == Mode::Resolve || regs.primitive_type == AmdGpu::PrimitiveType::None) {
        return false;
    }
    const bool depth_copy =
        regs.depth_render_override.force_z_dirty && regs.depth_render_override.force_z_valid &&
        regs.depth_buffer.DepthValid() && regs.depth_buffer.DepthWriteValid() &&
        regs.depth_buffer.DepthAddress() != regs.depth_buffer.DepthWriteAddress();
    const bool stencil_copy =
        regs.depth_render_override.force_stencil_dirty &&
        regs.depth_render_override.force_stencil_valid && regs.depth_buffer.StencilValid() &&
        regs.depth_buffer.StencilWriteValid() &&
        regs.depth_buffer.StencilAddress() != regs.depth_buffer.StencilWriteAddress();
    return !(mode == Mode::Disable && (depth_copy || stencil_copy));
}

// bbport diagnosis: BB_NULL_PIPELINE_LOG=1: draws dropped because no pipeline was selected (a
// shader the recompiler or the stage setup refuses, or one still compiling), by vertex and pixel
// program address and index count, every 5 s. A draw dropped every frame shows up as a steady
// count (U2: the carried gun skinned each frame but never drawn).
void Rasterizer::NoteNullPipelineDraw() {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_NULL_PIPELINE_LOG");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    const auto& regs = Regs();
    const auto program = [&](u32 stage) -> u64 {
        const auto* pgm = regs.ProgramForStage(stage);
        return pgm ? reinterpret_cast<u64>(pgm->Address<u32*>()) : 0;
    };
    struct Key {
        u64 vs, ps;
        u32 indices, stages;
        bool operator==(const Key&) const = default;
    };
    static std::vector<std::pair<Key, u64>> counts;
    static u64 total = 0;
    static auto window = std::chrono::steady_clock::now();
    // ProgramForStage: 0 = pixel, 1 = vertex.
    const Key key{program(1), program(0), regs.num_indices, regs.stage_enable.raw};
    ++total;
    auto it = std::ranges::find_if(counts, [&](const auto& c) { return c.first == key; });
    if (it == counts.end()) {
        if (counts.size() < 64) {
            counts.push_back({key, 1});
        }
    } else {
        ++it->second;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5)) {
        return;
    }
    window = now;
    std::ranges::sort(counts, std::greater{}, &std::pair<Key, u64>::second);
    std::printf("Null pipeline: %llu draws dropped in 5 s\n", static_cast<unsigned long long>(total));
    for (size_t i = 0; i < counts.size() && i < 12; ++i) {
        const auto& [k, n] = counts[i];
        std::printf("  %llu x vs %#llx ps %#llx, %u indices, stages %#x\n",
                    static_cast<unsigned long long>(n), static_cast<unsigned long long>(k.vs),
                    static_cast<unsigned long long>(k.ps), k.indices, k.stages);
    }
    counts.clear();
    total = 0;
}

// bbport diagnosis: BB_DRAW_WATCH_INDICES=<n>[,<n>...]: draws the game issues with those index
// counts, per 5 s, with their vertex/pixel program addresses (U2: is the carried gun's draw, 2991
// indices like the picked-up Beretta's, issued at all?).
// bbport 2026-11-09: do the games ever draw with alpha-to-coverage (DB_ALPHA_TO_MASK, 0xA2DC, bit 0)
// or a partial MSAA sample mask (PA_SC_AA_MASK_X0Y0_X1Y0 / X0Y1_X1Y1, 0xA30E/0xA30F)? The renderer
// ignores both (shadPS4 #5655 implements them). Each new combination is logged once (up to 16), with
// the draw count so far; BB_AA_STATE_LOG=0: off. The registers sit in padding of the Regs struct.
static void WatchAaState(const AmdGpu::Regs& regs) {
    static const bool on = [] {
        const char* env = std::getenv("BB_AA_STATE_LOG");
        return !(env && env[0] == '0');
    }();
    if (!on) {
        return;
    }
    const u32 a2m = regs.reg_array[0xA2DC];
    const u32 mask0 = regs.reg_array[0xA30E];
    const u32 mask1 = regs.reg_array[0xA30F];
    const bool a2m_on = (a2m & 1) != 0;
    const bool partial_mask = (mask0 != 0xFFFFFFFFu && mask0 != 0) || (mask1 != 0xFFFFFFFFu && mask1 != 0);
    static std::atomic<u64> draws{0};
    const u64 n = draws.fetch_add(1, std::memory_order_relaxed) + 1;
    if (!a2m_on && !partial_mask) {
        return;
    }
    static std::mutex lock;
    static std::vector<std::array<u32, 4>> seen;
    const std::array<u32, 4> key{a2m_on ? a2m : 0u, mask0, mask1, regs.aa_config.NumSamples()};
    std::scoped_lock guard{lock};
    if (seen.size() >= 16 || std::ranges::find(seen, key) != seen.end()) {
        return;
    }
    seen.push_back(key);
    std::printf("AA state: draw %llu uses %s%s (DB_ALPHA_TO_MASK %#x, PA_SC_AA_MASK %#010x %#010x, %u samples; "
                "not implemented here, shadPS4 #5655)\n",
                static_cast<unsigned long long>(n), a2m_on ? "alpha-to-coverage" : "",
                partial_mask ? (a2m_on ? " and a partial sample mask" : "a partial sample mask") : "", a2m,
                mask0, mask1, regs.aa_config.NumSamples());
    std::fflush(stdout);
}

static void WatchDrawIndices(const AmdGpu::Regs& regs) {
    static const std::vector<u32> watch = [] {
        std::vector<u32> out;
        if (const char* env = std::getenv("BB_DRAW_WATCH_INDICES")) {
            for (const char* p = env; *p;) {
                char* end;
                const unsigned long v = std::strtoul(p, &end, 10);
                if (end == p) {
                    break;
                }
                out.push_back(static_cast<u32>(v));
                p = *end == ',' ? end + 1 : end;
            }
        }
        return out;
    }();
    if (watch.empty() || std::ranges::find(watch, regs.num_indices) == watch.end()) {
        return;
    }
    static std::mutex mutex;
    static std::vector<std::pair<std::array<u64, 3>, u64>> seen;
    static auto window = std::chrono::steady_clock::now();
    std::scoped_lock lk{mutex};
    const auto program = [&](u32 stage) -> u64 {
        const auto* pgm = regs.ProgramForStage(stage);
        return pgm ? reinterpret_cast<u64>(pgm->Address<u32*>()) : 0;
    };
    const std::array<u64, 3> key{regs.num_indices, program(1), program(0)};
    auto it = std::ranges::find_if(seen, [&](const auto& s) { return s.first == key; });
    if (it == seen.end()) {
        seen.push_back({key, 1});
    } else {
        ++it->second;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5)) {
        return;
    }
    window = now;
    for (const auto& [k, n] : seen) {
        std::printf("Draw watch: %llu draws of %llu indices, vs %#llx ps %#llx (5 s)\n",
                    static_cast<unsigned long long>(n), static_cast<unsigned long long>(k[0]),
                    static_cast<unsigned long long>(k[1]), static_cast<unsigned long long>(k[2]));
    }
    seen.clear();
}

namespace {
/// bbport diagnosis (BB_MOTION_COST=1): cycles of a scope into two MotionCost counters.
struct MotionCostTimer {
    MotionCost::Counter draws, cycles;
    u64 start = MotionCost::On() ? __rdtsc() : 0;
    ~MotionCostTimer() {
        if (start) {
            MotionCost::Add(draws, 1);
            MotionCost::Add(cycles, __rdtsc() - start);
        }
    }
};
/// BB_MOTION_COST=1: every 600 frames, per frame: each thread's time and the motion parts per motion draw.
void ReportMotionCost() {
    static u64 frames = 0, tsc0 = 0;
    static std::chrono::steady_clock::time_point t0{};
    if (++frames % 600 != 0) {
        return;
    }
    const u64 tsc = __rdtsc();
    const auto now = std::chrono::steady_clock::now();
    static std::array<u64, MotionCost::Count> last{};
    const auto totals = MotionCost::Totals();
    std::array<u64, MotionCost::Count> c{};
    for (u32 i = 0; i < MotionCost::Count; ++i) {
        c[i] = totals[i] - last[i];
    }
    last = totals;
    if (tsc0) {
        const double ns = std::chrono::duration<double, std::nano>(now - t0).count() / double(tsc - tsc0);
        const auto us_frame = [&](u64 cycles) { return double(cycles) * ns / 600.0 / 1000.0; };
        const auto ns_each = [&](u64 cycles, u64 n) { return n ? double(cycles) * ns / double(n) : 0.0; };
        const u64 prep = c[MotionCost::PrepUsed] + c[MotionCost::PrepLate] + c[MotionCost::PrepUnavailable] +
                         c[MotionCost::PrepChecksum] + c[MotionCost::PrepRejected];
        std::printf("Motion cost (per frame, 600 frames, %.1f fps): stage A %.0f draws %.0f us (%.0f ns each); stage B "
                    "%.0f draws %.0f us (%.0f ns each) + %.0f motion draws %.0f us (%.0f ns each: identity %.1f, "
                    "offsets %.1f, history %.1f (allocation %.1f), attach %.1f; paired later %.1f ns a draw); workers %.0f draws %.0f us (%.0f ns each); prepared "
                    "used %.1f%%, late %.1f%%, unavailable %.1f%%, checksum %.1f%%, rejected %.1f%%\n",
                    600.0 / (std::chrono::duration<double>(now - t0).count()),
                    c[MotionCost::ADraws] / 600.0, us_frame(c[MotionCost::ACycles]),
                    ns_each(c[MotionCost::ACycles], c[MotionCost::ADraws]), c[MotionCost::BDraws] / 600.0,
                    us_frame(c[MotionCost::BCycles]), ns_each(c[MotionCost::BCycles], c[MotionCost::BDraws]),
                    c[MotionCost::BMotionDraws] / 600.0, us_frame(c[MotionCost::BMotionCycles]),
                    ns_each(c[MotionCost::BMotionCycles], c[MotionCost::BMotionDraws]),
                    ns_each(c[MotionCost::BIdentity], c[MotionCost::BMotionDraws]),
                    ns_each(c[MotionCost::BOffsets], c[MotionCost::BMotionDraws]),
                    ns_each(c[MotionCost::BHistory], c[MotionCost::BMotionDraws]),
                    ns_each(c[MotionCost::BPair], c[MotionCost::BMotionDraws]),
                    ns_each(c[MotionCost::BAttach], c[MotionCost::BMotionDraws]),
                    ns_each(c[MotionCost::BFlushCycles], c[MotionCost::BFlushDraws]), c[MotionCost::WDraws] / 600.0,
                    us_frame(c[MotionCost::WCycles]), ns_each(c[MotionCost::WCycles], c[MotionCost::WDraws]),
                    prep ? 100.0 * c[MotionCost::PrepUsed] / prep : 0.0,
                    prep ? 100.0 * c[MotionCost::PrepLate] / prep : 0.0,
                    prep ? 100.0 * c[MotionCost::PrepUnavailable] / prep : 0.0,
                    prep ? 100.0 * c[MotionCost::PrepChecksum] / prep : 0.0,
                    prep ? 100.0 * c[MotionCost::PrepRejected] / prep : 0.0);
        // The workers' parts of a prepared draw, by class.
        const auto worker = [&](const char* name, u32 draws, u32 base) {
            const u64 n = c[draws];
            const auto part = [&](u32 p) { return ns_each(c[base + p], n); };
            const double programs = n ? double(c[base + MotionCost::WorkerSplit::Programs]) / double(n) : 0.0;
            const double compares = c[base + MotionCost::WorkerSplit::Programs]
                                        ? double(c[base + MotionCost::WorkerSplit::PermCompares]) /
                                              double(c[base + MotionCost::WorkerSplit::Programs])
                                        : 0.0;
            using P = MotionCost::WorkerSplit;
            std::printf("Motion cost workers %s: %.0f draws a frame, ns a draw: key %.0f (in it, for %.1f stage "
                        "programs: find %.0f, info+flat %.0f, specialization %.0f, permutation %.0f with %.2f compares "
                        "each), pipeline lookup %.0f, ensure %.0f, stages+resources %.0f, identity+place %.0f, vertex "
                        "inputs %.0f, hand-over %.0f = %.0f\n",
                        name, double(n) / 600.0, part(P::Key), programs, part(P::ProgramFind), part(P::InfoFlat),
                        part(P::Spec), part(P::PermFind), compares, part(P::Lookup), part(P::Ensure), part(P::Stages),
                        part(P::Identity), part(P::VertexInputs), part(P::HandOver),
                        part(P::Key) + part(P::Lookup) + part(P::Ensure) + part(P::Stages) + part(P::Identity) +
                            part(P::VertexInputs) + part(P::HandOver));
        };
        worker("G-buffer", MotionCost::GWDraws, MotionCost::GW0);
        worker("others", MotionCost::NWDraws, MotionCost::NW0);
        if (c[MotionCost::BGate] || c[MotionCost::WStillDraws]) {
            std::printf("Motion cost gate: %.1f ns a motion draw on stage B (the still table %.1f), %.0f still draws a "
                        "frame; workers: %.0f places (with the gate: and still keys) a frame, %.0f ns each\n",
                        ns_each(c[MotionCost::BGate], c[MotionCost::BMotionDraws]),
                        ns_each(c[MotionCost::BGateSeen], c[MotionCost::BMotionDraws]),
                        c[MotionCost::BGated] / 600.0, c[MotionCost::WStillDraws] / 600.0,
                        ns_each(c[MotionCost::WStill], c[MotionCost::WStillDraws]));
        }
        const auto parts = [&](u32 base, u64 n) {
            return std::array<double, 5>{ns_each(c[base], n), ns_each(c[base + 1], n), ns_each(c[base + 2], n),
                                         ns_each(c[base + 3], n), ns_each(c[base + 4], n)};
        };
        const auto g = parts(MotionCost::C0, c[MotionCost::CDraws]);
        const auto o = parts(MotionCost::O0, c[MotionCost::ODraws]);
        std::printf("Motion cost parts (ns a draw: to binding, binding, to rendering, BeginRendering, rest): G-buffer "
                    "%.0f draws %.0f %.0f %.0f %.0f %.0f = %.0f; others %.0f draws %.0f %.0f %.0f %.0f %.0f = %.0f; "
                    "recording thread %.0f chunks %.0f us a frame\n",
                    c[MotionCost::CDraws] / 600.0, g[0], g[1], g[2], g[3], g[4], g[0] + g[1] + g[2] + g[3] + g[4],
                    c[MotionCost::ODraws] / 600.0, o[0], o[1], o[2], o[3], o[4], o[0] + o[1] + o[2] + o[3] + o[4],
                    c[MotionCost::RChunks] / 600.0, us_frame(c[MotionCost::RCycles]));
        const auto steps = [&](u32 base, u64 n) {
            std::array<double, 9> r{};
            for (u32 i = 0; i < 9; ++i) {
                r[i] = ns_each(c[base + i], n);
            }
            return r;
        };
        const auto gs = steps(MotionCost::CS0, c[MotionCost::CDraws]);
        const auto os = steps(MotionCost::OS0, c[MotionCost::ODraws]);
        std::printf("Motion cost rest steps (ns a draw: to motion, motion, jitter, push+descriptors, to dynamic state, "
                    "dynamic state, pass+barrier+begin, draw command, after): G-buffer %.0f %.0f %.0f %.0f %.0f %.0f "
                    "%.0f %.0f %.0f; others %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f\n",
                    gs[0], gs[1], gs[2], gs[3], gs[4], gs[5], gs[6], gs[7], gs[8], os[0], os[1], os[2], os[3], os[4],
                    os[5], os[6], os[7], os[8]);
        const auto bind = [&](u32 base, u64 n) {
            const double d = n ? double(n) : 1.0;
            return std::array<double, 6>{ns_each(c[base], n), ns_each(c[base + 1], n), c[base + 2] / d,
                                         c[base + 3] / d, 100.0 * c[base + 4] / d, c[base + 5] / d};
        };
        const auto gb = bind(MotionCost::CB0, c[MotionCost::CDraws]);
        const auto ob = bind(MotionCost::OB0, c[MotionCost::ODraws]);
        std::printf("Motion cost bind (a draw: push ns, descriptors ns, writes, descriptors, %% descriptor-set path, push "
                    "bytes): G-buffer %.0f %.0f %.1f %.1f %.1f%% %.0f; others %.0f %.0f %.1f %.1f %.1f%% %.0f\n",
                    gb[0], gb[1], gb[2], gb[3], gb[4], gb[5], ob[0], ob[1], ob[2], ob[3], ob[4], ob[5]);
    }
    tsc0 = tsc;
    t0 = now;
}
} // namespace

void Rasterizer::Draw(bool is_indexed, u32 index_offset, const PreparedDraw* prepared) {
    RENDERER_TRACE;
    MotionCostTimer motion_cost_timer{MotionCost::ADraws, MotionCost::ACycles};
    BbStats::draws.fetch_add(1, std::memory_order_relaxed);
    WatchDrawIndices(Regs());
    WatchAaState(Regs());

    // bbport: with the draw pipeline this thread only selects the pipeline and hands the draw
    // to the recording thread (DrawRecord there); draws FilterDraw handles itself run here.
    const bool pipelined = UseDrawPipe();
    if (pipelined && !FilterDrawPasses() &&
        !BbToggle::Disabled(BbToggle::PipelinedMemoryWrites)) {
        PostDraw(nullptr, nullptr, false, 0);
        return;
    }
    if (!pipelined || !FilterDrawPasses()) {
        DrainDrawPipe(DrawPipe::ReasonDraw);
        FrameCapture::Poll();
        scheduler.PopPendingOperations();
        if (!FilterDraw()) {
            return;
        }
    }
    const u64 lookup_start = StageBStats() ? __rdtsc() : 0;
    const GraphicsPipeline* pipeline = pipeline_cache.GetGraphicsPipeline({}, prepared);
    if (lookup_start) {
        g_a_draw_cycles[0] += __rdtsc() - lookup_start;
        ++g_a_draws;
    }
    if (pipeline && DrawBatchEnabled()) {
        pipeline_cache.GetBatchedGraphicsPipeline(pipeline);
    }
    const PreparedDraw* used_prepared = pipeline_cache.UsedPrepared();
    if (prepared) {
        draw_prep->Count(pipeline != nullptr &&
                         prepared->state.load(std::memory_order_acquire) == PreparedDraw::Ready &&
                         prepared->reg_checksum == liverpool->gfx_reg_checksum);
        if (MotionCost::On()) {
            const u32 state = prepared->state.load(std::memory_order_acquire);
            MotionCost::Add(used_prepared                            ? MotionCost::PrepUsed
                            : state == PreparedDraw::Pending         ? MotionCost::PrepLate
                            : state == PreparedDraw::Unavailable     ? MotionCost::PrepUnavailable
                            : prepared->reg_checksum != liverpool->gfx_reg_checksum ? MotionCost::PrepChecksum
                                                                                    : MotionCost::PrepRejected,
                            1);
        }
    }
    if (!pipeline) {
        NoteNullPipelineDraw();
        return;
    }
    if (pipelined && FilterDrawPasses()) {
        const u64 post_start = lookup_start ? __rdtsc() : 0;
        PostDraw(pipeline, used_prepared, is_indexed, index_offset);
        if (post_start) {
            g_a_draw_cycles[1] += __rdtsc() - post_start;
        }
        return;
    }
    DrawRecord(pipeline, used_prepared, is_indexed, index_offset);
}

// bbport diagnosis: BB_STALE_CHECK=<hex low>:<hex high> ("1": U3's deformed vertex area
// 0x1100000000-0x1101000000). Each compute dispatch writing there records its output slot; the
// guest's flip starts a new frame. Draws whose vertex inputs there lie in no slot written since
// the last flip are printed (recording thread only: dispatches, draws and the flip run there in
// stream order).
namespace {
struct StaleTracker {
    VAddr low = 0, high = 0;
    struct Slot {
        VAddr start, end;
        u32 stride, cs_hash;
        VAddr input; ///< the dispatch's first input buffer (the mesh it deforms)
        bool read = false; ///< a draw this frame read it
    };
    /// Outputs no draw read before the flip, by (cs hash, size), over the report window.
    std::vector<std::pair<std::pair<u32, u64>, u64>> unread;
    u64 slots_seen = 0;
    /// Draws: their first buffer outside the area (a fixed per-mesh stream) -> the input mesh of
    /// the slot they read, as first seen. A different pairing later is printed.
    std::unordered_map<VAddr, VAddr> pairing;
    u64 pair_changes = 0;
    std::vector<Slot> slots; ///< this frame's output slots
    u64 frames = 0, checked = 0, stale = 0, printed = 0;
    std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
};
StaleTracker& Stale() {
    static StaleTracker tracker = [] {
        StaleTracker t;
        if (const char* env = std::getenv("BB_STALE_CHECK")) {
            if (env[0] == '1' && env[1] == 0) {
                t.low = 0x1100000000ull;
                t.high = 0x1101000000ull;
            } else {
                char* end;
                t.low = std::strtoull(env, &end, 16);
                t.high = *end == ':' ? std::strtoull(end + 1, nullptr, 16) : 0;
            }
        }
        return t;
    }();
    return tracker;
}
bool StaleCheckEnabled() {
    return Stale().high != 0;
}
/// One dispatch's output: the lowest written buffer and its size (the interleaved streams of a
/// slot start at +0, +0xc, +0x14).
void NoteComputeSlot(VAddr start, u64 size, u32 stride, u32 cs_hash, VAddr input) {
    auto& t = Stale();
    if (start >= t.high || start + size <= t.low) {
        return;
    }
    t.slots.push_back({start, start + size, stride, cs_hash, input});
}
void CheckStaleRead(VAddr address, u64 size, u32 vs_hash) {
    auto& t = Stale();
    if (address >= t.high || address + size <= t.low) {
        return;
    }
    ++t.checked;
    bool found = false;
    for (auto& slot : t.slots) {
        if (address >= slot.start && address < slot.end) {
            slot.read = true;
            found = true;
        }
    }
    if (!found) {
        ++t.stale;
        if (t.printed++ < 300) {
            std::printf("Stale check: vs %08x reads %#llx (%llu bytes), in no output slot of frame "
                        "%llu (%zu slots)\n",
                        vs_hash, static_cast<unsigned long long>(address),
                        static_cast<unsigned long long>(size),
                        static_cast<unsigned long long>(t.frames), t.slots.size());
        }
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - t.window >= std::chrono::seconds(5)) {
        std::printf("Stale check: %llu of %llu vertex reads in no slot of the current frame (5 s, "
                    "%llu frames)\n",
                    static_cast<unsigned long long>(t.stale),
                    static_cast<unsigned long long>(t.checked),
                    static_cast<unsigned long long>(t.frames));
        t.checked = t.stale = 0;
        t.window = now;
    }
}
} // namespace


void Rasterizer::CheckConstants() {
    if (!ConstCheckHash()) {
        return;
    }
    std::scoped_lock lk{const_mutex};
    for (const auto& snapshot : const_pending) {
        ++const_checked;
        std::vector<u32> flat(snapshot.flat.size());
        std::memcpy(flat.data(), snapshot.user_data.data(),
                    std::min(flat.size(), snapshot.user_data.size()) * sizeof(u32));
        if (snapshot.walker) {
            snapshot.walker(snapshot.user_data.data(), flat.data());
        }
        std::string changes;
        for (size_t i = 0; i < flat.size(); ++i) {
            if (flat[i] != snapshot.flat[i] && changes.size() < 300) {
                changes += fmt::format(" flat[{}] {:08x}->{:08x}", i, snapshot.flat[i], flat[i]);
            }
        }
        for (const auto& [address, bytes] : snapshot.rings) {
            if (memory->IsValidGpuMapping(address, bytes.size()) &&
                std::memcmp(reinterpret_cast<const void*>(address), bytes.data(), bytes.size())) {
                changes += fmt::format(" ring {:#x} ({} bytes)", address, bytes.size());
            }
        }
        if (!changes.empty()) {
            ++const_changed;
            if (const_printed++ < 300) {
                std::printf("Const check: shader %08x constants changed before the fence:%s\n",
                            ConstCheckHash(), changes.c_str());
            }
        }
    }
    const_pending.clear();
    static auto window = std::chrono::steady_clock::now();
    if (std::chrono::steady_clock::now() - window >= std::chrono::seconds(5)) {
        window = std::chrono::steady_clock::now();
        std::printf("Const check: %llu draws checked, %llu with changed constants\n",
                    static_cast<unsigned long long>(const_checked),
                    static_cast<unsigned long long>(const_changed));
    }
}

// bbport diagnosis: BB_DRAW_BARRIER=1 — every draw starts a new render pass after a barrier
// from all commands to all commands (a missing draw -> later draw dependency shows as gone).
static void FullBarrierBeforeDraw(Scheduler& scheduler) {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_DRAW_BARRIER");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    scheduler.EndRendering();
    scheduler.Record([](vk::CommandBuffer cmdbuf) {
        const vk::MemoryBarrier2 barrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eMemoryRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
        };
        cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &barrier});
    });
}

// bbport diagnosis: BB_FORCE_VB_UPLOAD=1 (or letters: v vertex streams, i index data, b
// read-only shader buffers): every draw uploads that data from guest memory again.
static bool ForceUploadKind(char kind) {
    const char* env = std::getenv("BB_FORCE_VB_UPLOAD");
    if (!env || !env[0]) {
        return false;
    }
    return std::strcmp(env, "1") == 0 || std::strchr(env, kind) != nullptr;
}

// bbport diagnosis: BB_FORCE_FILTER=<letters> narrows the forced uploads of read-only shader
// buffers (BB_FORCE_VB_UPLOAD=b): c compute, g graphics, v vertex, f fragment stages; S up to
// 16 KiB, L larger, X 16 KiB to 4 MiB, M over 4 MiB. Letters of one group combine with or, the
// groups with and.
static bool ForceUploadFilter(Shader::SwStage sw_stage, u64 size) {
    static const std::string filter = [] {
        const char* env = std::getenv("BB_FORCE_FILTER");
        return std::string{env ? env : ""};
    }();
    const auto has = [&](char c) { return filter.find(c) != std::string::npos; };
    if (has('c') || has('g') || has('v') || has('f')) {
        const bool compute = sw_stage == Shader::SwStage::Compute;
        const bool ok = (has('c') && compute) || (has('g') && !compute) ||
                        (has('v') && sw_stage == Shader::SwStage::Vertex) ||
                        (has('f') && sw_stage == Shader::SwStage::Fragment);
        if (!ok) {
            return false;
        }
    }
    if (has('S') || has('L') || has('M') || has('X')) {
        const bool small = size <= 16_KB;
        const bool huge = size > 4_MB;
        if (!((has('S') && small) || (has('L') && !small) || (has('M') && huge) ||
              (has('X') && !small && !huge))) {
            return false;
        }
    }
    return true;
}

// bbport diagnosis: BB_FORCE_UPLOAD_VS=<vertex shader hash>[:index|:buffers]: that shader's
// draws upload their index data and/or read-only buffers from guest memory again (as
// BB_FORCE_VB_UPLOAD does for every draw).
static u32 ForceUploadVs(bool index) {
    static const std::pair<u32, int> setting = [] {
        const char* env = std::getenv("BB_FORCE_UPLOAD_VS");
        if (!env) {
            return std::pair<u32, int>{0, 0};
        }
        char* end;
        const u32 hash = static_cast<u32>(std::strtoull(env, &end, 16));
        const int kind = !std::strcmp(end, ":index") ? 1 : !std::strcmp(end, ":buffers") ? 2 : 3;
        return std::pair<u32, int>{hash, kind};
    }();
    return (setting.second & (index ? 1 : 2)) ? setting.first : 0;
}

// bbport: BB_DOF=0 leaves out the game's depth of field, BB_DOF=aim only while the player aims
// (bbgpu_note_aiming, until 0.4 s after the aiming camera stops: the game fades its blur out).
// Uncharted 2 and 3 share it: a separable blur of the half-size scene (compute 8b10b4cb,
// 1c3672c5); the composite then blends in the unblurred image left in its target.
static std::atomic<double> last_aiming{0.0};
extern "C" void bbgpu_note_aiming(void) {
    last_aiming.store(std::chrono::duration<double>(
                          std::chrono::steady_clock::now().time_since_epoch()).count(),
                      std::memory_order_relaxed);
}
static bool SkipDepthOfField(u64 hash) {
    if (static_cast<u32>(hash) != 0x8b10b4cbu && static_cast<u32>(hash) != 0x1c3672c5u) {
        return false;
    }
    // The frame's value (BbLive: the in-game menu's Depth of field changes it between frames).
    const int mode = BbLive::Render().depth_of_field;
    if (mode == BbLive::DofGame) {
        return false;
    }
    if (mode == BbLive::DofOff) {
        return true;
    }
    const double now = std::chrono::duration<double>(
                           std::chrono::steady_clock::now().time_since_epoch()).count();
    return now - last_aiming.load(std::memory_order_relaxed) < 0.4;
}

// bbport: BB_SKIP_SHADERS=<hash>,...: draws and dispatches of these pixel/compute shaders
// are not recorded (diagnostic: which pass of a frame causes a visual problem).
static bool SkipShader(u64 hash) {
    static const std::vector<u64> skipped = [] {
        std::vector<u64> list;
        if (const char* env = std::getenv("BB_SKIP_SHADERS")) {
            for (const char* p = env; *p;) {
                char* end;
                const u64 value = std::strtoull(p, &end, 16);
                if (end == p) {
                    break;
                }
                list.push_back(value);
                p = *end == ',' ? end + 1 : end;
            }
        }
        return list;
    }();
    if (hash && std::find(skipped.begin(), skipped.end(), hash) != skipped.end()) {
        return true;
    }
    return SkipDepthOfField(hash);
}

// bbport (runtime_info.h, ClipJitter): a pipeline whose vertex shader adds the jitter gets it in the push data
// offsets (NDC: pixels over the half viewport size, which push xscale / yscale hold for clip-enabled draws, also
// flipped), 0 when the draw is not jittered (the offsets otherwise hold the game's viewport offset, which only
// clip-disabled shaders read), and the viewport stays on whole pixels.
void Rasterizer::ClipJitterPush(const GraphicsPipeline* pipeline) {
    if (!pipeline->UsesClipJitter()) {
        return;
    }
    push_data.xoffset = draw_jitter[0] != 0.f && push_data.xscale != 0.f ? draw_jitter[0] / push_data.xscale : 0.f;
    push_data.yoffset = draw_jitter[1] != 0.f && push_data.yscale != 0.f ? draw_jitter[1] / push_data.yscale : 0.f;
    draw_jitter = {};
}

void Rasterizer::DrawRecord(const GraphicsPipeline* pipeline, const PreparedDraw* used_prepared,
                            bool is_indexed, u32 index_offset) {
    MotionCostTimer motion_cost_timer{pipeline->GetGraphicsKey().motion_vectors ? MotionCost::BMotionDraws
                                                                                 : MotionCost::BDraws,
                                      pipeline->GetGraphicsKey().motion_vectors ? MotionCost::BMotionCycles
                                                                                 : MotionCost::BCycles};
    if (GuestSync::On()) {
        GuestSync::NoteWork(false);
    }
    if (GuestSync::GuestBarriers()) {
        if (runtime.guest_dirty && (runtime.guest_barrier_pending || runtime.guest_last_work == 2)) {
            needs_barrier = true;
        }
        runtime.guest_last_work = 1;
    }
    // bbport diagnosis (BB_FRAME_STATS): stage B draws by class (depth-only / colour), cycles.
    struct DrawClassTimer {
        u32 cls;
        u64 start = StageBStats() ? __rdtsc() : 0;
        u64 pass = 0; ///< colour targets, depth, size (set at BeginRendering)
        ~DrawClassTimer() {
            if (!start) {
                return;
            }
            const u64 cycles = __rdtsc() - start;
            g_draw_class[cls].fetch_add(1, std::memory_order_relaxed);
            g_draw_class_cycles[cls].fetch_add(cycles, std::memory_order_relaxed);
            std::scoped_lock lk{g_pass_mutex};
            auto& entry = g_pass_stats[pass];
            ++entry.first;
            entry.second += cycles;
        }
    } draw_class_timer{(pipeline->GetGraphicsKey().mrt_mask & 0xff) == 0 ? 0u : 1u};
    if (DrawPipe::OnStageB()) {
        FrameCapture::Poll();
        scheduler.PopPendingOperations();
    }
    // bbport diagnosis (BB_LIST_PS=1): every 10 s, the pixel shaders drawn and their draw counts
    // (the candidates for a BB_SKIP_SHADERS bisect of a visual problem).
    if (static const bool list_ps = std::getenv("BB_LIST_PS") != nullptr; list_ps) {
        static std::unordered_map<u64, u64> drawn;
        static auto window = std::chrono::steady_clock::now();
        if (const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)]) {
            ++drawn[ps->pgm_hash];
        }
        if (const auto now = std::chrono::steady_clock::now(); now - window >= std::chrono::seconds(10)) {
            std::string line = "Pixel shaders (10 s):";
            for (const auto& [hash, count] : drawn) {
                line += fmt::format(" {:x}:{}", hash, count);
            }
            std::printf("%s\n", line.c_str());
            drawn.clear();
            window = now;
        }
    }
    if (const auto* skip_ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        skip_ps && SkipShader(skip_ps->pgm_hash)) {
        return;
    }
    if (SkipShader(pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash)) {
        return; // bbport: BB_SKIP_SHADERS also matches vertex shaders
    }
    const auto& regs = Regs();
    // bbport: the pass copying a finished frame to a display buffer; the previous draw's
    // target is that frame.
    if (camera_motion->Enabled() && regs.color_buffers[0] &&
        FrameCapture::IsDisplayBuffer(regs.color_buffers[0].Address())) {
        scene_started = false;
        scene_targets->Sweep();
        upscaler->BeforeDisplayPass(regs.color_buffers[0].Address());
        camera_motion->OnDisplayPass(cb_descs[0].first);
        if (upscaler->OnFrameStart()) {
            object_motion->InvalidateHistory();
            camera_motion->InvalidateHistory();
        }
        camera_motion->SetJitter(upscaler->Jitter());
        // bbport: once per shown frame. Uncharted draws into the display buffer several times a frame
        // (the composite, its copies, the HUD): when every one of them started a new object motion
        // frame, the positions stored during the scene were two or more "frames" old by the next
        // scene and never matched (BB_FRAME_STATS: "Object motion: N draws, N stored, 0 with
        // history": no object vectors at all).
        {
            static u64 motion_flip = ~0ull;
            const u64 flip = g_flips.load(std::memory_order_relaxed);
            if (flip != motion_flip) {
                motion_flip = flip;
                object_motion->OnFrameStart();
                if (Motion::Survey::On()) {
                    motion_survey.NextFrame();
                }
                if (MotionCost::On()) {
                    ReportMotionCost();
                }
            }
        }
        NoteFrameStart();
        static const char* scene_debug = std::getenv("BB_SCENE_DEBUG");
        scene_debug_frame = scene_debug && std::remove(scene_debug) == 0;
        scene_targets->debug = scene_debug_frame;
    }
    int cost_base = -1;
    if (MotionCost::On()) {
        const bool candidate = pipeline->GetGraphicsKey().motion_vectors || MotionCost::GbufferCandidate(Regs());
        MotionCost::Add(candidate ? MotionCost::CDraws : MotionCost::ODraws, 1);
        cost_base = candidate ? MotionCost::C0 : MotionCost::O0;
    }
    DrawPartTimer draw_parts{DispatchStatsOn(), cost_base};
    bind_prepared = used_prepared;
    motion_draw = pipeline->GetGraphicsKey().motion_vectors;
    motion_geometry = 0;

    PrepareRenderState(pipeline);
    if (upscaler->Enabled() && std::popcount(pipeline->GetGraphicsKey().mrt_mask) == 1) {
        const auto& viewport = Regs().viewports[0];
        upscaler->OnDraw(pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                         cb_descs[0].first, db_desc.first,
                         UiComposition::NativeViewport(viewport.xscale * 2, viewport.yscale * 2));
    }
    const PreparedDraw* draw_prepared = bind_prepared;
    // bbport: vertex and index buffers are resolved while the helper binds textures (their
    // commands are recorded after BeginRendering, as before).
    draw_inputs = {pipeline, draw_prepared, index_offset, is_indexed, true, false};
    current_vs_hash = u32(pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash);
    draw_parts.Next();
    const bool bound = BindResources(pipeline);
    draw_parts.Next();
    bind_prepared = nullptr; // indirect draws and dispatches bind without prepared sharps
    const bool inputs_resolved = draw_inputs.resolved;
    draw_inputs.pending = false;
    if (!bound) {
        return;
    }
    // bbport diagnosis: BB_TRACE_PS=<hash>: that pixel shader's buffers, the first 8 floats
    // (every 30th draw, 400 at most).
    {
        static const u64 trace_ps = [] {
            const char* env = std::getenv("BB_TRACE_PS");
            return env ? std::strtoull(env, nullptr, 16) : 0ull;
        }();
        const auto* ps_info = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        if (trace_ps && ps_info) {
            const auto& ps = *ps_info;
            static std::atomic<u32> traced{0};
            if (u32(ps.pgm_hash) == u32(trace_ps) && (traced.fetch_add(1) % 30) == 0 &&
                traced.load() < 30 * 400) {
                for (u32 i = 0; i < ps.buffers.size(); ++i) {
                    const auto& desc = ps.buffers[i];
                    if (desc.IsSpecial()) continue;
                    const auto sharp = desc.GetSharp(ps);
                    float f[8]{};
                    if (sharp.base_address && sharp.GetSize() >= 32) {
                        std::memcpy(f, reinterpret_cast<const void*>(sharp.base_address), 32);
                    }
                    std::printf("Trace ps %08x buffer %u: %g %g %g %g %g %g %g %g\n",
                                u32(ps.pgm_hash), i, f[0], f[1], f[2], f[3], f[4], f[5], f[6],
                                f[7]);
                }
            }
        }
    }
    // bbport diagnosis: BB_DUMP_PS=<pixel shader hash,...> with BB_DUMP_PS_TRIGGER=<file>: when
    // the file exists, the next frame's draws of those shaders write every RGBA16F/RGBA8 image they
    // bind (mips 0..3, as before the draw) to BB_DUMP_DIR as psdump_*.raw.
    {
        static const std::vector<u32> dump_ps = [] {
            std::vector<u32> list;
            if (const char* env = std::getenv("BB_DUMP_PS")) {
                for (const char* p = env; *p;) {
                    char* end;
                    const u32 value = u32(std::strtoul(p, &end, 16));
                    if (end == p) break;
                    list.push_back(value);
                    p = *end == ',' ? end + 1 : end;
                }
            }
            return list;
        }();
        static const char* dump_trigger = std::getenv("BB_DUMP_PS_TRIGGER");
        static u64 dump_flip = ~0ull;
        static u32 dump_draw = 0;
        const u64 flip_now = g_flips.load(std::memory_order_relaxed);
        const auto* dump_fs = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        if (dump_trigger && !dump_ps.empty()) {
            if (dump_flip == ~0ull && std::filesystem::exists(dump_trigger)) {
                std::error_code ec;
                std::filesystem::remove(dump_trigger, ec);
                dump_flip = flip_now + 1;
                dump_draw = 0;
            }
            if (dump_flip != ~0ull && flip_now > dump_flip) {
                dump_flip = ~0ull;
            }
            if (dump_fs && flip_now == dump_flip &&
                std::find(dump_ps.begin(), dump_ps.end(), u32(dump_fs->pgm_hash)) != dump_ps.end()) {
                static const std::string dir = [] {
                    const char* env = std::getenv("BB_DUMP_DIR");
                    return std::string{env && env[0] ? env : "out/dump"};
                }();
                ++dump_draw;
                scheduler.EndRendering();
                std::vector<VideoCore::ImageId> seen;
                u32 index = 0;
                for (const auto id : bound_images) {
                    if (!id || std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
                    seen.push_back(id);
                    auto& image = texture_cache.GetImage(id);
                    const auto format = image.info.pixel_format;
                    const bool rgba8 = format == vk::Format::eR8G8B8A8Unorm ||
                                       format == vk::Format::eR8G8B8A8Srgb;
                    if (format != vk::Format::eR16G16B16A16Sfloat && !rgba8) continue;
                    runtime.Transit(&image, vk::ImageLayout::eGeneral,
                                    vk::PipelineStageFlagBits2::eTransfer,
                                    vk::AccessFlagBits2::eTransferRead);
                    runtime.FlushBarriers();
                    const auto cmd = scheduler.CommandBuffer();
                    const u32 levels = std::min(4u, u32(image.info.resources.levels));
                    for (u32 mip = 0; mip < levels; ++mip) {
                        const u32 w = std::max(1u, image.info.size.width >> mip);
                        const u32 h = std::max(1u, image.info.size.height >> mip);
                        const VkDeviceSize size = VkDeviceSize(w) * h * (rgba8 ? 4 : 8);
                        const VkBufferCreateInfo buffer_ci{
                            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                            .size = size,
                            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        };
                        const VmaAllocationCreateInfo alloc_ci{
                            .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                                     VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
                            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                        };
                        VkBuffer buffer{};
                        VmaAllocation allocation{};
                        VmaAllocationInfo info{};
                        if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci,
                                            &buffer, &allocation, &info) != VK_SUCCESS) {
                            continue;
                        }
                        const vk::BufferImageCopy region{
                            .imageSubresource = {vk::ImageAspectFlagBits::eColor, mip, 0, 1},
                            .imageExtent = {w, h, 1},
                        };
                        cmd.copyImageToBuffer(image.GetImage(), vk::ImageLayout::eGeneral,
                                              vk::Buffer(buffer), region);
                        char path[512];
                        std::snprintf(path, sizeof(path), "%s/psdump_%08x_d%u_i%u_m%u_%ux%u_%s.raw",
                                      dir.c_str(), u32(dump_fs->pgm_hash), dump_draw, index, mip, w, h,
                                      rgba8 ? "rgba8" : "rgba16f");
                        scheduler.DeferPriorityOperation(
                            [allocator = instance.GetAllocator(), buffer, allocation, info, size,
                             file = std::string{path}] {
                                vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
                                if (FILE* f = std::fopen(file.c_str(), "wb")) {
                                    std::fwrite(info.pMappedData, 1, size, f);
                                    std::fclose(f);
                                }
                                vmaDestroyBuffer(allocator, buffer, allocation);
                            });
                    }
                    ++index;
                }
                std::printf("PS dump: %08x draw %u, %u images\n", u32(dump_fs->pgm_hash),
                            dump_draw, index);
            }
        }
    }
    draw_parts.Next();
    const auto state = BeginRendering(pipeline);
    draw_parts.Next();
    draw_class_timer.pass = u64(state.num_color_attachments) << 48 |
                            u64(state.depth_stencil_attachment.image_view ? 1 : 0) << 44 |
                            u64(state.width) << 22 | u64(state.height);
    // bbport diagnosis (BB_MATERIAL_STATS=1, native batch S1): the main pass's draws - images,
    // samplers and buffers per draw, distinct T#s and (VS, PS) pairs per frame, and how many of
    // a frame's T#s the previous frame used too (how well a bindless slot cache would hold).
    static const bool material_stats = [] {
        const char* env = std::getenv("BB_MATERIAL_STATS");
        return env && env[0] == '1';
    }();
    if (material_stats && state.num_color_attachments == 1 &&
        state.depth_stencil_attachment.image_view && state.width >= 1280) {
        static u64 frame = ~u64{0}, draws = 0, images = 0, samplers = 0, buffers = 0, frames = 0,
                   distinct = 0, reused = 0, pairs = 0;
        static std::unordered_set<u64> now_tsharps, last_tsharps, now_pairs;
        static auto window = std::chrono::steady_clock::now();
        const u64 flips = g_flips.load(std::memory_order_relaxed);
        if (flips != frame) {
            if (frame != ~u64{0}) {
                ++frames;
                distinct += now_tsharps.size();
                pairs += now_pairs.size();
                for (const u64 t : now_tsharps) {
                    reused += last_tsharps.contains(t);
                }
                last_tsharps.swap(now_tsharps);
            }
            now_tsharps.clear();
            now_pairs.clear();
            frame = flips;
        }
        ++draws;
        u64 pair = 0;
        u64 textures = 0; // every T# and S# of the draw
        for (const auto* stage : pipeline->GetStages()) {
            if (!stage) {
                continue;
            }
            pair = pair * 0x9E3779B97F4A7C15ull ^ stage->pgm_hash;
            images += stage->images.size();
            samplers += stage->samplers.size();
            buffers += stage->buffers.size();
            for (const auto& image : stage->images) {
                const auto sharp = image.GetSharp(*stage);
                const u64 h = XXH3_64bits(&sharp, sizeof(sharp));
                now_tsharps.insert(h);
                textures = textures * 0x100000001B3ull ^ h;
            }
            for (const auto& sampler : stage->samplers) {
                const auto ssharp = sampler.GetSharp(*stage);
                textures = textures * 0x100000001B3ull ^ XXH3_64bits(&ssharp, sizeof(ssharp));
            }
        }
        now_pairs.insert(pair);
        // Runs of consecutive main-pass draws: same pipeline and textures (batchable with a
        // per-draw table alone), and same pipeline only (batchable once textures are bindless).
        static const Pipeline* last_pipeline = nullptr;
        // Vertex streams and index buffer: a run that shares them needs no vertex pulling (one
        // binding, per-draw firstIndex / vertexOffset at most).
        u64 geometry = regs.index_base_address.Address<VAddr>();
        {
            const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
            for (const auto& resource : vs.buffers) {
                if (!resource.IsSpecial() && !resource.is_written) {
                    geometry = geometry * 0x100000001B3ull ^ resource.GetSharp(vs).base_address;
                }
            }
        }
        static u64 last_textures = 0, last_geometry = 0, same_all = 0, same_pipe = 0,
                   same_geometry = 0, run_draws = 0;
        // Draw batching (phase 2): the same buffer and image objects in every binding (offsets
        // aside): one descriptor set plus a per-draw offset table would serve the run.
        u64 handles = 0;
        for (const auto& info : buffer_infos) {
            handles = handles * 0x100000001B3ull ^ reinterpret_cast<u64>(VkBuffer(info.buffer));
        }
        for (const auto& info : image_infos) {
            handles = handles * 0x100000001B3ull ^ reinterpret_cast<u64>(VkImageView(info.imageView));
        }
        static u64 last_handles = 0, same_handles = 0;
        same_handles += pipeline == last_pipeline && handles == last_handles;
        last_handles = handles;
        ++run_draws;
        same_pipe += pipeline == last_pipeline;
        same_all += pipeline == last_pipeline && textures == last_textures;
        same_geometry += pipeline == last_pipeline && textures == last_textures &&
                         geometry == last_geometry;
        last_pipeline = pipeline;
        last_textures = textures;
        last_geometry = geometry;
        if (run_draws == 100000) {
            std::printf("Material runs: of %llu main-pass draws, %.0f%% continue a run of the same "
                        "pipeline and textures (%.0f%% with the same vertex/index buffers too), "
                        "%.0f%% of the same pipeline; %.0f%% the same pipeline and buffer/image "
                        "objects (offsets aside)\n",
                        static_cast<unsigned long long>(run_draws), 100.0 * same_all / run_draws,
                        100.0 * same_geometry / run_draws, 100.0 * same_pipe / run_draws,
                        100.0 * same_handles / run_draws);
            same_all = same_pipe = same_geometry = run_draws = same_handles = 0;
        }
        if (const auto t = std::chrono::steady_clock::now(); t - window >= std::chrono::seconds(5)) {
            const double d = std::max<u64>(draws, 1), f = std::max<u64>(frames, 1);
            std::printf("Material stats (main pass, 5 s): %.0f draws/frame; per draw %.1f images, "
                        "%.1f samplers, %.1f buffers; per frame %.0f distinct T#s (%.0f%% also last "
                        "frame), %.0f (VS, PS) pairs\n",
                        draws / f, images / d, samplers / d, buffers / d, distinct / f,
                        distinct ? 100.0 * reused / distinct : 0.0, pairs / f);
            draws = images = samplers = buffers = frames = distinct = reused = pairs = 0;
            window = t;
        }
    }

    if (!inputs_resolved) {
        ResolveVertexBuffers(pipeline, draw_prepared);
        if (is_indexed) {
            ResolveIndexBuffer(index_offset);
        }
    }
    // bbport (draw batching): a draw the pipeline's batched variant can take records nothing of
    // its own until it is known to join a run (then the run records it at its flush).
    const GraphicsPipeline* batch_variant =
        is_indexed && DrawBatchEnabled() ? pipeline->batch_variant.load(std::memory_order_acquire)
                                         : nullptr;
    if (!batch_variant) {
        EmitVertexBuffers();
        if (is_indexed) {
            EmitIndexBuffer();
        }
    }

    if (needs_barrier) {
        runtime.FlushBarriers(GuestSync::SiteDraw);
    }

    // bbport: screen-space (clip disabled) draws into the upscaler's output-size images.
    push_data.xscale *= target_scale[0];
    push_data.xoffset *= target_scale[0];
    push_data.yscale *= target_scale[1];
    push_data.yoffset *= target_scale[1];
    // bbport diagnosis: BB_VERTEX_CHECK=N, every Nth frame: vertex shader buffers (elements of
    // 12 to 64 bytes) whose elements start with impossible positions (NaN, infinity, beyond 1e5)
    // or with many exact zero triples, in guest memory as the draw is recorded.
    static const u64 vertex_check = [] {
        const char* env = std::getenv("BB_VERTEX_CHECK");
        return env ? std::max<u64>(1, std::strtoull(env, nullptr, 10)) : 0ull;
    }();
    if (StaleCheckEnabled()) {
        const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
        auto& t = Stale();
        // The mesh: its index data (the draw's first index), the same every frame.
        const auto& index_regs = Regs();
        const VAddr fixed =
            is_indexed ? index_regs.index_base_address.Address<VAddr>() +
                             u64(index_offset) *
                                 (index_regs.index_buffer_type.index_type ==
                                          AmdGpu::IndexType::Index16 ? 2u : 4u)
                       : 0;
        VAddr slot_input = 0, slot_start = 0;
        for (const auto& resource : vs.buffers) {
            if (!resource.IsSpecial() && !resource.is_written) {
                const auto sharp = resource.GetSharp(vs);
                CheckStaleRead(sharp.base_address, sharp.GetSize(), u32(vs.pgm_hash));
                const VAddr address = sharp.base_address;
                if (address >= t.low && address < t.high) {
                    for (const auto& slot : t.slots) {
                        if (address >= slot.start && address < slot.end) {
                            slot_input = slot.input;
                            slot_start = slot.start;
                        }
                    }
                }
            }
        }
        if (fixed && slot_input) {
            const auto [it, inserted] = t.pairing.try_emplace(fixed, slot_input);
            if (!inserted && it->second != slot_input && t.pair_changes++ < 300) {
                std::printf("Pairing check: frame %llu vs %08x mesh stream %#llx reads slot %#llx "
                            "deformed from %#llx, before from %#llx\n",
                            static_cast<unsigned long long>(t.frames), u32(vs.pgm_hash),
                            static_cast<unsigned long long>(fixed),
                            static_cast<unsigned long long>(slot_start),
                            static_cast<unsigned long long>(slot_input),
                            static_cast<unsigned long long>(it->second));
            }
        }
    }
    if (vertex_check && BbStats::gpu_frames.load(std::memory_order_relaxed) % vertex_check == 0) {
        const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
        for (u32 b = 0; b < vs.buffers.size(); ++b) {
            const auto& resource = vs.buffers[b];
            if (resource.IsSpecial()) continue;
            const auto buffer = resource.GetSharp(vs);
            const u32 stride = buffer.GetStride();
            const u32 size = buffer.GetSize();
            if (!buffer.Valid() || stride < 12 || stride > 64 || stride % 4 || size < stride) {
                continue;
            }
            const VAddr address = buffer.base_address;
            if (!memory->IsValidGpuMapping(address, 0) ||
                memory->ClampRangeSize(address, size) != size ||
                buffer_cache.IsRegionGpuModified(address, size)) {
                continue;
            }
            const u32 elements = std::min<u32>(size / stride, 65536);
            u32 bad = 0, zero = 0, first_bad = 0;
            for (u32 e = 0; e < elements; ++e) {
                const auto* f = reinterpret_cast<const float*>(address + u64(e) * stride);
                const bool insane = !(std::fabs(f[0]) < 1e5f && std::fabs(f[1]) < 1e5f &&
                                      std::fabs(f[2]) < 1e5f);
                first_bad = bad ? first_bad : e;
                bad += insane;
                zero += f[0] == 0.0f && f[1] == 0.0f && f[2] == 0.0f;
            }
            static std::atomic<u32> reports{0};
            if ((bad || (zero > 8 && zero * 8 > elements)) && reports.fetch_add(1) < 400) {
                std::printf("Vertex check: frame %llu vs %08x buffer %u at %#llx stride %u, %u "
                            "elements: %u insane (first %u), %u zero\n",
                            static_cast<unsigned long long>(BbStats::gpu_frames.load()),
                            u32(vs.pgm_hash), b, static_cast<unsigned long long>(address),
                            stride, elements, bad, bad ? first_bad : 0, zero);
            }
        }
    }
    // bbport diagnosis: BB_BONE_CHECK=1 reports vertex shader bone palettes (stride-16 buffers)
    // holding values no bone matrix has (NaN, infinity, beyond 1e5) as the draw is recorded.
    static const bool bone_check = std::getenv("BB_BONE_CHECK") != nullptr;
    if (bone_check) {
        const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
        for (u32 b = 0; b < vs.buffers.size(); ++b) {
            const auto& resource = vs.buffers[b];
            if (resource.IsSpecial()) continue;
            const auto buffer = resource.GetSharp(vs);
            const u32 size = buffer.GetSize();
            if (!buffer.Valid() || (buffer.GetStride() != 16 && buffer.GetStride() != 0) ||
                size < 48 * 4 || size > 16384 ||
                size % 48) {
                continue;
            }
            const VAddr address = buffer.base_address;
            if (!memory->IsValidGpuMapping(address, 0) ||
                memory->ClampRangeSize(address, size) != size) {
                continue;
            }
            const auto* f = reinterpret_cast<const float*>(address);
            u32 bad = 0, first = 0, zero_bones = 0, bones = size / 48;
            for (u32 i = 0; i < size / 4; ++i) {
                if (!(std::fabs(f[i]) < 1e5f)) {
                    first = bad++ ? first : i;
                }
            }
            for (u32 bone = 0; bone < bones; ++bone) {
                bool zero = true;
                for (u32 i = 0; i < 12 && zero; ++i) zero = f[bone * 12 + i] == 0.0f;
                zero_bones += zero;
            }
            static std::atomic<u32> reports{0};
            if ((bad || zero_bones) && reports.fetch_add(1) < 400) {
                std::printf("Bone check: vs %08x buffer %u at %#llx size %u: %u bad floats, first "
                            "at %u (%g), %u of %u bones zero, gpu modified %d\n",
                            u32(vs.pgm_hash), b, static_cast<unsigned long long>(address), size,
                            bad, first, f[first], zero_bones, bones,
                            int(buffer_cache.IsRegionGpuModified(address, size)));
            }
        }
    }
    // bbport (from BilalReloaded's Uncharted port, #84): Uncharted's G-buffer shaders read their
    // vertices from buffers (no vertex inputs): the draw's identity across frames comes from those
    // buffers' sizes and strides, not their addresses (skinned vertices can move between frames).
    // Every draw of the motion pipelines keeps its vertices' history, the level's too: #84 took
    // only the skinned ones (vertex buffers the GPU wrote this session), but the level moves as
    // well (U3 ch14's ship heaves in the world with the camera on it: under a camera-only
    // reprojection its deck, containers and fences got 64-220 px of motion while the picture
    // stood still).
    // Its vertex range is the streams' whole length: a buffer-fetched draw's indices address its
    // streams from their start, and an index past the longest stream fetches nothing, so the
    // index list is not scanned (the cached scan cost ~70 ns a draw on the GPU thread, its page
    // checks more). Constant buffers (stride 16) and raw buffers (stride 0) are not streams.
    u32 stream_records = 0;
    // BB_MOTION_COST: the last part of the draw in steps (MotionCost::CS0.. / OS0..).
    const int split_base = cost_base < 0 ? -1 : cost_base == MotionCost::C0 ? MotionCost::CS0 : MotionCost::OS0;
    struct SplitTimer {
        int base;
        u64 last = base >= 0 ? __rdtsc() : 0;
        u32 step = 0;
        void operator()() {
            if (base >= 0) {
                const u64 now = __rdtsc();
                MotionCost::Add(MotionCost::Counter(base + step), now - last);
                last = now;
            }
            ++step;
        }
        ~SplitTimer() {
            if (step == 8) {
                (*this)(); // CS8: after the draw's command, to the end
            }
        }
    } split{split_base};
    split(); // CS0: BeginRendering's end to here
    const u64 motion_cost_t0 = motion_draw && MotionCost::On() ? __rdtsc() : 0;
    u64 motion_cost_t1 = 0, motion_cost_t2 = 0;
    if (motion_draw && Shader::MotionVectors::characters && !motion_geometry) {
        // The draw-preparation worker's when the draw was prepared (the same sharps: its flattened user data matched).
        if (draw_prepared && draw_prepared->motion_geometry) {
            motion_geometry = draw_prepared->motion_geometry;
            stream_records = draw_prepared->motion_records;
            // BB_MOTION_IDENTITY_CHECK=1 (diagnosis): computed here as well and compared.
            static const bool check = [] {
                const char* env = std::getenv("BB_MOTION_IDENTITY_CHECK");
                return env && env[0] == '1';
            }();
            if (check) {
                static u64 checked = 0, differed = 0;
                u32 records = 0;
                const u64 hash = MotionDrawIdentity(pipeline->GetStage(Shader::SwStage::Vertex), records);
                differed += hash != motion_geometry || records != stream_records;
                if ((++checked & 0x3ffff) == 0) {
                    std::printf("Object motion identity check: %llu prepared draws, %llu differed\n",
                                (unsigned long long)checked, (unsigned long long)differed);
                }
            }
        } else {
            motion_geometry = MotionDrawIdentity(pipeline->GetStage(Shader::SwStage::Vertex), stream_records);
        }
    }
    motion_cost_t1 = motion_cost_t0 ? __rdtsc() : 0;
    // BB_MOTION_GATE_CEILING=<percent> (measurement only, the vectors are WRONG with it): that share of the motion
    // draws (picked by mesh, the same ones every frame) goes out without store, history and parameter, as a draw
    // gated for standing still would: the most a still-draw gate with a free decision can save on this thread.
    static const u32 gate_ceiling = [] {
        const char* env = std::getenv("BB_MOTION_GATE_CEILING");
        const u32 percent = env ? u32(std::strtoul(env, nullptr, 10)) : 0;
        if (percent) {
            std::printf("Object motion: BB_MOTION_GATE_CEILING=%u: %u%% of the motion draws without history "
                        "(measurement only, wrong vectors)\n", percent, percent);
        }
        return percent;
    }();
    bool ceiling_gated = false;
    if (gate_ceiling && motion_draw && motion_geometry) {
        u64 h = (motion_geometry ^ regs.index_base_address.Address<VAddr>() ^ u64(regs.num_indices) << 40) *
                0x9e3779b97f4a7c15ULL;
        h ^= h >> 32;
        ceiling_gated = h % 100 < gate_ceiling;
        if (ceiling_gated) {
            push_data.motion_param = 0;
        }
    }
    // bbport (object motion): where the draw's object stands (Motion::Draw::placement), for its pairing with the
    // previous frame: the worker's for a prepared draw (the same flat data), made here for one that was not. A
    // program whose camera place is not known yet learns it from this draw at the frame's velocity pass.
    u64 motion_placement = 0;
    if (motion_draw && motion_geometry && !ceiling_gated && Shader::MotionVectors::characters && PlacementOn()) {
        const auto* still_program = draw_prepared ? draw_prepared->still_program : nullptr;
        if (!still_program) {
            motion_placement = object_motion->PlacementOf(pipeline->GetStage(Shader::SwStage::Vertex));
        } else if (draw_prepared->placement) {
            motion_placement = draw_prepared->placement;
        } else if (still_program->state.load(std::memory_order_relaxed) == Motion::StillProgram::NoCamera) {
            const auto& vs_info = pipeline->GetStage(Shader::SwStage::Vertex);
            object_motion->LearnCameraFrom(vs_info.pgm_hash, const_cast<Motion::StillProgram&>(*still_program),
                                           vs_info.FlatUserData());
        }
    }
    // bbport (still draws): a prepared draw whose still key was drawn in the frame before stands still: the camera
    // pass gives its motion, it takes no store, history or parameter (ObjectMotion::Still). A draw without a key
    // (not prepared, or its program's position inputs or camera place are not known) keeps its history.
    bool still_draw = false;
    if (motion_draw && motion_geometry && !ceiling_gated && Shader::MotionVectors::characters &&
        object_motion->GateEnabled()) {
        const u64 gate_start = motion_cost_t0 ? __rdtsc() : 0;
        const auto* still_program = draw_prepared ? draw_prepared->still_program : nullptr;
        if (still_program && draw_prepared->still_key) {
            const auto flat = pipeline->GetStage(Shader::SwStage::Vertex).FlatUserData();
            const u64 key = draw_prepared->still_key ^ ((u64(index_offset) << 1 | u64(is_indexed)) *
                                                        0x9e3779b97f4a7c15ULL);
            still_draw = object_motion->Still(*still_program, flat, key, draw_prepared->camera_key);
        } else {
            object_motion->CountNoKey();
            if (still_program && still_program->state.load(std::memory_order_relaxed) ==
                                     Motion::StillProgram::NoCamera) {
                const auto& vs_info = pipeline->GetStage(Shader::SwStage::Vertex);
                object_motion->LearnCameraFrom(vs_info.pgm_hash, const_cast<Motion::StillProgram&>(*still_program),
                                               vs_info.FlatUserData());
            }
        }
        // BB_MOTION_GATE_CHECK=1 (diagnosis): the other way round, only the still draws keep their vectors.
        if (object_motion->GateCheck() ? !still_draw : still_draw) {
            push_data.motion_param = 0;
            still_draw = true;
        } else {
            still_draw = false;
        }
        if (gate_start) {
            MotionCost::Add(MotionCost::BGate, __rdtsc() - gate_start);
            MotionCost::Add(MotionCost::BGated, still_draw);
        }
    }
    if (motion_draw && motion_geometry && !ceiling_gated && !still_draw) {
        const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
        const auto [base_vertex, first_instance] =
            GetDrawOffsets(regs, vs, pipeline->GetFetchShader());
        const u32 index_size =
            regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16 ? 2u : 4u;
        const VAddr index_address = is_indexed
            ? regs.index_base_address.Address<VAddr>() + u64(index_offset) * index_size : 0;
        // Without a character-size skeleton the draw is gated on its bone palette changing
        // since last frame (model constants follow the camera, the palette does not). The
        // check comes first: most gated draws are static world pieces with long index lists.
        static const bool all_motion = [] {
            const char* value = std::getenv("BB_OBJECT_MOTION_ALL");
            return value && value[0] == '1';
        }();
        bool gated = !all_motion && !Shader::MotionVectors::characters;
        u64 palette = 0;
        // (Only a gated draw needs its palette: Uncharted's draws are never gated.)
        const size_t palette_buffers = gated ? vs.buffers.size() : 0;
        for (size_t i = 0; i < palette_buffers; ++i) {
            const auto& resource = vs.buffers[i];
            if (resource.IsSpecial()) continue;
            const auto buffer = resource.GetSharp(vs);
            const u32 size = buffer.GetSize();
            if (!buffer.Valid() || buffer.GetStride() != 16) continue;
            const auto role = Motion::ClassifyBuffer(size);
            if (role == Motion::BufferRole::Skeleton) {
                gated = false;
                break;
            }
            const VAddr address = buffer.base_address;
            if (role == Motion::BufferRole::SmallSkeleton &&
                memory->IsValidGpuMapping(address, 0) &&
                memory->ClampRangeSize(address, size) == size) {
                palette = XXH3_64bits_withSeed(reinterpret_cast<const void*>(address), size,
                                               palette);
            }
        }
        // BB_MOTION_STATIC_LOG=1 (diagnosis): the draw's inputs for the survey of draws that do not move.
        if (Motion::Survey::On()) {
            Motion::Survey::Draw survey{.shader = vs.pgm_hash,
                                        .geometry = motion_geometry,
                                        .indices = index_address,
                                        .index_count = regs.num_indices,
                                        .instances = regs.num_instances.NumInstances(),
                                        .first_instance = first_instance,
                                        .images = !vs.images.empty()};
            for (const auto& resource : vs.buffers) {
                if (resource.IsSpecial() || survey.num_buffers == Motion::Survey::MaxBuffers) continue;
                const auto buffer = resource.GetSharp(vs);
                if (!buffer.Valid()) continue;
                auto& out = survey.buffers[survey.num_buffers++];
                out.size = buffer.GetSize();
                out.stride = buffer.GetStride();
                out.address = buffer.base_address;
                out.gpu_written = buffer_cache.IsRegionGpuModified(out.address, out.size);
                if ((out.stride == 16 || out.stride == 0) && out.size && out.size <= 1_MB &&
                    memory->IsValidGpuMapping(out.address, 0) &&
                    memory->ClampRangeSize(out.address, out.size) == out.size) {
                    if (out.size >= 64_KB) {
                        // A large table: hashed once a frame (15 us a draw otherwise).
                        static VAddr big_address = 0;
                        static u64 big_frame = ~0ull, big_hash = 0;
                        survey.cpu_written |= buffer_cache.IsRegionCpuModified(out.address, out.size);
                        if (big_address != out.address || big_frame != motion_survey.Frame()) {
                            big_address = out.address;
                            big_frame = motion_survey.Frame();
                            big_hash = XXH3_64bits(reinterpret_cast<const void*>(out.address), out.size) | 1;
                        }
                        out.content = big_hash;
                    } else {
                        out.content = XXH3_64bits(reinterpret_cast<const void*>(out.address), out.size) | 1;
                    }
                }
            }
            const auto flat = vs.FlatUserData();
            survey.flat = flat.data();
            survey.flat_size = u32(flat.size());
            motion_survey.OnDraw(survey);
        }
        push_data.motion_param = 0;
        if (!gated || object_motion->Moving({.shader = vs.pgm_hash,
                                             .geometry = motion_geometry,
                                             .indices = index_address,
                                             .index_count = regs.num_indices,
                                             .instances = regs.num_instances.NumInstances(),
                                             .first_instance = first_instance},
                                            palette)) {
            Motion::VertexRange range{base_vertex, regs.num_indices};
            u64 topology = 0;
            // The streams' whole length (above) only when the draw can reach most of it: at most as many vertices as
            // it has indices, and a short stream. A submesh of a long stream that others share (a character's parts,
            // a level's pieces) reserved the whole stream again for each of them, and in dense scenes the frame's
            // 4 Mi positions ran out (review 2026-11-27 #3: "capacity skips", later draws without vectors, often the
            // characters). Those draws reserve the range their indices reach (scanned once, cached across frames).
            constexpr u32 WholeStreamMax = 64u << 10;
            if (is_indexed && stream_records && regs.num_indices >= stream_records &&
                stream_records <= WholeStreamMax) {
                range = {0, stream_records};
            } else if (is_indexed) {
                range = {};
                const u64 bytes = u64(regs.num_indices) * index_size;
                if (index_address && memory->IsValidGpuMapping(index_address, 0) &&
                    memory->ClampRangeSize(index_address, bytes) == bytes) {
                    const bool restart = regs.enable_primitive_restart != 0;
                    const u32 count = regs.num_indices;
                    const auto scanned = object_motion->IndexRange(
                        {index_address, count, index_size, s32(base_vertex), restart}, [&] {
                            const auto* data = reinterpret_cast<const void*>(index_address);
                            const auto scan_range =
                                index_size == 2
                                    ? Motion::IndexedRange(
                                          std::span(static_cast<const u16*>(data), count),
                                          s32(base_vertex), restart)
                                    : Motion::IndexedRange(
                                          std::span(static_cast<const u32*>(data), count),
                                          s32(base_vertex), restart);
                            return Motion::IndexRangeCache::Result{scan_range,
                                                                   XXH3_64bits(data, bytes)};
                        });
                    range = scanned.range;
                    topology = scanned.topology;
                    // Indices past the longest stream fetch nothing: not reserved.
                    if (stream_records && range.count) {
                        range.count = range.first < stream_records
                                          ? std::min(range.count, stream_records - range.first)
                                          : 0;
                    }
                } else if (stream_records) {
                    range = {0, stream_records}; // indices not readable here: the streams' whole length, as before
                }
            }
            motion_cost_t2 = motion_cost_t0 ? __rdtsc() : 0;
            push_data.motion_param = object_motion->PrepareDraw({
                .shader = vs.pgm_hash,
                .geometry = motion_geometry,
                .indices = index_address,
                .topology = topology,
                .index_count = regs.num_indices,
                .instances = regs.num_instances.NumInstances(),
                .first_instance = first_instance,
                .vertices = range,
                .placement = motion_placement,
            });
        }
    }
    if (motion_cost_t0) {
        const u64 end = __rdtsc();
        if (!motion_cost_t2) {
            motion_cost_t2 = end;
        }
        MotionCost::Add(MotionCost::BIdentity, motion_cost_t1 - motion_cost_t0);
        MotionCost::Add(MotionCost::BOffsets, motion_cost_t2 - motion_cost_t1);
        MotionCost::Add(MotionCost::BHistory, end - motion_cost_t2);
    }
    split(); // CS1: the motion block
    // bbport (BB_TWIN_USAGE_LOG, narrowing the prepared twins): each twin a draw bound, once, and once more when one
    // of its draws had history. (The GPU thread only: a map by pipeline, the key described on a change.)
    if (motion_draw && TwinUsageLogOn()) {
        static std::unordered_map<const GraphicsPipeline*, u8> twin_seen;
        const bool history =
            motion_geometry && push_data.motion_param != 0 && object_motion->LastDrawHadHistory();
        u8& state = twin_seen[pipeline];
        const u8 want = u8(1 | (history ? 2 : 0));
        if ((state | want) != state) {
            state |= want;
            const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
            NoteTwinUsage(pipeline->GetGraphicsKey(), pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                          ps ? ps->pgm_hash : 0, history, "draw");
        }
    }
    // (The same log, feature/charmotion-rule: each ordinary pipeline drawn with the scene depth, once per depth and
    // stencil state, how=plain-s<stencil>w<depth write>e<depth test>f<depth function>: which keys never are motion
    // draws.)
    if (!motion_draw && TwinUsageLogOn()) {
        static std::unordered_map<const GraphicsPipeline*, u64> plain_seen;
        const auto& dc = regs.depth_control;
        const u32 state = u32(dc.stencil_enable) | u32(dc.depth_write_enable) << 1 | u32(dc.depth_enable) << 2 |
                          (u32(dc.depth_func) & 7) << 3;
        u64& seen = plain_seen[pipeline];
        if (!(seen & (1ULL << state)) && pipeline->GetGraphicsKey().z_format != AmdGpu::DepthBuffer::ZFormat::Invalid) {
            seen |= 1ULL << state;
            const auto* vs = pipeline->GetStages()[u32(Shader::SwStage::Vertex)];
            const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
            const std::string how = fmt::format("plain-s{}w{}e{}f{}", u32(dc.stencil_enable), u32(dc.depth_write_enable),
                                                u32(dc.depth_enable), u32(dc.depth_func) & 7);
            NoteTwinUsage(pipeline->GetGraphicsKey(), vs ? vs->pgm_hash : 0, ps ? ps->pgm_hash : 0, false, how.c_str());
        }
    }
    // bbport: jitter geometry drawn with the scene depth, not full-screen passes (a shifted
    // full-screen quad leaves an edge column unwritten).
    draw_jitter = {};
    // A draw of up to 6 indices is usually a full-screen quad (not jittered), but a quad that
    // writes depth or tests it for equality is scene geometry: U3's chateau wall panels are single
    // quads. Left unjittered, they sat a fraction of a pixel off their jittered neighbours and the
    // seams opened into pinholes showing the scene colour's clear (0, 0, 1, 0): rows of bright
    // blue dots, only with an upscaler on. BB_JITTER_SMALL=0: off.
    static const bool jitter_small = [] {
        const char* env = std::getenv("BB_JITTER_SMALL");
        return !(env && env[0] == '0');
    }();
    const auto small_scene_geometry = [&] {
        if (!jitter_small || !regs.depth_control.depth_enable) {
            return false;
        }
        // Full-screen depth copies and resolves write depth with an always-passing test: not these.
        const auto func = LiverpoolToVK::CompareOp(regs.depth_control.depth_func);
        return func != vk::CompareOp::eAlways &&
               (bool(regs.depth_control.depth_write_enable) || func == vk::CompareOp::eEqual);
    };
    if (upscaler->Enabled() && db_desc.first &&
        (regs.num_indices > 6 || regs.num_instances.NumInstances() > 1 || small_scene_geometry())) {
        draw_jitter = SceneJitterFor(db_desc.first);
    } else if (const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
               ps && upscaler->Enabled() && JitterFullScreenPass(ps->pgm_hash)) {
        draw_jitter = upscaler->Jitter();
    }
    ClipJitterPush(pipeline);
    split(); // CS2: jitter
    if (!batch_variant) {
        MotionCost::bind_base = split_base < 0 ? -1 : split_base == MotionCost::CS0 ? MotionCost::CB0 : MotionCost::OB0;
        pipeline->BindResources(set_writes, push_data, set1_first_write);
        MotionCost::bind_base = -1;
    }
    split(); // CS3: push constants and descriptors
    // bbport diagnosis (BB_JITTER_DIAG=1): depth-tested draws jittered, drawn before the scene
    // depth was known, or into another depth buffer, every 5 s.
    if (static const bool jitter_diag = std::getenv("BB_JITTER_DIAG") != nullptr;
        jitter_diag && upscaler->Enabled() && db_desc.first &&
        (regs.num_indices > 6 || regs.num_instances.NumInstances() > 1)) {
        static u64 jittered = 0, no_depth = 0, other_depth = 0;
        static std::map<std::pair<u32, u32>, u64> other_sizes, scene_sizes;
        static std::map<u32, u64> scene_mrts; // colour targets of the scene-depth draws
        if (db_desc.first == camera_motion->Depth()) {
            ++scene_mrts[std::popcount(pipeline->GetGraphicsKey().mrt_mask & 0xff)];
        }
        static auto window = std::chrono::steady_clock::now();
        const auto scene_depth = camera_motion->Depth();
        const auto& db_info = texture_cache.GetImage(db_desc.first).info;
        if (!scene_depth) {
            ++no_depth;
        } else if (db_desc.first == scene_depth) {
            ++jittered;
            ++scene_sizes[{db_info.size.width, db_info.size.height}];
        } else {
            ++other_depth;
            ++other_sizes[{db_info.size.width, db_info.size.height}];
        }
        if (const auto now = std::chrono::steady_clock::now(); now - window >= std::chrono::seconds(5)) {
            std::printf("Jitter diag (5 s): depth-tested draws %llu jittered, %llu before the scene "
                        "depth was known, %llu into another depth buffer; scene depth",
                        (unsigned long long)jittered, (unsigned long long)no_depth,
                        (unsigned long long)other_depth);
            for (const auto& [size, n] : scene_sizes) std::printf(" %ux%u:%llu", size.first, size.second, (unsigned long long)n);
            std::printf("; others");
            for (const auto& [size, n] : other_sizes) std::printf(" %ux%u:%llu", size.first, size.second, (unsigned long long)n);
            std::printf("; scene draws by colour targets");
            for (const auto& [n, count] : scene_mrts) std::printf(" %u:%llu", n, (unsigned long long)count);
            std::printf("; scene mip bias %.2f\n", upscaler->SceneMipBias());
            jittered = no_depth = other_depth = 0;
            other_sizes.clear();
            scene_sizes.clear();
            scene_mrts.clear();
            window = now;
        }
    }
    split(); // CS4: to the dynamic state
    UpdateDynamicState(pipeline, is_indexed);
    split(); // CS5: the dynamic state
    MarkPass(pipeline, state);
    FullBarrierBeforeDraw(scheduler);
    scheduler.BeginRendering(state);
    split(); // CS6: pass, barrier, the scheduler's BeginRendering
    if (Scheduler::BreadcrumbsOn()) { // BB_GPU_BREADCRUMBS: the pass's shaders, listed with its number
        for (const auto* stage : pipeline->GetStages()) {
            if (stage) {
                scheduler.NotePassShader(stage->pgm_hash);
            }
        }
    }
    bool batched = false;
    if (batch_variant) {
        ++draw_batch.candidates;
        batched = AppendDrawBatch(pipeline, batch_variant);
        if (!batched) {
            pipeline->BindResources(set_writes, push_data, set1_first_write);
            EmitVertexBuffers();
            EmitIndexBuffer();
        }
    }

    const auto& vs_info = pipeline->GetStage(Shader::SwStage::Vertex);
    const auto& fetch_shader = pipeline->GetFetchShader();
    const auto [vertex_offset, instance_offset] = GetDrawOffsets(regs, vs_info, fetch_shader);

    const vk::Pipeline handle = pipeline->Handle();
    const u32 num_indices = regs.num_indices;
    const u32 num_instances = regs.num_instances.NumInstances();
    const u32 first_vertex = vertex_offset;
    const u32 first_instance = instance_offset;
    const void* checkpoint = nullptr;
    if (g_gpu_checkpoints) {
        const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        checkpoint = NoteCheckpoint("draw", vs_info.pgm_hash, ps ? ps->pgm_hash : 0, num_indices,
                                    num_instances, 0, 0);
    }
    ++g_pass_draws;
    if (!batched) scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        if (checkpoint) {
            cmdbuf.setCheckpointNV(checkpoint);
        }
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, handle);
        if (is_indexed) {
            cmdbuf.drawIndexed(num_indices, num_instances, 0, s32(first_vertex), first_instance);
        } else {
            cmdbuf.draw(num_indices, num_instances, first_vertex, first_instance);
        }
    });
    split(); // CS7: the draw's command (offsets, pipeline and draw recorded)
    // bbport (scene HDR): the tone pass and the pass after it, drawn again into the HDR shadows.
    if (pipeline->GetHdrRole() != GraphicsPipeline::HdrRole::None && !batched) [[unlikely]] {
        RecordHdrShadow(*pipeline, state, is_indexed, num_indices, num_instances, first_vertex,
                        first_instance);
    }
    if (upscaler->Enabled() && cb_descs[0].first) {
        const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        upscaler->OnDrawRecorded(ps ? ps->pgm_hash : 0, cb_descs[0].first);
    }
    // bbport: the camera of the game's velocity pass (BB_VELOCITY_PS, Uncharted): its constant
    // buffer, as this draw reads it, for the upscaler's and frame generation's motion vectors.
    if (camera_motion->VelocityMode()) {
        const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        if (ps && camera_motion->IsVelocityShader(ps->pgm_hash) && !ps->buffers.empty() &&
            !ps->buffers[0].IsSpecial()) {
            const PreparedStage* prepared_stage = nullptr;
            for (u32 i = 0; draw_prepared && i < draw_prepared->num_stages; ++i) {
                const auto& candidate = draw_prepared->stages[i];
                if (&candidate.program->info == ps && candidate.num_buffers == ps->buffers.size()) {
                    prepared_stage = &candidate;
                }
            }
            const auto sharp = prepared_stage ? prepared_stage->buffer_sharps[0]
                                              : ps->buffers[0].GetSharp(*ps);
            const u32 bytes = sharp.GetSize();
            if (sharp.base_address && bytes >= 64 * sizeof(float) &&
                memory->IsValidGpuMapping(sharp.base_address, bytes)) {
                camera_motion->OnVelocityConstants(
                    reinterpret_cast<const float*>(sharp.base_address), bytes / sizeof(float));
                // bbport (still draws): its world-to-clip rows (c24..c39) confirm the camera this frame's draws
                // were drawn with.
                object_motion->OnVelocityClip(reinterpret_cast<const float*>(sharp.base_address) + 24);
            }
        }
    }
    if (DrawLog::Active()) {
        if (DrawLog::LogValues(vs_info.pgm_hash)) {
            const auto& flat = vs_info.flattened_ud_buf;
            DrawLog::Values("U", flat.data(), std::min<size_t>(flat.size(), 96));
            // Render target 0's blend (factors as the BlendControl enum) and write mask.
            const auto& bc = regs.blend_control[0];
            DrawLog::Text(fmt::format(" blend e{} rgb {}*src {} {}*dst a {}*src {} {}*dst sep{} mask {:x} bypass {}",
                                      u32(bc.enable), u32(bc.color_src_factor), u32(bc.color_func),
                                      u32(bc.color_dst_factor), u32(bc.alpha_src_factor),
                                      u32(bc.alpha_func), u32(bc.alpha_dst_factor),
                                      u32(bc.separate_alpha_blend), regs.color_target_mask.raw & 0xf,
                                      u32(regs.color_buffers[0].info.blend_bypass)));
            // The first vertices it draws: the first 9 words of each (stream 0).
            auto* vmem = Core::Memory::Instance();
            if (DrawLog::vertex_base && DrawLog::vertex_stride >= 16 && DrawLog::index_base &&
                vmem->IsValidGpuMapping(DrawLog::index_base, 64)) {
                std::string verts = " V[";
                const u32 n = std::min<u32>(DrawLog::index_count, 12);
                for (u32 k = 0; k < n; ++k) {
                    const u32 idx = DrawLog::index_size == 2
                        ? reinterpret_cast<const u16*>(DrawLog::index_base)[k]
                        : reinterpret_cast<const u32*>(DrawLog::index_base)[k];
                    const VAddr at = DrawLog::vertex_base + VAddr(idx) * DrawLog::vertex_stride;
                    if (!vmem->IsValidGpuMapping(at, 36)) break;
                    const float* f = reinterpret_cast<const float*>(at);
                    const u32* w = reinterpret_cast<const u32*>(at);
                    verts += fmt::format("{}#{}:{:.5f},{:.5f},{:.3f},{:.3f} {:08x} {:08x} {:08x} {:08x} {:08x}",
                                         k ? " | " : "", idx, f[0], f[1], f[2], f[3], w[4], w[5], w[6],
                                         w[7], w[8]);
                }
                DrawLog::Text(verts + "]");
            }
            // The pixel shader's flattened resource-table data (its constants) too.
            if (const auto* fs = pipeline->GetStages()[u32(Shader::SwStage::Fragment)]) {
                const auto& ps_flat = fs->flattened_ud_buf;
                DrawLog::Values("P", ps_flat.data(), std::min<size_t>(ps_flat.size(), 96));
                // And the first floats of its guest buffers (its constant buffer).
                auto* memory = Core::Memory::Instance();
                u32 index = 0;
                for (const auto& desc : fs->buffers) {
                    if (desc.buffer_type != Shader::BufferType::Guest) {
                        continue;
                    }
                    const auto sharp = desc.GetSharp(*fs);
                    if (sharp.base_address && sharp.GetSize() &&
                        memory->IsValidGpuMapping(sharp.base_address, std::min<u64>(sharp.GetSize(), 256))) {
                        const char name[3] = {'B', char('0' + index % 10), 0};
                        DrawLog::Values(name, reinterpret_cast<const u32*>(sharp.base_address),
                                        std::min<size_t>(sharp.GetSize() / 4, 32));
                    }
                    ++index;
                }
            }
        }
        // The viewport (size and corner), the scissor, render target 0 and the bound images.
        const auto& vp = regs.viewports[0];
        const auto& cb0 = regs.color_buffers[0];
        if (cb0 && FrameCapture::IsDisplayBuffer(cb0.Address())) {
            DrawLog::Text(" DISPLAY");
        }
        const auto& ws = regs.window_scissor;
        const auto& gs = regs.generic_scissor;
        const auto& vs0 = regs.viewport_scissors[0];
        DrawLog::Text(fmt::format(" win {},{}-{},{} gen {},{}-{},{} vsc {},{}-{},{} scr {},{}",
                                  u32(ws.top_left_x), u32(ws.top_left_y), u32(ws.bottom_right_x),
                                  u32(ws.bottom_right_y), u32(gs.top_left_x), u32(gs.top_left_y),
                                  u32(gs.bottom_right_x), u32(gs.bottom_right_y),
                                  u32(vs0.top_left_x), u32(vs0.top_left_y),
                                  u32(vs0.bottom_right_x), u32(vs0.bottom_right_y),
                                  u32(regs.screen_scissor.top_left_x),
                                  u32(regs.screen_scissor.top_left_y)));
        DrawLog::Text(fmt::format(" vp {:.0f}x{:.0f}@{:.0f},{:.0f} sc {}-{} rt {}x{}{}",
                                  vp.xscale * 2, -vp.yscale * 2, vp.xoffset - vp.xscale,
                                  vp.yoffset + vp.yscale, regs.screen_scissor.bottom_right_x,
                                  regs.screen_scissor.bottom_right_y, cb0 ? cb0.Pitch() : 0,
                                  cb0 ? cb0.Height() : 0, DescribeImages()));
        const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        DrawLog::Draw(vs_info.pgm_hash, ps ? ps->pgm_hash : 0, num_indices, num_instances,
                      vertex_offset, instance_offset);
    }
    if (FrameCapture::Active()) {
        const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        FrameCapture::Draw(vs_info.pgm_hash, ps ? ps->pgm_hash : 0, num_indices, num_instances);
        if (const auto& bc = regs.blend_control[0]; bc.enable && regs.color_buffers[0]) {
            char note[128];
            std::snprintf(note, sizeof(note), "\n  blend ps %08x idx %u: src %u dst %u func %u z %u%u",
                          u32(ps ? ps->pgm_hash : 0), num_indices, u32(bc.color_src_factor),
                          u32(bc.color_dst_factor), u32(bc.color_func),
                          u32(regs.depth_control.depth_enable),
                          u32(regs.depth_control.depth_write_enable));
            FrameCapture::Note(note);
        }
    }
    DebugState.IncDrawCall();

    ResetBindings(false);
    scheduler.KickRecording();
}

void Rasterizer::DrawIndirect(bool is_indexed, VAddr arg_address, u32 offset, u32 stride,
                              u32 max_count, VAddr count_address, u16 vertex_sgpr_offset,
                              u16 instance_sgpr_offset) {
    RENDERER_TRACE;
    WatchAaState(Regs());
    // bbport: like direct draws, handed to the recording thread after the pipeline selection
    // (else the GPU thread waited here for a whole frame of queued draws).
    const bool pipelined = UseDrawPipe() && FilterDrawPasses() &&
                           !BbToggle::Disabled(BbToggle::PipelinedIndirectDraws);
    if (!pipelined) {
        DrainDrawPipe();
        scheduler.PopPendingOperations();
        if (!FilterDraw()) {
            return;
        }
    }

    const DrawIndirectParams params = {
        .vertex_sgpr_offset = vertex_sgpr_offset,
        .instance_sgpr_offset = instance_sgpr_offset,
    };
    const GraphicsPipeline* pipeline = pipeline_cache.GetGraphicsPipeline(params);
    if (!pipeline) {
        return;
    }
    const IndirectDraw indirect = {arg_address + offset, count_address, stride, max_count};
    if (pipelined) {
        PostDraw(pipeline, nullptr, is_indexed, 0, nullptr, &indirect);
        return;
    }
    DrawIndirectRecord(pipeline, is_indexed, indirect);
}

void Rasterizer::DrawIndirectRecord(const GraphicsPipeline* pipeline, bool is_indexed,
                                    const IndirectDraw& indirect) {
    if (DrawPipe::OnStageB()) {
        FrameCapture::Poll();
        scheduler.PopPendingOperations();
    }
    const VAddr count_address = indirect.count;
    const u32 stride = indirect.stride;
    const u32 max_count = indirect.max_count;

    // Indirect arguments may be GPU-written: leave these draws on camera fallback.
    motion_draw = false;
    motion_geometry = 0;
    PrepareRenderState(pipeline);
    if (upscaler->Enabled() && std::popcount(pipeline->GetGraphicsKey().mrt_mask) == 1) {
        const auto& viewport = Regs().viewports[0];
        upscaler->OnDraw(pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                         cb_descs[0].first, db_desc.first,
                         UiComposition::NativeViewport(viewport.xscale * 2, viewport.yscale * 2));
    }
    if (!BindResources(pipeline)) {
        return;
    }
    const auto state = BeginRendering(pipeline);

    BindVertexBuffers(pipeline);
    if (is_indexed) {
        BindIndexBuffer();
    }

    const auto [buffer, base] =
        buffer_cache.ObtainBuffer(indirect.args, stride * max_count, false);
    needs_barrier |= runtime.IsBufferAccessed(buffer, base, stride * max_count);

    const VideoCore::Buffer* count_buffer;
    u64 count_offset;
    if (count_address != 0) {
        std::tie(count_buffer, count_offset) = buffer_cache.ObtainBuffer(count_address, 4, false);
        needs_barrier |= runtime.IsBufferAccessed(count_buffer, count_offset, 4);
    }

    if (needs_barrier) {
        runtime.FlushBarriers(GuestSync::SiteDraw);
    }

    // bbport: screen-space (clip disabled) draws into the upscaler's output-size images.
    push_data.xscale *= target_scale[0];
    push_data.xoffset *= target_scale[0];
    push_data.yscale *= target_scale[1];
    push_data.yoffset *= target_scale[1];
    draw_jitter = {};
    if (upscaler->Enabled() && db_desc.first) {
        draw_jitter = SceneJitterFor(db_desc.first);
    } else if (const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
               ps && upscaler->Enabled() && JitterFullScreenPass(ps->pgm_hash)) {
        draw_jitter = upscaler->Jitter();
    }
    ClipJitterPush(pipeline);
    pipeline->BindResources(set_writes, push_data, set1_first_write);
    UpdateDynamicState(pipeline, is_indexed);
    MarkPass(pipeline, state);
    FullBarrierBeforeDraw(scheduler);
    scheduler.BeginRendering(state);

    ASSERT(stride == (is_indexed ? sizeof(VkDrawIndexedIndirectCommand)
                                 : sizeof(VkDrawIndirectCommand)));
    const vk::Pipeline handle = pipeline->Handle();
    const vk::Buffer args = buffer->Handle();
    const u64 args_offset = base;
    const vk::Buffer counts = count_address != 0 ? count_buffer->Handle() : vk::Buffer{};
    const u64 counts_offset = count_address != 0 ? count_offset : 0;
    const void* checkpoint = nullptr;
    if (g_gpu_checkpoints) {
        const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        checkpoint = NoteCheckpoint(is_indexed ? "indexed indirect draw" : "indirect draw",
                                    pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                                    ps ? ps->pgm_hash : 0, max_count, stride,
                                    count_address != 0, indirect.args);
    }
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        if (checkpoint) {
            cmdbuf.setCheckpointNV(checkpoint);
        }
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, handle);
        if (is_indexed) {
            if (counts) {
                cmdbuf.drawIndexedIndirectCount(args, args_offset, counts, counts_offset, max_count,
                                                stride);
            } else {
                cmdbuf.drawIndexedIndirect(args, args_offset, max_count, stride);
            }
        } else if (counts) {
            cmdbuf.drawIndirectCount(args, args_offset, counts, counts_offset, max_count, stride);
        } else {
            cmdbuf.drawIndirect(args, args_offset, max_count, stride);
        }
    });
    DebugState.IncDrawCall();

    ResetBindings(false);
    scheduler.KickRecording();
}

// bbport: small buffers compute shaders write that the game's CPU code reads (after G3545's
// upstream PR #449): U3's auto-exposure value, 16 bytes written by cs 7095d6c2 then 04f81a8f and
// read by the game besides the composite (stale in guest memory: the brightness pumped, Nate's
// weapon drew black). Only those shaders' buffers, copied at the next end-of-pipe event without
// waiting and written into guest memory once the GPU has run the copy (a frame later at most).
// Copying every small written buffer and waiting for each (PR #449 as merged in 0.3.6.11) cost
// about 10% in U3's Cartagena square (cloth solver counters among them).
// BB_READBACK_SMALL_BUFFERS=0: off; =all: every buffer up to 64 bytes, read back at once (A/B).
// BB_READBACK_SMALL_LOG=1: each shader that writes one, once.
static int SmallReadBackMode() {
    static const int mode = [] {
        const char* env = std::getenv("BB_READBACK_SMALL_BUFFERS");
        return !env ? 1 : env[0] == '0' ? 0 : std::strcmp(env, "all") == 0 ? 2 : 1;
    }();
    return mode;
}

void Rasterizer::NoteSmallWrittenBuffers(const Shader::Info& stage) {
    const int mode = SmallReadBackMode();
    const u32 hash = static_cast<u32>(stage.pgm_hash);
    static const bool log = [] {
        const char* env = std::getenv("BB_READBACK_SMALL_LOG");
        return env && env[0] == '1';
    }();
    if (!mode || (mode == 1 && !log && hash != 0x7095d6c2u && hash != 0x04f81a8fu)) {
        return;
    }
    for (const auto& desc : stage.buffers) {
        if (desc.IsSpecial() || !desc.is_written) {
            continue;
        }
        const auto sharp = desc.GetSharp(stage);
        const u32 size = sharp.GetSize();
        if (!sharp.base_address || size == 0 || size > 64) {
            continue;
        }
        if (log) {
            static std::mutex log_mutex;
            static std::unordered_set<u64> seen;
            std::scoped_lock lock{log_mutex};
            if (seen.insert(stage.pgm_hash ^ (u64(size) << 56)).second) {
                std::printf("Small written buffer: cs %08x writes %u bytes at %#llx\n", hash, size,
                            static_cast<unsigned long long>(sharp.base_address));
            }
            if (mode == 1 && hash != 0x7095d6c2u && hash != 0x04f81a8fu) {
                continue;
            }
        }
        std::scoped_lock lk{small_written_mutex};
        const std::pair<VAddr, u32> range{sharp.base_address, size};
        if (small_written_buffers.size() < 16 &&
            std::ranges::find(small_written_buffers, range) == small_written_buffers.end()) {
            small_written_buffers.push_back(range);
        }
    }
}

void Rasterizer::ReadBackSmallWrittenBuffers() {
    const int mode = SmallReadBackMode();
    if (mode == 1) {
        buffer_cache.CompleteReadBacks();
    }
    std::vector<std::pair<VAddr, u32>> ranges;
    {
        std::scoped_lock lk{small_written_mutex};
        ranges.swap(small_written_buffers);
    }
    for (const auto& [address, size] : ranges) {
        if (mode == 1) {
            buffer_cache.ReadBackLater(address, size);
        } else {
            buffer_cache.ReadMemory(address, size, false, true);
        }
    }
}

void Rasterizer::DispatchDirect() {
    RENDERER_TRACE;
    BbStats::dispatches.fetch_add(1, std::memory_order_relaxed);
    // bbport: like draws, handed to the draw recording thread after the pipeline selection.
    const bool pipelined = UseDrawPipe() && !BbToggle::Disabled(BbToggle::PipelinedDispatch);
    if (!pipelined) {
        DrainDrawPipe();
    }
    const ComputePipeline* pipeline = pipeline_cache.GetComputePipeline();
    if (!pipeline) {
        return;
    }
    // Native batch: the batched variant of a batchable program is built here, once.
    if (pipelined && NativeBatchEnabled() &&
        NativeBatchShader(pipeline->GetStage(Shader::SwStage::Compute).pgm_hash) &&
        pipeline_cache.GetBatchedComputePipeline(pipeline)) {
        native_run_open = true;
    }
    // bbport: the copy shaders run on the CPU (ExecuteShaderHLE) went to this thread after a
    // drain, ~2000 times a second in U3's Cartagena square (17% of this thread waiting). They
    // run in order on the recording thread now, like the other dispatches; their destination is
    // a written binding, so it is a pending write until then: constant ring copies leave it
    // alone and resource table walks reading it drain first (SyncSrtReads).
    // BB_PIPELINED_COPY_HLE=0: here after a drain, as before.
    static const bool pipelined_hle = [] {
        const char* env = std::getenv("BB_PIPELINED_COPY_HLE");
        return !(env && env[0] == '0');
    }();
    if (pipelined &&
        (pipelined_hle ||
         !IsGuestMemoryShaderHLE(pipeline->GetStage(Shader::SwStage::Compute).pgm_hash))) {
        PostDraw(pipeline, nullptr, false, 0, &CsRegs());
        // Diagnosis (U2 train flicker, 2026-11-03): BB_HLE_A_WAIT=1: this thread waits until the recording thread
        // has run a copy shader it queued (the order on the recording thread stays as it is).
        static const bool a_wait = [] {
            const char* env = std::getenv("BB_HLE_A_WAIT");
            return env && env[0] == '1';
        }();
        // The copy shader stage A's lead is bounded by (CopyLeadDraws); BB_HLE_WAIT_HASH=<hex> (diagnosis): another
        // one, 0: all of them.
        static const u64 wait_hash = [] {
            const char* env = std::getenv("BB_HLE_WAIT_HASH");
            return env ? std::strtoull(env, nullptr, 16) : 0x2d215c3bull;
        }();
        const u64 copy_hash = pipeline->GetStage(Shader::SwStage::Compute).pgm_hash;
        if ((a_wait || HleWaitAt()) && IsGuestMemoryShaderHLE(copy_hash) && (!wait_hash || copy_hash == wait_hash)) {
            const u64 end = draw_pipe->Head();
            hle_copy_end.store(end, std::memory_order_release);
            if (hle_copy_count < HleCopySlots) {
                hle_copies[(hle_copy_first + hle_copy_count++) % HleCopySlots] = {end, hle_draws};
            } else {
                // Full: the newest entry takes this copy too (keeps its earlier draw: waits sooner, never later).
                hle_copies[(hle_copy_first + HleCopySlots - 1) % HleCopySlots].end = end;
            }
            while (a_wait && !draw_pipe->Reached(end)) {
                _mm_pause();
            }
        }
        return;
    }
    DrainDrawPipe();
    DispatchRecord(pipeline);
}

/// bbport (U2 chapter 1 train flash, 2026-11-03): since the copy shaders run on the CPU went through the draw pipe
/// (ffc0de23), the train's platform flashed white for single frames (3-8 times in 3 minutes at checkpoint #2) when
/// stage A ran far past a one-dword copy (2d215c3b, material constants) the recording thread had not run yet. Which
/// read sees the destination too early is not known: the table walks never did (0 of 24.7M logged), the constant
/// ring and the worker's descriptors neither, and the copy's source never changed in between. Bounding the lead
/// fixes it: stage A waits for the copy at the draw after CopyLeadDraws() others (8 and 16: no flash in 3 minutes,
/// 32 and 64: 6-8; waiting at the first draw cost ~5% in U3's market, this is free there within noise).
/// BB_COPY_LEAD=<draws> (default 8), 0: off.
static u32 CopyLeadDraws() {
    static const u32 draws = [] {
        const char* env = std::getenv("BB_COPY_LEAD");
        return env ? u32(std::strtoul(env, nullptr, 10)) : 8u;
    }();
    return draws;
}

u32 Rasterizer::HleWaitAt() {
    static const u32 mask = [] {
        const char* env = std::getenv("BB_HLE_WAIT_AT");
        return env ? u32(std::strtoul(env, nullptr, 0)) : CopyLeadDraws() ? 1u : 0u;
    }();
    return mask;
}

void Rasterizer::WaitHleCopies(u32 where) {
    if (!(HleWaitAt() & where) || DrawPipe::OnStageB()) {
        return;
    }
    // The first N draws after a copy go on without waiting (BB_HLE_WAIT_SKIP=N overrides CopyLeadDraws, diagnosis).
    static const u32 skip = [] {
        const char* env = std::getenv("BB_HLE_WAIT_SKIP");
        return env ? u32(std::strtoul(env, nullptr, 10)) : CopyLeadDraws();
    }();
    u64 end = 0;
    // BB_COPY_LEAD_OLDEST=1: the bound counts from the oldest copy not run yet (code review A3: a copy every few
    // draws restarts the count, so the lead is not bounded). It made stage A wait about as early as waiting at the
    // first draw, ~5% lower dips in U3's market (0.3.6.44 A/B), so the default stays the count from the latest copy,
    // which kept the U2 train free of flashes in play.
    static const bool oldest = [] {
        const char* env = std::getenv("BB_COPY_LEAD_OLDEST");
        return env && env[0] == '1';
    }();
    if (skip && where == 1 && !oldest) {
        end = hle_copy_end.load(std::memory_order_acquire);
        if (!end || draw_pipe->Reached(end)) {
            return;
        }
        static thread_local u64 last_end = 0;
        static thread_local u32 passed = 0;
        if (end != last_end) {
            last_end = end;
            passed = 0;
        }
        if (passed < skip) {
            ++passed;
            return;
        }
    } else if (skip && where == 1) {
        // Counted from the oldest copy not run yet, not the latest: a copy every few draws must not restart it.
        ++hle_draws;
        while (hle_copy_count && draw_pipe->Reached(hle_copies[hle_copy_first].end)) {
            hle_copy_first = (hle_copy_first + 1) % HleCopySlots;
            --hle_copy_count;
        }
        if (!hle_copy_count || hle_draws - hle_copies[hle_copy_first].draw <= skip) {
            return;
        }
        end = hle_copies[hle_copy_first].end;
    } else {
        end = hle_copy_end.load(std::memory_order_acquire);
        if (!end || draw_pipe->Reached(end)) {
            return;
        }
    }
    static std::atomic<u64> waits[16]{}, timeouts{0};
    const u64 n = waits[where & 15].fetch_add(1, std::memory_order_relaxed) + 1;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    while (!draw_pipe->Reached(end)) {
        _mm_pause();
        if (std::chrono::steady_clock::now() > until) {
            timeouts.fetch_add(1, std::memory_order_relaxed);
            break;
        }
    }
    static const bool wait_log = std::getenv("BB_HLE_WAIT_AT") != nullptr;
    if (wait_log && (n & 16383) == 1) {
        std::printf("HLE wait at %u: %llu waits (1:%llu 2:%llu 4:%llu 8:%llu), %llu timeouts\n", where,
                    static_cast<unsigned long long>(n), static_cast<unsigned long long>(waits[1].load()),
                    static_cast<unsigned long long>(waits[2].load()), static_cast<unsigned long long>(waits[4].load()),
                    static_cast<unsigned long long>(waits[8].load()),
                    static_cast<unsigned long long>(timeouts.load()));
    }
}

void Rasterizer::DispatchRecord(const ComputePipeline* pipeline) {
    if (GuestSync::On()) {
        GuestSync::NoteWork(true);
    }
    if (GuestSync::GuestBarriers()) {
        if (runtime.guest_dirty && (runtime.guest_barrier_pending || runtime.guest_last_work == 1)) {
            needs_barrier = true;
        }
        runtime.guest_last_work = 2;
    }
    // bbport diagnosis (BB_DISPATCH_STATS=1): stage B time per dispatch by section.
    struct DispatchTimer {
        u64 last = __rdtsc();
        void Section(u32 s) {
            static const bool on = [] {
                const char* env = std::getenv("BB_DISPATCH_STATS");
                return env && env[0] == '1';
            }();
            if (!on) return;
            const u64 now = __rdtsc();
            g_dispatch_sections[s].fetch_add(now - last, std::memory_order_relaxed);
            last = now;
        }
    } dispatch_timer;
    FrameCapture::Poll();
    gbuffer_draw = false;

    scheduler.PopPendingOperations();

    const auto& cs_program = CsRegs();

    const auto& cs = pipeline->GetStage(Shader::SwStage::Compute);
    // bbport diagnosis (BB_LIST_PS=1): the compute shaders dispatched too, every 10 s.
    if (static const bool list_cs = std::getenv("BB_LIST_PS") != nullptr; list_cs) {
        static std::unordered_map<u64, u64> dispatched;
        static auto window = std::chrono::steady_clock::now();
        ++dispatched[cs.pgm_hash];
        if (const auto now = std::chrono::steady_clock::now(); now - window >= std::chrono::seconds(10)) {
            std::string line = "Compute shaders (10 s):";
            for (const auto& [hash, count] : dispatched) {
                line += fmt::format(" {:x}:{}", hash, count);
            }
            std::printf("%s\n", line.c_str());
            dispatched.clear();
            window = now;
        }
    }
    if (SkipShader(cs.pgm_hash)) {
        return;
    }
    // After the resource binding: its transfers (image uploads, downloads) mark themselves.
    const auto mark = [&] {
        if (auto* profiler = GpuProfiler::Get()) {
            profiler->Mark(cs.pgm_hash ^ 0xD15Aull, [&] {
                return fmt::format("dispatch cs {:016x} ({}x{}x{} groups)", cs.pgm_hash,
                                   cs_program.dim_x, cs_program.dim_y, cs_program.dim_z);
            });
        }
    };
    // bbport diagnosis (BB_EXPOSURE_LOG=1): the exposure histogram compute (cs aec539f0): its
    // workgroup counts and the first constants of its buffers, 12 times (every 120th dispatch).
    if (u32(cs.pgm_hash) == 0xaec539f0u) {
        static const bool exposure_log = std::getenv("BB_EXPOSURE_LOG") != nullptr;
        static u32 calls = 0, lines = 0;
        if (exposure_log && calls++ % 120 == 0 && lines < 400) {
            ++lines;
            std::printf("Exposure cs: groups %ux%ux%u", u32(cs_program.dim_x), u32(cs_program.dim_y),
                        u32(cs_program.dim_z));
            for (u32 b = 0; b < cs.buffers.size() && b < 3; ++b) {
                if (cs.buffers[b].IsSpecial()) continue;
                const auto sharp = cs.buffers[b].GetSharp(cs);
                const u32 bytes = sharp.GetSize();
                std::printf(" | buffer %u size %u stride %u written %d:", b, bytes, u32(sharp.GetStride()),
                            int(cs.buffers[b].is_written));
                if (sharp.base_address && bytes >= 48 && memory->IsValidGpuMapping(sharp.base_address, 48)) {
                    const auto* f = reinterpret_cast<const float*>(sharp.base_address);
                    const auto* u = reinterpret_cast<const u32*>(sharp.base_address);
                    for (u32 i = 0; i < 12; ++i) {
                        std::printf(" %g/%u", f[i], u[i]);
                    }
                }
            }
            std::printf("\n");
            // The row sums the last dispatch wrote (buffer 1, one float per row), read back: how many
            // rows hold data, their total and the average luminance the game derives (total x the
            // third constant row's third float).
            if (cs.buffers.size() >= 2 && !cs.buffers[0].IsSpecial() && !cs.buffers[1].IsSpecial()) {
                const auto consts = cs.buffers[0].GetSharp(cs);
                const auto rows = cs.buffers[1].GetSharp(cs);
                const u32 bytes = rows.GetSize();
                if (rows.base_address && bytes >= 4 && memory->IsValidGpuMapping(rows.base_address, bytes) &&
                    consts.base_address && memory->IsValidGpuMapping(consts.base_address, 48)) {
                    buffer_cache.ReadMemory(rows.base_address, bytes, false, true);
                    const auto* f = reinterpret_cast<const float*>(rows.base_address);
                    const float norm = reinterpret_cast<const float*>(consts.base_address)[10];
                    const u32 n = bytes / 4;
                    double total = 0.0;
                    u32 filled = 0, first = n, last = 0;
                    float low = 1e30f, high = 0.0f;
                    for (u32 i = 0; i < n; ++i) {
                        if (f[i] != 0.0f) {
                            ++filled;
                            first = std::min(first, i);
                            last = i;
                            low = std::min(low, f[i]);
                            high = std::max(high, f[i]);
                        }
                        total += f[i];
                    }
                    std::printf("Exposure rows: %u rows, %u non-zero (first %u, last %u), row sum min %g max %g, "
                                "total %g, x norm %g = average %g; rows 0, n/4, n/2, 3n/4, n-1: %g %g %g %g %g\n",
                                n, filled, first, last, low, high, total, norm, total * norm, f[0], f[n / 4],
                                f[n / 2], f[3 * n / 4], f[n - 1]);
                }
            }
        }
    }
    // Diagnosis (BB_EXPOSURE_LOG=1): the small buffers the two exposure computes after the row sums write (the
    // metered average, then its history / the value the game reads), as they stand in guest memory (read back a
    // frame late), every 60th dispatch.
    if (const u32 h = u32(cs.pgm_hash); h == 0x7095d6c2u || h == 0x04f81a8fu) {
        static const bool small_log = std::getenv("BB_EXPOSURE_LOG") != nullptr;
        static std::array<u32, 2> calls{};
        if (small_log && calls[h == 0x04f81a8fu]++ % 60 == 0) {
            std::printf("Exposure value cs %08x:", h);
            for (u32 b = 0; b < cs.buffers.size(); ++b) {
                if (cs.buffers[b].IsSpecial()) continue;
                const auto sharp = cs.buffers[b].GetSharp(cs);
                const u32 bytes = sharp.GetSize();
                if (!cs.buffers[b].is_written || bytes > 64 || !sharp.base_address ||
                    !memory->IsValidGpuMapping(sharp.base_address, bytes)) {
                    std::printf(" | buffer %u size %u written %d", b, bytes, int(cs.buffers[b].is_written));
                    continue;
                }
                std::printf(" | buffer %u size %u:", b, bytes);
                const auto* f = reinterpret_cast<const float*>(sharp.base_address);
                for (u32 i = 0; i < bytes / 4; ++i) {
                    std::printf(" %g", f[i]);
                }
            }
            std::printf("\n");
        }
    }
    if (upscaler->Enabled()) {
        upscaler->OnDispatch(cs.pgm_hash);
    }
    if (ExecuteShaderHLE(cs, Regs(), cs_program, *this)) {
        return;
    }
    // bbport diagnosis: BB_TRACE_CS=<hash>: that compute shader's buffers (first 200 dispatches),
    // with the buffer cache's view of them before binding.
    static const u64 trace_cs = [] {
        const char* env = std::getenv("BB_TRACE_CS");
        return env ? std::strtoull(env, nullptr, 16) : 0ull;
    }();
    if (trace_cs && u32(cs.pgm_hash) == u32(trace_cs)) {
        static std::atomic<u32> traced{0};
        if (traced.load() == 0) {
            std::printf("Trace cs %08x: workgroup %ux%ux%u, LDS %u bytes, subgroup %u; lane id %d, "
                        "shuffle %d, ballot %d, quad %d, readconst %d, dma %d\n",
                        u32(cs.pgm_hash), cs_program.num_thread_x.full, cs_program.num_thread_y.full,
                        cs_program.num_thread_z.full, cs_program.SharedMemSize(),
                        instance.SubgroupSize(), int(cs.uses_lane_id), int(cs.uses_group_shuffle),
                        int(cs.uses_group_ballot), int(cs.uses_group_quad), int(cs.has_readconst),
                        int(cs.uses_dma));
        }
        if (traced.fetch_add(1) < 200) {
            for (u32 i = 0; i < cs.buffers.size(); ++i) {
                const auto& desc = cs.buffers[i];
                if (desc.IsSpecial()) continue;
                const auto sharp = desc.GetSharp(cs);
                std::printf("Trace cs %08x buffer %u: %#llx size %u stride %u written %d gpu %d "
                            "cpu %d\n",
                            u32(cs.pgm_hash), i,
                            static_cast<unsigned long long>(sharp.base_address),
                            u32(sharp.GetSize()), u32(sharp.GetStride()), int(desc.is_written),
                            int(buffer_cache.IsRegionGpuModified(sharp.base_address,
                                                                 sharp.GetSize())),
                            int(buffer_cache.IsRegionCpuModified(sharp.base_address,
                                                                 sharp.GetSize())));
                // (its constants: a small buffer the shader only reads, as floats)
                if (!desc.is_written && sharp.base_address && sharp.GetSize() <= 256) {
                    std::string values;
                    const auto* f = reinterpret_cast<const float*>(sharp.base_address);
                    for (u32 k = 0; k < sharp.GetSize() / 4; ++k) {
                        values += fmt::format(" {:g}", f[k]);
                    }
                    std::printf("Trace cs %08x buffer %u values:%s\n", u32(cs.pgm_hash), i, values.c_str());
                }
            }
        }
    }

    dispatch_timer.Section(0);
    if (!BindResources(pipeline)) {
        return;
    }
    if (u32(cs.pgm_hash) == 0x19367542u) [[unlikely]] {
        ScaleMotionBlur(cs);
    }
    NoteSmallWrittenBuffers(cs);
    if (StaleCheckEnabled()) {
        VAddr slot = ~VAddr{0};
        u64 slot_size = 0;
        u32 slot_stride = 0;
        for (const auto& desc : cs.buffers) {
            if (!desc.IsSpecial() && desc.is_written) {
                const auto sharp = desc.GetSharp(cs);
                if (sharp.base_address < slot) {
                    slot = sharp.base_address;
                    slot_size = sharp.GetSize();
                    slot_stride = sharp.GetStride();
                }
            }
        }
        if (slot_size) {
            VAddr input = 0;
            for (const auto& desc : cs.buffers) {
                if (!desc.IsSpecial() && !desc.is_written) {
                    input = desc.GetSharp(cs).base_address;
                    break;
                }
            }
            NoteComputeSlot(slot, slot_size, slot_stride, u32(cs.pgm_hash), input);
        }
    }
    // bbport diagnosis: BB_CS_BONE_CHECK=<cs hash>: that compute shader's small read-only
    // buffers of 3x4 matrices (multiples of 48 bytes up to 64 KiB) with values no transform has
    // (NaN, infinity, beyond 1e5) or all-zero matrices, in guest memory at the dispatch.
    static const u64 cs_bone_check = [] {
        const char* env = std::getenv("BB_CS_BONE_CHECK");
        return env ? std::strtoull(env, nullptr, 16) : 0ull;
    }();
    if (cs_bone_check && u32(cs.pgm_hash) == u32(cs_bone_check)) {
        static u64 checked = 0, reports = 0;
        for (u32 b = 0; b < cs.buffers.size(); ++b) {
            const auto& desc = cs.buffers[b];
            if (desc.IsSpecial() || desc.is_written) continue;
            const auto sharp = desc.GetSharp(cs);
            const u32 size = sharp.GetSize();
            const VAddr address = sharp.base_address;
            if (size < 48 || size > 65536 || size % 48 || !memory->IsValidGpuMapping(address, 0) ||
                memory->ClampRangeSize(address, size) != size) {
                continue;
            }
            ++checked;
            const auto* f = reinterpret_cast<const float*>(address);
            u32 bad = 0, zero_matrices = 0;
            for (u32 i = 0; i < size / 4; ++i) {
                bad += !(std::fabs(f[i]) < 1e5f);
            }
            for (u32 m = 0; m < size / 48; ++m) {
                bool zero = true;
                for (u32 i = 0; i < 12 && zero; ++i) zero = f[m * 12 + i] == 0.0f;
                zero_matrices += zero;
            }
            if ((bad || zero_matrices) && reports++ < 300) {
                std::string where;
                for (u32 m = 0, listed = 0; m < size / 48 && listed < 6; ++m) {
                    for (u32 i = 0; i < 12; ++i) {
                        if (!(std::fabs(f[m * 12 + i]) < 1e5f)) {
                            where += fmt::format(" m{}[{}]={:g}", m, i, f[m * 12 + i]);
                            ++listed;
                            break;
                        }
                    }
                }
                std::printf("CS bone check: frame %llu buffer %u at %#llx (%u bytes): %u bad floats, "
                            "%u of %u matrices zero, gpu modified %d (%llu checked):%s\n",
                            static_cast<unsigned long long>(BbStats::gpu_frames.load()), b,
                            static_cast<unsigned long long>(address), size, bad, zero_matrices,
                            size / 48, int(buffer_cache.IsRegionGpuModified(address, size)),
                            static_cast<unsigned long long>(checked), where.c_str());
            }
            // With BB_STALE_CHECK (flip-delimited frames): each instance's matrices against the
            // previous frame (instance = mesh, the first input buffer, and its ordinal in the
            // frame). One matrix jumping while the others barely move is printed.
            if (!StaleCheckEnabled() || cs.buffers.empty()) {
                continue;
            }
            static std::unordered_map<u64, std::vector<float>> previous;
            static std::unordered_map<VAddr, u32> ordinals;
            static u64 ordinals_frame = ~0ull, jumps = 0;
            const u64 frame = Stale().frames;
            if (frame != ordinals_frame) {
                ordinals.clear();
                ordinals_frame = frame;
            }
            const VAddr mesh = cs.buffers[0].GetSharp(cs).base_address;
            const u64 key = (mesh << 8) ^ ordinals[mesh]++;
            auto& last = previous[key];
            const u32 matrices = size / 48;
            if (last.size() == size / 4) {
                float largest = 0.0f, typical = 0.0f;
                u32 largest_at = 0;
                for (u32 m = 0; m < matrices; ++m) {
                    float diff = 0.0f;
                    for (u32 i = 0; i < 12; ++i) {
                        diff = std::max(diff, std::fabs(f[m * 12 + i] - last[m * 12 + i]));
                    }
                    if (diff > largest) {
                        largest = diff;
                        largest_at = m;
                    }
                    typical += diff / matrices;
                }
                if (largest > 1.0f && largest > 8.0f * typical && jumps++ < 300) {
                    std::printf("CS bone jump: frame %llu mesh %#llx instance %u matrix %u of %u "
                                "moved %.2f (others %.3f on average) at %#llx\n",
                                static_cast<unsigned long long>(frame),
                                static_cast<unsigned long long>(mesh), ordinals[mesh] - 1,
                                largest_at, matrices, largest, typical,
                                static_cast<unsigned long long>(address));
                }
            }
            last.assign(f, f + size / 4);
        }
    }

    // bbport diagnosis (BB_QUEUE_SHADERS=1): dispatches and the barriers before them, by shader.
    if (static const bool tally = std::getenv("BB_QUEUE_SHADERS") != nullptr; tally) {
        static std::unordered_map<u64, std::pair<u64, u64>> table;
        static auto window = std::chrono::steady_clock::now();
        auto& entry = table[cs.pgm_hash];
        ++entry.first;
        entry.second += needs_barrier;
        if (const auto now = std::chrono::steady_clock::now(); now - window >= std::chrono::seconds(5)) {
            for (const auto& [hash, e] : table) {
                if (e.first >= 5000) {
                    std::printf("Dispatch barriers (5 s): cs %016llx %llu dispatches, %llu with a "
                                "barrier first\n",
                                (unsigned long long)hash, (unsigned long long)e.first,
                                (unsigned long long)e.second);
                }
            }
            table.clear();
            window = now;
        }
    }
    dispatch_timer.Section(1);
    if (needs_barrier) {
        runtime.FlushBarriers(GuestSync::SiteDispatch);
    }

    scheduler.EndRendering();
    mark();
    if (BbNanGuard::BloomPass(cs.pgm_hash)) {
        // The bright pass multiplies what it writes by this (emit_spirv_image.cpp): 0 with Bloom off, the frame's
        // value (BbLive). A compute shader has no use of its own for the viewport scale's slot.
        push_data.xscale = BbLive::Render().bloom ? 1.0f : 0.0f;
    }
    pipeline->BindResources(set_writes, push_data);
    dispatch_timer.Section(2);

    const vk::Pipeline handle = pipeline->Handle();
    // bbport (Umar-Qayyum-dev): workgroups compiled as smaller ones (Shader::WorkgroupSplit): that many times the
    // workgroups in X. Else shaders compiled as two 512-thread workgroups (shader_recompiler/cta_split.h) cover the
    // same index range only with twice as many workgroups.
    const Shader::HwComputeRuntimeInfo hw_cs = {
        .workgroup_size = {cs_program.num_thread_x.full, cs_program.num_thread_y.full,
                           cs_program.num_thread_z.full},
        .indirect = false,
    };
    const u32 workgroup_split = Shader::WorkgroupSplit(cs.cs_split_eligible, hw_cs);
    u32 dim_x = cs_program.dim_x, dim_y = cs_program.dim_y;
    const u32 dim_z = cs_program.dim_z;
    // bbport: the movie shader (YUV to RGB, one pixel per thread of a 32x2 group) is dispatched
    // with the render width / 32 groups, rounded down: exact at 1920, 16 columns short at 3440 (the
    // right edge kept what was there before, a white bar). The groups are raised to cover the
    // movie's size; the threads past the image's edge write nothing (robustImageAccess2).
    // From moistman7's PR #156 to BilalReloaded's port.
    if (u32 movie_w = 0, movie_h = 0; BbMovieShaderSize(cs.pgm_hash, movie_w, movie_h)) {
        const u32 tx = cs_program.num_thread_x.full, ty = cs_program.num_thread_y.full;
        const u32 need_x = tx ? (movie_w + tx - 1) / tx : dim_x;
        const u32 need_y = ty ? (movie_h + ty - 1) / ty : dim_y;
        if (dim_x < need_x || dim_y < need_y) {
            static std::atomic<int> noted{0};
            if (noted++ == 0) {
                std::printf("Movie: dispatch %ux%u groups raised to %ux%u (%ux%u pixels)\n", dim_x,
                            dim_y, std::max(dim_x, need_x), std::max(dim_y, need_y), movie_w,
                            movie_h);
            }
            dim_x = std::max(dim_x, need_x);
            dim_y = std::max(dim_y, need_y);
        }
    }
    const u32 groups_x = dim_x * (workgroup_split > 1 ? workgroup_split : Shader::CtaSplitFactor(cs.pgm_hash));
    if (FrameCapture::Active()) {
        FrameCapture::Dispatch(cs.pgm_hash, groups_x, dim_y, dim_z);
    }
    if (DrawLog::Active()) {
        DrawLog::Text(DescribeImages());
    }
    DrawLog::Dispatch(cs.pgm_hash, dim_x, dim_y, dim_z);
    // bbport diagnosis: BB_FULL_BARRIER=1 — every dispatch is followed by a barrier from all
    // commands to all commands (a missing compute -> later read dependency shows as gone);
    // BB_FULL_BARRIER=2 also precedes it with one (earlier reads -> its writes).
    static const int full_barrier = [] {
        const char* env = std::getenv("BB_FULL_BARRIER");
        return env ? std::atoi(env) : 0;
    }();
    const void* checkpoint = NoteCheckpoint("dispatch", cs.pgm_hash, 0, groups_x, dim_y, dim_z, 0);
    const u32 crumb = scheduler.NoteBreadcrumb(1, cs.pgm_hash); // BB_GPU_BREADCRUMBS
    const Scheduler* crumb_scheduler = &scheduler;
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        const vk::MemoryBarrier2 barrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eMemoryRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
        };
        const vk::DependencyInfo dependency{
            .memoryBarrierCount = 1,
            .pMemoryBarriers = &barrier,
        };
        if (full_barrier >= 2) {
            cmdbuf.pipelineBarrier2(dependency);
        }
        if (checkpoint) {
            cmdbuf.setCheckpointNV(checkpoint);
        }
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, handle);
        cmdbuf.dispatch(groups_x, dim_y, dim_z);
        if (full_barrier >= 1) {
            cmdbuf.pipelineBarrier2(dependency);
        }
        crumb_scheduler->WriteBreadcrumb(cmdbuf, crumb, vk::PipelineStageFlagBits2::eComputeShader);
    });
    DebugState.IncDispatch();
    if (upscaler->HdrScene()) [[unlikely]] {
        RecordHdrBlurShadow(*pipeline, cs.pgm_hash, groups_x, dim_y, dim_z);
    }

    ResetBindings(true);
    scheduler.KickRecording();
    dispatch_timer.Section(3);
}

void Rasterizer::DispatchIndirect(VAddr address, u32 offset, u32 size) {
    RENDERER_TRACE;
    // bbport: handed to the recording thread like direct dispatches.
    const bool pipelined = UseDrawPipe() && !BbToggle::Disabled(BbToggle::PipelinedIndirectDraws);
    if (!pipelined) {
        DrainDrawPipe();
    }
    const ComputePipeline* pipeline = pipeline_cache.GetComputePipeline(true);
    if (!pipeline) {
        return;
    }
    if (pipelined) {
        const IndirectDraw indirect = {address + offset, 0, size, 1};
        PostDraw(pipeline, nullptr, false, 0, &CsRegs(), &indirect);
        return;
    }
    DispatchIndirectRecord(pipeline, address + offset, size);
}

void Rasterizer::DispatchIndirectRecord(const ComputePipeline* pipeline, VAddr address,
                                        u32 size) {
    scheduler.PopPendingOperations();
    const u32 offset = 0;

    if (!BindResources(pipeline)) {
        return;
    }

    const auto [buffer, base] = buffer_cache.ObtainBuffer(address + offset, size, false);
    needs_barrier |= runtime.IsBufferAccessed(buffer, base, size);

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    scheduler.EndRendering();
    pipeline->BindResources(set_writes, push_data);

    const vk::Pipeline handle = pipeline->Handle();
    const vk::Buffer args = buffer->Handle();
    const u64 args_offset = base;
    const void* checkpoint =
        NoteCheckpoint("indirect dispatch", pipeline->GetStage(Shader::SwStage::Compute).pgm_hash,
                       0, size, 0, 0, address + offset);
    const u32 crumb =
        scheduler.NoteBreadcrumb(1, pipeline->GetStage(Shader::SwStage::Compute).pgm_hash); // BB_GPU_BREADCRUMBS
    const Scheduler* crumb_scheduler = &scheduler;
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        if (checkpoint) {
            cmdbuf.setCheckpointNV(checkpoint);
        }
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, handle);
        cmdbuf.dispatchIndirect(args, args_offset);
        crumb_scheduler->WriteBreadcrumb(cmdbuf, crumb, vk::PipelineStageFlagBits2::eComputeShader);
    });
    DebugState.IncDispatch();

    ResetBindings(true);
    scheduler.KickRecording();
}

u64 Rasterizer::Flush() {
    DrainDrawPipe();
    const u64 current_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return current_tick;
}

void Rasterizer::FlushInOrder() {
    if (!UseDrawPipe()) {
        Flush();
        return;
    }
    const u8 none = 0;
    RunInOrder(
        [](Rasterizer& self, const u8*) {
            SubmitInfo info{};
            self.scheduler.Flush(info);
        },
        &none, 0, BbToggle::PipelinedTasks, BbToggle::Disabled2(16384));
}

void Rasterizer::Finish() {
    DrainDrawPipe();
    scheduler.Finish();
}

void Rasterizer::OnSubmit() {
    DrainDrawPipe();
    if (fault_process_pending) {
        fault_process_pending = false;
        buffer_cache.ProcessFaultBuffer();
    }
    buffer_cache.PrefetchRecurringPages();
    texture_cache.ProcessDownloadImages();
    texture_cache.UpdateButtonPrompts();
    texture_cache.RunGarbageCollector();
    buffer_cache.ReclaimArenaMemory(); // bbport: VRAM give-back
    VramStats();
    runtime.TickFrame();
}

// bbport diagnostics (BB_VRAM_STATS=1, off by default): where the video memory goes over a long
// session. Every 30 s one "VRAM stats:" line (MiB): the driver's usage and budget
// (VK_EXT_memory_budget, per heap), the buffer arenas (memory allocated, bound to guest ranges,
// given back, reserved address space; bound windows unused for 60 s or more, the amount a
// give-back could free, and how much of that holds GPU data, which cannot go), the other
// buffers by kind, the images by kind, VMA's blocks and what is left ("other": driver, pipelines,
// descriptor pools, swapchain, upscalers; Vulkan cannot split it, so the pipelines, pipeline
// library parts, shader programs and descriptor pools kept are counted beside it). A burst of guest map/unmap
// (BB_VRAM_LOAD_MB per second, default 64; a level or area load) or a checkpoint test jump
// (BB_TEST_JUMP_EVERY) gives a "VRAM load:" line with the totals before and after, once the
// mapping has been quiet for 10 s. Sampled once a second on the GPU thread (cheap totals); the
// full line walks the image cache and the bound arena ranges.
void Rasterizer::VramStats() {
    if (!Vulkan::Vram::Stats()) {
        return;
    }
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    struct Totals {
        u64 usage = 0, arena_alloc = 0, arena_bound = 0, images = 0, buffers = 0;
        u64 mapped = 0, unmapped = 0, map_calls = 0, unmap_calls = 0;
    };
    static const Clock::time_point start = Clock::now();
    static Clock::time_point next_sample = start, next_line = start + 30s;
    const Clock::time_point now = Clock::now();
    if (now < next_sample) {
        return;
    }
    next_sample = now + 1s;
    const u64 seconds =
        u64(std::chrono::duration_cast<std::chrono::seconds>(now - start).count());
    const auto mib = [](u64 bytes) { return bytes >> 20; };
    const auto signed_mib = [](u64 after, u64 before) {
        return after >= before ? fmt::format("+{}", (after - before) >> 20)
                               : fmt::format("-{}", (before - after) >> 20);
    };

    Totals t;
    t.usage = instance.QueryVramTotals(false).usage;
    {
        const auto arenas = buffer_cache.GetArenaStats(false);
        t.arena_alloc = arenas.chunk_bytes;
        t.arena_bound = arenas.bound_bytes;
    }
    t.images = Vulkan::Vram::image_bytes.load(std::memory_order_relaxed);
    t.buffers = Vulkan::Vram::buffer_bytes.load(std::memory_order_relaxed);
    t.mapped = Vulkan::Vram::guest_mapped_bytes.load(std::memory_order_relaxed);
    t.unmapped = Vulkan::Vram::guest_unmapped_bytes.load(std::memory_order_relaxed);
    t.map_calls = Vulkan::Vram::guest_map_calls.load(std::memory_order_relaxed);
    t.unmap_calls = Vulkan::Vram::guest_unmap_calls.load(std::memory_order_relaxed);

    // Level and area loads.
    static const u64 burst_bytes = [] {
        const char* env = std::getenv("BB_VRAM_LOAD_MB");
        const u64 value = env && env[0] ? std::strtoull(env, nullptr, 10) : 64;
        return std::max<u64>(value, 1) << 20;
    }();
    static Totals prev = t, before{};
    static bool in_load = false;
    static const char* load_reason = "";
    static Clock::time_point load_start{}, last_busy{};
    static u32 seen_jump = 0;
    const u64 moved = (t.mapped - prev.mapped) + (t.unmapped - prev.unmapped);
    const u32 jump = Vulkan::Vram::test_jump_seq.load(std::memory_order_relaxed);
    const bool jumped = jump != seen_jump;
    seen_jump = jump;
    if (!in_load && (moved >= burst_bytes || jumped)) {
        in_load = true;
        load_reason = jumped ? "test jump" : "guest map/unmap burst";
        load_start = now - 1s;
        before = prev;
        last_busy = now;
    }
    if (in_load) {
        if (moved >= burst_bytes / 4 || jumped) {
            last_busy = now;
        }
        if (now - last_busy >= 10s) {
            in_load = false;
            const auto took =
                std::chrono::duration_cast<std::chrono::seconds>(last_busy - load_start);
            const std::string line = fmt::format(
                "VRAM load: t={} s, {} ({} s busy): guest mapped {} MiB ({} calls), unmapped {} "
                "MiB ({} calls); driver usage {} -> {} MiB ({}), arenas allocated {} -> {} ({}), "
                "arenas bound {} -> {} ({}), images {} -> {} ({}), buffers {} -> {} ({})",
                seconds, load_reason, took.count(), mib(t.mapped - before.mapped),
                t.map_calls - before.map_calls, mib(t.unmapped - before.unmapped),
                t.unmap_calls - before.unmap_calls, mib(before.usage), mib(t.usage),
                signed_mib(t.usage, before.usage), mib(before.arena_alloc), mib(t.arena_alloc),
                signed_mib(t.arena_alloc, before.arena_alloc), mib(before.arena_bound),
                mib(t.arena_bound), signed_mib(t.arena_bound, before.arena_bound),
                mib(before.images), mib(t.images), signed_mib(t.images, before.images),
                mib(before.buffers), mib(t.buffers), signed_mib(t.buffers, before.buffers));
            std::printf("%s\n", line.c_str());
            std::fflush(stdout);
        }
    }
    prev = t;

    if (now < next_line) {
        return;
    }
    next_line = now + 30s;
    static Totals last_line{};
    static bool had_line = false;

    const auto vram = instance.QueryVramTotals(true);
    const auto arenas = buffer_cache.GetArenaStats(true);
    const auto images = texture_cache.GetImageStats();
    const u64 recycled = VideoCore::UniqueImage::RecycledBytes();
    const u64 cached_images = images.target_bytes + images.texture_bytes;
    const u64 all_images = t.images;
    const u64 outside_cache =
        all_images > cached_images + recycled ? all_images - cached_images - recycled : 0;
    const auto kind = [](int k) {
        return fmt::format("{}/{}", Vulkan::Vram::buffer_kind_bytes[k].load() >> 20,
                           Vulkan::Vram::buffer_kind_count[k].load());
    };
    const u64 accounted = vram.vma_block_bytes + arenas.chunk_bytes;
    const std::string other = vram.usage >= accounted
                                  ? fmt::format("{}", (vram.usage - accounted) >> 20)
                                  : fmt::format("-{}", (accounted - vram.usage) >> 20);
    const u64 chunks = arenas.chunk_bytes + arenas.chunk_host_bytes;
    const u64 never_carved =
        chunks > arenas.chunk_carved_bytes ? chunks - arenas.chunk_carved_bytes : 0;
    const std::string unused =
        arenas.ages_known
            ? fmt::format("unused >= 60 s {} MiB in {} windows, {} MiB of it GPU data (a "
                          "give-back could free {} MiB)",
                          mib(arenas.unused_bytes), arenas.unused_windows,
                          mib(arenas.unused_gpu_bytes),
                          mib(arenas.unused_bytes - arenas.unused_gpu_bytes))
            : std::string("unused windows not known (give-back off: BB_ARENA_RECLAIM=0)");
    const std::string ballast =
        vram.ballast_bytes
            ? fmt::format("; less {} MiB simulator ballast", mib(vram.ballast_bytes))
            : std::string();
    const std::string change =
        had_line ? signed_mib(vram.usage, last_line.usage) : std::string("n/a");
    // What "other" holds that the port keeps for the whole session: pipelines (their shader code
    // lives in driver memory, partly video memory) and descriptor pools.
    const auto counts = pipeline_cache.GetVramCounts();
    static size_t last_pipelines = 0;
    const size_t pipelines = counts.graphics + counts.compute + counts.batched;
    // signed: the counts can shrink (pipelines dropped), a size_t difference would wrap
    const long long pipeline_delta =
        static_cast<long long>(pipelines) - static_cast<long long>(last_pipelines);
    const std::string pipeline_change =
        had_line ? fmt::format("{:+}", pipeline_delta) : std::string("n/a");
    last_pipelines = pipelines;
    const std::string line = fmt::format(
        "VRAM stats: t={} s; driver usage {} of budget {} MiB ({} in 30 s; heaps "
        "usage/budget/size, *=device-local: {}{}); arenas: allocated {} MiB (+{} in system "
        "memory), bound {}, free for reuse {}, given back waiting for the GPU {}, on probation "
        "{}, never handed out {}, reserved {} MiB in {} sparse buffers; {}; give-back limit {} "
        "MiB, given back so far {} MiB; other buffers: {} MiB device-local (MiB/count: device "
        "{}, upload {}, read-back {}, stream {}); images: {} MiB ({}): render targets/depth {} "
        "MiB ({}), textures {} MiB ({}), GPU-written {}, outside the cache {}, kept for "
        "recycling {}, deleted not yet freed {}; VMA blocks {} MiB ({} blocks, {} allocations "
        "{} MiB); other (driver, pipelines, descriptor pools, swapchain, upscalers) {} MiB; "
        "pipelines {} ({} in 30 s): graphics {}, compute {}, batched {}, library parts {}, "
        "programs {}, descriptor pools {}; guest mapped {} MiB ({} calls), unmapped {} MiB ({} calls) in 30 s",
        seconds, mib(vram.usage), mib(vram.budget), change, vram.heaps, ballast,
        mib(arenas.chunk_bytes), mib(arenas.chunk_host_bytes), mib(arenas.bound_bytes),
        mib(arenas.free_run_bytes), mib(arenas.held_bytes), mib(arenas.probation_bytes),
        mib(never_carved), mib(arenas.reserved_bytes), arenas.arenas, unused,
        mib(arenas.limit_bytes), mib(arenas.released_total_bytes), mib(t.buffers), kind(0),
        kind(1), kind(2), kind(3), mib(all_images),
        Vulkan::Vram::image_count.load(std::memory_order_relaxed), mib(images.target_bytes),
        images.target_count, mib(images.texture_bytes), images.texture_count,
        mib(images.gpu_written_bytes), mib(outside_cache), mib(recycled),
        mib(images.pending_free_bytes), mib(vram.vma_block_bytes), vram.vma_blocks,
        vram.vma_allocs, mib(vram.vma_alloc_bytes), other, pipelines, pipeline_change,
        counts.graphics, counts.compute, counts.batched, counts.library_parts, counts.programs,
        counts.descriptor_pools, mib(t.mapped - last_line.mapped),
        t.map_calls - last_line.map_calls, mib(t.unmapped - last_line.unmapped),
        t.unmap_calls - last_line.unmap_calls);
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    last_line = t;
    last_line.usage = vram.usage;
    had_line = true;
}

const PreparedStage* Rasterizer::FindPreparedStage(const Shader::Info& stage) const {
    // Sharps a draw-preparation worker read from the same flattened user data.
    if (!bind_prepared || BbToggle::Disabled(BbToggle::PreparedResources)) {
        return nullptr;
    }
    for (u32 i = 0; i < bind_prepared->num_stages; ++i) {
        const auto& candidate = bind_prepared->stages[i];
        if (&candidate.program->info == &stage &&
            candidate.num_images == stage.images.size() &&
            candidate.num_samplers == stage.samplers.size() &&
            candidate.num_buffers == stage.buffers.size()) {
            return &candidate;
        }
    }
    return nullptr;
}

bool Rasterizer::BindHelperWanted() {
    // A spinning helper pays off only with cores to spare (the recording thread spins too).
    const char* env = std::getenv("BB_TEXTURE_HELPER");
    if (env && env[0]) {
        return env[0] == '1';
    }
    // Measured neutral on 16 threads (docs/parallel_gpu.md): opt-in.
    return false;
}

bool Rasterizer::DrawsToDisplayForIcons() const {
    if (!FrameCapture::CollectingIcons()) {
        return false;
    }
    const auto& regs = Regs();
    return regs.color_buffers[0] && FrameCapture::IsDisplayBuffer(regs.color_buffers[0].Address());
}

bool Rasterizer::HelperEligible(const Pipeline* pipeline) const {
    if (pipeline->IsCompute() || !bind_helper.Available() || FrameCapture::Active() ||
        DrawsToDisplayForIcons() ||
        BbToggle::Disabled(BbToggle::TextureBindHelper) ||
        BbToggle::Disabled(BbToggle::TextureBindingMemo) ||
        BbToggle::Disabled(BbToggle::UpdateImageFastPath)) {
        return false;
    }
    for (const auto* stage : pipeline->GetStages()) {
        if (!stage) {
            continue;
        }
        // Mip arrays make the descriptor layout depend on the T#s.
        for (const auto& image : stage->images) {
            if (image.mip_fallback_mode != Shader::MipStorageFallbackMode::None) {
                return false;
            }
        }
        // Storage writes invalidate cached images from the buffer side.
        for (const auto& buffer : stage->buffers) {
            if (!buffer.IsSpecial() && buffer.is_written) {
                return false;
            }
        }
    }
    return true;
}

bool Rasterizer::TexturesBindableOnHelper(const Shader::Info& stage,
                                          const PreparedStage* prepared) {
    const u64 generation = texture_cache.RegistryGeneration();
    for (u32 image_index = 0; image_index < stage.images.size(); ++image_index) {
        const auto& image_desc = stage.images[image_index];
        if (image_desc.is_written) {
            return false;
        }
        const auto tsharp =
            prepared ? prepared->image_sharps[image_index] : image_desc.GetSharp(stage);
        const auto data_fmt = tsharp.GetDataFmt();
        const auto num_fmt = tsharp.GetNumberFmt();
        if (tsharp.Address() == 0 || data_fmt == AmdGpu::DataFormat::FormatInvalid ||
            !memory->IsValidGpuMapping(tsharp.Address(), 0) ||
            !IsKnownFormat(data_fmt, num_fmt) || !IsKnownTileMode(tsharp.GetTileMode())) {
            continue; // null descriptor
        }
        const auto& entry =
            prepared ? CachedImageDescEntry(tsharp, image_desc, prepared->image_hashes[image_index])
                     : CachedImageDescEntry(tsharp, image_desc);
        if (entry.found_generation != generation || !entry.plausible) {
            return false;
        }
        VideoCore::ImageId image_id = entry.found_id;
        auto* image = &texture_cache.GetImage(image_id);
        if (const auto depth_image_id =
                texture_cache.GetAssociatedDepth(*image, entry.found_desc.view_info.format)) {
            image_id = depth_image_id;
            image = &texture_cache.GetImage(image_id);
        }
        // fix/mip-evict: a low image read other than by normalized sampling gets its levels
        // back first, on this thread.
        if (image->binding.needs_rebind || !texture_cache.IsUpToDate(image_id) ||
            (image->IsLow() && image_desc.needs_native) ||
            scene_targets->Tracks(image->image_uid) ||
            (upscaler->Enabled() && upscaler->RedirectsSampled(image_id))) {
            return false;
        }
    }
    return true;
}

void Rasterizer::RunTextureTask(void* context) {
    auto& self = *static_cast<Rasterizer*>(context);
    auto& task = self.texture_task;
    for (u32 i = 0; i < task.count; ++i) {
        auto& stage = task.stages[i];
        if (!self.TexturesBindableOnHelper(*stage.info, stage.prepared)) {
            return;
        }
        auto binding = stage.binding;
        u32 write_index = stage.write_index;
        self.BindTextures(*stage.info, stage.prepared, binding, write_index, task.barrier, true);
        task.completed = i + 1;
    }
}

void Rasterizer::JoinBindHelper(void* context) {
    if (!BindHelper::OnHelper()) {
        static_cast<Rasterizer*>(context)->bind_helper.Join();
    }
}

std::string Rasterizer::DescribeImages() {
    std::string out = " img[";
    for (const auto& id : bound_images) {
        if (!id) {
            continue;
        }
        const auto& image = texture_cache.GetImage(id);
        out += fmt::format(" {}x{} {}@{:x}", image.info.size.width, image.info.size.height,
                           vk::to_string(image.info.pixel_format), image.info.guest_address);
    }
    return out + " ]";
}

bool Rasterizer::BindResources(const Pipeline* pipeline) {
    const bool timed = DispatchStatsOn();
    auto& bind_parts = pipeline->IsCompute() ? g_dispatch_bind : g_draw_bind;
    u64 last = timed ? __rdtsc() : 0;
    const auto section = [&](u32 s) {
        if (timed) {
            const u64 now = __rdtsc();
            bind_parts[s].fetch_add(now - last, std::memory_order_relaxed);
            last = now;
        }
    };
    cs_sharps_info = nullptr;
    if (pipeline->IsCompute()) {
        static const bool share = [] {
            const char* env = std::getenv("BB_SHARE_CS_SHARPS");
            return !(env && env[0] == '0');
        }();
        const auto& info = pipeline->GetStage(Shader::SwStage::Compute);
        if (share && info.buffers.size() <= cs_sharps.size()) {
            for (u32 i = 0; i < info.buffers.size(); ++i) {
                const auto& desc = info.buffers[i];
                cs_sharps[i] = desc.IsSpecial() ? AmdGpu::Buffer::Null() : desc.GetSharp(info);
            }
            cs_sharps_info = &info;
        }
    }
    if (IsComputeImageCopy(pipeline) || IsComputeMetaClear(pipeline) ||
        IsComputeImageClear(pipeline)) {
        cs_sharps_info = nullptr;
        return false;
    }
    section(0);

    set_write_index = 0;
    set_writes.clear();
    buffer_infos.clear();
    image_infos.clear();
    // bbport: G-buffer passes sample material textures for a scene rendered below the output
    // size; the temporal upscaler restores the detail of the output's mip level (FSR guide:
    // log2(render / output)). Shadows, post-processing and UI keep the guest's bias.
    sampler_lod_bias = 0.0f;
    material_draw = !pipeline->IsCompute() &&
        std::popcount(static_cast<const GraphicsPipeline*>(pipeline)->GetGraphicsKey().mrt_mask &
                      0xff) >= 5;
    // Uncharted (velocity mode) draws its scene into one colour target, never five: its scene
    // geometry is the draws with the scene depth (those the upscaler jitters). Without this the
    // bias never applied there and the upscaled picture came out soft (Quality: render 2288 for
    // a 3440 output, bias -0.59 unused).
    const bool scene_draw = !pipeline->IsCompute() && camera_motion->VelocityMode() &&
                            db_desc.first && db_desc.first == camera_motion->Depth();
    // (the texture filtering override too: it was gated on material_draw alone and never applied in Uncharted,
    // whose scene has one colour target; BB_ANISO_MATERIAL_ONLY=1: as before)
    static const bool aniso_material_only = [] {
        const char* e = std::getenv("BB_ANISO_MATERIAL_ONLY");
        return e && e[0] == '1';
    }();
    aniso_draw = material_draw || (!aniso_material_only && scene_draw);
    if ((material_draw || scene_draw) && !BbToggle::Disabled(BbToggle::SceneMipBias)) {
        sampler_lod_bias = upscaler->SceneMipBias();
        static float reported = 0.0f;
        if (sampler_lod_bias != reported) {
            reported = sampler_lod_bias;
            std::printf("Upscaler: scene texture LOD bias %.2f\n", sampler_lod_bias);
        }
    }

    bool uses_dma = false;

    static const bool stats = std::getenv("BB_FRAME_STATS") != nullptr;
    if (stats && ((helper_full + helper_partial + helper_serial) & 1023) == 0) {
        static auto window = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        if (now - window >= std::chrono::seconds(5)) {
            window = now;
            const double forks = std::max<double>(1, helper_full + helper_partial);
            std::printf("Texture helper: %llu binds in parallel, %llu partly, %llu serial; "
                        "per fork %.0f cycles helper task, %.0f cycles GPU thread wait\n",
                        static_cast<unsigned long long>(helper_full),
                        static_cast<unsigned long long>(helper_partial),
                        static_cast<unsigned long long>(helper_serial),
                        bind_helper.task_cycles.exchange(0) / forks,
                        bind_helper.wait_cycles / forks);
            bind_helper.wait_cycles = 0;
            helper_full = helper_partial = helper_serial = 0;
        }
    }

    // Bind resource buffers and textures.
    Shader::Backend::Bindings binding{};
    push_data = MakeUserData(Regs());
    // bbport (BB_GPL): a split layout's pre-raster stages bind set 1 from 0 (as the translator numbered them);
    // set1_first_write marks where their writes start (Pipeline::BindResources).
    set1_first_write = ~size_t{0};
    const bool split = pipeline->SplitSets();
    const auto enter_set1 = [&](const Shader::Info& stage) {
        if (split && set1_first_write == ~size_t{0} && stage.sw_stage != Shader::SwStage::Fragment) {
            binding.unified = 0;
            set1_first_write = set_write_index;
        }
    };
    if (!HelperEligible(pipeline)) {
        ++helper_serial;
        for (const auto* stage : pipeline->GetStages()) {
            if (!stage) {
                continue;
            }
            enter_set1(*stage);
            set_writes.resize(set_writes.size() + stage->buffers.size() + stage->images.size() +
                              stage->samplers.size());
            stage->PushUd(binding, push_data);
            const PreparedStage* prepared = FindPreparedStage(*stage);
            section(3);
            BindBuffers(*stage, prepared, binding, push_data, set_write_index);
            section(1);
            BindTextures(*stage, prepared, binding, set_write_index, needs_barrier);
            section(2);
            uses_dma |= stage->uses_dma;
        }
    } else {
        // bbport: textures on the helper, buffers here. Without mip arrays every stage's
        // descriptors are [buffers][images][samplers], one each, so both sides know their
        // binding numbers and descriptor write slots up front.
        struct BufferStage {
            const Shader::Info* info;
            const PreparedStage* prepared;
            Shader::Backend::Bindings binding;
            u32 write_index;
        };
        std::array<BufferStage, Shader::MaxStageTypes> buffer_stages;
        auto& task = texture_task;
        task.count = 0;
        task.completed = 0;
        task.barrier = false;
        for (const auto* stage : pipeline->GetStages()) {
            if (!stage) {
                continue;
            }
            enter_set1(*stage);
            const u32 num_buffers = static_cast<u32>(stage->buffers.size());
            const u32 num_descriptors =
                num_buffers + static_cast<u32>(stage->images.size() + stage->samplers.size());
            set_writes.resize(set_writes.size() + num_descriptors);
            stage->PushUd(binding, push_data);
            const PreparedStage* prepared = FindPreparedStage(*stage);
            buffer_stages[task.count] = {stage, prepared, binding, set_write_index};
            auto texture_binding = binding;
            texture_binding.buffer += num_buffers;
            texture_binding.unified += num_buffers;
            task.stages[task.count] = {stage, prepared, texture_binding,
                                       set_write_index + num_buffers};
            ++task.count;
            binding.buffer += num_buffers;
            binding.unified += num_descriptors;
            set_write_index += num_descriptors;
            uses_dma |= stage->uses_dma;
        }
        bind_helper.Fork(&RunTextureTask, this);
        for (u32 i = 0; i < task.count; ++i) {
            auto& stage = buffer_stages[i];
            BindBuffers(*stage.info, stage.prepared, stage.binding, push_data, stage.write_index);
        }
        if (draw_inputs.pending && !BbToggle::Disabled(BbToggle::EarlyDrawInputs)) {
            ResolveVertexBuffers(draw_inputs.pipeline, draw_inputs.prepared);
            if (draw_inputs.is_indexed) {
                ResolveIndexBuffer(draw_inputs.index_offset);
            }
            draw_inputs.resolved = true;
        }
        bind_helper.Join();
        needs_barrier |= task.barrier;
        ++(task.completed == task.count ? helper_full
                                        : task.completed ? helper_partial : helper_serial);
        // Stages the helper left (an image needing work that records commands).
        for (u32 i = task.completed; i < task.count; ++i) {
            auto& stage = task.stages[i];
            u32 write_index = stage.write_index;
            BindTextures(*stage.info, stage.prepared, stage.binding, write_index, needs_barrier);
        }
    }

    if (uses_dma) {
        buffer_cache.SynchronizeDmaBuffers();
        fault_process_pending = true;
    }
    cs_sharps_info = nullptr;
    section(3);

    return true;
}

void Rasterizer::BindVertexBuffers(const GraphicsPipeline* pipeline, const PreparedDraw* prepared) {
    ResolveVertexBuffers(pipeline, prepared);
    EmitVertexBuffers();
}

void Rasterizer::EmitVertexBuffers() {
    // bbport: only the used entries go into the recording chunk (the static vectors hold 32 of
    // each: ~3 KiB copied per draw).
    auto& v = vertex_binds;
    const bool dynamic_input = instance.IsVertexInputDynamicState();
    const u32 num_buffers = v.num_buffers;
    scheduler.ReserveRecordData(
        v.bindings.size() * sizeof(v.bindings[0]) + v.attributes.size() * sizeof(v.attributes[0]) +
        num_buffers * (sizeof(vk::Buffer) + 3 * sizeof(vk::DeviceSize)) + 128);
    if (dynamic_input) {
        scheduler.Record([bindings = scheduler.RecordData(std::span<const vk::VertexInputBindingDescription2EXT>{v.bindings.data(), v.bindings.size()}),
                          attributes = scheduler.RecordData(std::span<const vk::VertexInputAttributeDescription2EXT>{
                              v.attributes.data(), v.attributes.size()})](
                             vk::CommandBuffer cmdbuf) {
            cmdbuf.setVertexInputEXT(bindings, attributes);
        });
    }
    if (num_buffers == 0) {
        return;
    }
    const auto buffers = scheduler.RecordData(std::span<const vk::Buffer>{v.host_buffers.data(), num_buffers});
    const auto offsets = scheduler.RecordData(std::span<const vk::DeviceSize>{v.host_offsets.data(), num_buffers});
    if (dynamic_input) {
        scheduler.Record([num_buffers, buffers, offsets](vk::CommandBuffer cmdbuf) {
            cmdbuf.bindVertexBuffers(0, num_buffers, buffers.data(), offsets.data());
        });
        return;
    }
    const auto sizes = scheduler.RecordData(std::span<const vk::DeviceSize>{v.host_sizes.data(), num_buffers});
    const auto strides = scheduler.RecordData(std::span<const vk::DeviceSize>{v.host_strides.data(), num_buffers});
    scheduler.Record([num_buffers, buffers, offsets, sizes, strides](vk::CommandBuffer cmdbuf) {
        cmdbuf.bindVertexBuffers2(0, num_buffers, buffers.data(), offsets.data(), sizes.data(),
                                  strides.data());
    });
}

void Rasterizer::ResolveVertexBuffers(const GraphicsPipeline* pipeline,
                                      const PreparedDraw* prepared) {
    const auto& regs = Regs();
    auto& v = vertex_binds;
    v.num_buffers = 0;
    v.host_buffers.clear();
    v.host_offsets.clear();
    v.host_sizes.clear();
    v.host_strides.clear();
    auto& attributes = v.attributes;
    auto& bindings = v.bindings;
    attributes.clear();
    bindings.clear();
    VertexInputs<vk::VertexInputBindingDivisorDescriptionEXT> divisors;
    VertexInputs<AmdGpu::Buffer> guest_buffers;
    // Inputs a draw-preparation worker read from the same registers and (verified) user data.
    const auto& fetch = pipeline->GetFetchShader();
    const PreparedVertexInputs* ready =
        prepared && prepared->vertex.valid && instance.IsVertexInputDynamicState() && fetch &&
                fetch->attributes.size() == prepared->vertex.count && !FrameCapture::Active() &&
                !BbToggle::Disabled(BbToggle::PreparedResources)
            ? &prepared->vertex
            : nullptr;
    if (ready) {
        attributes.assign(ready->attributes, ready->attributes + ready->count);
        bindings.assign(ready->bindings, ready->bindings + ready->count);
        guest_buffers.assign(ready->buffers, ready->buffers + ready->count);
    } else {
        pipeline->GetVertexInputs(attributes, bindings, divisors, guest_buffers,
                                  regs.vgt_instance_step_rate_0, regs.vgt_instance_step_rate_1);
    }

    if (bindings.empty()) {
        // If there are no bindings, there is nothing further to do.
        return;
    }
    if (StaleCheckEnabled()) {
        for (const auto& vb : guest_buffers) {
            CheckStaleRead(vb.base_address, vb.GetSize(),
                           u32(pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash));
        }
    }
    if (motion_draw && !guest_buffers.empty()) {
        // Include every stream: identical position buffers can be paired with different
        // skinning/instance data. Index topology and base offsets are matched separately.
        motion_geometry = ready ? ready->buffers_hash
                                : XXH3_64bits(guest_buffers.data(),
                                              guest_buffers.size() * sizeof(AmdGpu::Buffer));
    }
    // Object motion research: vertex streams of G-buffer draws.
    if (FrameCapture::Active() && gbuffer_draw) {
        for (const auto& vb : guest_buffers) {
            char note[128];
            std::snprintf(note, sizeof(note), "\n  gb vb at %#llx size %u stride %u",
                          (unsigned long long)vb.base_address, u32(vb.GetSize()),
                          u32(vb.GetStride()));
            FrameCapture::Note(note);
        }
    }

    struct BufferRange {
        VAddr base_address;
        VAddr end_address;
        const VideoCore::Buffer* buffer;
        u64 offset;

        [[nodiscard]] size_t GetSize() const {
            return end_address - base_address;
        }
    };

    // Build list of ranges covering the requested buffers
    VertexInputs<BufferRange> ranges{};
    VertexInputs<BufferRange> ranges_merged{};
    if (ready) {
        for (u32 i = 0; i < ready->num_ranges; ++i) {
            ranges_merged.emplace_back(ready->ranges[i].base, ready->ranges[i].end);
        }
    } else {
        for (const auto& buffer : guest_buffers) {
            if (buffer.base_address != 0 && buffer.GetSize() > 0) {
                ranges.emplace_back(buffer.base_address, buffer.base_address + buffer.GetSize());
            }
        }
    }

    // Merge connecting ranges together
    if (!ranges.empty()) {
        std::ranges::sort(ranges, [](const BufferRange& lhv, const BufferRange& rhv) {
            return lhv.base_address < rhv.base_address;
        });
        ranges_merged.emplace_back(ranges[0]);
        for (auto range : ranges) {
            auto& prev_range = ranges_merged.back();
            if (prev_range.end_address < range.base_address) {
                ranges_merged.emplace_back(range);
            } else {
                prev_range.end_address = std::max(prev_range.end_address, range.end_address);
            }
        }
    }

    // Map buffers for merged ranges
    static const bool force_vb_upload = ForceUploadKind('v');
    const bool force_this_draw =
        force_vb_upload || (ForceUploadVs(false) && ForceUploadVs(false) == current_vs_hash);
    for (auto& range : ranges_merged) {
        const u64 size = memory->ClampRangeSize(range.base_address, range.GetSize());
        if (force_this_draw) {
            buffer_cache.ForceUpload(range.base_address, size);
        }
        std::tie(range.buffer, range.offset) =
            buffer_cache.ObtainBuffer(range.base_address, size, false);
        needs_barrier |= runtime.IsBufferAccessed(range.buffer, range.offset, size);
    }

    // Bind vertex buffers
    auto& host_buffers = v.host_buffers;
    auto& host_offsets = v.host_offsets;
    auto& host_sizes = v.host_sizes;
    auto& host_strides = v.host_strides;
    u32 stream_with_memory = 0;
    if (DrawLog::Active()) {
        DrawLog::vertex_base = guest_buffers.empty() ? 0 : guest_buffers[0].base_address;
        DrawLog::vertex_stride = guest_buffers.empty() ? 0 : guest_buffers[0].GetStride();
        for (u32 i = 0; i < guest_buffers.size(); ++i) {
            DrawLog::Buffer('F', i, guest_buffers[i].base_address, guest_buffers[i].GetSize(),
                            guest_buffers[i].GetStride(), false);
        }
    }
    for (const auto& buffer : guest_buffers) {
        if (buffer.base_address != 0 && buffer.GetSize() > 0) {
            const auto host_buffer_info =
                ready ? ranges_merged.begin() + ready->range_index[stream_with_memory++]
                      : std::ranges::find_if(ranges_merged, [&](const BufferRange& range) {
                            return buffer.base_address >= range.base_address &&
                                   buffer.base_address < range.end_address;
                        });
            ASSERT(host_buffer_info != ranges_merged.cend());
            host_buffers.emplace_back(host_buffer_info->buffer->Handle());
            host_offsets.push_back(host_buffer_info->offset + buffer.base_address -
                                   host_buffer_info->base_address);
        } else {
            host_buffers.emplace_back(VK_NULL_HANDLE);
            host_offsets.push_back(0);
        }
        host_sizes.push_back(buffer.GetSize());
        host_strides.push_back(LiverpoolToVK::VertexInputStride(buffer));
    }

    v.num_buffers = static_cast<u32>(guest_buffers.size());
}

void Rasterizer::BindIndexBuffer(u32 index_offset) {
    ResolveIndexBuffer(index_offset);
    EmitIndexBuffer();
}

void Rasterizer::EmitIndexBuffer() {
    scheduler.Record([handle = index_bind.handle, offset = index_bind.offset,
                      type = index_bind.type](vk::CommandBuffer cmdbuf) {
        cmdbuf.bindIndexBuffer(handle, offset, type);
    });
}

void Rasterizer::ResolveIndexBuffer(u32 index_offset) {
    const auto& regs = Regs();

    // Figure out index type and size.
    const bool is_index16 = regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16;
    const vk::IndexType index_type = is_index16 ? vk::IndexType::eUint16 : vk::IndexType::eUint32;
    const u32 index_size = is_index16 ? sizeof(u16) : sizeof(u32);
    const VAddr index_address =
        regs.index_base_address.Address<VAddr>() + index_offset * index_size;

    // Bind index buffer.
    const u32 index_buffer_size = regs.num_indices * index_size;
    DrawLog::Buffer('I', 0, index_address, index_buffer_size, index_size, false);
    DrawLog::index_base = index_address;
    DrawLog::index_size = index_size;
    DrawLog::index_count = regs.num_indices;
    static const bool force_ib_upload = ForceUploadKind('i');
    if (force_ib_upload || (ForceUploadVs(true) && ForceUploadVs(true) == current_vs_hash)) {
        buffer_cache.ForceUpload(index_address, index_buffer_size);
    }
    const auto [buffer, offset] =
        buffer_cache.ObtainBuffer(index_address, index_buffer_size, false);
    needs_barrier |= runtime.IsBufferAccessed(buffer, offset, index_buffer_size);
    index_bind = {buffer->Handle(), offset, index_type};
}

void Rasterizer::ResetBindings(bool is_compute) {
    for (auto& image_id : bound_images) {
        texture_cache.GetImage(image_id).binding = {};
    }
    for (const auto [buffer, offset, size, is_written] : bound_buffers) {
        const auto dst_stage = is_compute ? vk::PipelineStageFlagBits2::eComputeShader
                                          : vk::PipelineStageFlagBits2::eAllGraphics;
        const auto write_flag =
            is_written ? vk::AccessFlagBits2::eShaderWrite : vk::AccessFlagBits2::eNone;
        runtime.AccessBuffer(buffer, offset, size, dst_stage,
                             vk::AccessFlagBits2::eShaderRead | write_flag);
    }
    bound_images.clear();
    bound_buffers.clear();
    num_checkpoint_buffers = 0;
    needs_barrier = false;
}

bool Rasterizer::IsComputeMetaClear(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Most of the time when a metadata is updated with a shader it gets cleared. It means
    // we can skip the whole dispatch and update the tracked state instead. Also, it is not
    // intended to be consumed and in such rare cases (e.g. HTile introspection, CRAA) we
    // will need its full emulation anyways.
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);

    // bbport: each V# read once (BB_META_ONE_PASS=0: twice, as before): the reads decide in
    // the first loop, the writes are only looked at when no read is metadata.
    static const bool one_pass = [] {
        const char* env = std::getenv("BB_META_ONE_PASS");
        return !(env && env[0] == '0');
    }();
    if (one_pass) {
        boost::container::static_vector<VAddr, Shader::NUM_BUFFERS> written;
        for (u32 i = 0; i < info.buffers.size(); ++i) {
            const auto& desc = info.buffers[i];
            if (desc.IsSpecial()) {
                continue;
            }
            const VAddr address = ComputeSharp(info, i).base_address;
            if (!desc.is_written) {
                if (texture_cache.IsMeta(address)) {
                    return false;
                }
            } else if (!info.has_bitwise_xor) {
                written.push_back(address);
            }
        }
        for (const VAddr address : written) {
            if (texture_cache.ClearMeta(address)) {
                LOG_TRACE(Render_Vulkan, "Metadata update skipped");
                return true;
            }
        }
        return false;
    }

    // Assume if a shader reads metadata, it is a copy shader.
    for (const auto& desc : info.buffers) {
        const VAddr address = desc.GetSharp(info).base_address;
        if (!desc.IsSpecial() && !desc.is_written && texture_cache.IsMeta(address)) {
            return false;
        }
    }

    // Metadata surfaces are tiled and thus need address calculation to be written properly.
    // If a shader wants to encode HTILE, for example, from a depth image it will have to compute
    // proper tile address from dispatch invocation id. This address calculation contains an xor
    // operation so use it as a heuristic for metadata writes that are probably not clears.
    if (!info.has_bitwise_xor) {
        // Assume if a shader writes metadata without address calculation, it is a clear shader.
        for (const auto& desc : info.buffers) {
            const VAddr address = desc.GetSharp(info).base_address;
            if (!desc.IsSpecial() && desc.is_written && texture_cache.ClearMeta(address)) {
                // Assume all slices were updates
                LOG_TRACE(Render_Vulkan, "Metadata update skipped");
                return true;
            }
        }
    }
    return false;
}

bool Rasterizer::IsComputeImageCopy(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Ensure shader only has 2 bound buffers
    const auto& cs_pgm = CsRegs();
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);
    if (cs_pgm.num_thread_x.full != 64 || info.buffers.size() != 2 || !info.images.empty()) {
        return false;
    }

    // Those 2 buffers must both be formatted. One must be source and another destination.
    const auto& desc0 = info.buffers[0];
    const auto& desc1 = info.buffers[1];
    if (!desc0.is_formatted || !desc1.is_formatted || desc0.is_written == desc1.is_written) {
        return false;
    }

    // Buffers must have the same size and each thread of the dispatch must copy 1 dword of data
    const AmdGpu::Buffer buf0 = ComputeSharp(info, 0);
    const AmdGpu::Buffer buf1 = ComputeSharp(info, 1);
    if (buf0.GetSize() != buf1.GetSize() || cs_pgm.dim_x != (buf0.GetSize() / 256)) {
        return false;
    }

    // Find images the buffer alias
    const auto image0_id = texture_cache.FindImageFromRange(buf0.base_address, buf0.GetSize());
    if (!image0_id) {
        return false;
    }
    const auto image1_id =
        texture_cache.FindImageFromRange(buf1.base_address, buf1.GetSize(), false);
    if (!image1_id) {
        return false;
    }

    // Image copy must be valid
    VideoCore::Image& image0 = texture_cache.GetImage(image0_id);
    VideoCore::Image& image1 = texture_cache.GetImage(image1_id);
    if (image0.info.guest_size != image1.info.guest_size ||
        image0.info.pitch != image1.info.pitch || image0.info.guest_size != buf0.GetSize() ||
        image0.info.num_bits != image1.info.num_bits) {
        return false;
    }

    // Perform image copy
    VideoCore::Image& src_image = desc0.is_written ? image1 : image0;
    VideoCore::Image& dst_image = desc0.is_written ? image0 : image1;
    runtime.CopyColorAndDepth(&src_image, &dst_image);
    return true;
}

bool Rasterizer::IsComputeImageClear(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Ensure shader only has 2 bound buffers
    const auto& cs_pgm = CsRegs();
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);
    if (cs_pgm.num_thread_x.full != 64 || info.buffers.size() != 2 || !info.images.empty()) {
        return false;
    }

    // From those 2 buffers, first must hold the clear vector and second the image being cleared
    const auto& desc0 = info.buffers[0];
    const auto& desc1 = info.buffers[1];
    if (desc0.is_formatted || !desc1.is_formatted || desc0.is_written || !desc1.is_written) {
        return false;
    }

    // First buffer must have size of vec4 and second the size of a single layer
    const AmdGpu::Buffer buf0 = ComputeSharp(info, 0);
    const AmdGpu::Buffer buf1 = ComputeSharp(info, 1);
    const u32 buf1_bpp = AmdGpu::NumBitsPerBlock(buf1.GetDataFmt());
    if (buf0.GetSize() != 16 || (cs_pgm.dim_x * 128ULL * (buf1_bpp / 8)) != buf1.GetSize()) {
        return false;
    }

    // Find image the buffer alias
    const auto image1_id =
        texture_cache.FindImageFromRange(buf1.base_address, buf1.GetSize(), false);
    if (!image1_id) {
        return false;
    }

    // Image clear must be valid, and the buffer's component count must match the image's
    // (shadPS4 #5598: a fill writing one value is not a 4-value clear colour).
    VideoCore::Image& image1 = texture_cache.GetImage(image1_id);
    if (image1.info.guest_size != buf1.GetSize() || image1.info.num_bits != buf1_bpp ||
        image1.info.props.is_depth ||
        AmdGpu::NumComponents(buf1.GetDataFmt()) != vk::componentCount(image1.info.pixel_format)) {
        return false;
    }

    // Perform image clear
    const float* values = reinterpret_cast<float*>(buf0.base_address);
    const vk::ClearValue clear = {
        .color = {.float32 = std::array<float, 4>{values[0], values[1], values[2], values[3]}},
    };
    const VideoCore::SubresourceRange range = {
        .base =
            {
                .level = 0,
                .layer = 0,
            },
        .extent = image1.info.resources,
    };
    runtime.ClearImage(&image1, range, clear);
    return true;
}

namespace {
/// bbport diagnosis: BB_WATCH_GPU_WRITE=<address>: GPU writes into the 4 KiB from there are printed.
VAddr WatchedGpuWrite() {
    static const VAddr value = [] {
        const char* env = std::getenv("BB_WATCH_GPU_WRITE");
        return env ? VAddr(std::strtoull(env, nullptr, 16)) : VAddr{0};
    }();
    return value;
}
} // namespace

// Off by default (review 2026-11-01): InvalidateMemoryFromGPU(lo, hi - lo) only marks images that start at the
// span's lowest address, so a cached image at another view's base address stayed stale (the per-view calls it
// replaced each matched their own base). BB_SPAN_INVALIDATE=1: the span-wide call (experiment).
static bool TypedNullImages() {
    static const bool on = [] {
        const char* env = std::getenv("BB_TYPED_NULL_IMAGES");
        return !(env && env[0] == '0');
    }();
    return on;
}

static bool SpanInvalidate() {
    static const bool on = [] {
        const char* env = std::getenv("BB_SPAN_INVALIDATE");
        return env && env[0] == '1';
    }();
    return on;
}

// perf11 MEASUREMENT ONLY (BB_BIND_MEMO_CEILING=1, UNSAFE, off): the ceiling of a binding memo. A stage
// whose buffers are all read-only plain buffers (no ring copies, no special buffers) and whose V#s equal those of
// its last binding in the same command buffer (tick) and stream buffer lap replays that binding's results: the
// descriptor infos, push offsets and barrier ranges, with the barrier check redone. NOT checked: CPU writes to the
// buffers since (no upload) - wrong data possible. Counts hits/misses every 5 s.
namespace {
struct BindMemoEntry {
    u64 key = 0;
    u64 tick = ~u64{0};
    u64 lap = 0;
    const Shader::Info* stage = nullptr;
    u32 count = 0;
    struct Item {
        vk::Buffer handle;
        u64 offset;
        u64 range;
        u32 adjust;
        const VideoCore::Buffer* buffer; ///< null: not tracked
        u64 track_offset;
        u64 track_size;
    };
    std::array<Item, 16> items;
};
std::array<BindMemoEntry, 1024> g_bind_memo;
u64 g_bind_memo_hits = 0, g_bind_memo_misses = 0, g_bind_memo_ineligible = 0;
bool BindMemoCeiling() {
    static const bool on = [] {
        const char* env = std::getenv("BB_BIND_MEMO_CEILING");
        return env && env[0] == '1';
    }();
    return on;
}
} // namespace

/// bbport: draws and dispatches that read a movie picture (the decoder's NV12 output) since the
/// last frame was prepared: the frame shows a movie (TakeSceneFrame keeps it 16:9).
std::atomic<u32> g_frame_movie_reads{0};

/// bbport: while movie pictures are live (decoded in the last 300 ms), whether this stage reads
/// one as a texture or a buffer. The first read by each shader is logged.
static void NoteMovieReads(const Shader::Info& stage, const PreparedStage* prepared, bool images) {
    bool reads = false;
    const char* kind = "texture";
    if (images) {
        for (u32 i = 0; i < stage.images.size() && !reads; ++i) {
            const auto t =
                prepared ? prepared->image_sharps[i] : stage.images[i].GetSharp(stage);
            reads = !stage.images[i].is_written &&
                    Libraries::VideoOut::ReadsMoviePicture(t.Address(), 1);
        }
    } else {
        kind = "buffer";
        for (u32 i = 0; i < stage.buffers.size() && !reads; ++i) {
            const auto& desc = stage.buffers[i];
            if (desc.IsSpecial() || desc.is_written) {
                continue;
            }
            const auto v = prepared ? prepared->buffer_sharps[i] : desc.GetSharp(stage);
            reads = v.base_address && Libraries::VideoOut::ReadsMoviePicture(
                                          v.base_address, std::max<u64>(v.GetSize(), 1));
        }
    }
    if (!reads) {
        return;
    }
    g_frame_movie_reads.fetch_add(1, std::memory_order_relaxed);
    if (runtime_ultrawide_fill) {
        static std::mutex mutex;
        static std::vector<u32> seen;
        std::scoped_lock lock{mutex};
        if (std::find(seen.begin(), seen.end(), u32(stage.pgm_hash)) == seen.end() &&
            seen.size() < 32) {
            seen.push_back(u32(stage.pgm_hash));
            std::printf("Ultrawide: movie picture read by shader %08x (stage %u, %s)\n",
                        u32(stage.pgm_hash), u32(stage.sw_stage), kind);
        }
    }
}

void Rasterizer::BindBuffers(const Shader::Info& stage, const PreparedStage* prepared,
                             Shader::Backend::Bindings& binding,
                             Shader::PushData& push_data, u32& write_index) {
    if (Libraries::VideoOut::g_movie_pictures_live.load(std::memory_order_relaxed)) {
        NoteMovieReads(stage, prepared, false);
    }
    const u64 alignment = instance.StorageMinAlignment();
    BindMemoEntry* memo_entry = nullptr;
    u64 memo_key = 0;
    if (BindMemoCeiling() && DrawPipe::OnStageB()) {
        static auto window = std::chrono::steady_clock::now();
        if (const auto now = std::chrono::steady_clock::now(); now - window >= std::chrono::seconds(5)) {
            std::printf("Bind memo ceiling (5 s): hits %llu, misses %llu, ineligible %llu\n",
                        (unsigned long long)g_bind_memo_hits, (unsigned long long)g_bind_memo_misses,
                        (unsigned long long)g_bind_memo_ineligible);
            g_bind_memo_hits = g_bind_memo_misses = g_bind_memo_ineligible = 0;
            window = now;
        }
        bool eligible = !stage.buffers.empty() && stage.buffers.size() <= 16 && !FrameCapture::Active() && !gbuffer_draw &&
                        !DrawLog::Active();
        u64 key = stage.pgm_hash * 0x9E3779B97F4A7C15ull ^ reinterpret_cast<u64>(&stage);
        for (u32 i = 0; eligible && i < stage.buffers.size(); ++i) {
            const auto& desc = stage.buffers[i];
            // Ring copies and the flat user data buffer are made again on a hit (cheap); other special buffers
            // and written buffers leave the stage to the full path.
            if (num_ring_stages && FindRingBinding(stage, i)) {
                continue;
            }
            if (desc.IsSpecial() && desc.buffer_type == Shader::BufferType::Flatbuf) {
                continue;
            }
            if (desc.IsSpecial() || desc.is_written) {
                eligible = false;
                break;
            }
            const AmdGpu::Buffer v = prepared ? prepared->buffer_sharps[i] : desc.GetSharp(stage);
            u64 words[2];
            std::memcpy(words, &v, sizeof(words));
            key = (key ^ words[0]) * 0x100000001B3ull;
            key = (key ^ words[1]) * 0x100000001B3ull;
        }
        if (!eligible) {
            ++g_bind_memo_ineligible;
        } else {
            memo_key = key | 1;
            auto& e = g_bind_memo[(memo_key >> 7) % g_bind_memo.size()];
            const u64 tick = scheduler.CurrentTick();
            const u64 lap = buffer_cache.GetStreamBuffer().Laps();
            if (e.key == memo_key && e.stage == &stage && e.tick == tick && e.lap == lap &&
                e.count == stage.buffers.size()) {
                ++g_bind_memo_hits;
                for (u32 i = 0; i < e.count; ++i) {
                    const auto& item = e.items[i];
                    const auto& desc = stage.buffers[i];
                    if (const RingBinding* ring = num_ring_stages ? FindRingBinding(stage, i) : nullptr) {
                        if (!desc.IsSpecial()) {
                            push_data.AddOffset(binding.buffer, 0);
                        }
                        buffer_infos.emplace_back(constant_ring->Handle(), ring->offset, ring->size);
                    } else if (desc.IsSpecial()) {
                        auto& vk_buffer = buffer_cache.GetStreamBuffer();
                        const u32 ubo_size = stage.FlatUserData().size() * sizeof(u32);
                        const u64 offset = vk_buffer.Copy(stage.FlatUserData().data(), ubo_size, alignment);
                        buffer_infos.emplace_back(vk_buffer.Handle(), offset, ubo_size);
                    } else {
                        push_data.AddOffset(binding.buffer, item.adjust);
                        buffer_infos.emplace_back(item.handle, item.offset, item.range);
                    }
                    if (item.buffer) {
                        bound_buffers.emplace_back(item.buffer, item.track_offset, item.track_size, false);
                        needs_barrier |= runtime.IsBufferAccessed(item.buffer, item.track_offset, item.track_size,
                                                                  false);
                    }
                    auto& set_write = set_writes[write_index++];
                    set_write.dstSet = VK_NULL_HANDLE;
                    set_write.dstBinding = binding.unified++;
                    set_write.dstArrayElement = 0;
                    set_write.descriptorCount = 1;
                    set_write.descriptorType = vk::DescriptorType::eStorageBuffer;
                    set_write.pBufferInfo = &buffer_infos.back();
                    ++binding.buffer;
                }
                return;
            }
            ++g_bind_memo_misses;
            memo_entry = &e;
            e.key = 0; // filled at the end
        }
    }
    const size_t memo_infos_before = buffer_infos.size();
    const size_t memo_bound_before = bound_buffers.size();
    const u32 memo_first_buffer = binding.buffer;
    // bbport diagnosis: BB_TRACE_BUFFERS=<hash> prints the V# of every buffer binding of that
    // shader and the first bytes of guest memory behind it (first 6 draws).
    static const u64 trace_hash = [] {
        const char* env = std::getenv("BB_TRACE_BUFFERS");
        return env ? std::strtoull(env, nullptr, 16) : 0ull;
    }();
    if (trace_hash && u32(stage.pgm_hash) == u32(trace_hash)) {
        static std::atomic<u32> traced{0};
        if (traced.fetch_add(1, std::memory_order_relaxed) < 6) {
            for (u32 i = 0; i < stage.buffers.size(); ++i) {
                if (stage.buffers[i].IsSpecial()) {
                    continue;
                }
                const auto v = prepared ? prepared->buffer_sharps[i] : stage.buffers[i].GetSharp(stage);
                std::printf("Trace %08x buffer %u: at 0x%llx stride %u records %u dfmt %u nfmt %u "
                            "written %d:", u32(stage.pgm_hash), i,
                            static_cast<unsigned long long>(v.base_address), u32(v.GetStride()),
                            u32(v.num_records), u32(v.GetDataFmt()), u32(v.GetNumberFmt()),
                            int(stage.buffers[i].is_written));
                if (v.base_address && memory->IsValidGpuMapping(v.base_address, 64)) {
                    const auto* words = reinterpret_cast<const u32*>(v.base_address);
                    for (u32 w = 0; w < 15; ++w) {
                        std::printf(" %08x", words[w]);
                    }
                }
                std::printf("\n");
            }
            const auto ud = stage.UserData();
            std::printf("Trace %08x user data:", u32(stage.pgm_hash));
            for (u32 w = 0; w < ud.size() && w < 16; ++w) {
                std::printf(" %08x", ud[w]);
            }
            std::printf("\n");
            std::fflush(stdout);
        }
    }
    // bbport: read-only buffers of one stage that lie close together in guest memory are streamed
    // as one span: one copy, one stream reservation and one barrier range instead of one each.
    // U3's skinning (cs 8f067540, ~1,550 dispatches a frame, ~80% of all) reads five inputs that
    // lie back to back; binding was ~30% of the draw recording thread. BB_COALESCE_STREAMS=0: off.
    struct {
        VAddr lo = 0, hi = 0;
        const VideoCore::Buffer* buffer = nullptr;
        u64 offset = 0;
        bool tracked = false;
    } span;
    // Each V# read once (the pre-passes below and the binding loop).
    std::array<AmdGpu::Buffer, 32> sharps;
    u32 sharps_read = 0;
    const auto sharp_of = [&](u32 i) -> AmdGpu::Buffer {
        if (prepared) {
            return prepared->buffer_sharps[i];
        }
        if (&stage == cs_sharps_info && i < cs_sharps.size()) {
            return cs_sharps[i];
        }
        if (i >= sharps.size()) {
            return stage.buffers[i].GetSharp(stage);
        }
        if (!(sharps_read >> i & 1)) {
            sharps[i] = stage.buffers[i].GetSharp(stage);
            sharps_read |= 1u << i;
        }
        return sharps[i];
    };
    static const bool coalesce = [] {
        const char* env = std::getenv("BB_COALESCE_STREAMS");
        return !(env && env[0] == '0');
    }();
    const bool timed = DispatchStatsOn() && stage.sw_stage == Shader::SwStage::Compute;
    u64 last = timed ? __rdtsc() : 0;
    const auto section = [&](u32 s) {
        if (timed) {
            const u64 now = __rdtsc();
            g_dispatch_buffers[s].fetch_add(now - last, std::memory_order_relaxed);
            last = now;
        }
    };
    if (coalesce) {
        // The candidates by address; the largest group of neighbours (gaps up to 4 KiB, 64 KiB
        // at most) becomes the span. Others (a small constant block elsewhere) bind as before.
        std::array<std::pair<VAddr, VAddr>, 16> ranges;
        u32 count = 0;
        for (u32 i = 0; i < stage.buffers.size() && count < ranges.size(); ++i) {
            const auto& desc = stage.buffers[i];
            if (desc.IsSpecial() || desc.is_written ||
                (num_ring_stages && FindRingBinding(stage, i))) {
                continue;
            }
            const auto vsharp = sharp_of(i);
            const u64 size = vsharp.GetSize();
            if (vsharp.base_address == 0 || size == 0 ||
                size > VideoCore::BufferCache::STREAM_THRESHOLD) {
                continue;
            }
            ranges[count++] = {vsharp.base_address, vsharp.base_address + size};
        }
        std::sort(ranges.begin(), ranges.begin() + count);
        VAddr best_lo = 0, best_hi = 0;
        u32 best = 0;
        for (u32 i = 0; i < count;) {
            VAddr lo = ranges[i].first, hi = ranges[i].second;
            u32 j = i + 1;
            while (j < count && ranges[j].first <= hi + 4_KB &&
                   std::max(hi, ranges[j].second) - lo <= 64_KB) {
                hi = std::max(hi, ranges[j].second);
                ++j;
            }
            if (j - i > best) {
                best = j - i;
                best_lo = lo;
                best_hi = hi;
            }
            i = j;
        }
        if (best >= 2 && memory->IsValidGpuMapping(best_lo, best_hi - best_lo) &&
            memory->ClampRangeSize(best_lo, best_hi - best_lo) == best_hi - best_lo &&
            !buffer_cache.IsRegionGpuModified(best_lo, best_hi - best_lo)) {
            const auto [buffer, offset] =
                buffer_cache.ObtainBuffer(best_lo, u32(best_hi - best_lo), false, false, 64_KB);
            span = {best_lo, best_hi, buffer, offset, false};
        }
    }
    // Written views that overlap (U3's skinning writes interleaved vertices through three views
    // 12 and 20 bytes apart) are obtained once, as their union: one sync and one GPU-modified
    // mark instead of one per view. Each view keeps its own barrier range (tight writes).
    struct WrittenSpan {
        VAddr lo, hi;
        const VideoCore::Buffer* buffer;
        u64 offset;
    };
    section(0);
    std::array<WrittenSpan, 4> written_spans;
    u32 num_written_spans = 0;
    if (coalesce) {
        std::array<std::pair<VAddr, VAddr>, 16> ranges;
        u32 count = 0;
        for (u32 i = 0; i < stage.buffers.size() && count < ranges.size(); ++i) {
            const auto& desc = stage.buffers[i];
            if (desc.IsSpecial() || !desc.is_written) {
                continue;
            }
            const auto vsharp = sharp_of(i);
            if (vsharp.base_address == 0 || vsharp.GetSize() == 0) {
                continue;
            }
            const u64 size = memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize());
            if (size == 0) {
                continue;
            }
            ranges[count++] = {vsharp.base_address, vsharp.base_address + size};
        }
        std::sort(ranges.begin(), ranges.begin() + count);
        for (u32 i = 0; i < count && num_written_spans < written_spans.size();) {
            VAddr lo = ranges[i].first, hi = ranges[i].second;
            u32 j = i + 1;
            while (j < count && ranges[j].first < hi) {
                hi = std::max(hi, ranges[j].second);
                ++j;
            }
            if (j - i >= 2 && hi - lo <= 0xFFFFFFFFull) {
                const u64 t_ob = timed ? __rdtsc() : 0;
                const auto [buffer, offset] = buffer_cache.ObtainBuffer(lo, u32(hi - lo), true);
                if (timed) {
                    g_wspan_parts[0].fetch_add(__rdtsc() - t_ob, std::memory_order_relaxed);
                }
                written_spans[num_written_spans++] = {lo, hi, buffer, offset};
                // bbport experiment (BB_SPAN_INVALIDATE=1, off by default): the views of a span
                // make cached images stale once, as their union. Known gap: only images at the
                // span's lowest address are marked; the default invalidates per view.
                if (SpanInvalidate()) {
                    const u64 t_inv = StageBStats() ? __rdtsc() : 0;
                    const u64 t_iv = timed ? __rdtsc() : 0;
                    texture_cache.InvalidateMemoryFromGPU(lo, hi - lo);
                    if (timed) {
                        g_wspan_parts[1].fetch_add(__rdtsc() - t_iv, std::memory_order_relaxed);
                    }
                    if (t_inv) {
                        g_bind_cycles[2].fetch_add(__rdtsc() - t_inv, std::memory_order_relaxed);
                    }
                }
            }
            i = j;
        }
    }
    section(1);
    struct LoopTimer {
        decltype(section)& done;
        ~LoopTimer() { done(2); }
    } loop_timer{section};
    for (u32 buffer_index = 0; buffer_index < stage.buffers.size(); ++buffer_index) {
        const auto& desc = stage.buffers[buffer_index];
        const RingBinding* ring = num_ring_stages ? FindRingBinding(stage, buffer_index) : nullptr;
        if (ring) {
            // Copied by the GPU command thread into the constant ring (read-only).
            static const bool ring_check = std::getenv("BB_RING_CHECK") != nullptr;
            if (ring_check && !desc.IsSpecial() && memory->IsValidGpuMapping(ring->address, 0)) {
                const u8* copied = nullptr;
                if (u8* shadow = RingCheckShadow()) {
                    copied = shadow + ring->offset;
                } else {
                    // Streaming loads: plain reads of the write-combined ring ran at 1 fps.
                    static thread_local std::vector<__m128i> stream_bytes;
                    const u32 blocks = (ring->size + 15) / 16;
                    stream_bytes.resize(blocks);
                    StreamLoad(stream_bytes.data(),
                               reinterpret_cast<__m128i*>(constant_ring->Data(ring->offset)), blocks);
                    copied = reinterpret_cast<const u8*>(stream_bytes.data());
                }
                // Read through the backing view: pages protected for GPU tracking would fault
                // into a read-back for every binding (1 fps).
                static thread_local std::vector<u8> now_bytes;
                now_bytes.resize(ring->size);
                const u8* now = now_bytes.data();
                if (runtime_memory_read_backing(ring->address, now_bytes.data(), ring->size) &&
                    std::memcmp(copied, now, ring->size) != 0) {
                    u32 first = 0, count = 0;
                    for (u32 b = 0; b < ring->size; b += 4) {
                        if (std::memcmp(copied + b, now + b, 4) != 0) {
                            first = count++ ? first : b;
                        }
                    }
                    u32 was = 0, is = 0;
                    std::memcpy(&was, copied + first, 4);
                    std::memcpy(&is, now + first, 4);
                    static std::atomic<u32> reports{0};
                    if (reports.fetch_add(1) < 4000) {
                        std::printf("Ring check: shader %08x buffer %u at %#llx size %u: %u words "
                                    "changed since the copy (first at +%u: %08x -> %08x, %g -> %g)\n",
                                    u32(stage.pgm_hash), buffer_index,
                                    static_cast<unsigned long long>(ring->address), ring->size,
                                    count, first, was, is, std::bit_cast<float>(was),
                                    std::bit_cast<float>(is));
                    }
                }
            }
            if (!desc.IsSpecial()) {
                if (ring->size == 864 && gbuffer_draw &&
                    memory->IsValidGpuMapping(ring->address, 0)) {
                    camera_motion->OnConstants(reinterpret_cast<const float*>(ring->address));
                }
                push_data.AddOffset(binding.buffer, 0);
            }
            buffer_infos.emplace_back(constant_ring->Handle(), ring->offset, ring->size);
        } else if (desc.IsSpecial()) {
            if (desc.buffer_type == Shader::BufferType::GdsBuffer) {
                const auto* gds_buf = buffer_cache.GetGdsBuffer();
                buffer_infos.emplace_back(gds_buf->Handle(), 0, gds_buf->SizeBytes());
                needs_barrier |= runtime.IsBufferAccessed(gds_buf, 0, gds_buf->SizeBytes());
            } else if (desc.buffer_type == Shader::BufferType::Flatbuf) {
                auto& vk_buffer = buffer_cache.GetStreamBuffer();
                const u32 ubo_size = stage.FlatUserData().size() * sizeof(u32);
                if (FrameCapture::Active()) {
                    FrameCapture::Buffer(stage.pgm_hash, binding.buffer, 0,
                                         stage.FlatUserData().data(), ubo_size);
                }
                const u64 offset =
                    vk_buffer.Copy(stage.FlatUserData().data(), ubo_size, alignment);
                buffer_infos.emplace_back(vk_buffer.Handle(), offset, ubo_size);
            } else if (desc.buffer_type == Shader::BufferType::ClipPlanes) {
                // Permutations compiled without enabled planes never read the buffer, so the
                // declared binding is satisfied with a null descriptor instead of a copy.
                if (Regs().clipper_control.user_clip_plane_enable == 0) {
                    buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
                } else {
                    auto& vk_buffer = buffer_cache.GetStreamBuffer();
                    std::array<float, AmdGpu::NUM_CLIP_PLANES * 4> planes{};
                    for (u32 i = 0; i < AmdGpu::NUM_CLIP_PLANES; ++i) {
                        const auto& plane = Regs().clip_user_data[i];
                        planes[i * 4 + 0] = std::bit_cast<float>(plane.data_x);
                        planes[i * 4 + 1] = std::bit_cast<float>(plane.data_y);
                        planes[i * 4 + 2] = std::bit_cast<float>(plane.data_z);
                        planes[i * 4 + 3] = std::bit_cast<float>(plane.data_w);
                    }
                    const u32 ubo_size = static_cast<u32>(sizeof(planes));
                    const u64 offset = vk_buffer.Copy(planes.data(), ubo_size, alignment);
                    buffer_infos.emplace_back(vk_buffer.Handle(), offset, ubo_size);
                }
            } else if (desc.buffer_type == Shader::BufferType::BdaPagetable) {
                const auto* bda_buffer = buffer_cache.GetBdaPageTableBuffer();
                buffer_infos.emplace_back(bda_buffer->Handle(), 0, bda_buffer->SizeBytes());
            } else if (desc.buffer_type == Shader::BufferType::FaultBuffer) {
                const auto* fault_buffer = buffer_cache.GetFaultBuffer();
                buffer_infos.emplace_back(fault_buffer->Handle(), 0, fault_buffer->SizeBytes());
            } else if (desc.buffer_type == Shader::BufferType::SharedMemory) {
                auto& lds_buffer = buffer_cache.GetStreamBuffer();
                const auto& cs_program = CsRegs();
                const auto lds_size = cs_program.SharedMemSize() * cs_program.NumWorkgroups();
                const auto [data, offset] = lds_buffer.Map(lds_size, alignment);
                std::memset(data, 0, lds_size);
                lds_buffer.Commit();
                buffer_infos.emplace_back(lds_buffer.Handle(), offset, lds_size);
            } else {
                UNREACHABLE_MSG("Unexpected buffer type {}", u32(desc.buffer_type));
            }
        } else {
            const auto vsharp = sharp_of(buffer_index);
            if (vsharp.GetSize() == 864 && gbuffer_draw &&
                memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                camera_motion->OnConstants(reinterpret_cast<const float*>(vsharp.base_address));
            }
            // Object motion research: the vertex shader buffers of G-buffer draws.
            if (FrameCapture::Active() && gbuffer_draw && stage.sw_stage == Shader::SwStage::Vertex &&
                vsharp.base_address != 0 && memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                const auto* f = reinterpret_cast<const float*>(vsharp.base_address);
                char note[192];
                std::snprintf(note, sizeof(note),
                              "\n  gb vs %08x slot %u at %#llx size %u stride %u: %g %g %g %g",
                              u32(stage.pgm_hash), binding.buffer,
                              (unsigned long long)vsharp.base_address, u32(vsharp.GetSize()),
                              u32(vsharp.GetStride()), f[0], f[1], f[2], f[3]);
                FrameCapture::Note(note);
            }
            if (DrawLog::Active()) {
                const char kind = stage.sw_stage == Shader::SwStage::Vertex     ? 'V'
                                  : stage.sw_stage == Shader::SwStage::Fragment ? 'P'
                                  : stage.sw_stage == Shader::SwStage::Compute  ? 'C'
                                                                                : 'O';
                DrawLog::Buffer(kind, binding.buffer, vsharp.base_address, vsharp.GetSize(),
                                vsharp.GetStride(), desc.is_written);
                if (DrawLog::LogValues(stage.pgm_hash) && vsharp.base_address &&
                    vsharp.GetSize() <= 1_KB &&
                    memory->IsValidGpuMapping(vsharp.base_address, vsharp.GetSize())) {
                    const char name[3] = {kind, char('0' + binding.buffer % 10), 0};
                    DrawLog::Values(name, reinterpret_cast<const u32*>(vsharp.base_address),
                                    std::min<size_t>(vsharp.GetSize() / 4, 64));
                }
            }
            if (FrameCapture::Active() && vsharp.base_address != 0 && vsharp.GetSize() != 0 &&
                memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                FrameCapture::Buffer(stage.pgm_hash, binding.buffer, vsharp.base_address,
                                     reinterpret_cast<const void*>(vsharp.base_address),
                                     memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize()));
            }
            if (vsharp.base_address == 0 || vsharp.GetSize() == 0) {
                buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
            } else {
                const u64 size = memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize());
                if (size != vsharp.GetSize()) {
                    LOG_ERROR(Render, "Clamped size from {} to {} for stage {:#x}",
                              vsharp.GetSize(), size, stage.pgm_hash);
                }
                static const bool force_upload = ForceUploadKind('b');
                const bool force_vs =
                    ForceUploadVs(false) && ForceUploadVs(false) == u32(stage.pgm_hash);
                if (((force_upload && ForceUploadFilter(stage.sw_stage, size)) || force_vs) &&
                    !desc.is_written) {
                    buffer_cache.ForceUpload(vsharp.base_address, size);
                }
                const bool in_span = span.buffer && !desc.is_written &&
                                     vsharp.base_address >= span.lo &&
                                     vsharp.base_address + size <= span.hi;
                const WrittenSpan* in_written = nullptr;
                for (u32 w = 0; desc.is_written && w < num_written_spans; ++w) {
                    if (vsharp.base_address >= written_spans[w].lo &&
                        vsharp.base_address + size <= written_spans[w].hi) {
                        in_written = &written_spans[w];
                    }
                }
                const u64 t_obtain = StageBStats() ? __rdtsc() : 0;
                const auto [buffer, offset] =
                    in_span ? std::pair<const VideoCore::Buffer*, u64>{span.buffer,
                                                            span.offset +
                                                                (vsharp.base_address - span.lo)}
                    : in_written
                        ? std::pair<const VideoCore::Buffer*, u64>{in_written->buffer,
                                                                   in_written->offset +
                                                                       (vsharp.base_address -
                                                                        in_written->lo)}
                            : buffer_cache.ObtainBuffer(vsharp.base_address, size,
                                                        desc.is_written, desc.is_formatted);
                if (t_obtain) {
                    g_bind_cycles[desc.is_written ? 1 : 0].fetch_add(__rdtsc() - t_obtain,
                                                                    std::memory_order_relaxed);
                }
                // bbport diagnosis: BB_GPU_WRITE_WATCH=<hex address>: the shaders whose written
                // bindings cover its 64 KiB (U2 reads GPU results there every frame).
                if (desc.is_written) {
                    static const VAddr watch = [] {
                        const char* env = std::getenv("BB_GPU_WRITE_WATCH");
                        return env ? static_cast<VAddr>(std::strtoull(env, nullptr, 16)) : VAddr{0};
                    }();
                    static std::atomic<u32> shader_prints{0};
                    if (watch && vsharp.base_address < watch + 0x10000 &&
                        watch < vsharp.base_address + size &&
                        shader_prints.fetch_add(1, std::memory_order_relaxed) < 40) {
                        std::printf("GPU write watch: %s shader %016llx writes %#llx+%#llx "
                                    "(binding %u, stride %u)\n",
                                    stage.sw_stage == Shader::SwStage::Compute ? "compute" : "graphics",
                                    static_cast<unsigned long long>(stage.pgm_hash),
                                    static_cast<unsigned long long>(vsharp.base_address),
                                    static_cast<unsigned long long>(size), buffer_index,
                                    vsharp.GetStride());
                    }
                }
                if (!desc.is_written && stage.sw_stage == Shader::SwStage::Vertex) {
                    SubmitCheckRead(vsharp.base_address, size);
                }
                if (!desc.is_written && DeformCheck::Wanted(stage.pgm_hash, vsharp.base_address)) {
                    DeformCheck::Record(runtime, scheduler, vsharp.base_address, size,
                                        vsharp.GetStride(), stage.pgm_hash, buffer, offset);
                }
                if (PoolCheck::frames_left.load(std::memory_order_relaxed) > 0 &&
                    !desc.is_written && stage.sw_stage == Shader::SwStage::Vertex &&
                    size > 16_KB && size <= 4_MB) {
                    PoolCheck::Record(runtime, scheduler, buffer_cache, vsharp.base_address, size,
                                      buffer, offset);
                }
                const u64 offset_aligned = Common::AlignDown(offset, alignment);
                const u64 adjust = offset - offset_aligned;
                if (adjust % 4 != 0) {
                    LOG_WARNING(Render_Vulkan, "Buffer binding in shader {:#x} isn't dword aligned",
                                stage.pgm_hash);
                }
                push_data.AddOffset(binding.buffer, adjust);
                buffer_infos.emplace_back(buffer->Handle(), offset_aligned, size + adjust);
                // bbport: what typed writes can reach (BB_TIGHT_WRITES=0: the whole range).
                // Through a strided view a typed store writes one element per record, so the
                // last record ends `stride - element` before the nominal end. U3's skinning
                // (cs 8f067540, ~108k single-group dispatches/s) writes interleaved vertices
                // through two views 12 bytes apart: the second view's nominal end overlapped
                // the next object's first vertex, and ~86% of those dispatches waited for the
                // GPU to drain behind a barrier for bytes nobody writes.
                const u64 tracked_size = [&]() -> u64 {
                    static const bool tight = [] {
                        const char* env = std::getenv("BB_TIGHT_WRITES");
                        return !(env && env[0] == '0');
                    }();
                    const u32 stride = vsharp.GetStride();
                    const u32 records = u32(vsharp.num_records);
                    if (!tight || !desc.is_written || !desc.is_formatted || stride == 0 ||
                        records == 0) {
                        return size;
                    }
                    const u32 element = AmdGpu::NumBitsPerBlock(vsharp.GetDataFmt()) / 8;
                    if (element == 0 || element > stride) {
                        return size;
                    }
                    return std::min<u64>(size, u64(stride) * (records - 1) + element);
                }();
                // A coalesced span is tracked once, as a whole.
                // bbport: read-only data in the stream buffer was written by the host into a
                // region the GPU does not write while it is in use (laps and ticks guard reuse):
                // no barrier can be needed for it. BB_STREAM_NO_TRACK=0: tracked as before.
                static const bool stream_no_track = [] {
                    const char* env = std::getenv("BB_STREAM_NO_TRACK");
                    return !(env && env[0] == '0');
                }();
                const bool track = (!in_span || !span.tracked) &&
                                   !(stream_no_track && !desc.is_written &&
                                     buffer == &buffer_cache.GetStreamBuffer());
                const u64 track_offset = in_span ? span.offset : offset;
                const u64 track_size = in_span ? span.hi - span.lo : tracked_size;
                span.tracked |= in_span;
                if (GuestSync::GuestBarriers()) {
                    if (desc.is_written) {
                        runtime.NoteGuestWrite();
                    }
                } else if (track) {
                    bound_buffers.emplace_back(buffer, track_offset, track_size, desc.is_written);
                }
                if (g_gpu_checkpoints && num_checkpoint_buffers < std::size(checkpoint_buffers)) {
                    checkpoint_buffers[num_checkpoint_buffers++] = {
                        vsharp.base_address, static_cast<u32>(size), desc.is_written};
                }
                if (desc.is_written) {
                    VideoCore::StencilClearLog::NoteWrite(
                        VideoCore::StencilClearLog::Path::ShaderWrite, vsharp.base_address, size,
                        stage.pgm_hash);
                }
                if (desc.is_written && !(in_written && SpanInvalidate())) {
                    // Raw storage-buffer writes can also make an aliased cached image stale.
                    const u64 t_inv = StageBStats() ? __rdtsc() : 0;
                    texture_cache.InvalidateMemoryFromGPU(vsharp.base_address, size);
                    if (t_inv) {
                        g_bind_cycles[2].fetch_add(__rdtsc() - t_inv, std::memory_order_relaxed);
                    }
                }
                if (track && !GuestSync::GuestBarriers()) {
                    const u64 t_find = StageBStats() ? __rdtsc() : 0;
                    needs_barrier |= runtime.IsBufferAccessed(buffer, track_offset, track_size,
                                                              desc.is_written);
                    if (t_find) {
                        g_bind_cycles[3].fetch_add(__rdtsc() - t_find, std::memory_order_relaxed);
                    }
                }
                if (const VAddr watch = WatchedGpuWrite();
                    watch && desc.is_written && vsharp.base_address < watch + 0x1000 &&
                    watch < vsharp.base_address + size) {
                    static std::atomic<u32> reported{0};
                    if (reported.fetch_add(1, std::memory_order_relaxed) < 20) {
                        std::printf("Watch: shader %016llx (stage %u) writes buffer 0x%llx+0x%llx\n",
                                    static_cast<unsigned long long>(stage.pgm_hash),
                                    u32(stage.sw_stage), static_cast<unsigned long long>(vsharp.base_address),
                                    static_cast<unsigned long long>(size));
                    }
                }
            }
        }

        auto& set_write = set_writes[write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified++;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = 1;
        set_write.descriptorType = vk::DescriptorType::eStorageBuffer;
        set_write.pBufferInfo = &buffer_infos.back();
        ++binding.buffer;
    }
    // BB_BIND_MEMO_CEILING: this binding's results for the next identical one. Barrier ranges are matched to the
    // buffers by order (one bound_buffers entry per tracked buffer; a coalesced span is tracked by its first view).
    if (memo_entry && buffer_infos.size() - memo_infos_before == stage.buffers.size()) {
        auto& e = *memo_entry;
        const size_t tracked = bound_buffers.size() - memo_bound_before;
        size_t next_bound = memo_bound_before;
        bool ok = true;
        for (u32 i = 0; i < stage.buffers.size(); ++i) {
            const auto& info = buffer_infos[memo_infos_before + i];
            auto& item = e.items[i];
            item.handle = info.buffer;
            item.offset = info.offset;
            item.range = info.range;
            item.adjust = push_data.buf_offsets[memo_first_buffer + i];
            item.buffer = nullptr;
            if (next_bound < bound_buffers.size() && bound_buffers[next_bound].buffer->Handle() == info.buffer) {
                item.buffer = bound_buffers[next_bound].buffer;
                item.track_offset = bound_buffers[next_bound].offset;
                item.track_size = bound_buffers[next_bound].size;
                ++next_bound;
            }
        }
        ok = next_bound - memo_bound_before == tracked;
        if (ok) {
            e.key = memo_key;
            e.stage = &stage;
            e.tick = scheduler.CurrentTick();
            e.lap = buffer_cache.GetStreamBuffer().Laps();
            e.count = u32(stage.buffers.size());
        }
    }
    if (BindMemoStats() && DrawPipe::OnStageB() && !stage.buffers.empty()) {
        u64 key = stage.pgm_hash * 0x9E3779B97F4A7C15ull;
        bool cpu_written = false;
        for (u32 i = 0; i < stage.buffers.size(); ++i) {
            const auto& desc = stage.buffers[i];
            if (desc.IsSpecial()) {
                key = (key ^ (0x100 + i)) * 0x100000001B3ull;
                continue;
            }
            const auto v = sharp_of(i);
            u64 words[2];
            std::memcpy(words, &v, sizeof(words));
            key = (key ^ words[0]) * 0x100000001B3ull;
            key = (key ^ words[1] ^ (u64(desc.is_written) << 63)) * 0x100000001B3ull;
            if (!cpu_written && !desc.is_written && v.base_address && v.GetSize() &&
                !(num_ring_stages && FindRingBinding(stage, i))) {
                cpu_written = buffer_cache.IsRegionCpuModified(v.base_address, v.GetSize());
            }
        }
        key |= 1;
        auto& slot = g_bind_memo_keys[(key >> 7) % g_bind_memo_keys.size()];
        const u32 kind = slot == key ? (cpu_written ? 1 : 0) : 2;
        slot = key;
        g_bind_memo_counts[kind].fetch_add(1, std::memory_order_relaxed);
    }
}

Rasterizer::ImageDescCacheEntry& Rasterizer::CachedImageDescEntry(const AmdGpu::Image& sharp,
                                                                   const Shader::ImageResource& res,
                                                                   u64 hash) {
    std::array<u64, 4> key;
    std::memcpy(key.data(), &sharp, sizeof(key));
    const u32 flags = u32(res.is_written) | u32(res.is_depth) << 1 | u32(res.is_array) << 2;
    // Two-way set associative: a frame binds a few thousand distinct T#s.
    auto* set = &image_desc_cache[(hash % (image_desc_cache.size() / 2)) * 2];
    const auto matches = [&](const ImageDescCacheEntry& e) {
        return e.flags == flags && e.sharp == key;
    };
    const bool disabled = BbToggle::Disabled(BbToggle::ImageDescCache);
    ImageDescCacheEntry* slot = nullptr;
    if (!disabled && matches(set[0])) {
        slot = &set[0];
    } else if (!disabled && matches(set[1])) {
        slot = &set[1];
    } else {
        // Replace the least recently used way that no binding of this call points at.
        slot = set[0].last_use <= set[1].last_use ? &set[0] : &set[1];
        if (slot->pinned == bind_epoch) {
            slot = slot == &set[0] ? &set[1] : &set[0];
        }
        if (slot->pinned == bind_epoch) {
            slot = &image_desc_overflow.emplace_back();
        }
    }
    slot->last_use = ++desc_use_counter;
    auto& entry = *slot;
    if (entry.flags != flags || entry.sharp != key ||
        BbToggle::Disabled(BbToggle::ImageDescCache)) {
        entry.desc = VideoCore::TextureCache::ImageDesc{sharp, res};
        entry.sharp = key;
        entry.flags = flags;
        entry.found_generation = ~0ULL;
        entry.view_memo = {};
        entry.plausible = ImageInPlausibleMemory(entry.desc.info);
    } else if (!entry.plausible) {
        // The memory may have been mapped since.
        entry.plausible = ImageInPlausibleMemory(entry.desc.info);
    }
    return entry;
}

// bbport: an image larger than any texture a PS4 game can hold, or starting in unmapped
// memory, comes from a garbage T#. Creating it tracked and uploaded gigabytes of unmapped
// memory and crashed (U3 chapter 2, leaving the museum: a 2.7 GB image at 0x117802c000).
// fix/review-vram (issue #42, U2, RTX 3060 Ti): such T#s at 1280x720 claimed 1054 and 2050 MiB,
// the size of 1200 and 2333 layers of an 8-bit image: a garbage layer (depth) field. One just under
// the 1 GiB limit was then created and the allocation failed (an assertion). Also rejected: an image
// whose last layer (or depth slice) of mip 0 starts outside mapped memory (a real array lies in its
// mapping), and one past the device's image limits (layers, extent), which no driver can create.
bool Rasterizer::ImageInPlausibleMemory(const VideoCore::ImageInfo& info) {
    static constexpr u64 MaxImageBytes = 1_GB;
    // Mip 0's slices in 64 bits (a lower bound: tiling only pads): where its last one starts.
    const u64 slices = u64(std::max(info.size.depth, 1u)) * std::max(u32(info.resources.layers), 1u);
    const u64 slice_bytes = u64(info.pitch) * info.size.height * info.num_bits / 8 *
                            std::max(info.num_samples, 1u) / (info.props.is_block ? 16 : 1);
    const u64 last_slice = (slices - 1) * slice_bytes;
    const bool is_3d = info.type == AmdGpu::ImageType::Color3D;
    const u32 max_extent = is_3d ? instance.GetMaxImageDimension3D() : instance.GetMaxImageDimension2D();
    const char* why = "not in GPU memory";
    if (u32(info.resources.layers) > instance.GetMaxImageArrayLayers() ||
        info.size.width > max_extent || info.size.height > max_extent ||
        (is_3d && info.size.depth > max_extent)) {
        why = "past the GPU's image limits";
    } else if (info.guest_size <= MaxImageBytes && last_slice < MaxImageBytes &&
               // The page of its first byte (4 KiB from the start could run past the end of a
               // mapping that holds a small image).
               IsMapped(Common::AlignDown(info.guest_address, 4_KB), 4_KB) &&
               (last_slice < 4_KB ||
                IsMapped(Common::AlignDown(info.guest_address + last_slice, 4_KB), 4_KB))) {
        return true;
    }
    static std::atomic<u32> reported{0};
    if (reported.fetch_add(1, std::memory_order_relaxed) < 8) {
        std::printf("Textures: rejected an image at %#llx of %llu MiB (%ux%ux%u, %u layers, %u levels, "
                    "%s): %s\n",
                    static_cast<unsigned long long>(info.guest_address),
                    static_cast<unsigned long long>(info.guest_size >> 20), info.size.width,
                    info.size.height, info.size.depth, u32(info.resources.layers),
                    u32(info.resources.levels), vk::to_string(info.pixel_format).c_str(), why);
    }
    return false;
}

void Rasterizer::BindTextures(const Shader::Info& stage, const PreparedStage* prepared,
                              Shader::Backend::Bindings& binding, u32& write_index,
                              bool& barrier, bool on_helper) {
    const u32 first_image_idx = image_infos.size();
    if (Libraries::VideoOut::g_movie_pictures_live.load(std::memory_order_relaxed)) {
        NoteMovieReads(stage, prepared, true);
    }
    // bbport diagnosis: BB_TRACE_SHADER=<hash> prints the T# of every texture binding of that
    // shader (first 8 draws).
    static const u64 trace_hash = [] {
        const char* env = std::getenv("BB_TRACE_SHADER");
        return env ? std::strtoull(env, nullptr, 16) : 0ull;
    }();
    if (trace_hash && u32(stage.pgm_hash) == u32(trace_hash)) {
        // The frame with the draw is dumped too (BB_FRAME_DUMP_TRIGGER, at most every 300 ms).
        static auto last_dump = std::chrono::steady_clock::time_point{};
        static std::atomic<u32> dumps{0};
        if (const char* trigger = std::getenv("BB_FRAME_DUMP_TRIGGER");
            trigger && std::chrono::steady_clock::now() - last_dump > std::chrono::milliseconds(300) &&
            dumps.fetch_add(1, std::memory_order_relaxed) < 12) {
            last_dump = std::chrono::steady_clock::now();
            if (FILE* f = std::fopen(trigger, "wb")) {
                std::fclose(f);
            }
        }
        static std::atomic<u32> traced{0};
        if (traced.fetch_add(1, std::memory_order_relaxed) < 8) {
            for (u32 i = 0; i < stage.images.size(); ++i) {
                const auto t = prepared ? prepared->image_sharps[i] : stage.images[i].GetSharp(stage);
                std::printf("Trace %08x image %u: at 0x%llx %ux%u data %u num %u dst_sel %u%u%u%u "
                            "levels %u-%u type %u written %d\n",
                            u32(stage.pgm_hash), i, static_cast<unsigned long long>(t.Address()),
                            u32(t.width + 1), u32(t.height + 1), u32(t.data_format),
                            u32(t.num_format), u32(t.dst_sel_x), u32(t.dst_sel_y), u32(t.dst_sel_z),
                            u32(t.dst_sel_w), u32(t.base_level), u32(t.last_level), u32(t.type),
                            int(stage.images[i].is_written));
            }
            // The constant blocks behind the user data pointer (SGPR0-1): its words, and the
            // first 16 floats of the blocks its pointer pairs 2/3, 4/5 and 6/7 lead to.
            const auto ud = stage.UserData();
            if (ud.size() >= 2) {
                const VAddr p = VAddr(ud[0]) | VAddr(ud[1]) << 32;
                if (memory->IsValidGpuMapping(p, 32)) {
                    const auto* pw = reinterpret_cast<const u32*>(p);
                    std::printf("Trace %08x user data pointer 0x%llx:", u32(stage.pgm_hash),
                                static_cast<unsigned long long>(p));
                    for (u32 w = 0; w < 8; ++w) {
                        std::printf(" %08x", pw[w]);
                    }
                    std::printf("\n");
                    for (u32 pair = 2; pair < 8; pair += 2) {
                        const VAddr q = VAddr(pw[pair]) | VAddr(pw[pair + 1]) << 32;
                        if (!memory->IsValidGpuMapping(q, 64)) {
                            continue;
                        }
                        const auto* qf = reinterpret_cast<const float*>(q);
                        std::printf("Trace %08x block %u/%u at 0x%llx (gpu modified %d):",
                                    u32(stage.pgm_hash), pair, pair + 1,
                                    static_cast<unsigned long long>(q),
                                    int(buffer_cache.IsRegionGpuModified(q, 64)));
                        for (u32 w = 0; w < 16; ++w) {
                            std::printf(" %g", qf[w]);
                        }
                        std::printf("\n");
                    }
                }
            }
            for (u32 i = 0; i < stage.samplers.size(); ++i) {
                const auto s = stage.samplers[i].GetSharp(stage);
                std::printf("Trace %08x sampler %u: raw %016llx %016llx lod bias %.2f min %.2f max "
                            "%.2f mip filter %u min/mag %u/%u aniso %u perf_mip %u\n",
                            u32(stage.pgm_hash), i, static_cast<unsigned long long>(s.raw0),
                            static_cast<unsigned long long>(s.raw1), s.LodBias(), s.MinLod(),
                            s.MaxLod(), u32(s.mip_filter.Value()), u32(s.xy_min_filter.Value()),
                            u32(s.xy_mag_filter.Value()), u32(s.max_aniso.Value()),
                            u32(s.perf_mip.Value()));
            }
            std::fflush(stdout);
        }
    }
    // BB_ICON_COLLECT=1: the HUD and prompt pictures, drawn straight into a display buffer.
    const bool collect_icons =
        !on_helper && stage.sw_stage != Shader::SwStage::Compute && DrawsToDisplayForIcons();
    TextureSet* set_slot = nullptr;
    if (!on_helper && !collect_icons &&
        BindTexturesFromSet(stage, prepared, first_image_idx, barrier, set_slot)) {
        // Descriptor writes: one per image (no mip arrays in a memoized set).
        for (u32 i = 0; i < stage.images.size(); ++i) {
            auto& set_write = set_writes[write_index++];
            set_write.dstSet = VK_NULL_HANDLE;
            set_write.dstBinding = binding.unified++;
            set_write.dstArrayElement = 0;
            set_write.descriptorCount = 1;
            set_write.descriptorType = vk::DescriptorType::eSampledImage;
            set_write.pImageInfo = &image_infos[first_image_idx + i];
        }
        BindSamplers(stage, prepared, binding, write_index);
        return;
    }
    image_bindings.clear();
    image_binding_entries.clear();
    image_desc_overflow.clear();
    image_desc_storage.clear();
    ++bind_epoch;
    // To emulate storing to explicit mip levels, build a descriptor array with each mip level.
    boost::container::small_vector<u32, 8> image_descriptor_array_sizes;
    // TextureSetMemo: what this call resolves, to remember when the set qualifies.
    std::array<TextureSetEntry, TextureSet::MaxImages> resolved{};
    bool set_ok = set_slot != nullptr;
    // bbport (gow3_pc 1974453, sourama / Bradley7900 SpartanPort 03781589e0): the generation the first binding
    // resolved under. A later binding's FindImage may (un)register images, which can change an earlier binding's
    // answer; stamped with the generation after that, the set kept replaying the earlier answer. The set is now
    // recorded only when the generation did not move while it was resolved. BB_TEXSET_STAMP=0: as before.
    static const bool stamp_first = [] {
        const char* env = std::getenv("BB_TEXSET_STAMP");
        return !(env && env[0] == '0');
    }();
    const u64 set_generation = texture_cache.RegistryGeneration();
    // SampleSceneProxies: bindings that may read a reduced scene proxy instead of the native
    // image (normalized sampling only; see Shader::ImageResource::needs_native).
    boost::container::small_vector<bool, 16> binding_proxy_ok;
    // fix/mip-evict: bindings that may sample a low image (top mip levels dropped under memory
    // pressure): normalized sampling only (Shader::ImageResource::needs_native), not written.
    boost::container::small_vector<bool, 16> binding_low_ok;
    const bool sample_proxies = !BbToggle::Disabled(BbToggle::SampleSceneProxies) &&
                                !on_helper && scene_targets->Reduced();

    for (u32 image_index = 0; image_index < stage.images.size(); ++image_index) {
        const auto& image_desc = stage.images[image_index];
        const auto tsharp =
            prepared ? prepared->image_sharps[image_index] : image_desc.GetSharp(stage);
        // bbport: a hash lookup per texture per draw for a diagnostic only.
        static const bool warn_meta = std::getenv("BB_WARN_META_TEXTURE") != nullptr;
        if (warn_meta && texture_cache.IsMeta(tsharp.Address())) {
            LOG_WARNING(Render_Vulkan, "Unexpected metadata read by a shader (texture)");
        }

        // A null descriptor for this slot, of the binding's own type (storage for a written image)
        // and with the pipeline layout's descriptor count (NumBindings of the same T#: a
        // DynamicIndex mip array). A sampled count-1 null was invalid Vulkan there and shifted
        // every later binding of the stage (from BilalReloaded's port 0.8.0;
        // BB_TYPED_NULL_IMAGES=0: as before).
        // Levels reversed (base above last; a zeroed address with stale level fields): 1, not the
        // ~4e9 the unsigned difference gives (that looped until out of memory; code review A5). The
        // layout of a null slot is not kept per pipeline, so a null T# whose levels differ from the
        // one the pipeline was built with still writes its own count (as NumBindings did there).
        const u32 layout_count =
            image_desc.mip_fallback_mode == Shader::MipStorageFallbackMode::DynamicIndex &&
                    tsharp.last_level >= tsharp.base_level
                ? static_cast<u32>(tsharp.last_level - tsharp.base_level + 1)
                : 1u;
        const auto bind_null = [&] {
            auto& null_desc = image_desc_storage.emplace_back();
            const u32 count = TypedNullImages() ? layout_count : 1u;
            if (TypedNullImages() && image_desc.is_written) {
                null_desc.type = VideoCore::TextureCache::BindingType::Storage;
            }
            for (u32 i = 0; i < count; ++i) {
                image_bindings.emplace_back(VideoCore::ImageId{}, &null_desc);
                image_binding_entries.push_back(nullptr);
                binding_proxy_ok.push_back(false);
                binding_low_ok.push_back(false);
            }
            image_descriptor_array_sizes.push_back(count);
        };

        const auto data_fmt = tsharp.GetDataFmt();
        const auto num_fmt = tsharp.GetNumberFmt();
        if (tsharp.Address() == 0 || data_fmt == AmdGpu::DataFormat::FormatInvalid) {
            bind_null();
            continue;
        }

        if (!memory->IsValidGpuMapping(tsharp.Address(), 0) ||
            !IsKnownFormat(data_fmt, num_fmt) || !IsKnownTileMode(tsharp.GetTileMode())) {
            LOG_WARNING(Render_Vulkan,
                        "Rejecting invalid T# address={:#x}, pitch={}, width={}, "
                        "data_format={}, num_format={}",
                        tsharp.Address(), tsharp.pitch, tsharp.width, static_cast<u32>(data_fmt),
                        static_cast<u32>(num_fmt));
            bind_null();
            continue;
        }

        const Shader::MipStorageFallbackMode mip_fallback_mode = image_desc.mip_fallback_mode;
        // Same as image_desc.NumBindings(stage), without fetching the T# again. Levels reversed (a
        // broken T#): 1, not the ~4e9 the unsigned difference gives (BilalReloaded's port 0.8.3, via
        // El Dorado 778cc70c; like layout_count above).
        const u32 num_bindings =
            mip_fallback_mode == Shader::MipStorageFallbackMode::DynamicIndex
                ? Shader::ImageResource::MipBindingCount(tsharp)
                : 1u;
        const bool low_ok = !image_desc.needs_native && !image_desc.is_written &&
                            mip_fallback_mode == Shader::MipStorageFallbackMode::None;
        const bool proxy_candidate = sample_proxies && num_bindings == 1 &&
                                     !image_desc.needs_native && !image_desc.is_written &&
                                     mip_fallback_mode == Shader::MipStorageFallbackMode::None;

        auto& desc_entry =
            prepared ? CachedImageDescEntry(tsharp, image_desc, prepared->image_hashes[image_index])
                     : CachedImageDescEntry(tsharp, image_desc);
        if (!desc_entry.plausible) {
            bind_null();
            set_ok = false;
            continue;
        }
        // BB_SCENE_DEBUG: proxied scene targets this binding reads at the native size, and why.
        const auto debug_native = [&](const VideoCore::Image& image) {
            if (!scene_debug_frame || proxy_candidate || !image.scene_proxy) return;
            std::printf("Scene native read: %s %016llx %s %ux%u needs_native %d written %d "
                        "bindings %u mip_fallback %d\n",
                        stage.sw_stage == Shader::SwStage::Compute ? "cs" : "gfx",
                        (unsigned long long)stage.pgm_hash,
                        vk::to_string(image.info.pixel_format).c_str(), image.info.size.width,
                        image.info.size.height, int(image_desc.needs_native),
                        int(image_desc.is_written), num_bindings, int(mip_fallback_mode));
        };
        for (auto i = 0; i < num_bindings; i++) {
            // bbport: a plain binding (no mip override) of the same T# resolves to the same image
            // while no image was registered or unregistered.
            if (mip_fallback_mode == Shader::MipStorageFallbackMode::None &&
                desc_entry.found_generation == texture_cache.RegistryGeneration() &&
                !BbToggle::Disabled(BbToggle::TextureBindingMemo)) {
                desc_entry.pinned = bind_epoch;
                auto& [image_id, _] =
                    image_bindings.emplace_back(desc_entry.found_id, &desc_entry.found_desc);
                image_binding_entries.push_back(&desc_entry);
                binding_proxy_ok.push_back(proxy_candidate);
                binding_low_ok.push_back(low_ok);
                texture_cache.MarkFound(image_id);
                auto* image = &texture_cache.GetImage(image_id);
                if (auto depth_image_id = texture_cache.GetAssociatedDepth(
                        *image, desc_entry.found_desc.view_info.format)) {
                    image_id = depth_image_id;
                    image = &texture_cache.GetImage(image_id);
                }
                debug_native(*image);
                if (image->binding.is_bound) {
                    image->binding.force_general |= image_desc.is_written;
                }
                image->binding.is_bound = 1u;
                continue;
            }
            auto& desc = image_desc_storage.emplace_back(desc_entry.desc);
            auto& [image_id, _] = image_bindings.emplace_back(VideoCore::ImageId{}, &desc);
            image_binding_entries.push_back(nullptr);
            binding_proxy_ok.push_back(proxy_candidate);
            binding_low_ok.push_back(low_ok);

            if (mip_fallback_mode == Shader::MipStorageFallbackMode::ConstantIndex) {
                ASSERT(num_bindings == 1);
                desc.view_info.range.base.level += image_desc.constant_mip_index;
                desc.view_info.range.extent.levels = 1;
            } else if (mip_fallback_mode == Shader::MipStorageFallbackMode::DynamicIndex) {
                desc.view_info.range.base.level += i;
                desc.view_info.range.extent.levels = 1;
            }

            const u64 generation = texture_cache.RegistryGeneration();
            image_id = texture_cache.FindImage(desc);
            if (mip_fallback_mode == Shader::MipStorageFallbackMode::None &&
                generation == texture_cache.RegistryGeneration() &&
                desc_entry.pinned != bind_epoch) {
                desc_entry.found_generation = generation;
                desc_entry.found_id = image_id;
                desc_entry.found_desc = desc;
                desc_entry.view_memo = {};
            }
            auto* image = &texture_cache.GetImage(image_id);
            if (auto depth_image_id =
                    texture_cache.GetAssociatedDepth(*image, desc.view_info.format)) {
                // If this image has an associated depth image, it's a stencil attachment.
                // Redirect the access to the actual depth-stencil buffer.
                image_id = depth_image_id;
                image = &texture_cache.GetImage(image_id);
            }
            debug_native(*image);
            if (image->binding.is_bound) {
                // The image is already bound. In case if it is about to be used as storage we
                // need to force general layout on it.
                image->binding.force_general |= image_desc.is_written;
            }
            image->binding.is_bound = 1u;
        }

        image_descriptor_array_sizes.push_back(num_bindings);
    }

    // Second pass to re-bind images that were updated after binding
    for (u32 binding_index = 0; binding_index < image_bindings.size(); ++binding_index) {
        auto& [image_id, desc_ptr] = image_bindings[binding_index];
        auto* memo_entry = image_binding_entries[binding_index];
        const auto& desc = *desc_ptr;
        bool is_storage = desc.type == VideoCore::TextureCache::BindingType::Storage;
        if (!image_id) {
            image_infos.emplace_back(VK_NULL_HANDLE, VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
        } else {
            if (auto& old_image = texture_cache.GetImage(image_id);
                old_image.binding.needs_rebind) {
                old_image.binding = {};
                auto& rebind_desc = image_desc_storage.emplace_back(desc);
                desc_ptr = &rebind_desc;
                image_id = texture_cache.FindImage(rebind_desc);
                memo_entry = nullptr;
                set_ok = false;
            }

            bound_images.emplace_back(image_id);

            // fix/mip-evict: texel loads, size queries and the like need all the levels.
            // (Not on the binding helper: TexturesBindableOnHelper leaves those draws to this thread.)
            if (!binding_low_ok[binding_index] && !on_helper) {
                texture_cache.EnsureFullMips(image_id);
            }
            auto& image = texture_cache.GetImage(image_id);
            auto& image_view = texture_cache.FindTexture(
                image_id, desc, memo_entry ? &memo_entry->view_memo : nullptr, !on_helper);
            if (FrameCapture::Active() && !is_storage) {
                FrameCapture::DumpTexture(runtime, image);
            }
            if (collect_icons && !is_storage) {
                FrameCapture::CollectIcon(runtime, image);
            }
            const auto binding = image.binding;

            // bbport: a proxied scene image sampled with normalized coordinates reads the proxy:
            // no resample to the native size (the native image is not touched).
            if (binding_proxy_ok[binding_index] && !is_storage && !binding.force_general &&
                !binding.is_target &&
                !(upscaler->Enabled() && upscaler->RedirectsSampled(image_id))) {
                if (const auto proxy = scene_targets->SampleProxy(image, desc.view_info)) {
                    image.usage.texture = 1u;
                    image_infos.emplace_back(VK_NULL_HANDLE, proxy->view, proxy->layout);
                    if (set_ok && binding_index < resolved.size()) {
                        resolved[binding_index] = {image_id, proxy->view, image.backing,
                                                   desc.view_info.range, true};
                    }
                    ++proxy_samples;
                    continue;
                }
            }
            // The image is either bound as storage in a separate descriptor or bound as render
            // target in feedback loop. Depth images are excluded because they can't be bound as
            // storage and feedback loop doesn't make sense for them
            if ((binding.force_general || binding.is_target) && !image.info.props.is_depth) {
                if (instance.IsAttachmentFeedbackLoopLayoutSupported() && image.binding.is_target) {
                    barrier |= runtime.Transit(
                        &image, vk::ImageLayout::eAttachmentFeedbackLoopOptimalEXT,
                        vk::PipelineStageFlagBits2::eAllGraphics, vk::AccessFlagBits2::eShaderRead);
                } else {
                    barrier |= runtime.Transit(
                        &image, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eAllCommands,
                        vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
                }
            } else {
                if (is_storage) {
                    barrier |= runtime.Transit(
                        &image, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eAllCommands,
                        vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
                        desc.view_info.range);
                } else {
                    const auto new_layout = image.info.props.is_depth
                                                ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                                                : vk::ImageLayout::eShaderReadOnlyOptimal;
                    // bbport: a depth image sampled while it is this draw's depth target keeps the
                    // attachment's stages and accesses in its state: recorded as a shader read only,
                    // the render pass's depth/stencil store was lost to the next barrier, which then
                    // waited for shader reads alone (sync validation: WRITE_AFTER_WRITE on the layout
                    // transition after vkCmdEndRendering, READ_AFTER_WRITE on the next pass's depth
                    // load; U3's 1720x720 half-resolution depth at 3440x1440, every frame).
                    // BB_DEPTH_TARGET_STATE=0: as before (A/B).
                    static const bool depth_target_state = [] {
                        const char* env = std::getenv("BB_DEPTH_TARGET_STATE");
                        return !(env && env[0] == '0');
                    }();
                    const bool depth_target = depth_target_state && image.info.props.is_depth && binding.is_target;
                    const auto stage = depth_target
                                           ? vk::PipelineStageFlagBits2::eAllCommands |
                                                 vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                                 vk::PipelineStageFlagBits2::eLateFragmentTests
                                           : vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eAllCommands);
                    const auto access = depth_target
                                            ? vk::AccessFlagBits2::eShaderRead |
                                                  vk::AccessFlagBits2::eDepthStencilAttachmentRead |
                                                  vk::AccessFlagBits2::eDepthStencilAttachmentWrite
                                            : vk::AccessFlags2(vk::AccessFlagBits2::eShaderRead);
                    // FSR night: the sampled depth target's own attachment write is not this sampling's: as a
                    // write it marked the native image written, so a reduced pass refilled the stand-in it had
                    // just resolved (a resolve and a refill per pass). A native pass records its depth write in
                    // BeginRenderingFull. BB_SCENE_DEPTH_SAMPLE=0: as before.
                    static const bool sample_only = [] {
                        const char* env = std::getenv("BB_SCENE_DEPTH_SAMPLE");
                        return !(env && env[0] == '0');
                    }();
                    runtime.scene_sample_only = sample_only && depth_target;
                    barrier |= runtime.Transit(&image, new_layout, stage, access, desc.view_info.range);
                    runtime.scene_sample_only = false;
                }
            }
            image.usage.storage |= is_storage;
            image.usage.texture |= !is_storage;
            if (FrameCapture::Active()) {
                FrameCapture::Sampled(image.info, is_storage);
            }

            vk::ImageView view = *image_view.image_view;
            vk::ImageLayout layout = image.backing->state.layout;
            if (upscaler->Enabled()) {
                // bbport: the display pass reads the upscaled frame (scaled presets).
                upscaler->RedirectSampled(image_id, image_view.info, view, layout, is_storage);
            }
            image_infos.emplace_back(VK_NULL_HANDLE, view, layout);
            if (set_ok && binding_index < resolved.size()) {
                const bool exact = image.info.guest_address == desc.info.guest_address &&
                                   image.info.guest_size == desc.info.guest_size &&
                                   image.info.size == desc.info.size &&
                                   image.info.pixel_format == desc.info.pixel_format;
                resolved[binding_index] = {image_id, *image_view.image_view, image.backing,
                                           desc.view_info.range, false, exact, image.image_uid};
                set_ok = !is_storage && !binding.force_general && !binding.is_target;
            }
        }
    }
    if (set_ok && image_bindings.size() == stage.images.size() &&
        (!stamp_first || texture_cache.RegistryGeneration() == set_generation)) {
        // Remember the set: the same T#s resolve the same way while no image is (un)registered.
        set_slot->generation = stamp_first ? set_generation : texture_cache.RegistryGeneration();
        set_slot->scene_generation = scene_targets->Generation();
        set_slot->count = static_cast<u32>(stage.images.size());
        std::copy_n(resolved.begin(), set_slot->count, set_slot->entries.begin());
    } else if (set_slot) {
        set_slot->key = 0;
    }

    u32 image_info_idx = first_image_idx;
    u32 image_binding_idx = 0;
    for (u32 array_size : image_descriptor_array_sizes) {
        const auto& desc = *image_bindings[image_binding_idx].second;
        const bool is_storage = desc.type == VideoCore::TextureCache::BindingType::Storage;
        auto& set_write = set_writes[write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = array_size;
        set_write.descriptorType =
            is_storage ? vk::DescriptorType::eStorageImage : vk::DescriptorType::eSampledImage;
        set_write.pImageInfo = &image_infos[image_info_idx];

        image_info_idx += array_size;
        image_binding_idx += array_size;
        binding.unified += array_size;
    }

    BindSamplers(stage, prepared, binding, write_index);
}

// bbport (from bloodborne_pc 0.3): the PS4 build samples most scene textures with little or no
// anisotropic filtering, so floors and walls seen at a grazing angle blur with distance.
// Mipmapped linear samplers of G-buffer draws (the scene's material textures) get BB_ANISO
// (default 16; 0 = the game's) times. Not post-processing: on every draw it softened U3's picture
// (blur and downsampling passes read their mip chains on purpose).
static void ForceAnisotropy(AmdGpu::Sampler& sharp, bool is_depth, bool scene) {
    // The frame's value (BbLive: Texture filtering can change in the in-game menu; a sampler is looked up from its
    // state at every bind, so the next frame's draws get the new one).
    const int forced = BbLive::Render().anisotropy;
    if (static int noted = -1; noted != forced) {
        noted = forced;
        std::printf("Anisotropic filtering: %s\n", forced > 1 ? std::to_string(forced).append("x").c_str()
                                                              : "the game's");
    }
    if (forced <= 1 || is_depth || !scene || sharp.mip_filter == AmdGpu::MipFilter::None ||
        (sharp.xy_min_filter != AmdGpu::Filter::Bilinear &&
         sharp.xy_min_filter != AmdGpu::Filter::AnisoLinear)) {
        return;
    }
    if (AmdGpu::IsAnisoFilter(sharp.xy_min_filter) && sharp.MaxAniso() >= forced) {
        return;
    }
    const auto ratio = forced >= 16 ? AmdGpu::AnisoRatio::Sixteen
                       : forced >= 8 ? AmdGpu::AnisoRatio::Eight
                       : forced >= 4 ? AmdGpu::AnisoRatio::Four
                                     : AmdGpu::AnisoRatio::Two;
    sharp.xy_min_filter.Assign(AmdGpu::Filter::AnisoLinear);
    if (sharp.xy_mag_filter == AmdGpu::Filter::Bilinear) {
        sharp.xy_mag_filter.Assign(AmdGpu::Filter::AnisoLinear);
    }
    sharp.max_aniso.Assign(ratio);
}

// bbport: the games' SSAO (half-size compute passes, four variants) point-samples the full-size
// depth and normals at offsets that land on texel edges; on PC the occlusion beats into 32 px
// vertical bars on bright snow (Uncharted 2's convoy, the bank beside the truck). Their samplers
// filter linearly instead. BB_SSAO_LINEAR=0: the game's point sampling.
static void SmoothSsaoDepth(AmdGpu::Sampler& sharp, bool is_depth, u64 pgm_hash) {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_SSAO_LINEAR");
        return !(env && env[0] == '0');
    }();
    static constexpr u32 ssao_shaders[] = {0x3f1210b1u, 0xd0aca433u, 0xa0b87e41u, 0x12ed77bfu};
    if (!enabled || is_depth ||
        std::ranges::find(ssao_shaders, static_cast<u32>(pgm_hash)) == std::end(ssao_shaders)) {
        return;
    }
    const auto linear = [](AmdGpu::Filter f) {
        return f == AmdGpu::Filter::Point       ? AmdGpu::Filter::Bilinear
               : f == AmdGpu::Filter::AnisoPoint ? AmdGpu::Filter::AnisoLinear
                                                 : f;
    };
    sharp.xy_min_filter.Assign(linear(sharp.xy_min_filter));
    sharp.xy_mag_filter.Assign(linear(sharp.xy_mag_filter));
}

void Rasterizer::BindSamplers(const Shader::Info& stage, const PreparedStage* prepared,
                              Shader::Backend::Bindings& binding, u32& write_index) {
    for (u32 sampler_index = 0; sampler_index < stage.samplers.size(); ++sampler_index) {
        const auto& sampler = stage.samplers[sampler_index];
        auto ssharp =
            prepared ? prepared->sampler_sharps[sampler_index] : sampler.GetSharp(stage);
        ForceAnisotropy(ssharp, sampler.is_depth, aniso_draw);
        SmoothSsaoDepth(ssharp, sampler.is_depth, stage.pgm_hash);
        const auto vk_sampler = texture_cache.GetSampler(
            ssharp, Regs().ta_bc_base, sampler.is_depth, sampler.is_depth ? 0.0f : sampler_lod_bias);
        image_infos.emplace_back(vk_sampler, VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
        auto& set_write = set_writes[write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified++;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = 1;
        set_write.descriptorType = vk::DescriptorType::eSampler;
        set_write.pImageInfo = &image_infos.back();
    }
}

Rasterizer::BeginSignature Rasterizer::MakeBeginSignature(const GraphicsPipeline* pipeline) const {
    const auto& key = pipeline->GetGraphicsKey();
    const auto& regs = Regs();
    BeginSignature sig;
    const u32 num_color = std::bit_width(key.mrt_mask);
    for (u32 cb = 0; cb < num_color && cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        sig.ids[cb] = cb_descs[cb].first;
        if (cb_descs[cb].first) {
            sig.views[cb] = cb_descs[cb].second.view_info;
        }
        sig.color_samples[cb] = key.color_samples[cb];
    }
    sig.ids[AmdGpu::NUM_COLOR_BUFFERS] = db_desc.first;
    if (db_desc.first) {
        sig.views[AmdGpu::NUM_COLOR_BUFFERS] = db_desc.second.view_info;
    }
    sig.mrt_mask = key.mrt_mask;
    sig.num_samples = key.num_samples;
    sig.motion = key.motion_vectors;
    sig.scene_started = scene_started;
    sig.raster_scaling = upscaler->RasterScaling();
    sig.upscaler_state = upscaler->RedirectState();
    sig.generation = texture_cache.RegistryGeneration();
    std::memcpy(&sig.depth_control, &regs.depth_control, sizeof(u32));
    sig.depth_valid = regs.depth_buffer.DepthValid();
    sig.stencil_valid = regs.depth_buffer.StencilValid();
    return sig;
}

bool Rasterizer::BindTexturesFromSet(const Shader::Info& stage, const PreparedStage* prepared,
                                     u32 first_image_idx, bool& barrier, TextureSet*& slot) {
    const u32 count = static_cast<u32>(stage.images.size());
    if (!prepared || count == 0 || count > TextureSet::MaxImages ||
        BbToggle::Disabled(BbToggle::TextureSetMemo) || FrameCapture::Active()) {
        return false;
    }
    for (const auto& image : stage.images) {
        if (image.is_written || image.mip_fallback_mode != Shader::MipStorageFallbackMode::None) {
            return false;
        }
    }
    u64 key = XXH3_64bits_withSeed(prepared->image_hashes, count * sizeof(u64),
                                   reinterpret_cast<u64>(&stage));
    key |= 1; // 0 marks an empty slot
    auto& set = texture_sets[key % texture_sets.size()];
    slot = &set;
    const u64 generation = texture_cache.RegistryGeneration();
    // bbport: any image (un)registration changes the generation (U2: ~37 % of the lookups
    // missed, nearly all for this). A set whose images are all exact matches of their T#s and
    // still registered resolves the same way (FindImage keeps such matches too).
    bool generation_ok = set.generation == generation;
    if (!generation_ok && set.key == key && set.stage == &stage && set.count == count &&
        set.generation != ~0ull && !BbToggle::Disabled2(BbToggle::TextureSetExact)) {
        generation_ok = true;
        for (u32 i = 0; i < count && generation_ok; ++i) {
            const auto& entry = set.entries[i];
            if (!entry.id) {
                continue;
            }
            const auto* image = entry.exact ? texture_cache.TryGetImage(entry.id, entry.uid) : nullptr;
            generation_ok = image && True(image->flags & VideoCore::ImageFlagBits::Registered);
        }
        if (generation_ok) {
            set.generation = generation;
            ++texture_set_revalidated;
        }
    }
    const bool match = set.key == key && set.stage == &stage && set.count == count &&
                       generation_ok &&
                       set.scene_generation == scene_targets->Generation() &&
                       std::equal(set.hashes.begin(), set.hashes.begin() + count,
                                  prepared->image_hashes);
    if (!match) {
        ++texture_set_why[set.key != key ? 0 : set.generation != generation ? 1 : 3];
        ++texture_set_misses;
        set.key = key;
        set.stage = &stage;
        set.count = 0;
        set.generation = ~0ull;
        std::copy_n(prepared->image_hashes, count, set.hashes.begin());
        return false;
    }
    // Every image still has the backing its view belongs to and needs no refresh.
    for (u32 i = 0; i < count; ++i) {
        const auto& entry = set.entries[i];
        if (!entry.id) {
            continue;
        }
        const auto& image = texture_cache.GetImage(entry.id);
        // Proxy entries need a current proxy; native entries of a proxied image go through
        // BindTextures, which may sample the proxy instead.
        const bool proxies_on = !BbToggle::Disabled(BbToggle::SampleSceneProxies);
        if (image.backing != entry.backing || image.binding.needs_rebind ||
            image.binding.is_target || !texture_cache.IsUpToDate(entry.id) ||
            (entry.proxy ? !proxies_on ||
                               !scene_targets->ProxyCurrent(image, entry.range.base.level,
                                                            entry.range.extent.levels)
                         : image.scene_proxy && proxies_on) ||
            (upscaler->Enabled() && upscaler->RedirectsSampled(entry.id))) {
            ++texture_set_why[2];
            ++texture_set_misses;
            set.generation = ~0ull;
            return false;
        }
    }
    ++texture_set_hits;
    slot = nullptr;
    for (u32 i = 0; i < count; ++i) {
        const auto& entry = set.entries[i];
        if (!entry.id) {
            image_infos.emplace_back(VK_NULL_HANDLE, VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
            continue;
        }
        texture_cache.MarkFound(entry.id);
        auto& image = texture_cache.GetImage(entry.id);
        image.binding.is_bound = 1u;
        bound_images.emplace_back(entry.id);
        image.usage.texture = 1u;
        if (entry.proxy) {
            image_infos.emplace_back(VK_NULL_HANDLE, entry.view,
                                     scene_targets->PrepareSample(image, entry.range.base.level));
            ++proxy_samples;
            continue;
        }
        const auto new_layout = image.info.props.is_depth
                                    ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                                    : vk::ImageLayout::eShaderReadOnlyOptimal;
        barrier |= runtime.Transit(&image, new_layout, vk::PipelineStageFlagBits2::eAllCommands,
                                   vk::AccessFlagBits2::eShaderRead, entry.range);
        image_infos.emplace_back(VK_NULL_HANDLE, entry.view, image.backing->state.layout);
    }
    (void)first_image_idx;
    return true;
}

RenderState Rasterizer::BeginRendering(const GraphicsPipeline* pipeline) {
    // bbport: RenderStateMemo (see BeginMemo).
    const bool memo_on = !BbToggle::Disabled(BbToggle::RenderStateMemo) && !FrameCapture::Active();
    if (BbStats::enabled && ((begin_memo_hits + begin_memo_misses) & 0x3FFFF) == 0x3FFFF) {
        std::printf("Render state memo: %llu hits, %llu misses; texture sets: %llu hits, %llu "
                    "misses\n",
                    static_cast<unsigned long long>(begin_memo_hits),
                    static_cast<unsigned long long>(begin_memo_misses),
                    static_cast<unsigned long long>(texture_set_hits),
                    static_cast<unsigned long long>(texture_set_misses));
        std::printf("  texture set misses: other key %llu, generation %llu, image check %llu, "
                    "other %llu\n",
                    (unsigned long long)texture_set_why[0], (unsigned long long)texture_set_why[1],
                    (unsigned long long)texture_set_why[2], (unsigned long long)texture_set_why[3]);
        std::printf("  scene proxies sampled directly: %llu bindings\n",
                    static_cast<unsigned long long>(proxy_samples));
        proxy_samples = 0;
        texture_set_why = {};
        begin_memo_hits = begin_memo_misses = texture_set_hits = texture_set_misses = 0;
    }
    BeginSignature signature;
    if (memo_on) {
        signature = MakeBeginSignature(pipeline);
        const auto& regs = Regs();
        bool usable = begin_memo.valid && scheduler.IsRenderingWith(begin_memo.state) &&
                      begin_memo.meta_clears == texture_cache.MetaClears() &&
                      !regs.depth_render_control.depth_clear_enable &&
                      !regs.depth_render_control.stencil_clear_enable &&
                      signature == begin_memo.signature;
        for (const auto id : signature.ids) {
            if (usable && id) {
                const auto& image = texture_cache.GetImage(id);
                usable = !image.binding.is_bound && !image.binding.needs_rebind;
            }
        }
        if (usable) {
            ++begin_memo_hits;
            attachment_feedback_loop = false;
            push_data.scene_size = begin_memo.scene_size;
            target_scale = begin_memo.target_scale;
            return begin_memo.state;
        }
        ++begin_memo_misses;
    }
    begin_memo.valid = false;
    RenderState state = BeginRenderingFull(pipeline);
    if (memo_on && !attachment_feedback_loop) {
        // (is_clear of the depth attachment shares its bytes with has_depth.)
        bool clears = state.depth_stencil_attachment.depth_clear ||
                      state.depth_stencil_attachment.stencil_clear;
        for (u32 i = 0; i < state.num_color_attachments; ++i) {
            clears |= state.color_attachments[i].is_clear != 0;
        }
        if (!clears) {
            // Recomputed after the full path: it may have started the scene (scene_started).
            begin_memo = {true, MakeBeginSignature(pipeline), state, push_data.scene_size,
                          target_scale, texture_cache.MetaClears()};
        }
    }
    return state;
}

RenderState Rasterizer::BeginRenderingFull(const GraphicsPipeline* pipeline) {
    attachment_feedback_loop = false;
    using VulkanUpscalerTarget = TemporalUpscaler::Target;
    VulkanUpscalerTarget redirect{};
    bool color_redirected = false, depth_redirected = false, post_mixed = false;
    std::pair<u32, u32> guest_extent{1, 1};
    std::pair<vk::ImageView, vk::ImageLayout> original_color{};
    const auto& regs = Regs();
    const auto& key = pipeline->GetGraphicsKey();
    if (std::popcount(key.mrt_mask & 0x7f) >= 5 && db_desc.first &&
        scene_targets->EligibleScene(texture_cache.GetImage(db_desc.first))) scene_started = true;
    // FSR night: Uncharted has no 5-target G-buffer, so the reduced scene never started there: with the upscale before
    // the post (FSR 3.1 / FSR 4 at Quality .. Performance) the game drew the whole scene at the output size and the
    // upscaler's input was a downsample of it (no GPU saving, a filtered image instead of jittered samples: grain and
    // crawling on fine detail, Nate's hair on U3's horse ride). The scene starts at the frame's first depth-writing pass
    // into an output-size depth (velocity mode). BB_UNCHARTED_REDUCED=0: as before; =1: also in U1 and U2.
    // Default: U3 only, the game it was measured on (#417 ride: FPS as the old order, no memory growth). U1 and U2 keep
    // the old order until their stand-in copies are cut: U2's forward passes sample the full-size depth between
    // depth-writing draws (16 resolves a frame; museum, FSR 3.1 Quality 3440: 146 FPS against 167-175); U1's scene
    // colour and depth go back and forth ~16 times a frame (jungle: 203-219 FPS against 226-232). On this CPU-bound
    // RTX 5080 that is a loss; a GPU-bound PC may gain from the smaller scene, not measured.
    static const int uncharted_reduced = [] {
        const char* env = std::getenv("BB_UNCHARTED_REDUCED");
        return env && env[0] ? (env[0] == '1' ? 1 : 0) : -1; // -1: by game
    }();
    const bool reduced_here = uncharted_reduced == 1 || (uncharted_reduced == -1 && runtime_uncharted_game == 3);
    {
        static int noted = -2;
        const int game = runtime_uncharted_game;
        if (camera_motion->VelocityMode() && noted != game && game != 0) {
            noted = game;
            std::printf("Scene resolution: U%d's scene drawn at the render size before the post %s "
                        "(BB_UNCHARTED_REDUCED%s)\n", game, reduced_here ? "on" : "off",
                        uncharted_reduced == -1 ? " unset: U3 only" : "");
        }
    }
    if (reduced_here && !scene_started && camera_motion->VelocityMode() && db_desc.first &&
        regs.depth_control.depth_write_enable &&
        scene_targets->EligibleScene(texture_cache.GetImage(db_desc.first))) scene_started = true;
    // A proxy attachment cannot represent MSAA or a feedback loop that reads the
    // same image through the guest's native descriptor during this draw.
    bool reduced = scene_started && upscaler->RasterScaling() && key.num_samples == 1;
    // BB_SCENE_DEBUG=<file>: once the file exists, why the passes of one frame keep the
    // native size (see NoteFrameStart).
    const bool debug_pass = scene_debug_frame && scene_started;
    std::string why;
    if (debug_pass) {
        why = fmt::format("pass vs {:08x} ps {:08x} mrt {:#x} samples {} raster_scaling {}:",
                          pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                          key.mrt_mask ? pipeline->GetStage(Shader::SwStage::Fragment).pgm_hash
                                       : 0,
                          key.mrt_mask, u32(key.num_samples), upscaler->RasterScaling());
    }
    // Only this pass's attachments: slots past the mask's width keep earlier passes' targets,
    // often the G-buffer images the lighting passes sample (bound), which kept those native.
    const u32 num_attachments = BbToggle::Disabled(BbToggle::SceneAttachmentsOnly)
                                    ? u32(cb_descs.size())
                                    : u32(std::bit_width(key.mrt_mask));
    // All attachments of a reduced pass share one proxy size (scene or half resolution).
    std::optional<SceneResolution::Size> pass_size;
    const auto same_size = [&](const VideoCore::Image& image, u32 level) {
        const auto proxy = scene_targets->ProxySize(image, level);
        if (!pass_size) pass_size = proxy;
        return *pass_size == proxy;
    };
    for (u32 cb = 0; cb < num_attachments; ++cb) {
        // FSR night: the object motion twin's mask carries the motion output (bit Output, 7): the slots between
        // the guest's targets and it are no attachments of this pass (they held earlier passes' targets and kept
        // Uncharted's G-buffer native with character motion on). BB_SCENE_MASKED_SLOTS=0: as before.
        static const bool masked_slots = [] {
            const char* env = std::getenv("BB_SCENE_MASKED_SLOTS");
            return !(env && env[0] == '0');
        }();
        if (masked_slots && key.motion_vectors && !(key.mrt_mask & (1u << cb))) continue;
        const auto& [id, desc] = cb_descs[cb];
        if (id) {
            const auto& image = texture_cache.GetImage(id);
            // Mip levels of eligible chains have their own proxies (SceneTargets::Get).
            if (!scene_targets->Eligible(image) || image.binding.is_bound ||
                image.binding.needs_rebind || desc.view_info.range.base.layer ||
                !same_size(image, desc.view_info.range.base.level)) reduced = false;
            if (debug_pass) {
                why += fmt::format(" [{} {}x{} eligible {} bound {} rebind {} level {} layer {}]",
                                   vk::to_string(image.info.pixel_format), image.info.size.width,
                                   image.info.size.height, scene_targets->Eligible(image),
                                   u32(image.binding.is_bound), u32(image.binding.needs_rebind),
                                   desc.view_info.range.base.level,
                                   desc.view_info.range.base.layer);
            }
        }
    }
    if (db_desc.first && (!scene_targets->Eligible(texture_cache.GetImage(db_desc.first)) ||
                          !same_size(texture_cache.GetImage(db_desc.first), 0))) {
        reduced = false;
    }
    // FSR night: a depth attachment this draw also samples (bound as a texture) stays native, as a bound colour target
    // does. U3's half-size light passes attach and sample their depth and write its stencil: reduced, every pass
    // resolved the stand-in for the native read (ride, FSR 3.1 Quality: host copies up to 18%, mean 128.6 low 50.0;
    // with this rule 150.4 / 121.9). In U2 such passes alternate with depth-writing reduced ones on the full-size
    // depth (16 resolves a frame), one reason U2 keeps the old order (BB_UNCHARTED_REDUCED). BB_SCENE_BOUND_DEPTH=0: off.
    static const bool bound_depth_native = [] {
        const char* env = std::getenv("BB_SCENE_BOUND_DEPTH");
        return !(env && env[0] == '0');
    }();
    if (bound_depth_native && reduced && db_desc.first && texture_cache.GetImage(db_desc.first).binding.is_bound) {
        reduced = false;
    }
    if (debug_pass) {
        if (db_desc.first) {
            const auto& depth = texture_cache.GetImage(db_desc.first);
            why += fmt::format(" depth [{} {}x{} eligible {}]",
                               vk::to_string(depth.info.pixel_format), depth.info.size.width,
                               depth.info.size.height, scene_targets->Eligible(depth));
        }
        std::printf("Scene pass: reduced %d %s\n", reduced, why.c_str());
    }
    push_data.scene_size = reduced ? scene_targets->PackedForShaders() : 0;
    if (BbStats::enabled) {
        BbStats::reduced_draws.fetch_add(reduced, std::memory_order_relaxed);
        BbStats::scene_draws.fetch_add(scene_started, std::memory_order_relaxed);
    }
    RenderState state;
    state.width = instance.GetMaxFramebufferWidth();
    state.height = instance.GetMaxFramebufferHeight();
    state.num_layers = std::numeric_limits<u16>::max();
    state.num_color_attachments = std::bit_width(key.mrt_mask);
    for (auto cb = 0u; cb < state.num_color_attachments; ++cb) {
        auto& [image_id, desc] = cb_descs[cb];
        // FSR night: the motion twin's unused slots (see above) are not attached; with the reduced scene their stale
        // native targets got stand-ins filled every pass.
        static const bool masked_slots = [] {
            const char* env = std::getenv("BB_SCENE_MASKED_SLOTS");
            return !(env && env[0] == '0');
        }();
        if (masked_slots && reduced && key.motion_vectors && !(key.mrt_mask & (1u << cb))) {
            state.color_attachments[cb] = {};
            continue;
        }
        if (!image_id) {
            state.color_attachments[cb] = {};
            continue;
        }
        auto* image = &texture_cache.GetImage(image_id);
        if (image->binding.needs_rebind) {
            last_targets[cb].generation = ~0ULL; // FindImage may rewrite the description
            image_id = bound_images.emplace_back(texture_cache.FindImage(desc));
            image = &texture_cache.GetImage(image_id);
        }
        // fix/similar-uploads: a CMASK-cleared target is cleared, not loaded (TextureCache).
        if (!texture_cache.IsUpToDate(image_id)) {
            const auto& cleared_buf = regs.color_buffers[cb];
            texture_cache.UpdateColorTarget(image_id, desc, cleared_buf.CmaskAddress(),
                                            LiverpoolToVK::ColorBufferClearValue(cleared_buf));
        }
        runtime.SetBackingSamples(image, key.color_samples[cb]);
        const auto& image_view = texture_cache.FindRenderTarget(image_id, desc);
        const auto slice = image_view.info.range.base.layer;
        const auto mip = image_view.info.range.base.level;

        const auto& col_buf = regs.color_buffers[cb];
        const bool is_clear = texture_cache.IsMetaCleared(col_buf.CmaskAddress(), slice);
        texture_cache.TouchMeta(col_buf.CmaskAddress(), slice, false);

        if (reduced) {
            // The native image is resolved lazily when a shader/copy actually reads it.
        } else if (image->binding.is_bound) {
            ASSERT_MSG(!image->binding.force_general,
                       "Having image both as storage and render target is unsupported");
            runtime.FlushBarriers();
            needs_barrier |=
                runtime.Transit(image,
                                instance.IsAttachmentFeedbackLoopLayoutSupported()
                                    ? vk::ImageLayout::eAttachmentFeedbackLoopOptimalEXT
                                    : vk::ImageLayout::eGeneral,
                                vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                vk::AccessFlagBits2::eColorAttachmentWrite |
                                    vk::AccessFlagBits2::eColorAttachmentRead);
            attachment_feedback_loop = true;
        } else {
            needs_barrier |= runtime.Transit(image, vk::ImageLayout::eColorAttachmentOptimal,
                                             vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                             vk::AccessFlagBits2::eColorAttachmentWrite |
                                                 vk::AccessFlagBits2::eColorAttachmentRead,
                                             desc.view_info.range);
        }

        state.width = std::min<u32>(state.width, std::max(image->info.size.width >> mip, 1u));
        state.height = std::min<u32>(state.height, std::max(image->info.size.height >> mip, 1u));
        state.num_layers = std::min<u32>(state.num_layers, image_view.info.range.extent.layers);

        const auto clear_value =
            is_clear ? LiverpoolToVK::ColorBufferClearValue(col_buf) : vk::ClearValue{};
        auto& attachment = state.color_attachments[cb];
        attachment.image_view = *image_view.image_view;
        attachment.image_layout = image->backing->state.layout;
        attachment.clear_value = clear_value.color.uint32;
        attachment.is_clear = is_clear;

        if (reduced) {
            const auto target = scene_targets->Attachment(image_id, desc.view_info);
            attachment.image_view = target.view;
            attachment.image_layout = target.layout;
        }
        image->usage.render_target = 1u;
        if (cb == 0 && upscaler->Enabled()) {
            color_redirected = upscaler->RedirectColor(image_id, desc.view_info, redirect);
            if (color_redirected) {
                guest_extent = {image->info.size.width, image->info.size.height};
                original_color = {attachment.image_view, attachment.image_layout};
                attachment.image_view = redirect.view;
                attachment.image_layout = redirect.layout;
            }
        }
    }
    for (u32 cb = state.num_color_attachments; cb < state.color_attachments.size(); ++cb) {
        state.color_attachments[cb] = {};
    }

    if (auto image_id = db_desc.first; image_id) {
        auto& desc = db_desc.second;
        const auto htile_address = regs.depth_htile_data_base.GetAddress();
        // fix/upload-wait: the clear test below decides for each slice; a depth image still to be
        // loaded with every slice cleared is cleared instead of loaded (TextureCache).
        const VideoCore::TextureCache::DepthBindClear bind_clear{
            .htile_address = htile_address, .clear_depth = regs.depth_clear};
        const auto& image_view = texture_cache.FindDepthTarget(image_id, desc, &bind_clear);
        auto& image = texture_cache.GetImage(image_id);

        const auto slice = image_view.info.range.base.layer;
        const bool is_depth_clear =
            (regs.depth_render_control.depth_clear_enable && regs.depth_control.depth_enable &&
             regs.depth_control.depth_write_enable) ||
            texture_cache.IsMetaCleared(htile_address, slice);
        const bool is_stencil_clear = regs.depth_render_control.stencil_clear_enable;
        if (image.info.resources.layers > 1 && VideoCore::TextureCache::HtileLogOn()) {
            // Each (surface, slice, clear) combination once.
            static std::set<std::tuple<VAddr, u32, bool, u32>> seen;
            if (seen.emplace(image.info.guest_address, slice, is_depth_clear, image.info.size.width).second) {
                VideoCore::TextureCache::HtileLog(
                    "depth bind %#llx %ux%u layers %u slice %u htile %#llx: %s (meta %s)\n",
                    static_cast<unsigned long long>(image.info.guest_address), image.info.size.width,
                    image.info.size.height, image.info.resources.layers, slice,
                    static_cast<unsigned long long>(htile_address),
                    is_depth_clear ? "cleared" : "kept",
                    texture_cache.IsMeta(htile_address) ? "registered" : "none");
            }
        }
        texture_cache.TouchMeta(htile_address, slice, false);
        ASSERT(desc.view_info.range.extent.levels == 1 && !image.binding.needs_rebind);

        const bool has_stencil = image.info.props.has_stencil;
        // Stencil writes can be enabled while depth writes are off.
        const bool stencil_write =
            has_stencil && regs.depth_control.stencil_enable && !desc.view_info.is_storage;
        const auto new_layout = desc.view_info.is_storage
                                    ? has_stencil ? vk::ImageLayout::eDepthStencilAttachmentOptimal
                                                  : vk::ImageLayout::eDepthAttachmentOptimal
                                : stencil_write
                                    ? vk::ImageLayout::eDepthReadOnlyStencilAttachmentOptimal
                                : has_stencil ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                                              : vk::ImageLayout::eDepthReadOnlyOptimal;
        if (!reduced) needs_barrier |= runtime.Transit(&image, new_layout,
                                         vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                             vk::PipelineStageFlagBits2::eLateFragmentTests,
                                         vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
                                             vk::AccessFlagBits2::eDepthStencilAttachmentRead,
                                         desc.view_info.range);

        state.width = std::min<u32>(state.width, image.info.size.width);
        state.height = std::min<u32>(state.height, image.info.size.height);
        state.num_layers = std::min<u32>(state.num_layers, image_view.info.range.extent.layers);

        auto& attachment = state.depth_stencil_attachment;
        attachment.image_view = *image_view.image_view;
        attachment.image_layout = image.backing->state.layout;
        attachment.clear_value = {};
        attachment.is_clear = 0;

        if (regs.depth_buffer.DepthValid()) {
            attachment.clear_value[0] = is_depth_clear ? std::bit_cast<u32>(regs.depth_clear) : 0u;
            attachment.has_depth = true;
            attachment.depth_clear = is_depth_clear;
        }
        if (regs.depth_buffer.StencilValid()) {
            if (is_stencil_clear) {
                VideoCore::StencilClearLog::NoteWrite(VideoCore::StencilClearLog::Path::DbClear,
                                                      regs.depth_buffer.StencilWriteAddress(), 1,
                                                      regs.stencil_clear);
            }
            attachment.clear_value[1] = is_stencil_clear ? regs.stencil_clear : 0u;
            attachment.has_stencil = true;
            attachment.stencil_clear = is_stencil_clear;
        }

        if (reduced) {
            // FSR night: a depth stand-in only tested (no depth or stencil writes, no clear) stays as it was: marked
            // written, the next native read of the depth resolved it again (BB_SCENE_DEPTH_SAMPLE=0: as before).
            static const bool read_only_kept = [] {
                const char* env = std::getenv("BB_SCENE_DEPTH_SAMPLE");
                return !(env && env[0] == '0');
            }();
            const bool writes = !read_only_kept || regs.depth_control.depth_write_enable || stencil_write ||
                                is_depth_clear || is_stencil_clear;
            const auto target = scene_targets->Attachment(image_id, desc.view_info, writes);
            attachment.image_view = target.view;
            attachment.image_layout = target.layout;
        }
        image.usage.depth_target = true;
        if (upscaler->Enabled()) {
            VulkanUpscalerTarget depth_redirect;
            depth_redirected = upscaler->RedirectDepth(image_id, depth_redirect, color_redirected);
            if (depth_redirected) {
                // (an output-size copy of the scene depth under a colour target that is output-size itself: the
                // pass's viewport is that target's already)
                post_mixed = depth_redirect.post_copy && !color_redirected && cb_descs[0].first;
                if (post_mixed) {
                    const auto& color = texture_cache.GetImage(cb_descs[0].first);
                    post_mixed = color.info.size.width == depth_redirect.width &&
                                 color.info.size.height == depth_redirect.height;
                }
                if (post_mixed) {
                    guest_extent = {depth_redirect.width, depth_redirect.height};
                } else {
                    guest_extent = {image.info.size.width, image.info.size.height};
                }
                attachment.image_view = depth_redirect.view;
                attachment.image_layout = depth_redirect.layout;
                redirect = depth_redirect;
            }
        }
    } else {
        state.depth_stencil_attachment = {};
    }

    // bbport: a pass drawn into the upscaler's output-size images (UI, display pass): every
    // attachment must be redirected, viewports and scissors are scaled.
    target_scale = {1.0f, 1.0f};
    if (color_redirected || depth_redirected) {
        u32 color_targets = 0;
        for (u32 cb = 0; cb < state.num_color_attachments; ++cb) {
            color_targets += state.color_attachments[cb].image_view ? 1 : 0;
        }
        const bool has_depth = bool(db_desc.first);
        if (!post_mixed && ((color_targets > 0 && !color_redirected) || (has_depth && !depth_redirected) ||
                            color_targets > 1)) {
            static u32 warned = 0;
            if (warned < 8) {
                ++warned;
                const auto describe = [&](VideoCore::ImageId id) {
                    if (!id) {
                        return std::string{"-"};
                    }
                    const auto& info = texture_cache.GetImage(id).info;
                    return fmt::format("{:#x} {}x{} {}", info.guest_address, info.size.width,
                                       info.size.height, vk::to_string(info.pixel_format));
                };
                std::printf("Upscaler: pass not redirected (color %s: %s, depth %s: %s, %u "
                            "targets)\n",
                            color_redirected ? "yes" : "no", describe(cb_descs[0].first).c_str(),
                            depth_redirected ? "yes" : "no", describe(db_desc.first).c_str(),
                            state.num_color_attachments);
            }
            if (color_redirected) {
                state.color_attachments[0].image_view = original_color.first;
                state.color_attachments[0].image_layout = original_color.second;
            }
            if (depth_redirected) {
                auto& depth_image = texture_cache.GetImage(db_desc.first);
                state.depth_stencil_attachment.image_view =
                    *texture_cache.FindDepthTarget(db_desc.first, db_desc.second).image_view;
                state.depth_stencil_attachment.image_layout = depth_image.backing->state.layout;
            }
        } else {
            state.width = redirect.width;
            state.height = redirect.height;
            // The UI movie viewport is now 1920x1080 even when the scene is 960x540.
            // A native viewport (or native window-space UI vertices) must not be doubled
            // again. The final display copy still uses the guest render-size coordinates.
            const auto& viewport = regs.viewports[0];
            const bool native_coordinates = redirect.native_ui &&
                (UiComposition::NativeViewport(viewport.xscale * 2, viewport.yscale * 2) ||
                 (regs.IsClipDisabled() && !regs.viewport_control.xscale_enable &&
                  !regs.viewport_control.yscale_enable));
            target_scale = UiComposition::Scale(guest_extent.first, guest_extent.second,
                                                redirect.width, redirect.height,
                                                native_coordinates);
        }
    }

    if (state.num_layers == std::numeric_limits<u16>::max()) {
        state.num_layers = 1;
    }

    if (reduced) {
        // Half-resolution passes keep the scene's factor (proxy / native = scene / 1920).
        const auto size = scene_targets->Size();
        const auto proxy = pass_size.value_or(size);
        state.width = proxy.width;
        state.height = proxy.height;
        const auto native = scene_targets->Native();
        target_scale = {float(size.width) / float(native.width),
                        float(size.height) / float(native.height)};
    }
    if (FrameCapture::Active()) {
        std::array<const VideoCore::ImageInfo*, AmdGpu::NUM_COLOR_BUFFERS> colors{};
        for (u32 cb = 0; cb < state.num_color_attachments; ++cb) {
            if (cb_descs[cb].first) {
                colors[cb] = &texture_cache.GetImage(cb_descs[cb].first).info;
            }
        }
        const auto* depth =
            db_desc.first ? &texture_cache.GetImage(db_desc.first).info : nullptr;
        FrameCapture::BeginPass(colors.data(), state.num_color_attachments, depth);
    }
    // bbport: object motion vector attachment of G-buffer pipelines.
    if (key.motion_vectors) {
        const u64 attach_start = MotionCost::On() ? __rdtsc() : 0;
        object_motion->Attach(state, state.width, state.height);
        if (attach_start) {
            MotionCost::Add(MotionCost::BAttach, __rdtsc() - attach_start);
        }
    }
    return state;
}

void Rasterizer::Resolve() {
    const auto& mrt0_hint = CbExtent(0);
    const auto& mrt1_hint = CbExtent(1);
    VideoCore::TextureCache::ImageDesc mrt0_desc{Regs().color_buffers[0], mrt0_hint};
    VideoCore::TextureCache::ImageDesc mrt1_desc{Regs().color_buffers[1], mrt1_hint};
    auto& mrt0_image = texture_cache.GetImage(texture_cache.FindImage(mrt0_desc, true));
    auto& mrt1_image = texture_cache.GetImage(texture_cache.FindImage(mrt1_desc, true));

    ScopeMarkerBegin(fmt::format("Resolve:MRT0={:#x}:MRT1={:#x}",
                                 Regs().color_buffers[0].Address(),
                                 Regs().color_buffers[1].Address()));
    runtime.ResolveImage(&mrt0_image, &mrt1_image, mrt0_desc.view_info.range,
                         mrt1_desc.view_info.range);
    ScopeMarkerEnd();
}

void Rasterizer::DepthStencilCopy(bool is_depth, bool is_stencil) {
    auto& regs = Regs();

    auto read_desc = VideoCore::TextureCache::ImageDesc(
        regs.depth_buffer, regs.depth_view, regs.depth_control,
        regs.depth_htile_data_base.GetAddress(), DbExtent(), false);
    auto write_desc = VideoCore::TextureCache::ImageDesc(
        regs.depth_buffer, regs.depth_view, regs.depth_control,
        regs.depth_htile_data_base.GetAddress(), DbExtent(), true);

    auto& read_image = texture_cache.GetImage(texture_cache.FindImage(read_desc));
    auto& write_image = texture_cache.GetImage(texture_cache.FindImage(write_desc));

    VideoCore::SubresourceRange sub_range;
    sub_range.base.layer = Regs().depth_view.slice_start;
    sub_range.extent.layers = Regs().depth_view.NumSlices() - sub_range.base.layer;

    ScopeMarkerBegin(fmt::format(
        "DepthStencilCopy:DR={:#x}:SR={:#x}:DW={:#x}:SW={:#x}", regs.depth_buffer.DepthAddress(),
        regs.depth_buffer.StencilAddress(), regs.depth_buffer.DepthWriteAddress(),
        regs.depth_buffer.StencilWriteAddress()));

    runtime.CopyDepthStencil(&read_image, &write_image, sub_range);

    ScopeMarkerEnd();
}

void Rasterizer::FillBuffer(VAddr address, u32 num_bytes, u32 value, bool is_gds) {
    DrainDrawPipe();
    buffer_cache.ForgetStreamCopies();
    ASSERT_MSG(address % 4 == 0 && num_bytes % 4 == 0,
               "FillBuffer address and size must be a multiple of 4 bytes");
    if (!is_gds) {
        texture_cache.ClearMeta(address);
        if (!buffer_cache.IsRegionGpuModified(address, num_bytes)) {
            u32* buffer = std::bit_cast<u32*>(address);
            std::fill(buffer, buffer + (num_bytes / sizeof(u32)), value);
            return;
        }
    }
    const auto [buffer, offset] = [&] -> std::pair<const VideoCore::Buffer*, u64> {
        if (is_gds) {
            return {buffer_cache.GetGdsBuffer(), address};
        }
        // fix/similar-uploads: the fill writes every byte: nothing of the range is uploaded first.
        return buffer_cache.ObtainBufferOverwritten(address, num_bytes);
    }();
    runtime.FillBuffer(buffer, offset, num_bytes, value);
}

void Rasterizer::CopyBuffer(VAddr dst, VAddr src, u32 num_bytes, bool dst_gds, bool src_gds) {
    DrainDrawPipe();
    buffer_cache.ForgetStreamCopies();
    if (static const char* qw = std::getenv("BB_QUEUE_WATCH"); qw && !dst_gds) {
        const VAddr watch = VAddr(std::strtoull(qw, nullptr, 16));
        static std::atomic<u32> prints{0};
        if (dst < watch + 0x10000 && watch < dst + num_bytes &&
            prints.fetch_add(1, std::memory_order_relaxed) < 40) {
            std::printf("Queue watch: DMA copy on queue %d: %#llx <- %s%#llx (%u bytes)\n",
                        AmdGpu::g_decoding_queue.load(std::memory_order_relaxed),
                        (unsigned long long)dst, src_gds ? "GDS " : "", (unsigned long long)src,
                        num_bytes);
        }
    }
    if (const VAddr watch = WatchedGpuWrite(); watch && !dst_gds && dst < watch + 0x1000 && watch < dst + num_bytes) {
        static std::atomic<u32> reported{0};
        if (reported.fetch_add(1, std::memory_order_relaxed) < 20) {
            std::printf("Watch: DMA copy 0x%llx <- 0x%llx (%u bytes), dst gpu modified %d, src gpu "
                        "modified %d\n", static_cast<unsigned long long>(dst),
                        static_cast<unsigned long long>(src), num_bytes,
                        int(buffer_cache.IsRegionGpuModified(dst, num_bytes)),
                        int(!src_gds && buffer_cache.IsRegionGpuModified(src, num_bytes)));
        }
    }
    if (!dst_gds && !buffer_cache.IsRegionGpuModified(dst, num_bytes)) {
        if (!src_gds && !buffer_cache.IsRegionGpuModified(src, num_bytes) &&
            !texture_cache.FindImageFromRange(src, num_bytes)) {
            // Both buffers were not transferred to GPU yet. Can safely copy in host memory.
            std::memcpy(std::bit_cast<void*>(dst), std::bit_cast<void*>(src), num_bytes);
            return;
        }
    }
    if (!dst_gds) {
        // bbport: the copy writes exactly this range; textures the game moves this way can sit
        // anywhere in it (#38: blue/white textures until re-uploaded).
        texture_cache.InvalidateMemoryFromGPU(dst, num_bytes, true);
    }
    const auto* gds_buffer = buffer_cache.GetGdsBuffer();
    const auto [src_buffer, src_offset] = [&] -> std::pair<const VideoCore::Buffer*, u64> {
        if (src_gds) {
            return {gds_buffer, src};
        }
        return buffer_cache.ObtainBuffer(src, num_bytes, false, true);
    }();
    const auto [dst_buffer, dst_offset] = [&] -> std::pair<const VideoCore::Buffer*, u64> {
        if (dst_gds) {
            return {gds_buffer, dst};
        }
        // fix/similar-uploads: the copy writes every byte: nothing of the range is uploaded first.
        return buffer_cache.ObtainBufferOverwritten(dst, num_bytes, true);
    }();
    const vk::BufferCopy copy = {
        .srcOffset = src_offset,
        .dstOffset = dst_offset,
        .size = num_bytes,
    };
    runtime.CopyBuffer(src_buffer, dst_buffer, std::span{&copy, 1});
}

u32 Rasterizer::ReadDataFromGds(u32 gds_offset) {
    DrainDrawPipe();
    auto* gds_buf = buffer_cache.GetGdsBuffer();
    u32 value;
    std::memcpy(&value, gds_buf->mapped_data.data() + gds_offset, sizeof(u32));
    return value;
}

bool Rasterizer::InvalidateMemory(VAddr addr, u64 size, bool assume_locks, bool before_write) {
    DrainDrawPipe();
    if (!IsMapped(addr, size)) {
        // Not GPU mapped memory, can skip invalidation logic entirely.
        return false;
    }
    buffer_cache.InvalidateMemory(addr, size, assume_locks);
    texture_cache.InvalidateMemory(addr, size, before_write);
    return true;
}

bool Rasterizer::OnWriteFault(VAddr addr, bool assume_locks) {
    BbStats::write_fault_count.fetch_add(1, std::memory_order_relaxed);
    DrainDrawPipe();
    if (!InvalidateMemory(addr, 8, assume_locks, true)) {
        return false;
    }
    buffer_cache.ExtendWriteFault(addr);
    return true;
}

bool Rasterizer::ReadMemory(VAddr addr, u64 size, bool assume_locks) {
    DrainDrawPipe();
    if (!IsMapped(addr, size)) {
        // Not GPU mapped memory, can skip invalidation logic entirely.
        return false;
    }
    buffer_cache.ReadMemory(addr, size, false, assume_locks);
    return true;
}

} // namespace Vulkan

// src/runtime_ultrawide.c: the camera widening of gameplay frames on or off.
extern "C" void runtime_ultrawide_select(int wide);
extern "C" void runtime_fov_take(unsigned percent); // runtime_ultrawide.c
extern "C" int runtime_ultrawide_fill;

namespace Vulkan {

/// bbport: depth-tested draws on a full-size depth buffer since the last frame was prepared (the
/// presenter's TakeSceneFrame; the pipeline cache's ultrawide UI test reads it too).
std::atomic<u32> g_frame_scene_draws{0};
/// bbport: the previous frame showed the 3D scene. The draw-preparation workers select pipelines
/// ahead of the GPU thread, before this frame's scene draws are counted: the ultrawide UI test
/// uses this (wrong for one frame when gameplay starts or stops).
std::atomic<bool> g_last_frame_scene{false};
/// bbport: the frame just prepared drew the 3D scene (at least SceneExitDraws() depth-tested
/// full-size draws; TakeSceneFrame): the cover after skipped intro logos ends there (vk_presenter.cpp).
std::atomic<bool> g_last_frame_drew_scene{false};

std::atomic<u32> g_frame_menu_draws{0};

/// bbport: depth-tested draws that make a frame gameplay. Measured: U2's title screen 118-129 and
/// main menu up to 151; U3's opening (scripted scenes) at least 216, gameplay hundreds to
/// thousands. BB_ULTRAWIDE_SCENE_DRAWS overrides 190.
u32 SceneFrameDraws() {
    static const u32 draws = [] {
        const char* env = std::getenv("BB_ULTRAWIDE_SCENE_DRAWS");
        return env ? static_cast<u32>(std::strtoul(env, nullptr, 10)) : 190u;
    }();
    return draws;
}

/// bbport (experiment): BB_MENU_PS=<hash,...>: pixel shaders of a menu backdrop drawn into the
/// display buffer; a frame with one is a menu. Off by default: 749bbec9 (U2's title, U1's pause
/// menu) is drawn in U3's gameplay too.
bool MenuBackdropShader(u64 ps_hash) {
    static const std::vector<u32> hashes = [] {
        std::vector<u32> list;
        const char* env = std::getenv("BB_MENU_PS");
        for (const char* p = env ? env : ""; *p;) {
            char* end;
            const u32 h = static_cast<u32>(std::strtoul(p, &end, 16));
            if (end == p) break;
            list.push_back(h);
            p = *end == ',' ? end + 1 : end;
        }
        return list;
    }();
    return std::find(hashes.begin(), hashes.end(), static_cast<u32>(ps_hash)) != hashes.end();
}

/// bbport: depth-tested draws below which a gameplay frame no longer counts as one (leaving
/// gameplay). Gameplay dips to ~180 in sparse scripted scenes (U3, 2026-10-19: 179 flipped a
/// scripted sequence to 16:9) while menus reach ~150: one threshold has no room between them.
/// Entering still needs SceneFrameDraws (menus never reach it); leaving goes through loading
/// screens, fades or movies with almost no 3D draws (U2: 0-3). Aiming with the face against a
/// wall draws as few as 76 (U2 museum, 2026-10-20: 100 flipped it to 16:9), so leaving needs
/// fewer than 20. BB_ULTRAWIDE_EXIT_DRAWS overrides 20.
u32 SceneExitDraws() {
    static const u32 draws = [] {
        const char* env = std::getenv("BB_ULTRAWIDE_EXIT_DRAWS");
        return env ? static_cast<u32>(std::strtoul(env, nullptr, 10)) : 20u;
    }();
    return draws;
}


bool Rasterizer::TakeSceneFrame() noexcept {
    // bbport: the frame boundary of the options that change while the game runs (bbport_live.h): what the menu
    // asked for since the last frame is in use from here, for everything recorded for the next frame.
    BbLive::TakeRender();
    runtime_fov_take(static_cast<unsigned>(BbLive::Render().fov_percent));
    VideoCore::ButtonPrompts::TakeSetting();
    const u32 scene_draws = g_frame_scene_draws.exchange(0, std::memory_order_relaxed);
    const u32 menu_draws = g_frame_menu_draws.exchange(0, std::memory_order_relaxed);
    const u32 movie_reads = g_frame_movie_reads.exchange(0, std::memory_order_relaxed);
    Libraries::VideoOut::MoviePicturesExpire();
    static bool gameplay = false;
    const bool raw = scene_draws >= (gameplay ? SceneExitDraws() : SceneFrameDraws()) &&
                     menu_draws == 0;
    // BB_ULTRAWIDE_STATS=1 (diagnosis): every 120 frames, the lowest, middle and highest scene
    // draw counts and the frames with a menu backdrop (to tune the threshold).
    static const bool stats = [] {
        const char* env = std::getenv("BB_ULTRAWIDE_STATS");
        return env && env[0] == '1';
    }();
    if (runtime_ultrawide_fill && stats) {
        static std::array<u32, 120> counts{};
        static u32 n = 0, backdrops = 0;
        counts[n++] = scene_draws;
        backdrops += menu_draws != 0;
        if (n == counts.size()) {
            std::sort(counts.begin(), counts.end());
            std::printf("Ultrawide: scene draws over 120 frames: lowest %u, middle %u, highest %u; "
                        "%u with a menu backdrop\n",
                        counts.front(), counts[60], counts.back(), backdrops);
            n = backdrops = 0;
        }
    }
    // Gameplay starts after 3 such frames in a row and ends after 30 without (half a second):
    // sparse gameplay frames (close-ups in U3's scripted scenes) do not flip it to a menu, while
    // menus, title screens and loading last much longer. BB_ULTRAWIDE_EXIT_FRAMES overrides 30.
    static const u32 exit_frames = [] {
        const char* env = std::getenv("BB_ULTRAWIDE_EXIT_FRAMES");
        return env ? static_cast<u32>(std::strtoul(env, nullptr, 10)) : 30u;
    }();
    // A frame that reads a movie picture (the decoder's output: a prerecorded cutscene, U1's
    // cutscenes nearly all) shows the movie: 16:9 at once instead of after the 30 frames, which
    // showed the movie's first half second stretched over the window. After the movie the first
    // gameplay frame fills the window again (1 frame instead of 3: menus never reach the scene
    // threshold), and the camera stays widened through the movie and 120 frames after it, so the
    // game (building its camera a frame or two ahead) has the first frames after it widened
    // already. BB_ULTRAWIDE_MOVIE=0: movies as before (the draw count alone).
    static const bool movie_switch = [] {
        const char* env = std::getenv("BB_ULTRAWIDE_MOVIE");
        return !(env && env[0] == '0');
    }();
    const bool movie = movie_switch && movie_reads != 0;
    // The movie manager's Start was called (probe.c patch_movie_start) and the movie's first
    // picture not read yet: the movie is about to start. A frame without the 3D scene then (the
    // black before the movie) switches to 16:9 at once, so the movie's first picture is already
    // shown 16:9.
    static int seen_starts = 0, seen_opens = 0;
    static u32 since_start = ~0u; // frames since a Start whose picture was not read yet
    const int starts = __atomic_load_n(&runtime_movie_starts, __ATOMIC_ACQUIRE);
    const int opens = __atomic_load_n(&runtime_movie_opens, __ATOMIC_ACQUIRE);
    const bool started = starts != seen_starts, opened = opens != seen_opens;
    seen_starts = starts;
    seen_opens = opens;
    since_start = movie_reads ? ~0u : started ? 0u : since_start + (since_start != ~0u);
    const bool pending = movie_switch && since_start <= 600;
    const bool pending_black = pending && scene_draws < SceneExitDraws();
    static u32 after_movie = ~0u; // frames since the last movie frame
    after_movie = movie ? 0 : after_movie + (after_movie != ~0u);
    const bool after_movie_window = after_movie <= 120;
    static u32 run = 0;
    if (movie || pending_black) {
        run = 0;
        if (gameplay) {
            gameplay = false;
            if (runtime_ultrawide_fill) {
                std::printf("Ultrawide: %s, 16:9 (last frame: %u scene draws)\n",
                            movie ? "movie" : "movie about to start", scene_draws);
            }
        }
    } else if (raw == gameplay) {
        run = 0;
    } else if (++run >= (gameplay ? exit_frames : after_movie_window ? 1u : 3u)) {
        gameplay = raw;
        run = 0;
        // Logged at every window shape: test tools take "Ultrawide: gameplay" as the start of play (a 16:9
        // screen has nothing to widen, but the line still marks it).
        std::printf("Ultrawide: %s (last frame: %u scene draws, %u menu backdrop draws)\n",
                    gameplay ? (runtime_ultrawide_fill ? "gameplay, wide" : "gameplay, 16:9 window")
                             : "menu or loading, 16:9",
                    scene_draws, menu_draws);
    }
    // BB_ULTRAWIDE_MOVIE_LOG=1 (diagnosis): a line per frame from the first movie picture decoded
    // until 120 frames after the last read or decode, with the mode the draw count alone gave (before the
    // movie switch).
    static const bool movie_log = [] {
        const char* env = std::getenv("BB_ULTRAWIDE_MOVIE_LOG");
        return env && env[0] == '1';
    }();
    if (movie_log && runtime_ultrawide_fill) {
        static bool old_gameplay = false;
        static u32 old_run = 0, log_left = 0;
        static u64 frame = 0;
        ++frame;
        const bool old_raw = scene_draws >= (old_gameplay ? SceneExitDraws() : SceneFrameDraws()) &&
                             menu_draws == 0;
        if (old_raw == old_gameplay) {
            old_run = 0;
        } else if (++old_run >= (old_gameplay ? exit_frames : 3u)) {
            old_gameplay = old_raw;
            old_run = 0;
        }
        if (movie_reads || since_start <= 600 ||
            Libraries::VideoOut::g_movie_pictures_live.load(std::memory_order_relaxed)) {
            log_left = 120;
        }
        if (log_left) {
            --log_left;
            std::printf("Ultrawide frame %llu: %u scene draws, %u movie reads, shown %s, before "
                        "%s%s%s\n",
                        static_cast<unsigned long long>(frame), scene_draws, movie_reads,
                        gameplay ? "wide" : "16:9", old_gameplay ? "wide" : "16:9",
                        started ? ", Start" : "", opened ? ", stream opened" : "");
        }
    }
    // BB_ULTRAWIDE=always (launcher: Always fill): the camera stays widened and every frame fills
    // the window, menus and movies stretched, for players bothered by wrong switches. The UI
    // squeeze still follows the detection (g_last_frame_scene).
    static const bool always = [] {
        const char* env = std::getenv("BB_ULTRAWIDE");
        return env && std::strcmp(env, "always") == 0;
    }();
    g_last_frame_scene.store(gameplay, std::memory_order_relaxed);
    g_last_frame_drew_scene.store(scene_draws >= SceneExitDraws(), std::memory_order_relaxed);
    const bool scene = always || gameplay;
    // The game's camera: widened for gameplay (and through movies), its own for menus and title
    // screens.
    runtime_ultrawide_select(scene || (movie_switch && after_movie_window) ? 1 : 0);
    return scene;
}

void Rasterizer::OnGuestFlip() {
    static u64 flips = 0;
    ++flips;
    g_flips.store(flips, std::memory_order_relaxed);
    BbTrace::OnFlip();
    VertexCheckPoll();
    LoopCountPoll();
    DrawLog::Flip(flips);
    PoolCheck::Flip();
    // The age of GPU data in the buffer cache's pages (BufferCache::InvalidateMemory).
    VideoCore::g_guest_frames.fetch_add(1, std::memory_order_relaxed);
    // BB_VRAM_SIMULATE_MIB: the ballast used about once a second stays in video memory.
    if (instance.HasBallast() && flips % 60 == 1) {
        scheduler.EndRendering();
        scheduler.Record([&instance = instance](vk::CommandBuffer cmdbuf) {
            instance.TouchBallast(cmdbuf);
        });
    }
    if (StaleCheckEnabled()) {
        CheckComputeOutputs();
        auto& t = Stale();
        // bbport diagnosis: compute outputs (U2/U3 skinning: deformed vertices) that no draw read
        // this frame, every 5 s: an object deformed each frame but never drawn (U2's weapons
        // carried into a chapter).
        t.slots_seen += t.slots.size();
        for (const auto& slot : t.slots) {
            if (slot.read) {
                continue;
            }
            const std::pair<u32, u64> key{slot.cs_hash, slot.end - slot.start};
            auto it = std::ranges::find_if(t.unread, [&](const auto& u) { return u.first == key; });
            if (it != t.unread.end()) {
                ++it->second;
            } else if (t.unread.size() < 256) {
                t.unread.push_back({key, 1});
            }
        }
        static auto unread_window = std::chrono::steady_clock::now();
        if (const auto now = std::chrono::steady_clock::now(); now - unread_window >= std::chrono::seconds(5)) {
            unread_window = now;
            std::ranges::sort(t.unread, std::greater{}, &std::pair<std::pair<u32, u64>, u64>::second);
            std::printf("Unread outputs: %zu kinds of %llu compute outputs no draw read (5 s)\n",
                        t.unread.size(), static_cast<unsigned long long>(t.slots_seen));
            for (size_t i = 0; i < t.unread.size() && i < 60; ++i) {
                std::printf("  cs %08x %llu bytes: unread in %llu frames\n", t.unread[i].first.first,
                            static_cast<unsigned long long>(t.unread[i].first.second),
                            static_cast<unsigned long long>(t.unread[i].second));
            }
            t.unread.clear();
            t.slots_seen = 0;
        }
        t.slots.clear();
        ++t.frames;
    }
}

void Rasterizer::CheckComputeOutputs() {
    static const u64 every = [] {
        const char* env = std::getenv("BB_OUTPUT_CHECK");
        return env ? std::strtoull(env, nullptr, 10) : 0ull;
    }();
    if (!every || !StaleCheckEnabled()) {
        return;
    }
    static u64 checked = 0, reports = 0;
    if (Stale().frames % every) {
        return;
    }
    auto& t = Stale();
    VAddr low = ~VAddr{0}, high = 0;
    for (const auto& slot : t.slots) {
        low = std::min(low, slot.start);
        high = std::max(high, slot.end);
    }
    if (high <= low || !memory->IsValidGpuMapping(low, high - low)) {
        return;
    }
    // GPU-written vertices only exist on the GPU: copied back first (waits for the GPU).
    buffer_cache.ReadMemory(low, high - low, false, true);
    for (const auto& [start, end, stride, cs_hash, input, read] : t.slots) {
        if (stride < 12) {
            continue;
        }
        ++checked;
        u32 bad = 0, zero = 0, first = ~0u, count = 0;
        float sample[3]{};
        // Interleaved vertices, the position first (U3's deformed vertex streams).
        for (VAddr a = start; a + stride <= end; a += stride, ++count) {
            const auto* f = reinterpret_cast<const float*>(a);
            const bool insane = !(std::fabs(f[0]) < 1e5f && std::fabs(f[1]) < 1e5f &&
                                  std::fabs(f[2]) < 1e5f);
            const bool is_zero = f[0] == 0.0f && f[1] == 0.0f && f[2] == 0.0f;
            if ((insane || is_zero) && first == ~0u) {
                first = count;
                std::memcpy(sample, f, sizeof(sample));
            }
            bad += insane;
            zero += is_zero;
        }
        if ((bad || zero) && reports++ < 300) {
            std::printf("Output check: frame %llu cs %08x slot %#llx (%u vertices, stride %u): %u "
                        "impossible, %u zero, first at %u (%g %g %g) (%llu slots checked)\n",
                        static_cast<unsigned long long>(t.frames), cs_hash,
                        static_cast<unsigned long long>(start), count, stride, bad, zero, first,
                        sample[0], sample[1], sample[2], static_cast<unsigned long long>(checked));
        }
        // bbport: vertices far outside their own mesh (an exploded triangle stays below the
        // limits above): distance from the median position over 20 times the median distance.
        if (count < 16 || bad) {
            continue;
        }
        std::array<std::vector<float>, 3> axis;
        for (VAddr a = start; a + stride <= end; a += stride) {
            const auto* f = reinterpret_cast<const float*>(a);
            for (u32 k = 0; k < 3; ++k) {
                axis[k].push_back(f[k]);
            }
        }
        float center[3];
        for (u32 k = 0; k < 3; ++k) {
            auto v = axis[k];
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            center[k] = v[v.size() / 2];
        }
        std::vector<float> dist(count);
        for (u32 i = 0; i < count; ++i) {
            const float dx = axis[0][i] - center[0], dy = axis[1][i] - center[1],
                        dz = axis[2][i] - center[2];
            dist[i] = std::sqrt(dx * dx + dy * dy + dz * dz);
        }
        auto sorted = dist;
        std::nth_element(sorted.begin(), sorted.begin() + count / 2, sorted.end());
        const float median = std::max(sorted[count / 2], 1e-3f);
        u32 outliers = 0, worst = 0;
        for (u32 i = 0; i < count; ++i) {
            if (dist[i] > 20.0f * median) {
                ++outliers;
                worst = dist[i] > dist[worst] ? i : worst;
            }
        }
        static u64 outlier_reports = 0;
        if (outliers && outlier_reports++ < 300) {
            std::printf("Output check: frame %llu cs %08x slot %#llx (%u vertices): %u far outside "
                        "the mesh, worst %u at %.1f x the median distance %.3f (%g %g %g)\n",
                        static_cast<unsigned long long>(t.frames), cs_hash,
                        static_cast<unsigned long long>(start), count, outliers, worst,
                        dist[worst] / median, median, axis[0][worst], axis[1][worst],
                        axis[2][worst]);
        }
    }
}

void Rasterizer::ProcessDownloadImages() {
    DrainDrawPipe();
    texture_cache.ProcessDownloadImages();
}

bool Rasterizer::IsMapped(VAddr addr, u64 size) {
    if (size == 0) {
        // There is no memory, so not mapped.
        return false;
    }
    if (static_cast<u64>(addr) > std::numeric_limits<u64>::max() - size) {
        // Memory range wrapped the address space, cannot be mapped.
        return false;
    }
    const auto range = decltype(mapped_ranges)::interval_type::right_open(addr, addr + size);

    Common::RecursiveSharedLock lock{mapped_ranges_mutex};
    return boost::icl::contains(mapped_ranges, range);
}

void Rasterizer::MapMemory(VAddr addr, u64 size) {
    // feature/low-vram: counted always (BB_GC_LOAD_CLEAN sees level loads by them; BB_VRAM_STATS lines).
    Vulkan::Vram::guest_mapped_bytes.fetch_add(size, std::memory_order_relaxed);
    Vulkan::Vram::guest_map_calls.fetch_add(1, std::memory_order_relaxed);
    {
        std::scoped_lock lock{mapped_ranges_mutex};
        mapped_ranges += decltype(mapped_ranges)::interval_type::right_open(addr, addr + size);
    }
}

void Rasterizer::RegisterMemory(VAddr addr, u64 size) {
    page_manager.OnGpuMap(addr, size);
}

void Rasterizer::UnmapMemory(VAddr addr, u64 size) {
    // feature/low-vram: counted always (BB_GC_LOAD_CLEAN sees level loads by them; BB_VRAM_STATS lines).
    Vulkan::Vram::guest_unmapped_bytes.fetch_add(size, std::memory_order_relaxed);
    Vulkan::Vram::guest_unmap_calls.fetch_add(1, std::memory_order_relaxed);
    // bbport: guest threads unmap memory (games that move their pages do it hundreds of times
    // per level load). The caches are changed on the command processor thread, between draws:
    // a texture freed while that thread was preparing a draw with it reached the GPU destroyed
    // (device lost reading an invalid address).
    // BB_UNMAP_V2 (default on): the range's GPU data is dropped, not handled as a guest write
    // (that queued landings merging old GPU bytes into a later mapping there, or read the range
    // back with a full GPU wait), and copies still reading guest memory finish first: the host
    // unmap follows this (code review 2026-11-01).
    static const bool v2 = [] {
        const char* env = std::getenv("BB_UNMAP_V2");
        return !(env && env[0] == '0');
    }();
    const auto unmap = [this, addr, size] {
        DrainDrawPipe();
        if (v2) {
            scheduler.WaitHostCopies();
            buffer_cache.ForgetUnmapped(addr, size);
        }
        buffer_cache.InvalidateMemory(addr, size, true);
        texture_cache.UnmapMemory(addr, size);
    };
    if (AmdGpu::Liverpool::OnProcessorThread()) {
        unmap();
    } else {
        liverpool->SendCommand<true>(unmap);
    }
    {
        std::scoped_lock lock{mapped_ranges_mutex};
        mapped_ranges -= decltype(mapped_ranges)::interval_type::right_open(addr, addr + size);
    }
}

void Rasterizer::UpdateDynamicState(const GraphicsPipeline* pipeline, const bool is_indexed) const {
    UpdateViewportScissorState(pipeline);
    UpdateDepthStencilState();
    UpdatePrimitiveState(is_indexed);
    UpdateRasterizationState();
    UpdateColorBlendingState(pipeline);

    auto& dynamic_state = scheduler.GetDynamicState();
    // BB_DRAW_BATCH_DIAG=1: which dynamic states change while a run of batched draws is open.
    static const bool batch_diag = [] {
        const char* env = std::getenv("BB_DRAW_BATCH_DIAG");
        return env && env[0] == '1';
    }();
    if (batch_diag && scheduler.batch_open) {
        static std::array<u64, 32> counts{};
        static auto window = std::chrono::steady_clock::now();
        const u32 bits = dynamic_state.DirtyBits();
        for (u32 i = 0; i < 32; ++i) {
            counts[i] += (bits >> i) & 1;
        }
        if (const auto now = std::chrono::steady_clock::now();
            now - window >= std::chrono::seconds(5)) {
            std::printf("Draw batch dynamic state changes (bit:count):");
            for (u32 i = 0; i < 32; ++i) {
                if (counts[i]) {
                    std::printf(" %u:%llu", i, (unsigned long long)counts[i]);
                }
            }
            std::printf("\n");
            counts = {};
            window = now;
        }
    }
    dynamic_state.CommitWith(instance.IsDepthBoundsSupported(),
                             instance.IsDynamicColorWriteMaskSupported(),
                             instance.IsAttachmentFeedbackLoopLayoutSupported(),
                             [&](auto&& command) { scheduler.Record(std::move(command)); });
}

void Rasterizer::UpdateViewportScissorState(const GraphicsPipeline* pipeline) const {
    const auto& regs = Regs();

    const auto combined_scissor_value_tl = [](s16 scr, s16 win, s16 gen, s16 win_offset) {
        return std::max({scr, s16(win + win_offset), s16(gen + win_offset)});
    };
    const auto combined_scissor_value_br = [](s16 scr, s16 win, s16 gen, s16 win_offset) {
        return std::min({scr, s16(win + win_offset), s16(gen + win_offset)});
    };
    const bool enable_offset = !regs.window_scissor.window_offset_disable;

    AmdGpu::Scissor scsr{};
    scsr.top_left_x = combined_scissor_value_tl(
        regs.screen_scissor.top_left_x, s16(regs.window_scissor.top_left_x),
        s16(regs.generic_scissor.top_left_x),
        enable_offset ? regs.window_offset.window_x_offset : 0);
    scsr.top_left_y = combined_scissor_value_tl(
        regs.screen_scissor.top_left_y, s16(regs.window_scissor.top_left_y),
        s16(regs.generic_scissor.top_left_y),
        enable_offset ? regs.window_offset.window_y_offset : 0);
    scsr.bottom_right_x = combined_scissor_value_br(
        regs.screen_scissor.bottom_right_x, regs.window_scissor.bottom_right_x,
        regs.generic_scissor.bottom_right_x,
        enable_offset ? regs.window_offset.window_x_offset : 0);
    scsr.bottom_right_y = combined_scissor_value_br(
        regs.screen_scissor.bottom_right_y, regs.window_scissor.bottom_right_y,
        regs.generic_scissor.bottom_right_y,
        enable_offset ? regs.window_offset.window_y_offset : 0);

    boost::container::static_vector<vk::Viewport, AmdGpu::NUM_VIEWPORTS> viewports;
    boost::container::static_vector<vk::Rect2D, AmdGpu::NUM_VIEWPORTS> scissors;

    if (regs.polygon_control.enable_window_offset &&
        (regs.window_offset.window_x_offset != 0 || regs.window_offset.window_y_offset != 0)) {
        LOG_ERROR(Render_Vulkan,
                  "PA_SU_SC_MODE_CNTL.VTX_WINDOW_OFFSET_ENABLE support is not yet implemented.");
    }

    const auto& vp_ctl = regs.viewport_control;
    for (u32 i = 0; i < AmdGpu::NUM_VIEWPORTS; i++) {
        const auto& vp = regs.viewports[i];
        const auto& vp_d = regs.viewport_depths[i];
        if (vp.xscale == 0) {
            continue;
        }

        const auto zoffset = vp_ctl.zoffset_enable ? vp.zoffset : 0.f;
        const auto zscale = vp_ctl.zscale_enable ? vp.zscale : 1.f;

        vk::Viewport viewport{};

        // https://gitlab.freedesktop.org/mesa/mesa/-/blob/209a0ed/src/amd/vulkan/radv_pipeline_graphics.c#L688-689
        // https://gitlab.freedesktop.org/mesa/mesa/-/blob/209a0ed/src/amd/vulkan/radv_cmd_buffer.c#L3103-3109
        // When the clip space is ranged [-1...1], the zoffset is centered.
        // By reversing the above viewport calculations, we get the following:
        if (regs.clipper_control.clip_space == AmdGpu::ClipSpace::MinusWToW) {
            viewport.minDepth = zoffset - zscale;
            viewport.maxDepth = zoffset + zscale;
        } else {
            viewport.minDepth = zoffset;
            viewport.maxDepth = zoffset + zscale;
        }

        if (!instance.IsDepthRangeUnrestrictedSupported()) {
            // Unrestricted depth range not supported by device. Restrict to valid range.
            viewport.minDepth = std::max(viewport.minDepth, 0.f);
            viewport.maxDepth = std::min(viewport.maxDepth, 1.f);
        }

        if (regs.IsClipDisabled()) {
            // In case if clipping is disabled we patch the shader to convert vertex position
            // from screen space coordinates to NDC by defining a render space as full hardware
            // window range [0..16383, 0..16383] and setting the viewport to its size.
            viewport.x = 0.f;
            viewport.y = 0.f;
            viewport.width = float(std::min<u32>(instance.GetMaxViewportWidth(), 16_KB));
            viewport.height = float(std::min<u32>(instance.GetMaxViewportHeight(), 16_KB));
        } else {
            const auto xoffset = vp_ctl.xoffset_enable ? vp.xoffset : 0.f;
            const auto xscale = vp_ctl.xscale_enable ? vp.xscale : 1.f;
            const auto yoffset = vp_ctl.yoffset_enable ? vp.yoffset : 0.f;
            const auto yscale = vp_ctl.yscale_enable ? vp.yscale : 1.f;

            // bbport: sub-pixel jitter of scene geometry for the temporal upscaler; the same
            // shift as jittering the projection.
            viewport.x = (xoffset - xscale) * target_scale[0] + draw_jitter[0];
            viewport.y = (yoffset - yscale) * target_scale[1] + draw_jitter[1];
            viewport.width = xscale * 2.0f * target_scale[0];
            viewport.height = yscale * 2.0f * target_scale[1];
        }

        viewports.push_back(viewport);

        auto vp_scsr = scsr;
        if (regs.mode_control.vport_scissor_enable) {
            vp_scsr.top_left_x =
                std::max(vp_scsr.top_left_x, s16(regs.viewport_scissors[i].top_left_x));
            vp_scsr.top_left_y =
                std::max(vp_scsr.top_left_y, s16(regs.viewport_scissors[i].top_left_y));
            vp_scsr.bottom_right_x = std::min(AmdGpu::Scissor::Clamp(vp_scsr.bottom_right_x),
                                              regs.viewport_scissors[i].bottom_right_x);
            vp_scsr.bottom_right_y = std::min(AmdGpu::Scissor::Clamp(vp_scsr.bottom_right_y),
                                              regs.viewport_scissors[i].bottom_right_y);
        }
        if (target_scale[0] != 1.0f || target_scale[1] != 1.0f) {
            const auto scale = [](s32 v, float f) { return s32(std::lround(float(v) * f)); };
            const s32 x0 = scale(vp_scsr.top_left_x, target_scale[0]);
            const s32 y0 = scale(vp_scsr.top_left_y, target_scale[1]);
            const s32 x1 = scale(vp_scsr.top_left_x + s32(vp_scsr.GetWidth()), target_scale[0]);
            const s32 y1 = scale(vp_scsr.top_left_y + s32(vp_scsr.GetHeight()), target_scale[1]);
            scissors.push_back({
                .offset = {x0, y0},
                .extent = {u32(std::max(x1 - x0, 0)), u32(std::max(y1 - y0, 0))},
            });
        } else {
            scissors.push_back({
                .offset = {vp_scsr.top_left_x, vp_scsr.top_left_y},
                .extent = {vp_scsr.GetWidth(), vp_scsr.GetHeight()},
            });
        }
    }

    // bbport diagnosis (BB_JITTER_EDGE_SIM=1): what AMD's drivers do with a fractional viewport edge, on any GPU: the
    // implicit viewport scissor ends at int(x + width) / int(y + height), so a viewport shifted left or up by the
    // jitter leaves out its last column / row (runtime_info.h, ClipJitter).
    static const bool edge_sim = [] {
        const char* env = std::getenv("BB_JITTER_EDGE_SIM");
        return env && env[0] == '1';
    }();
    if (edge_sim) {
        for (size_t i = 0; i < viewports.size() && i < scissors.size(); ++i) {
            const auto& v = viewports[i];
            auto& r = scissors[i];
            static u64 cut = 0, seen = 0;
            const u32 w0 = r.extent.width, h0 = r.extent.height;
            if (v.width > 0.f) {
                const s32 right = s32(v.x + v.width);
                r.extent.width = u32(std::max(0, std::min(r.offset.x + s32(r.extent.width), right) - r.offset.x));
            }
            if (v.height != 0.f) { // (a flipped viewport, negative height, ends at y)
                const s32 bottom = s32(std::max(v.y, v.y + v.height));
                r.extent.height = u32(std::max(0, std::min(r.offset.y + s32(r.extent.height), bottom) - r.offset.y));
            }
            ++seen;
            if (r.extent.width != w0 || r.extent.height != h0) {
                if (++cut % 20000 == 1) {
                    std::printf("Jitter edge sim: %llu of %llu viewports cut (viewport %.2f %.2f %.2fx%.2f, scissor %ux%u -> "
                                "%ux%u)\n",
                                (unsigned long long)cut, (unsigned long long)seen, v.x, v.y, v.width, v.height, w0, h0,
                                r.extent.width, r.extent.height);
                }
            }
        }
    }

    if (viewports.empty()) {
        // Vulkan requires providing at least one viewport.
        constexpr vk::Viewport empty_viewport = {
            .x = -1.0f,
            .y = -1.0f,
            .width = 1.0f,
            .height = 1.0f,
            .minDepth = 0.0f,
            .maxDepth = 1.0f,
        };
        constexpr vk::Rect2D empty_scissor = {
            .offset = {0, 0},
            .extent = {1, 1},
        };
        viewports.push_back(empty_viewport);
        scissors.push_back(empty_scissor);
    }

    // bbport: antikmewzik's key prompts (bbport_keyicons). A draw sampling the icon atlas is noted (bbgpu_atlas_recent), the
    // first draw of each HUD button texture logged; the prompts the game draws smaller or elsewhere than the others (the
    // "rotate the stick" frames, the d-pad "V", the journal, the press frames) are zoomed about a fixed point of the target
    // (fractions of it: any resolution) by widening the viewport. With a controller only the journal and U3's d-pad move.
    if (BbKeyIcons::Enabled() && !bound_images.empty()) {
        int kind = 0;
        const bool pad = BbKeyIcons::InputMode() != 0;
        bool painting = false;
        for (const auto id : bound_images) {
            const auto icon = texture_cache.KeyIcon(id);
            if (icon.key == 1) {
                BbKeyIcons::NoteAtlasDraw();
            } else if (icon.key == 2) {
                BbKeyIcons::NoteKeyDraw(icon.hash);
                if (!kind && icon.prompt && (!pad || icon.prompt == 3 || icon.prompt == 6)) {
                    kind = icon.prompt;
                }
                painting = painting || icon.pending_ns != 0;
            }
        }
        // A prompt whose texture still shows the game's own picture while its keys (or Xbox buttons) are painted (the first
        // sight of each picture, 10-30 ms on the key icon thread: a frame or two) is left out meanwhile, not drawn with the
        // PlayStation buttons (the U1 stick frames flickered once each). At most half a second: a paint that never lands
        // gives the game's picture back. Not with PlayStation buttons (InputMode 1): there the game's picture is the one.
        if (painting && BbKeyIcons::InputMode() != 1) {
            s64 oldest = 0;
            for (const auto id : bound_images) {
                const auto icon = texture_cache.KeyIcon(id);
                if (icon.key == 2 && icon.pending_ns && (!oldest || icon.pending_ns < oldest)) {
                    oldest = icon.pending_ns;
                }
            }
            const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count();
            if (now - oldest < 500'000'000) {
                for (auto& s : scissors) {
                    s.extent = vk::Extent2D{0, 0};
                }
                static std::atomic<int> noted{0};
                if (noted.fetch_add(1) < 8) {
                    std::printf("KeyIcons: a prompt left out while its picture is painted (%.0f ms so far)\n",
                                double(now - oldest) / 1e6);
                }
            }
        }
        if (kind && !regs.IsClipDisabled()) {
            float zoom, ax, ay, down, right;
            BbKeyIcons::PromptTransform(kind, &zoom, &ax, &ay, &down, &right);
            // The fixed point and the shifts are measured on a 16:9 picture. A widened frame's UI is squeezed back to
            // 16:9 about the middle by its vertex shader (ultrawide: x *= k; 16:10, Vert+: y *= k): the same map takes
            // them there, so the prompt lands where it does at 16:9. Unsqueezed, the x2.9 zoom of the stick keys about
            // a 16:9 point put them hundreds of pixels right of the other prompts at 3440x1440 (U1 submarine, 2026-12-04).
            if (pipeline && pipeline->GetGraphicsKey().ui_squeeze) {
                const float k = runtime_ultrawide_scale;
                if (k > 0.0f) {
                    ax = 0.5f + (ax - 0.5f) * k;
                    right *= k;
                } else if (k < 0.0f) {
                    ay = 0.5f + (ay - 0.5f) * -k;
                    down *= -k;
                }
            }
            auto& vp = viewports[0];
            // The viewport may be flipped (negative height): the anchor is a fraction from the top of the target
            // either way, the zoom is the same linear map about it.
            const float top = std::min(vp.y, vp.y + vp.height);
            const float cx = vp.x + ax * vp.width, cy = top + ay * std::fabs(vp.height);
            vk::Viewport z = vp;
            z.x = cx - zoom * (cx - vp.x) + right * std::fabs(vp.width);
            z.y = cy - zoom * (cy - vp.y) + down * std::fabs(vp.height);
            z.width = vp.width * zoom;
            z.height = vp.height * zoom;
            const float max_w = float(instance.GetMaxViewportWidth()), max_h = float(instance.GetMaxViewportHeight());
            const float y_low = std::min(z.y, z.y + z.height), y_high = std::max(z.y, z.y + z.height);
            static std::atomic<bool> reported{false};
            if ((zoom != 1.0f || down != 0.0f || right != 0.0f) && z.width <= max_w && std::fabs(z.height) <= max_h &&
                z.x >= -max_w && y_low >= -max_h && z.x + z.width < max_w && y_high < max_h) {
                if (!reported.exchange(true)) {
                    std::printf("KeyIcons: prompt kind %d zoomed x%.2f about (%.3f, %.3f), down %.3f, of a %.0fx%.0f target\n",
                                kind, zoom, ax, ay, down, vp.width, vp.height);
                }
                vp = z;
            } else if (!reported.exchange(true)) {
                std::printf("KeyIcons: prompt zoom skipped (viewport %.0fx%.0f, limit %.0fx%.0f)\n", z.width, z.height,
                            max_w, max_h);
            }
        }
    }

    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetViewports(viewports);
    dynamic_state.SetScissors(scissors);
}

void Rasterizer::UpdateDepthStencilState() const {
    const auto& regs = Regs();
    auto& dynamic_state = scheduler.GetDynamicState();

    const auto depth_test_enabled =
        regs.depth_control.depth_enable && regs.depth_buffer.DepthValid();
    dynamic_state.SetDepthTestEnabled(depth_test_enabled);
    if (depth_test_enabled) {
        dynamic_state.SetDepthWriteEnabled(regs.depth_control.depth_write_enable &&
                                           !regs.depth_render_control.depth_clear_enable);
        dynamic_state.SetDepthCompareOp(LiverpoolToVK::CompareOp(regs.depth_control.depth_func));
    }

    const auto depth_bounds_test_enabled = regs.depth_control.depth_bounds_enable;
    dynamic_state.SetDepthBoundsTestEnabled(depth_bounds_test_enabled);
    if (depth_bounds_test_enabled) {
        dynamic_state.SetDepthBounds(regs.depth_bounds_min, regs.depth_bounds_max);
    }

    const auto depth_bias_enabled = regs.polygon_control.NeedsBias();
    dynamic_state.SetDepthBiasEnabled(depth_bias_enabled);
    if (depth_bias_enabled) {
        const bool front = regs.polygon_control.enable_polygon_offset_front;
        dynamic_state.SetDepthBias(
            front ? regs.poly_offset.front_offset : regs.poly_offset.back_offset,
            regs.poly_offset.depth_bias,
            (front ? regs.poly_offset.front_scale : regs.poly_offset.back_scale) / 16.f);
    }

    const auto stencil_test_enabled =
        regs.depth_control.stencil_enable && regs.depth_buffer.StencilValid();
    dynamic_state.SetStencilTestEnabled(stencil_test_enabled);
    if (stencil_test_enabled) {
        const StencilOps front_ops{
            .fail_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_fail_front),
            .pass_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zpass_front),
            .depth_fail_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zfail_front),
            .compare_op = LiverpoolToVK::CompareOp(regs.depth_control.stencil_ref_func),
        };
        // A rect list has no back face on the GPU, so it always takes the front stencil state.
        // Its tessellation emulation can come out back-facing on the host.
        const bool use_back = regs.depth_control.backface_enable &&
                              regs.primitive_type != AmdGpu::PrimitiveType::RectList;
        const StencilOps back_ops = use_back ? StencilOps{
            .fail_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_fail_back),
            .pass_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zpass_back),
            .depth_fail_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zfail_back),
            .compare_op = LiverpoolToVK::CompareOp(regs.depth_control.stencil_bf_func),
        } : front_ops;
        dynamic_state.SetStencilOps(front_ops, back_ops);

        const bool stencil_clear = regs.depth_render_control.stencil_clear_enable;
        const auto front = regs.stencil_ref_front;
        const auto back = use_back ? regs.stencil_ref_back : regs.stencil_ref_front;
        // GCN REPLACE_OP writes DB_STENCILREFMASK.STENCILOPVAL, so a face whose stencil ops
        // include ReplaceOp takes its Vulkan reference from op_val.
        const auto& sc = regs.stencil_control;
        const auto uses_op_val = [](AmdGpu::StencilFunc fail, AmdGpu::StencilFunc zpass,
                                    AmdGpu::StencilFunc zfail) {
            return fail == AmdGpu::StencilFunc::ReplaceOp ||
                   zpass == AmdGpu::StencilFunc::ReplaceOp ||
                   zfail == AmdGpu::StencilFunc::ReplaceOp;
        };
        const bool front_op =
            uses_op_val(sc.stencil_fail_front, sc.stencil_zpass_front, sc.stencil_zfail_front);
        const bool back_op =
            use_back ? uses_op_val(sc.stencil_fail_back, sc.stencil_zpass_back, sc.stencil_zfail_back)
                     : front_op;
        const auto ref_conflict = [](AmdGpu::CompareFunc func, const AmdGpu::StencilRefMask& ref) {
            return func != AmdGpu::CompareFunc::Always && func != AmdGpu::CompareFunc::Never &&
                   ref.stencil_test_val != ref.stencil_op_val;
        };
        if ((front_op && ref_conflict(regs.depth_control.stencil_ref_func, front)) ||
            (back_op && use_back &&
             ref_conflict(regs.depth_control.stencil_bf_func, back))) {
            LOG_WARNING(Render_Vulkan, "Stencil test requires test_val while ReplaceOp requires "
                                       "op_val; the stencil test will use op_val");
        }
        dynamic_state.SetStencilReferences(front_op ? front.stencil_op_val : front.stencil_test_val,
                                           back_op ? back.stencil_op_val : back.stencil_test_val);
        dynamic_state.SetStencilWriteMasks(!stencil_clear ? front.stencil_write_mask : 0U,
                                           !stencil_clear ? back.stencil_write_mask : 0U);
        dynamic_state.SetStencilCompareMasks(front.stencil_mask, back.stencil_mask);
    }
}

void Rasterizer::UpdatePrimitiveState(const bool is_indexed) const {
    const auto& regs = Regs();
    auto& dynamic_state = scheduler.GetDynamicState();

    const auto is_list_topology = [](const AmdGpu::PrimitiveType type) {
        const auto topology = LiverpoolToVK::PrimitiveType(type);
        return topology == vk::PrimitiveTopology::ePointList ||
               topology == vk::PrimitiveTopology::eLineList ||
               topology == vk::PrimitiveTopology::eTriangleList ||
               topology == vk::PrimitiveTopology::eLineListWithAdjacency ||
               topology == vk::PrimitiveTopology::eTriangleListWithAdjacency;
    };
    const auto is_patch_list_topology = [](const AmdGpu::PrimitiveType type) {
        // Quad and rect lists are emulated using tessellation.
        return type == AmdGpu::PrimitiveType::PatchPrimitive ||
               type == AmdGpu::PrimitiveType::QuadList || type == AmdGpu::PrimitiveType::RectList;
    };

    const auto prim_restart =
        (regs.enable_primitive_restart & 1) != 0 &&
        (instance.IsListRestartSupported() || !is_list_topology(regs.primitive_type)) &&
        (instance.IsPatchListRestartSupported() || !is_patch_list_topology(regs.primitive_type));
    ASSERT_MSG(!is_indexed || !prim_restart || regs.primitive_restart_index == 0xFFFF ||
                   regs.primitive_restart_index == 0xFFFFFFFF,
               "Primitive restart index other than -1 is not supported yet");

    const auto cull_mode = LiverpoolToVK::IsPrimitiveCulled(regs.primitive_type)
                               ? LiverpoolToVK::CullMode(regs.polygon_control.CullingMode())
                               : vk::CullModeFlagBits::eNone;
    const auto front_face = LiverpoolToVK::FrontFace(regs.polygon_control.front_face);

    dynamic_state.SetPrimitiveRestartEnabled(prim_restart);
    dynamic_state.SetRasterizerDiscardEnabled(regs.clipper_control.dx_rasterization_kill);
    dynamic_state.SetCullMode(cull_mode);
    dynamic_state.SetFrontFace(front_face);
}

void Rasterizer::UpdateRasterizationState() const {
    const auto& regs = Regs();
    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetLineWidth(regs.line_control.Width());
}

void Rasterizer::UpdateColorBlendingState(const GraphicsPipeline* pipeline) const {
    const auto& regs = Regs();
    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetBlendConstants(regs.blend_constants);
    dynamic_state.SetColorWriteMasks(pipeline->GetGraphicsKey().write_masks);
    dynamic_state.SetAttachmentFeedbackLoopEnabled(attachment_feedback_loop);
}

void Rasterizer::ScopeMarkerBegin(const std::string_view& str, bool from_guest) {
    DrainDrawPipe();
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
        .pLabelName = str.data(),
    });
}

void Rasterizer::ScopeMarkerEnd(bool from_guest) {
    DrainDrawPipe();
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.endDebugUtilsLabelEXT();
}

void Rasterizer::ScopedMarkerInsert(const std::string_view& str, bool from_guest) {
    DrainDrawPipe();
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.insertDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
        .pLabelName = str.data(),
    });
}

void Rasterizer::ScopedMarkerInsertColor(const std::string_view& str, const u32 color,
                                         bool from_guest) {
    DrainDrawPipe();
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.insertDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
        .pLabelName = str.data(),
        .color = std::array<f32, 4>(
            {(f32)((color >> 16) & 0xff) / 255.0f, (f32)((color >> 8) & 0xff) / 255.0f,
             (f32)(color & 0xff) / 255.0f, (f32)((color >> 24) & 0xff) / 255.0f})});
}

std::thread::id Rasterizer::GetGpuCommandProcessorThread() {
    return liverpool->GetGpuCommandProcessorThread();
}

#if defined(__linux__) || defined(_WIN32)
u32 Rasterizer::GetGpuCommandProcessorThreadId() {
    return liverpool->GetGpuCommandProcessorThreadId();
}
#endif

} // namespace Vulkan

namespace Vulkan {

void Rasterizer::MarkPass(const GraphicsPipeline* pipeline, const RenderState& state) {
    auto* profiler = GpuProfiler::Get();
    if (!profiler || !scheduler.WillBeginRendering(state)) {
        return;
    }
    const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
    const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
    std::array<u64, AmdGpu::NUM_COLOR_BUFFERS + 6> parts{};
    parts[0] = state.width | u64(state.height) << 32;
    parts[1] = vs.pgm_hash;
    parts[2] = ps ? ps->pgm_hash : 0;
    parts[3] = db_desc.first ? u64(texture_cache.GetImage(db_desc.first).info.pixel_format) : 0;
    for (u32 cb = 0; cb < state.num_color_attachments && cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        parts[4 + cb] = cb_descs[cb].first
                            ? u64(texture_cache.GetImage(cb_descs[cb].first).info.pixel_format) + 1
                            : 0;
    }
    const u64 key = XXH3_64bits(parts.data(), sizeof(parts));
    profiler->Mark(key, [&] {
        std::string targets;
        for (u32 cb = 0; cb < state.num_color_attachments; ++cb) {
            targets += cb_descs[cb].first
                           ? vk::to_string(texture_cache.GetImage(cb_descs[cb].first).info.pixel_format)
                           : std::string{"-"};
            targets += ' ';
        }
        return fmt::format("pass {}x{} [{}] depth {} vs {:016x} ps {:016x}", state.width,
                           state.height, targets,
                           db_desc.first ? vk::to_string(
                                               texture_cache.GetImage(db_desc.first).info.pixel_format)
                                         : std::string{"-"},
                           vs.pgm_hash, ps ? ps->pgm_hash : 0);
    });
}

void Rasterizer::NoteFrameStart() {
    if (auto* profiler = GpuProfiler::Get()) {
        profiler->BeginFrame();
    }
    const u64 frame = BbStats::gpu_frames.fetch_add(1, std::memory_order_relaxed) + 1;
    // BB_BUFFER_STATS=1: how many earlier frames the GPU has not finished when the GPU thread
    // starts a frame — the lag that decides whether guest memory can be read in place.
    static const bool stats = [] {
        const char* value = std::getenv("BB_BUFFER_STATS");
        return value && value[0] == '1';
    }();
    if (!stats) {
        return;
    }
    static std::array<u64, 16> frame_ticks{};
    static std::array<u64, 17> lag_histogram{};
    u32 lag = 0;
    for (u32 back = 1; back < frame_ticks.size() && back < frame; ++back) {
        const u64 tick = frame_ticks[(frame - back) % frame_ticks.size()];
        if (tick && !scheduler.IsFree(tick)) {
            lag = back;
        }
    }
    ++lag_histogram[lag];
    frame_ticks[frame % frame_ticks.size()] = scheduler.CurrentTick();
    if (frame % 600 == 0) {
        std::printf("GPU lag at frame start (frames not finished: count):");
        for (u32 i = 0; i < lag_histogram.size(); ++i) {
            if (lag_histogram[i]) {
                std::printf(" %u:%llu", i, static_cast<unsigned long long>(lag_histogram[i]));
            }
        }
        std::printf("\n");
        lag_histogram = {};
    }
}

} // namespace Vulkan

namespace Vulkan {

// bbport (native batch, offline experiment): see vk_rasterizer.h NativeBatch.
bool Rasterizer::NativeBatchEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_NATIVE_BATCH");
        return env && env[0] == '1';
    }();
    return enabled;
}

bool Rasterizer::NativeBatchShader(u64 pgm_hash) {
    static const std::vector<u32> shaders = [] {
        std::vector<u32> list;
        const char* env = std::getenv("BB_NATIVE_BATCH_SHADERS");
        for (const char* p = env ? env : "8f067540"; *p;) {
            char* end;
            const u32 value = u32(std::strtoul(p, &end, 16));
            if (end == p) {
                break;
            }
            list.push_back(value);
            p = *end == ',' ? end + 1 : end;
        }
        return list;
    }();
    return std::ranges::find(shaders, u32(pgm_hash)) != shaders.end();
}

void Rasterizer::EndNativeRun() {
    if (!native_run_open) {
        return;
    }
    native_run_open = false;
    if (!UseDrawPipe()) {
        return;
    }
    const u32 total = sizeof(TaskPacket) + AlignPacket(1);
    u8* out = draw_pipe->Begin(total);
    *reinterpret_cast<TaskPacket*>(out) = {PacketKind::Task, 1, &EndNativeRunTask};
    out[sizeof(TaskPacket)] = 0;
    draw_pipe->Commit(total);
}

bool Rasterizer::DeferToNativeBatch(OrderedTask task, const u8* data, u32 size) {
    if (!native_batch.count || task != native_batch_deferrable) {
        return false;
    }
    native_batch.deferred.emplace_back(task, u32(native_batch.deferred_data.size()));
    native_batch.deferred_data.insert(native_batch.deferred_data.end(), data, data + size);
    ++native_batch.fences;
    return true;
}

bool Rasterizer::AppendNativeBatch(const ComputePipeline* pipeline) {
    // perf11: why dispatches did not join a batch (printed every 5 s): no batched variant or not
    // one workgroup, split workgroups, special buffer, empty V#, read-back/GPU data/big input,
    // two arenas.
    static std::array<u64, 7> bail{};
    static u64 appended = 0;
    static auto bail_window = std::chrono::steady_clock::now();
    if (const auto now = std::chrono::steady_clock::now(); now - bail_window >= std::chrono::seconds(5)) {
        std::printf("Native batch bail-outs (5 s): appended %llu, variant/shape %llu, split %llu, special "
                    "%llu, empty %llu, input %llu, arenas %llu\n",
                    (unsigned long long)appended, (unsigned long long)bail[0], (unsigned long long)bail[1],
                    (unsigned long long)bail[2], (unsigned long long)bail[3], (unsigned long long)bail[4],
                    (unsigned long long)bail[5]);
        bail = {};
        appended = 0;
        bail_window = now;
    }
    auto& b = native_batch;
    u64 t_last = __rdtsc();
    const auto lap_time = [&](u32 slot) {
        const u64 now = __rdtsc();
        g_append_cycles[slot].fetch_add(now - t_last, std::memory_order_relaxed);
        t_last = now;
    };
    const ComputePipeline* batched = pipeline_cache.FindBatchedComputePipeline(pipeline);
    const auto& cs_program = CsRegs();
    if (!batched || cs_program.dim_x != 1 || cs_program.dim_y != 1 || cs_program.dim_z != 1) {
        ++bail[0];
        return false;
    }
    const auto& cs = pipeline->GetStage(Shader::SwStage::Compute);
    // Split workgroups (cta_split.h, Shader::WorkgroupSplit) need more workgroups than the batch dispatches.
    const Shader::HwComputeRuntimeInfo hw_cs = {
        .workgroup_size = {cs_program.num_thread_x.full, cs_program.num_thread_y.full,
                           cs_program.num_thread_z.full},
        .indirect = false,
    };
    if (Shader::IsSplitCtaProgram(cs.pgm_hash) || Shader::WorkgroupSplit(cs.cs_split_eligible, hw_cs) > 1) {
        ++bail[1];
        return false;
    }
    const u32 num_buffers = static_cast<u32>(cs.buffers.size());
    const auto flat = cs.FlatUserData();
    const u32 num_ud = cs.ud_mask.NumRegs();
    const u32 stride = num_buffers + num_ud + static_cast<u32>(flat.size());
    constexpr u32 MaxObjects = 256;

    // This object's buffers; any buffer the batch cannot carry leaves it to DispatchRecord.
    std::array<VAddr, Shader::NUM_BUFFERS> address{};
    std::array<u64, Shader::NUM_BUFFERS> size{};
    for (u32 i = 0; i < num_buffers; ++i) {
        const auto& desc = cs.buffers[i];
        if (desc.buffer_type == Shader::BufferType::Flatbuf) {
            continue;
        }
        if (desc.IsSpecial()) {
            ++bail[2];
            return false;
        }
        const auto sharp = desc.GetSharp(cs);
        if (!sharp.base_address || !sharp.GetSize()) {
            ++bail[3];
            return false;
        }
        size[i] = memory->ClampRangeSize(sharp.base_address, sharp.GetSize());
        // Written typed views end at their last record's element (tight writes, as BindBuffers
        // tracks them): U3's interleaved vertex views otherwise overlap the next object.
        if (desc.is_written && desc.is_formatted && sharp.GetStride() && sharp.num_records) {
            const u32 element = AmdGpu::NumBitsPerBlock(sharp.GetDataFmt()) / 8;
            if (element && element <= sharp.GetStride()) {
                size[i] = std::min<u64>(size[i], u64(sharp.GetStride()) * (sharp.num_records - 1) +
                                                     element);
            }
        }
        if (!size[i] || (desc.is_written && size[i] <= 64) ||
            (!desc.is_written &&
             (size[i] > VideoCore::BufferCache::STREAM_THRESHOLD ||
              buffer_cache.IsRegionGpuModified(sharp.base_address, size[i])))) {
            ++bail[4];
            return false; // read-backs, GPU data and big inputs go the usual way
        }
        address[i] = sharp.base_address;
    }
    lap_time(0);
    // Groups of this object's buffers that overlap or lie close: one obtain each, as BindBuffers
    // does (written: overlapping views; read-only: neighbours with gaps up to 4 KiB, 64 KiB).
    struct Group {
        VAddr lo, hi;
        bool written;
    };
    boost::container::static_vector<Group, Shader::NUM_BUFFERS> groups;
    std::array<u32, Shader::NUM_BUFFERS> group_of{};
    {
        std::array<u32, Shader::NUM_BUFFERS> order{};
        u32 n = 0;
        for (u32 i = 0; i < num_buffers; ++i) {
            if (address[i]) {
                order[n++] = i;
            }
        }
        std::sort(order.begin(), order.begin() + n,
                  [&](u32 x, u32 y) { return address[x] < address[y]; });
        for (u32 k = 0; k < n; ++k) {
            const u32 i = order[k];
            const bool written = cs.buffers[i].is_written;
            const VAddr end = address[i] + size[i];
            Group* last = nullptr;
            for (auto& g : groups) {
                if (g.written == written &&
                    (written ? address[i] < g.hi
                             : address[i] <= g.hi + 4_KB && std::max(g.hi, end) - g.lo <= 64_KB)) {
                    last = &g;
                }
            }
            if (last) {
                last->hi = std::max(last->hi, end);
            } else {
                groups.push_back({address[i], end, written});
                last = &groups.back();
            }
            group_of[i] = u32(last - groups.data());
        }
    }
    // Another program or shape, a full batch, another arena, or a hazard with the objects
    // already in the batch: the batch goes first.
    u32 reason = !b.count                                  ? 0
                 : b.base != pipeline || b.stride != stride ? 4
                 : b.count >= MaxObjects                    ? 5
                                                            : 0;
    bool fits = b.count && !reason;
    u64 arena_key = ~u64{0};
    for (const auto& g : groups) {
        if (!g.written) {
            continue;
        }
        const u64 key = buffer_cache.ArenaKey(g.lo);
        if (buffer_cache.ArenaKey(g.hi - 1) != key ||
            (arena_key != ~u64{0} && key != arena_key)) {
            ++bail[5];
            return false; // an object over two arenas: the usual way
        }
        arena_key = key;
    }
    if (fits && arena_key != ~u64{0} && b.arena_key != ~u64{0} && arena_key != b.arena_key) {
        fits = false;
        reason = 6;
    }
    const auto overlaps = [](const std::vector<std::pair<VAddr, VAddr>>& ranges, VAddr lo,
                             VAddr hi, VAddr min, VAddr max) {
        if (hi <= min || lo >= max) {
            return false; // outside the bounds: the usual case
        }
        for (const auto& [rlo, rhi] : ranges) {
            if (lo < rhi && rlo < hi) {
                return true;
            }
        }
        return false;
    };
    for (const auto& g : groups) {
        if (!fits) {
            break;
        }
        // A write over anything the batch reads or writes, or a read of what it writes.
        if (overlaps(b.write_ranges, g.lo, g.hi, b.write_min, b.write_max) ||
            (g.written && overlaps(b.read_ranges, g.lo, g.hi, b.read_min, b.read_max))) {
            fits = false;
            reason = 7;
        }
    }
    const auto start_batch = [&] {
        b.base = pipeline;
        b.batched = batched;
        b.num_buffers = num_buffers;
        b.stride = stride;
        b.table.assign(1, stride);
        b.addresses.clear();
        b.stream_offsets.clear();
        b.stream_lo = ~u64{0};
        b.stream_hi = 0;
        b.read_ranges.clear();
        b.write_ranges.clear();
        b.read_min = b.write_min = ~VAddr{0};
        b.read_max = b.write_max = 0;
        b.arena_key = ~u64{0};
        b.ring_mode = false;
        b.written.assign(num_buffers, 0);
        for (u32 i = 0; i < num_buffers; ++i) {
            b.written[i] = cs.buffers[i].is_written;
        }
    };
    ++appended;
    lap_time(1);
    if (!fits) {
        FlushNativeBatch(reason);
        start_batch();
    }
    lap_time(2);
    // BB_NB_RING: read-only inputs the ring collector already copied into the constant ring are
    // used from there (one view of the ring for the batch) instead of being streamed again here
    // on stage B. All of an object's inputs or none; a batch does not mix the two.
    static const bool nb_ring = [] {
        const char* env = std::getenv("BB_NB_RING");
        return !(env && env[0] == '0');
    }();
    std::array<u64, Shader::NUM_BUFFERS> ring_offset{};
    bool all_ring = nb_ring && ring_collector && num_ring_stages;
    u64 ring_lo = ~u64{0}, ring_hi = 0;
    for (u32 i = 0; i < num_buffers && all_ring; ++i) {
        if (!address[i] || cs.buffers[i].is_written) {
            continue;
        }
        const RingBinding* r = FindRingBinding(cs, i);
        if (!r || r->address != address[i] || r->size < size[i]) {
            all_ring = false;
            break;
        }
        ring_offset[i] = r->offset;
        ring_lo = std::min(ring_lo, r->offset);
        ring_hi = std::max(ring_hi, r->offset + size[i]);
    }
    if (b.count && (b.ring_mode != all_ring ||
                    (all_ring && std::max(b.stream_hi, ring_hi) -
                                         std::min(b.stream_lo, ring_lo) > 16_MB))) {
        FlushNativeBatch(9); // the other kind of inputs, or the ring wrapped
        start_batch();
    }
    if (!b.count) {
        b.ring_mode = all_ring;
    }
    // The read-only inputs are streamed now: copies of consecutive objects lie side by side in
    // the stream buffer, so one view of it serves every object of the batch. A copy streamed
    // earlier in this command buffer (the stream memo) may lie below: the view grows down.
    // Written ranges are obtained at the flush (merged runs; the fences wait for it anyway).
    auto& stream = buffer_cache.GetStreamBuffer();
    std::array<u64, Shader::NUM_BUFFERS> group_offset{};
    u64 lap = ~u64{0};
    for (u32 g = 0; g < groups.size() && !all_ring; ++g) {
        if (groups[g].written) {
            continue;
        }
        const auto [buffer, offset] = buffer_cache.ObtainBuffer(
            groups[g].lo, u32(groups[g].hi - groups[g].lo), false, false, 64_KB);
        if (buffer != &stream || (lap != ~u64{0} && stream.Laps() != lap)) {
            return false; // not streamed after all, or its own copies straddle a lap
        }
        lap = stream.Laps();
        group_offset[g] = offset;
    }
    if (b.count && lap != ~u64{0} && lap != b.stream_lap) {
        FlushNativeBatch(8); // a new lap of the stream buffer: the batch so far goes first
        start_batch();
    }
    if (lap != ~u64{0}) {
        b.stream_lap = lap;
    }
    lap_time(3);
    if (arena_key != ~u64{0}) {
        b.arena_key = arena_key;
    }
    for (u32 g = 0; g < groups.size(); ++g) {
        if (groups[g].written) {
            b.write_ranges.emplace_back(groups[g].lo, groups[g].hi);
            b.write_min = std::min(b.write_min, groups[g].lo);
            b.write_max = std::max(b.write_max, groups[g].hi);
        } else {
            b.read_ranges.emplace_back(groups[g].lo, groups[g].hi);
            b.read_min = std::min(b.read_min, groups[g].lo);
            b.read_max = std::max(b.read_max, groups[g].hi);
            if (!all_ring) {
                b.stream_lo = std::min(b.stream_lo, group_offset[g]);
                b.stream_hi =
                    std::max(b.stream_hi, group_offset[g] + (groups[g].hi - groups[g].lo));
            }
        }
    }
    if (all_ring && ring_hi) {
        b.stream_lo = std::min(b.stream_lo, ring_lo);
        b.stream_hi = std::max(b.stream_hi, ring_hi);
    }
    for (u32 i = 0; i < num_buffers; ++i) {
        u64 offset = 0;
        if (address[i] && !cs.buffers[i].is_written) {
            const u32 g = group_of[i];
            offset = all_ring ? ring_offset[i] : group_offset[g] + (address[i] - groups[g].lo);
        }
        b.addresses.push_back(address[i]);
        b.stream_offsets.push_back(offset); // written: resolved at the flush
        b.table.push_back(0);               // the offset, at the flush
    }
    const auto ud = cs.UserData();
    for (u32 mask = cs.ud_mask.mask; mask;) {
        const u32 index = std::countr_zero(mask);
        mask &= ~(1U << index);
        b.table.push_back(ud[index]);
    }
    b.table.insert(b.table.end(), flat.begin(), flat.end());
    if (upscaler->Enabled()) {
        upscaler->OnDispatch(cs.pgm_hash);
    }
    lap_time(4);
    ++b.count;
    ++b.objects;
    return true;
}

void Rasterizer::FlushNativeBatch(u32 reason) {
    auto& b = native_batch;
    if (!b.count) {
        return;
    }
    ++b.flush_reasons[std::min<u32>(reason, 9)];
    FrameCapture::Poll();
    scheduler.PopPendingOperations();
    set_write_index = 0;
    set_writes.clear();
    buffer_infos.clear();
    image_infos.clear();
    bound_images.clear();
    const u64 alignment = instance.StorageMinAlignment();
    // Read-only: one view of the stream buffer over every object's copies.
    auto& stream = buffer_cache.GetStreamBuffer();
    const u64 stream_aligned = Common::AlignDown(b.stream_lo, alignment);
    const u64 stream_bytes = b.stream_hi > b.stream_lo ? b.stream_hi - stream_aligned : 0;
    // BB_NB_RING: the constant ring (host-written, read-only on the GPU: no barrier).
    const vk::Buffer read_handle = b.ring_mode ? constant_ring->Handle() : stream.Handle();
    if (stream_bytes && !b.ring_mode) {
        needs_barrier |= runtime.IsBufferAccessed(&stream, b.stream_lo,
                                                  b.stream_hi - b.stream_lo, false);
        bound_buffers.emplace_back(&stream, b.stream_lo, b.stream_hi - b.stream_lo, false);
    }
    // Written: the objects' outputs merged into runs (touching or overlapping), one obtain per
    // run; every run lies in the batch's arena, one buffer, viewed from the lowest to the highest.
    struct Run {
        VAddr lo, hi;
        u64 offset;
    };
    std::vector<Run> runs;
    {
        auto ranges = b.write_ranges;
        std::sort(ranges.begin(), ranges.end());
        for (const auto& [lo, hi] : ranges) {
            if (!runs.empty() && lo <= runs.back().hi) {
                runs.back().hi = std::max(runs.back().hi, hi);
            } else {
                runs.push_back({lo, hi, 0});
            }
        }
    }
    const VideoCore::Buffer* written_buffer = nullptr;
    u64 written_lo = ~u64{0}, written_hi = 0;
    for (auto& run : runs) {
        const auto [buffer, offset] = buffer_cache.ObtainBuffer(run.lo, u32(run.hi - run.lo), true);
        texture_cache.InvalidateMemoryFromGPU(run.lo, run.hi - run.lo);
        ASSERT_MSG(!written_buffer || buffer == written_buffer,
                   "Native batch: outputs in two buffers of one arena");
        written_buffer = buffer;
        run.offset = offset;
        written_lo = std::min(written_lo, offset);
        written_hi = std::max(written_hi, offset + (run.hi - run.lo));
    }
    const u64 written_aligned = written_buffer ? Common::AlignDown(written_lo, alignment) : 0;
    if (written_buffer) {
        needs_barrier |=
            runtime.IsBufferAccessed(written_buffer, written_lo, written_hi - written_lo, true);
        bound_buffers.emplace_back(written_buffer, written_lo, written_hi - written_lo, true);
    }
    // Per object, per buffer: the byte offset of its data in its binding.
    for (u32 o = 0; o < b.count; ++o) {
        for (u32 i = 0; i < b.num_buffers; ++i) {
            const u32 at = o * b.num_buffers + i;
            const VAddr address = b.addresses[at];
            if (!address) {
                continue;
            }
            u64 value;
            if (b.written[i]) {
                const auto run = std::upper_bound(runs.begin(), runs.end(), address,
                                                  [](VAddr a, const Run& r) { return a < r.lo; }) -
                                 1;
                value = run->offset + (address - run->lo) - written_aligned;
            } else {
                value = b.stream_offsets[at] - stream_aligned;
            }
            b.table[1 + o * b.stride + i] = u32(value);
        }
    }
    const auto& cs = b.batched->GetStage(Shader::SwStage::Compute);
    push_data = MakeUserData(Regs());
    set_writes.resize(b.num_buffers);
    for (u32 i = 0; i < b.num_buffers; ++i) {
        const auto& desc = cs.buffers[i];
        if (desc.buffer_type == Shader::BufferType::Flatbuf) {
            const u32 bytes = u32(b.table.size() * sizeof(u32));
            const u64 offset = stream.Copy(b.table.data(), bytes, alignment);
            buffer_infos.emplace_back(stream.Handle(), offset, bytes);
        } else if (b.written[i]) {
            buffer_infos.emplace_back(written_buffer->Handle(), written_aligned,
                                      std::max<u64>(written_hi - written_aligned, 4));
        } else {
            buffer_infos.emplace_back(read_handle, stream_aligned,
                                      std::max<u64>(stream_bytes, 4));
        }
        auto& write = set_writes[set_write_index++];
        write.dstSet = VK_NULL_HANDLE;
        write.dstBinding = i;
        write.dstArrayElement = 0;
        write.descriptorCount = 1;
        write.descriptorType = vk::DescriptorType::eStorageBuffer;
        write.pBufferInfo = &buffer_infos.back();
    }
    if (needs_barrier) {
        runtime.FlushBarriers(GuestSync::SiteBatch);
    }
    scheduler.EndRendering();
    b.batched->BindResources(set_writes, push_data);
    const vk::Pipeline handle = b.batched->Handle();
    const u32 groups = b.count;
    scheduler.Record([handle, groups](vk::CommandBuffer cmdbuf) {
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, handle);
        cmdbuf.dispatch(groups, 1, 1);
    });
    ResetBindings(true);
    scheduler.KickRecording();
    ++b.batches;
    // The fences held back, in order, now that the batch is recorded.
    auto deferred = std::move(b.deferred);
    auto deferred_data = std::move(b.deferred_data);
    b.deferred.clear();
    b.deferred_data.clear();
    b.count = 0;
    b.base = nullptr;
    for (const auto& [task, at] : deferred) {
        task(*this, deferred_data.data() + at);
    }
    static auto window = std::chrono::steady_clock::now();
    if (const auto now = std::chrono::steady_clock::now(); now - window >= std::chrono::seconds(5)) {
        std::printf("Native batch: %llu objects in %llu batches (%.1f each), %llu fences held "
                    "back (5 s)\n",
                    static_cast<unsigned long long>(b.objects),
                    static_cast<unsigned long long>(b.batches),
                    b.batches ? double(b.objects) / b.batches : 0.0,
                    static_cast<unsigned long long>(b.fences));
        std::printf("Native batch flushes (5 s): end of run %llu, task %llu, packet %llu, "
                    "dispatch %llu, shape %llu, full %llu, arena %llu, hazard %llu, stream lap "
                    "%llu\n",
                    (unsigned long long)b.flush_reasons[0], (unsigned long long)b.flush_reasons[1],
                    (unsigned long long)b.flush_reasons[2], (unsigned long long)b.flush_reasons[3],
                    (unsigned long long)b.flush_reasons[4], (unsigned long long)b.flush_reasons[5],
                    (unsigned long long)b.flush_reasons[6], (unsigned long long)b.flush_reasons[7],
                    (unsigned long long)b.flush_reasons[8]);
        b.flush_reasons = {};
        b.objects = b.batches = b.fences = 0;
        window = now;
    }
}

} // namespace Vulkan
