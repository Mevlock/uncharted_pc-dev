// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <thread>
#include <array>
#include <map>
#include <unordered_map>
#include <mutex>
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <magic_enum/magic_enum.hpp>
#include <xxhash.h>
#include "bbport_copy.h"
#include "bbport_toggles.h"
#include "common/thread.h"
#include "core/libraries/videoout/game_frame.h"
#include "common/scope_exit.h"
#include "video_core/landing_gate.h"
#include "common/alignment.h"
#include "core/memory.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/buffer_cache/memory_tracker.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_vram.h"
#include "video_core/renderer_vulkan/vk_draw_pipe.h"
#include "video_core/texture_cache/texture_cache.h"

#include <vk_mem_alloc.h>
#include <cstdio>
#include <cstring>
// src/runtime_memory.c: guest memory through the backing mapping (no protection faults).
extern "C" int runtime_memory_read_backing(uintptr_t address, void* out, uint64_t size);
extern "C" void runtime_output_flush(void); // probe.c: console output written before the process ends
#ifdef _WIN32
#include <windows.h>
#endif

// bbport: the crash report's recent events (shim/bbport_crash_events.cpp)
extern "C" void bb_crash_event(const char* what, unsigned long long a, unsigned long long b);

namespace Vulkan {
extern void (*g_gpu_crash_context)();
extern void (*g_gpu_crash_address)(u64);
extern void (*g_gpu_stall_context)();
}

extern "C" char __ImageBase; // the executable's load address (PE linkers define it)

namespace Vulkan {
extern void (*g_drain_draw_pipe)(); // vk_scheduler.cpp
}

namespace VideoCore {

namespace {
// bbport (device-loss build): when each give-back window (ReleaseArenaBlocks, WatchArenaBlocks)
// was last given back and whether it is watched, by first block; written at give-back rate.
struct GiveBackNote {
    u64 end_block;
    s64 released_ns; ///< steady clock (0: never released)
    bool watched;
};
std::mutex give_back_mutex;
std::map<u64, GiveBackNote> give_back_notes;
std::vector<VAddr> low32_candidates; ///< guest addresses CheckLow32 found (for DumpArenas)

s64 SteadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void NoteGiveBack(u64 first_block, u64 end_block, bool released, bool watched) {
    std::scoped_lock lk{give_back_mutex};
    auto& note = give_back_notes[first_block];
    note.end_block = end_block;
    note.watched = watched;
    if (released) {
        note.released_ns = SteadyNowNs();
    }
}

u32 ThreadIdNow() {
#ifdef _WIN32
    return GetCurrentThreadId();
#else
    return static_cast<u32>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
}

// bbport (device-loss build): the last 128 arena events (R ensure-resident, G give-back, W watch,
// U unwatch, P page-table slice, S sparse bind submission) with block range, tick and thread.
struct ArenaEvent {
    s64 ns;
    u64 first_block, end_block, tick;
    u32 thread;
    char kind;
};
constexpr u64 ArenaEventRing = 128;
std::array<ArenaEvent, ArenaEventRing> arena_events{};
std::atomic<u64> arena_event_count{0};

void NoteArenaEvent(char kind, u64 first_block, u64 end_block) {
    const u64 i = arena_event_count.fetch_add(1, std::memory_order_relaxed);
    arena_events[i % ArenaEventRing] = {SteadyNowNs(), first_block, end_block,
                                        g_gpu_write_done_tick ? g_gpu_write_done_tick() - 1 : 0,
                                        ThreadIdNow(), kind};
}

// bbport (device-loss build): page table writes (and so scheduler.Record) from a thread that is
// neither the GPU command thread (stage A) nor the draw recording thread (stage B): counted,
// logged the first time and then at most once a minute.
std::atomic<u64> off_thread_table_writes{0};
std::atomic<s64> off_thread_logged_ns{0};

void NoteOffThread(const char* function) {
    if (AmdGpu::Liverpool::OnProcessorThread() || Vulkan::DrawPipe::OnStageB()) {
        return;
    }
    const u64 n = off_thread_table_writes.fetch_add(1, std::memory_order_relaxed) + 1;
    const s64 now = SteadyNowNs();
    s64 last = off_thread_logged_ns.load(std::memory_order_relaxed);
    if ((n == 1 || now - last >= 60'000'000'000ll) &&
        off_thread_logged_ns.compare_exchange_strong(last, now)) {
        char thread_name[64] = "?";
#ifdef _WIN32
        PWSTR description = nullptr;
        if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &description)) && description) {
            WideCharToMultiByte(CP_UTF8, 0, description, -1, thread_name, sizeof(thread_name),
                                nullptr, nullptr);
            LocalFree(description);
        }
#endif
        std::printf("Arena: table write off the GPU thread '%s' (id %u) from %s (%llu so far)\n",
                    thread_name, ThreadIdNow(), function, static_cast<unsigned long long>(n));
    }
}
} // namespace

namespace {
// bbport fix/bda-table-barriers (0.3.6.70.1): every shader reads the BDA page table (get_bda_pointer), but the
// table is bound outside the barrier tracker (vk_rasterizer.cpp, the page table binding), so its copies and fills
// had no barrier against those reads. A reader could see an 8-byte entry half written: the low half of an arena
// address with a high half of 0 (or the reverse on a give-back), a pointer below 4 GiB and a device lost ("read of
// an invalid address" with no buffer near it; player reports 12-08, RTX 3060 Laptop and RTX 4070 SUPER). Each table
// write now waits for all earlier work and finishes before any later command reads.
void BdaTableBarrier(Vulkan::Scheduler& scheduler, bool before_write) {
    scheduler.EndRendering();
    scheduler.Record([before_write](vk::CommandBuffer cmdbuf) {
        const vk::MemoryBarrier2 barrier =
            before_write
                ? vk::MemoryBarrier2{
                      .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                      .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                      .dstStageMask = vk::PipelineStageFlagBits2::eAllTransfer,
                      .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
                  }
                : vk::MemoryBarrier2{
                      .srcStageMask = vk::PipelineStageFlagBits2::eAllTransfer,
                      .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                      .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                      .dstAccessMask = vk::AccessFlagBits2::eMemoryRead,
                  };
        cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &barrier});
    });
}
} // namespace

namespace {
// bbport: deferred raycaster copies (landing_gate.h). The instance is cleared and the stopping
// flag set first thing in ~BufferCache: every wait on the landing thread is released then.
std::atomic<BufferCache*> land_instance{nullptr};
std::atomic<bool> land_stopping{false};
} // namespace

static constexpr size_t GDS_BUFFER_SIZE = 64_KB;
static constexpr size_t STREAM_BUFFER_SIZE = 128_MB;

static constexpr auto ARENA_USAGE =
    vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eTransferDst |
    vk::BufferUsageFlagBits::eUniformBuffer | vk::BufferUsageFlagBits::eStorageBuffer |
    vk::BufferUsageFlagBits::eIndexBuffer | vk::BufferUsageFlagBits::eVertexBuffer |
    vk::BufferUsageFlagBits::eIndirectBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress;

std::optional<u32> FindMemoryType(const vk::PhysicalDeviceMemoryProperties& properties,
                                  vk::MemoryPropertyFlags wanted, u32 memory_type_bits) {
    for (u32 i = 0; i < properties.memoryTypeCount; ++i) {
        if (((memory_type_bits >> i) & 1) == 0) {
            continue;
        }
        const auto flags = properties.memoryTypes[i].propertyFlags;
        if ((flags & wanted) == wanted) {
            return i;
        }
    }
    return std::nullopt;
}

struct BufferCache::SideQueue {
    static constexpr u64 StagingSize = 4_MB;
    /// Read-backs in flight at once: guest threads wait for theirs while the GPU thread goes on
    /// (BeginSideDownload / WaitSideDownload / FinishSideDownload).
    static constexpr u32 NumSlots = 4;

    struct Slot {
        Slot(const Vulkan::Instance& instance, vk::Device device)
            : staging{instance, 0, StagingSize, MemoryType::HostCached, "Side queue download"} {
            pool = Vulkan::Check(device.createCommandPoolUnique({
                .flags = vk::CommandPoolCreateFlagBits::eTransient,
                .queueFamilyIndex = instance.GetSideQueueFamilyIndex(),
            }));
            cmdbuf = Vulkan::Check(device.allocateCommandBuffers({
                                       .commandPool = *pool,
                                       .level = vk::CommandBufferLevel::ePrimary,
                                       .commandBufferCount = 1,
                                   }))
                         .front();
            fence = Vulkan::Check(device.createFenceUnique({}));
        }
        Buffer staging;
        vk::UniqueCommandPool pool;
        vk::CommandBuffer cmdbuf;
        vk::UniqueFence fence;
        bool busy = false;
    };

    SideQueue(const Vulkan::Instance& instance, vk::Queue queue_)
        : device{instance.GetDevice()}, queue{queue_} {
        for (u32 i = 0; i < NumSlots; ++i) {
            slots.push_back(std::make_unique<Slot>(instance, device));
        }
    }

    Slot* Acquire() {
        std::scoped_lock lk{mutex};
        for (auto& slot : slots) {
            if (!slot->busy) {
                slot->busy = true;
                return slot.get();
            }
        }
        return nullptr;
    }
    void Release(Slot* slot) {
        std::scoped_lock lk{mutex};
        slot->busy = false;
    }

    vk::Device device;
    vk::Queue queue;
    std::vector<std::unique_ptr<Slot>> slots;
    std::mutex mutex;
    /// the queue: read-backs (GPU thread) and landings (bb:Landing); shared so that
    /// Scheduler::WaitDeviceIdle holds it too
    std::mutex& submit_mutex = Vulkan::g_side_queue_mutex;
};

/// A side queue read-back between its submission (GPU thread) and its completion.
struct BufferCache::SideTicket {
    SideQueue::Slot* slot = nullptr;
    const Buffer* arena = nullptr;
    boost::container::small_vector<VAddr, 16> pages;
    boost::container::small_vector<vk::BufferCopy, 16> copies;
    u64 total = 0;
    u64 write_tick = 0;
    std::chrono::steady_clock::time_point start;
    bool async = false; // BB_ASYNC_TRACE
};

/// bbport: one command buffer's copies of recurring read-back pages (PrefetchRecurringPages).
struct BufferCache::PrefetchBatch {
    static constexpr u64 StagingSize = 2_MB;
    static constexpr u32 NumBatches = 8;

    explicit PrefetchBatch(const Vulkan::Instance& instance)
        : staging{instance, 0, StagingSize, MemoryType::HostCached, "Prefetched read-backs"} {}

    struct Entry {
        VAddr page;
        boost::container::small_vector<std::pair<VAddr, VAddr>, 4> parts; ///< GPU bytes copied
        u64 offset; ///< of the first part in staging; the others follow, 16-byte aligned
    };
    /// The batch's tick as written by the GPU after its copies (Landed): the last 16 bytes of the
    /// staging; the copies stay below MarkSpace.
    static constexpr u64 MarkOffset = StagingSize - 16;
    static constexpr u64 MarkSpace = StagingSize - 256;

    Buffer staging;
    std::vector<Entry> entries;
    u64 tick = 0; ///< the command buffer that copies them (0: unused)
    bool landed = false;      ///< its mark was seen: the copies are in host memory
    bool invalidated = false;
};

/// bbport: a prefetch batch's copies are in host memory (prefetch_mutex held): its tick is done on
/// the GPU, and the batch's tick, written by the GPU after its copies, is there (a safety check).
/// On the U3 horse ride at a 60 cap with combo2's GPU holds (~10 ms between frames) 12% of the
/// copies served were not there yet (the staging still held the batch's previous use; the copy
/// landed ~15 ms later, 2026-11-18, BB_PREFETCH_VERIFY diagnosis): the guest got the last frame but
/// one's GPU bytes of its skinning ring, and single frames had the game's motion blur bursting
/// around Nate. The cause was the batch's tick, one submission too early (PrefetchRecurringPages);
/// the mark stays as a check that a batch is never served before its copies are seen.
bool BufferCache::PrefetchLanded(PrefetchBatch& batch) {
    if (batch.landed) {
        return true;
    }
    if (batch.tick == 0 || !scheduler.IsFree(batch.tick)) {
        return false;
    }
    batch.staging.Invalidate(PrefetchBatch::MarkOffset, 16);
    u32 mark;
    std::memcpy(&mark, batch.staging.mapped_data.data() + PrefetchBatch::MarkOffset, sizeof(mark));
    batch.landed = mark == u32(batch.tick);
    return batch.landed;
}

static void CheckArenaAlignment(u64 gpu, u32 block_shift);

BufferCache::BufferCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                         Vulkan::Runtime& runtime_, AmdGpu::Liverpool* liverpool_,
                         TextureCache& texture_cache_, PageManager& tracker)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_},
      staging_pool{runtime_.GetStagingPool()}, liverpool{liverpool_},
      memory{Core::Memory::Instance()}, texture_cache{texture_cache_},
      memory_tracker{std::make_unique<MemoryTracker>(tracker)},
      stream_buffer{instance, scheduler, MemoryType::Stream, STREAM_BUFFER_SIZE},
      gds_buffer{instance, 0, GDS_BUFFER_SIZE, MemoryType::Stream, "GDS Buffer"},
      memory_semaphore{instance} {
    while (arena_page_bits > MIN_ARENA_PAGE_BITS &&
           (u64{2} << arena_page_bits) > instance.GetMaxBufferSize()) {
        --arena_page_bits;
    }
    arena_page_size = u64{1} << arena_page_bits;
    num_arena_pages = u64{1} << (ADDRESS_SPACE_BITS - arena_page_bits);
    if (arena_page_bits != MAX_ARENA_PAGE_BITS) {
        LOG_INFO(Render_Vulkan, "Buffer arenas of {} MiB (driver buffer limit {} MiB)",
                 arena_page_size >> 20, instance.GetMaxBufferSize() >> 20);
    }
    const std::array families = {instance.GetGraphicsQueueFamilyIndex(),
                                 instance.GetSideQueueFamilyIndex()};
    const bool shared = families[0] != families[1];
    const vk::BufferCreateInfo probe_ci = {
        .flags =
            vk::BufferCreateFlagBits::eSparseBinding | vk::BufferCreateFlagBits::eSparseResidency,
        .size = arena_page_size,
        .usage = ARENA_USAGE,
        .sharingMode = shared ? vk::SharingMode::eConcurrent : vk::SharingMode::eExclusive,
        .queueFamilyIndexCount = shared ? 2u : 0u,
        .pQueueFamilyIndices = shared ? families.data() : nullptr,
    };
    const vk::DeviceBufferMemoryRequirements req_info = {
        .pCreateInfo = &probe_ci,
    };
    const auto device = instance.GetDevice();
    const auto reqs = device.getBufferMemoryRequirements(req_info).memoryRequirements;
    block_size = Common::AlignUp(std::max<u64>(reqs.alignment, MIN_BLOCK_SIZE), reqs.alignment);
    ASSERT_MSG(std::popcount(block_size) == 1, "Sparse block size {} is not a power of 2",
               block_size);
    block_shift = std::bit_width(block_size) - 1;
    blocks_per_arena_page = arena_page_size / block_size;
    blocks_per_arena_page_shift = arena_page_bits - block_shift;
    arena_memory_type_index =
        FindMemoryType(instance.GetMemoryProperties(), vk::MemoryPropertyFlagBits::eDeviceLocal,
                       reqs.memoryTypeBits)
            .value();
    {
        // bbport: system memory for arena blocks when the card is full (EnsureResident).
        const auto& mem_props = instance.GetMemoryProperties();
        const auto wanted = vk::MemoryPropertyFlagBits::eHostVisible |
                            vk::MemoryPropertyFlagBits::eHostCoherent;
        for (u32 i = 0; i < mem_props.memoryTypeCount; ++i) {
            const auto flags = mem_props.memoryTypes[i].propertyFlags;
            if (((reqs.memoryTypeBits >> i) & 1) && (flags & wanted) == wanted &&
                !(flags & vk::MemoryPropertyFlagBits::eDeviceLocal)) {
                arena_host_memory_type_index = i;
                break;
            }
        }
    }

    const u64 bda_pagetable_size =
        (blocks_per_arena_page * num_arena_pages) * sizeof(vk::DeviceAddress);
    fault_manager = std::make_unique<FaultManager>(instance, scheduler, *this, block_shift,
                                                   blocks_per_arena_page * num_arena_pages);
    // fix/memfoot: a sparse page table where unbacked entries read as 0 (BackPageTable).
    {
        const auto sparse_props = instance.GetPhysicalDevice().getProperties().sparseProperties;
        const char* env = std::getenv("BB_BDA_SPARSE");
        bda_sparse = sparse_props.residencyNonResidentStrict && !(env && env[0] == '0') &&
                     !Vulkan::Vram::Legacy();
    }
    if (bda_sparse) {
        bda_pagetable_buffer = std::make_unique<Buffer>(instance, 0, bda_pagetable_size,
                                                        MemoryType::Sparse, "BDA Page Table Buffer");
        const auto reqs = device.getBufferMemoryRequirements(bda_pagetable_buffer->Handle());
        bda_slice_bytes = blocks_per_arena_page * sizeof(vk::DeviceAddress);
        if (!((reqs.memoryTypeBits >> arena_memory_type_index) & 1) || !reqs.alignment ||
            bda_slice_bytes % reqs.alignment != 0) {
            bda_sparse = false;
            bda_pagetable_buffer.reset();
        }
    }
    if (!bda_sparse) {
        bda_pagetable_buffer = std::make_unique<Buffer>(
            instance, 0, bda_pagetable_size, MemoryType::DeviceLocal, "BDA Page Table Buffer");
        runtime.FillBuffer(bda_pagetable_buffer.get(), 0u, bda_pagetable_size, 0u);
        BdaTableBarrier(scheduler, false);
    }
    std::printf("GPU: BDA page table %s (%llu MiB of address space%s)\n",
                bda_sparse ? "sparse: backed per arena page" : "dense",
                static_cast<unsigned long long>(bda_pagetable_size >> 20),
                bda_sparse ? ", 512 KiB of memory per 4 GiB arena page" : "; BB_BDA_SPARSE");
    static BufferCache* crash_report_cache;
    crash_report_cache = this;
    Vulkan::g_gpu_crash_context = [] { crash_report_cache->DumpArenas(); };
    Vulkan::g_gpu_crash_address = [](u64 address) { crash_report_cache->CheckLow32(address); };
    Vulkan::g_gpu_stall_context = [] { crash_report_cache->DumpArenas(false); };

    // A GPU write marked now is in the command buffer being recorded or, if that is submitted
    // before the command lands, in the next one.
    static Vulkan::Scheduler* write_scheduler;
    write_scheduler = &scheduler;
    g_gpu_write_done_tick = [] { return write_scheduler->CurrentTick() + 1; };
    land_stopping.store(false, std::memory_order_release);
    land_instance.store(this, std::memory_order_release);
    const char* side_env = std::getenv("BB_SIDE_DOWNLOAD");
    if (instance.GetSideQueue() && !(side_env && side_env[0] == '0')) {
        side_queue = std::make_unique<SideQueue>(instance, instance.GetSideQueue());
    }
}

// bbport diagnosis: BB_ASYNC_TRACE=1 — GPU-side accesses (buffer bindings, constant ring copies,
// texture uploads) to pages whose side queue read-back is in flight, and uploads of pages
// shortly after a read-back handed them back (async or synchronous, for comparison).
namespace {
struct TraceRange {
    std::atomic<u64> start{0}, end{0}, time_ns{0};
    std::atomic<bool> async{false};
    std::atomic<bool> touched{false}; // a GPU-side access overlapped it while in flight
};
std::array<TraceRange, 16> trace_in_flight;
std::array<TraceRange, 64> trace_handed_back;
std::atomic<u64> trace_handed_head{0};
std::atomic<u64> trace_counts[7]; // in-flight access, handback upload async/sync, finish skips x3,
                                  // strict discards
std::atomic<u32> in_flight_count{0};
std::atomic<u32> trace_prints{0};

bool AsyncTraceEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_ASYNC_TRACE");
        return env && env[0] == '1';
    }();
    return enabled;
}

u64 TraceNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void TracePrintSummary() {
    static std::atomic<u64> last{0};
    const u64 now = TraceNowNs();
    u64 prev = last.load(std::memory_order_relaxed);
    if (now - prev < 5'000'000'000ull || !last.compare_exchange_strong(prev, now)) {
        return;
    }
    std::printf("Async trace (5 s): %llu in-flight accesses, %llu uploads after async handback, "
                "%llu after sync handback; finish skipped %llu handed back, %llu cpu-modified, "
                "%llu newer GPU write; %llu touched read-backs redone\n",
                (unsigned long long)trace_counts[0].exchange(0),
                (unsigned long long)trace_counts[1].exchange(0),
                (unsigned long long)trace_counts[2].exchange(0),
                (unsigned long long)trace_counts[3].exchange(0),
                (unsigned long long)trace_counts[4].exchange(0),
                (unsigned long long)trace_counts[5].exchange(0),
                (unsigned long long)trace_counts[6].exchange(0));
}

void TraceBegin(VAddr start, VAddr end, bool async) {
    for (auto& r : trace_in_flight) {
        u64 expected = 0;
        if (r.start.compare_exchange_strong(expected, start)) {
            r.touched.store(false);
            r.end.store(end);
            r.async.store(async);
            in_flight_count.fetch_add(1);
            r.time_ns.store(TraceNowNs());
            return;
        }
    }
}

void TraceFinish(VAddr start, std::span<const VAddr> handed, bool async) {
    for (auto& r : trace_in_flight) {
        if (start && r.start.load() == start) {
            r.end.store(0);
            r.start.store(0);
            in_flight_count.fetch_sub(1);
            break;
        }
    }
    const u64 now = TraceNowNs();
    for (const VAddr page : handed) {
        auto& h = trace_handed_back[trace_handed_head.fetch_add(1) % trace_handed_back.size()];
        h.start.store(page);
        h.end.store(page + 4096);
        h.async.store(async);
        h.time_ns.store(now);
    }
}
/// BB_ASYNC_STRICT (default on): an async read-back whose pages a GPU-side access touched while
/// it was in flight is discarded and redone synchronously.
bool AsyncStrict() {
    static const bool strict = [] {
        const char* env = std::getenv("BB_ASYNC_STRICT");
        return !(env && env[0] == '0');
    }();
    return strict;
}

bool TicketTouched(VAddr start) {
    for (auto& r : trace_in_flight) {
        if (start && r.start.load() == start) {
            return r.touched.load();
        }
    }
    return false;
}
} // namespace

/// BB_ASYNC_PAUSE=2: a draw or dispatch reading a window whose async read-back is in flight
/// waits for it (Rasterizer::WaitAsyncWindows).
bool AsyncPauseTargeted() {
    static const bool targeted = [] {
        const char* env = std::getenv("BB_ASYNC_PAUSE");
        return env && env[0] == '2';
    }();
    return targeted;
}

bool AsyncWindowsInFlight() {
    return in_flight_count.load(std::memory_order_relaxed) != 0;
}

bool AsyncWindowOverlaps(VAddr address, u64 size) {
    const VAddr end = address + size;
    for (auto& r : trace_in_flight) {
        const VAddr rs = r.start.load(std::memory_order_acquire);
        if (rs && rs < end && address < r.end.load(std::memory_order_relaxed) &&
            r.async.load(std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

bool AsyncAccessTracking() {
    return AsyncTraceEnabled() || in_flight_count.load(std::memory_order_relaxed) != 0;
}

/// Called for GPU-side accesses to guest memory (kind names the path).
void NoteAsyncAccess(const char* kind, VAddr address, u64 size, bool written, bool uploads) {
    const bool trace = AsyncTraceEnabled();
    if (!trace && in_flight_count.load(std::memory_order_relaxed) == 0) {
        return;
    }
    if (trace) {
        TracePrintSummary();
    }
    const VAddr end = address + size;
    for (auto& r : trace_in_flight) {
        const VAddr rs = r.start.load(std::memory_order_relaxed);
        if (rs && rs < end && address < r.end.load(std::memory_order_relaxed)) {
            r.touched.store(true);
            trace_counts[0].fetch_add(1);
            if (trace && trace_prints.fetch_add(1) < 300) {
                std::printf("Async trace: %s %#llx+%#llx%s during %s read-back of %#llx-%#llx "
                            "(%.2f ms in) thread '%s'\n",
                            kind, (unsigned long long)address, (unsigned long long)size,
                            written ? " (written)" : "", r.async.load() ? "async" : "sync",
                            (unsigned long long)rs, (unsigned long long)r.end.load(),
                            (TraceNowNs() - r.time_ns.load()) / 1e6,
                            Common::GetCurrentThreadName().c_str());
            }
        }
    }
    if (!uploads || !trace) {
        return;
    }
    const u64 now = TraceNowNs();
    for (auto& h : trace_handed_back) {
        const VAddr hs = h.start.load(std::memory_order_relaxed);
        const u64 t = h.time_ns.load(std::memory_order_relaxed);
        if (hs && hs < end && address < h.end.load(std::memory_order_relaxed) &&
            now - t < 5'000'000ull) {
            const bool async = h.async.load();
            trace_counts[async ? 1 : 2].fetch_add(1);
            if (async && trace_prints.fetch_add(1) < 300) {
                std::printf("Async trace: %s %#llx+%#llx uploads page %#llx %.2f ms after its "
                            "async handback, thread '%s'\n",
                            kind, (unsigned long long)address, (unsigned long long)size,
                            (unsigned long long)hs, (now - t) / 1e6,
                            Common::GetCurrentThreadName().c_str());
            }
            return;
        }
    }
}

/// bbport: guest threads waiting for an async side queue read-back (BB_ASYNC_PAUSE: the GPU
/// thread decodes no draw or dispatch meanwhile, see Liverpool).
std::atomic<u32> g_async_stalled{0};

bool BufferCache::DownloadOnSideQueue(VAddr page, u64 length) {
    SideTicket ticket;
    // bbport diagnosis (BB_PERF_DIAG=1): where a synchronous read-back's time goes. U3's
    // Cartagena square: ~78% find the writing work done (~50 us); the rest wait ~4 ms for the GPU
    // to catch up, nearly all on two regions: GDS counters copied next to records the guest
    // writes (and then reads the counters: skipping the wait crashed it), and a ring of mixed
    // guest/GPU blocks whose pages move every frame.
    static const bool diag = [] {
        const char* env = std::getenv("BB_PERF_DIAG");
        return env && env[0] == '1';
    }();
    if (TryPrefetched(page, length)) {
        return true;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const u64 tick_before = scheduler.CurrentTick();
    if (!BeginSideDownload(page, length, ticket)) {
        return false;
    }
    const auto t1 = std::chrono::steady_clock::now();
    const bool was_done = ticket.write_tick == 0 || scheduler.IsFree(ticket.write_tick);
    const u64 flushes = scheduler.CurrentTick() - tick_before;
    WaitSideDownload(ticket);
    const auto t2 = std::chrono::steady_clock::now();
    const u64 pages = ticket.pages.size(), bytes = ticket.total;
    const bool ok = FinishSideDownload(ticket, page, length); // nothing came in between here
    if (ok && was_done) {
        NotePrefetchCandidate(page, length);
    }
    if (diag) {
        const auto t3 = std::chrono::steady_clock::now();
        static u64 n = 0, done = 0, flush_count = 0, page_count = 0, byte_count = 0;
        static double begin_us = 0, wait_us = 0, wait_done_us = 0, finish_us = 0;
        static auto window = t3;
        const auto us = [](auto d) { return std::chrono::duration<double, std::micro>(d).count(); };
        ++n;
        done += was_done;
        flush_count += flushes;
        page_count += pages;
        byte_count += bytes;
        begin_us += us(t1 - t0);
        wait_us += us(t2 - t1);
        if (was_done) {
            wait_done_us += us(t2 - t1);
        }
        finish_us += us(t3 - t2);
        if (t3 - window >= std::chrono::seconds(5)) {
            std::printf("Sync read-back breakdown: %llu, writing work already done for %.0f%% "
                        "(wait %.0f us then), %.2f flushes each; begin %.0f us, wait %.0f us, "
                        "store %.0f us; %.1f pages, %.1f KiB each\n",
                        (unsigned long long)n, 100.0 * done / n,
                        done ? wait_done_us / done : 0.0, double(flush_count) / n, begin_us / n,
                        wait_us / n, finish_us / n, double(page_count) / n,
                        byte_count / 1024.0 / n);
            n = done = flush_count = page_count = byte_count = 0;
            begin_us = wait_us = wait_done_us = finish_us = 0;
            window = t3;
        }
    }
    return ok;
}

/// GPU thread: chooses the pages and submits their copy on the side queue (which waits there
/// for the work that wrote them). False: nothing submitted, the caller takes another path.
bool BufferCache::BeginSideDownload(VAddr page, u64 length, SideTicket& ticket) {
    if (!side_queue) {
        return false;
    }
    ticket.start = std::chrono::steady_clock::now();
    // The pages around the fault whose GPU data is complete come along: the guest fills its
    // rings page after page, and each would fault and wait for a round trip of its own.
    // BB_SIDE_WINDOW_KB (diagnosis): the window size, 4 = the faulting page only.
    static const u64 Window = [] {
        const char* env = std::getenv("BB_SIDE_WINDOW_KB");
        const u64 kb = env ? std::strtoull(env, nullptr, 10) : 64;
        return std::max<u64>(kb, 4) * 1_KB;
    }();
    const u64 first_block = page >> block_shift;
    const u64 last_block = (page + length - 1) >> block_shift;
    const Buffer* arena = GetArena(first_block, last_block);
    ticket.arena = arena;
    const VAddr window_start = std::max(Common::AlignDown(page, Window), arena->cpu_addr);
    const VAddr window_end = std::min(
        std::max(Common::AlignDown(page, Window) + Window, page + length),
        arena->cpu_addr + arena->size_bytes);
    auto& pages = ticket.pages;
    u64& write_tick = ticket.write_tick;
    {
        for (VAddr at = window_start; at < window_end; at += TRACKER_BYTES_PER_PAGE) {
            const bool faulting = at >= page && at < page + length;
            if (!memory_tracker->IsRegionGpuModified(at, TRACKER_BYTES_PER_PAGE)) {
                continue;
            }
            const u64 tick = memory_tracker->LatestGpuWriteTick(at, TRACKER_BYTES_PER_PAGE);
            // The faulting pages are read back whatever their GPU work's state (the side queue
            // waits for it); neighbours only when complete, and not while the guest writes them.
            const bool usable = faulting || (scheduler.IsFree(tick) &&
                                             !memory_tracker->IsRegionCpuModified(
                                                 at, TRACKER_BYTES_PER_PAGE));
            if (!usable) {
                if (faulting) {
                    return false;
                }
                continue;
            }
            pages.push_back(at);
            write_tick = std::max(write_tick, tick);
        }
    }
    auto& copies = ticket.copies;
    u64& total = ticket.total;
    for (const VAddr at : pages) {
        gpu_modified_ranges.ForEachInRange(at, TRACKER_BYTES_PER_PAGE, [&](VAddr start, VAddr end) {
            if (!copies.empty() &&
                copies.back().srcOffset + copies.back().size == start - arena->cpu_addr &&
                copies.back().dstOffset + copies.back().size == total) {
                copies.back().size += end - start;
                total += end - start;
                return;
            }
            total = Common::AlignUp(total, 64);
            copies.push_back(vk::BufferCopy{
                .srcOffset = start - arena->cpu_addr,
                .dstOffset = total,
                .size = end - start,
            });
            total += end - start;
        });
    }
    if (total > SideQueue::StagingSize) {
        return false;
    }
    if (total == 0) {
        return true; // nothing to copy: Finish only updates the tracking
    }
    // The side queue waits on the timeline for the writing work, which must be submitted to
    // signal it: a write is marked for the command buffer being recorded or the next one
    // (g_gpu_write_done_tick), so up to two flushes. Nothing waits for the main queue.
    for (int flushes = 0; scheduler.CurrentTick() <= write_tick; ++flushes) {
        if (flushes == 2) {
            return false; // not a tick of this scheduler: the read-back path waits instead
        }
        scheduler.Flush();
    }
    auto& side = *side_queue;
    auto* slot = side.Acquire();
    if (!slot) {
        return false; // every slot in flight: the caller reads back synchronously
    }
    ticket.slot = slot;
    Vulkan::Check(side.device.resetCommandPool(*slot->pool));
    Vulkan::Check(slot->cmdbuf.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}));
    slot->cmdbuf.copyBuffer(arena->Handle(), slot->staging.Handle(), copies);
    const vk::MemoryBarrier2 to_host = {
        .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eHost,
        .dstAccessMask = vk::AccessFlagBits2::eHostRead,
    };
    slot->cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &to_host});
    Vulkan::Check(slot->cmdbuf.end());
    // Waiting on the timeline orders the writing work's writes before the copy.
    const vk::Semaphore timeline = scheduler.GetWorkSemaphore()->Handle();
    const vk::PipelineStageFlags wait_stage = vk::PipelineStageFlagBits::eTransfer;
    const vk::TimelineSemaphoreSubmitInfo timeline_info = {
        .waitSemaphoreValueCount = 1,
        .pWaitSemaphoreValues = &write_tick,
    };
    const vk::SubmitInfo submit = {
        .pNext = &timeline_info,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &timeline,
        .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 1,
        .pCommandBuffers = &slot->cmdbuf,
    };
    {
        std::scoped_lock submit_lock{side.submit_mutex};
        Vulkan::Check(side.queue.submit(submit, *slot->fence));
    }
    if ((AsyncTraceEnabled() || (ticket.async && (AsyncStrict() || AsyncPauseTargeted()))) &&
        !pages.empty()) {
        TraceBegin(pages.front(), pages.back() + TRACKER_BYTES_PER_PAGE, ticket.async);
    }
    return true;
}

/// Any thread: waits for the copy. Storing it in guest memory is FinishSideDownload's: only it
/// knows which pages are still the GPU's (another path may have handed one back meanwhile, and
/// the guest may have written it since; storing the older GPU data over that left stale vertex
/// data: spikes and tears in U3's pub).
void BufferCache::WaitSideDownload(SideTicket& ticket) {
    auto* slot = ticket.slot;
    if (!slot) {
        return;
    }
    Vulkan::Check(side_queue->device.waitForFences(*slot->fence, true, UINT64_MAX));
    Vulkan::Check(side_queue->device.resetFences(*slot->fence));
    slot->staging.Invalidate(0, ticket.total);
}

static bool PrefetchEnabled();
static std::atomic<u64> prefetch_served{0}, prefetch_missed{0}, prefetch_copied_pages{0},
    prefetch_copied_bytes{0};

bool BufferCache::ReadBackOnFaultThread(VAddr device_addr, u64 size) {
    // bbport: with accurate GPU memory (U2) a guest write to a page holding GPU data waited for
    // the GPU command thread to take its read back: the command waited until that thread came
    // round (it may sleep on a display buffer label for a vblank), drained the draw pipe, waited
    // for the GPU there and blocked it meanwhile (~150 faults a second in U2's Borneo jungle,
    // ~20% of that thread; the exact read back cost ~16% of the frame rate). When the writes on
    // the faulting pages are submitted, the faulting thread waits for them and reads back on the
    // second queue itself. Page states change under their region's lock, the one the recording
    // thread marks GPU writes under, and only if no write was marked since the read back began
    // (a later write has a later tick); else the GPU command thread's path settles the fault.
    // On by default (BB_FAULT_HERE=0: off; toggle2 FaultReadbackHere: off). It once read back
    // before the GPU command thread's fault policy (shared writes) and stored GPU data over memory
    // U3 had reused (crashes in the pub); the strict check below takes only the faults the policy
    // would read back, only the faulting pages. The rooftop route then still crashed in about 1 run
    // of 3 until DownloadMemory's and the late read-backs' unconditional stores were fixed
    // (downloads_in_flight, CompleteReadBacks). 2026-10-27: route 12 of 12 clean, pub fight, U2
    // Borneo and gun save 4 min each clean; U3 square 149.4 -> 155.3 FPS, 8 threads at 60% CPU
    // 82.1 -> 87.4.
    static const bool enabled = [] {
        const char* env = std::getenv("BB_FAULT_HERE");
        return !(env && env[0] == '0');
    }();
    if (!enabled || !side_queue || BbToggle::Disabled2(BbToggle::FaultReadbackHere)) {
        return false;
    }
    // bbport: only where the GPU command thread's policy would read back too (BB_FAULT_HERE_STRICT,
    // default on): not while a shared landing is in flight or landed but not settled there (its
    // GPU bytes merge with guest writes made after the share; storing a read back over those
    // writes loses them), and not while the writing work is still running (the policy shares the
    // page then instead of waiting). Those faults take the ordered path as before. Strict also
    // reads back only the faulting pages: a neighbour is not known to be write protected (a
    // shared page stays writable while it holds GPU data), and a guest pointer stored there
    // without a fault was overwritten (U3 rooftop route: a read of 0xffffffffffffffff).
    static const bool strict = [] {
        const char* env = std::getenv("BB_FAULT_HERE_STRICT");
        return !(env && env[0] == '0');
    }();
    if (strict && (landing_registered.load(std::memory_order_acquire) !=
                       landing_done.load(std::memory_order_acquire) ||
                   shared_landed_pending.load(std::memory_order_acquire) ||
                   downloads_in_flight.load(std::memory_order_seq_cst) != 0)) {
        return false;
    }
    const auto start_time = std::chrono::steady_clock::now();
    const VAddr page = Common::AlignDown(device_addr, TRACKER_BYTES_PER_PAGE);
    const u64 length = Common::AlignUp(device_addr + size, TRACKER_BYTES_PER_PAGE) - page;
    // The arena of GPU data exists already; one is never created from here.
    const u64 arena_page = (page >> block_shift) >> blocks_per_arena_page_shift;
    if (arena_page != (((page + length - 1) >> block_shift) >> blocks_per_arena_page_shift)) {
        return false;
    }
    const Buffer* arena = address_space[arena_page];
    if (!arena || page < arena->cpu_addr || page + length > arena->cpu_addr + arena->size_bytes) {
        return false;
    }
    // As DownloadOnSideQueue: the completed GPU data of the pages around the fault comes along.
    constexpr u64 Window = 64_KB;
    const VAddr window_start = std::max(Common::AlignDown(page, Window), arena->cpu_addr);
    const VAddr window_end =
        std::min(std::max(Common::AlignDown(page, Window) + Window, page + length),
                 arena->cpu_addr + arena->size_bytes);
    struct Candidate {
        VAddr at;
        u64 tick;
    };
    boost::container::small_vector<Candidate, 16> pages;
    auto& semaphore = *scheduler.GetWorkSemaphore();
    u64 fault_tick = 0;
    bool faulting_found = false;
    const bool locked = memory_tracker->WithRegionLocked(
        window_start, window_end - window_start, [&](RegionManager& manager) {
            for (VAddr at = window_start; at < window_end; at += TRACKER_BYTES_PER_PAGE) {
                const u64 offset = at - manager.GetCpuAddr();
                if (!manager.IsRegionModified<Type::GPU>(offset, TRACKER_BYTES_PER_PAGE)) {
                    continue;
                }
                const u64 tick = manager.LatestGpuWriteTick(at, TRACKER_BYTES_PER_PAGE);
                if (at >= page && at < page + length) {
                    faulting_found = true;
                    fault_tick = std::max(fault_tick, tick);
                    pages.push_back({at, tick});
                } else if (!strict && tick != 0 && semaphore.IsFree(tick) &&
                           !manager.IsRegionModified<Type::CPU>(offset, TRACKER_BYTES_PER_PAGE)) {
                    pages.push_back({at, tick});
                }
            }
        });
    // Writes still in the command buffer being recorded need a flush from the GPU side.
    if (!locked || !faulting_found || fault_tick == 0 || fault_tick >= scheduler.CurrentTick()) {
        return false;
    }
    if (strict && !semaphore.IsFree(fault_tick)) {
        return false;
    }
    // bbport (BB_PREFETCH_READBACK=1): every page's GPU bytes already copied at the end of a command buffer that
    // finished after its last GPU write (recurring read-backs, PrefetchRecurringPages): those copies are stored
    // below instead of a side queue round trip (~5 us instead of ~75). Stored under the same region lock and checks.
    std::unique_lock<std::mutex> prefetch_lock;
    boost::container::small_vector<PrefetchRef, 16> prefetched;
    if (PrefetchEnabled()) {
        prefetch_lock = std::unique_lock{prefetch_mutex};
        for (const auto& candidate : pages) {
            const auto it = prefetch_latest.find(candidate.at);
            if (it == prefetch_latest.end() || it->second.batch->tick < candidate.tick ||
                !PrefetchLanded(*it->second.batch)) {
                prefetched.clear();
                break;
            }
            prefetched.push_back(it->second);
        }
        if (prefetched.empty()) {
            prefetch_lock.unlock();
        }
    }
    const bool from_prefetch = !prefetched.empty();
    boost::container::small_vector<vk::BufferCopy, 16> copies;
    u64 total = 0;
    auto& side = *side_queue;
    SideQueue::Slot* slot = nullptr;
    if (!from_prefetch) {
    semaphore.Wait(fault_tick);
    for (const auto& candidate : pages) {
        gpu_modified_ranges.ForEachInRange(
            candidate.at, TRACKER_BYTES_PER_PAGE, [&](VAddr start, VAddr end) {
                if (!copies.empty() &&
                    copies.back().srcOffset + copies.back().size == start - arena->cpu_addr &&
                    copies.back().dstOffset + copies.back().size == total) {
                    copies.back().size += end - start;
                    total += end - start;
                    return;
                }
                total = Common::AlignUp(total, 64);
                copies.push_back(vk::BufferCopy{
                    .srcOffset = start - arena->cpu_addr,
                    .dstOffset = total,
                    .size = end - start,
                });
                total += end - start;
            });
    }
    if (total > SideQueue::StagingSize) {
        return false;
    }
    if (total != 0) {
        slot = side.Acquire();
        if (!slot) {
            return false; // every slot in flight: the GPU command thread's path settles it
        }
        Vulkan::Check(side.device.resetCommandPool(*slot->pool));
        Vulkan::Check(slot->cmdbuf.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}));
        slot->cmdbuf.copyBuffer(arena->Handle(), slot->staging.Handle(), copies);
        const vk::MemoryBarrier2 to_host = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eHost,
            .dstAccessMask = vk::AccessFlagBits2::eHostRead,
        };
        slot->cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &to_host});
        Vulkan::Check(slot->cmdbuf.end());
        const vk::Semaphore timeline = semaphore.Handle();
        const vk::PipelineStageFlags wait_stage = vk::PipelineStageFlagBits::eTransfer;
        const vk::TimelineSemaphoreSubmitInfo timeline_info = {
            .waitSemaphoreValueCount = 1,
            .pWaitSemaphoreValues = &fault_tick,
        };
        const vk::SubmitInfo submit = {
            .pNext = &timeline_info,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores = &timeline,
            .pWaitDstStageMask = &wait_stage,
            .commandBufferCount = 1,
            .pCommandBuffers = &slot->cmdbuf,
        };
        {
            std::scoped_lock submit_lock{side.submit_mutex};
            Vulkan::Check(side.queue.submit(submit, *slot->fence));
        }
        const vk::Result result = side.device.waitForFences(*slot->fence, true, UINT64_MAX);
        if (result == vk::Result::eErrorDeviceLost) {
            Vulkan::DeviceLost(side.device);
        }
        Vulkan::Check(result);
        Vulkan::Check(side.device.resetFences(*slot->fence));
        slot->staging.Invalidate(0, total);
    }
    } // !from_prefetch
    // bbport: the copy is stored per page, under the region lock, and only on pages that are still
    // the GPU's with the write tick seen at the start (as FinishSideDownload). The wait above can be
    // long: meanwhile the GPU command thread may have read a neighbour back and handed it to the
    // guest, which wrote it; storing this older copy over that brings stale data back. Stored
    // unchecked and with a plain store, U3's pub stopped at a Havok spherecastMain assertion on a
    // rigid body handle within seconds (2026-10-26).
    const auto store_page = [&](VAddr at) {
        if (from_prefetch) {
            for (size_t i = 0; i < pages.size(); ++i) {
                if (pages[i].at != at) {
                    continue;
                }
                PrefetchBatch* batch = prefetched[i].batch;
                if (!batch->invalidated) {
                    batch->staging.Invalidate(0, PrefetchBatch::StagingSize);
                    batch->invalidated = true;
                }
                const auto& entry = batch->entries[prefetched[i].entry];
                const u8* staging = batch->staging.mapped_data.data();
                u64 offset = entry.offset;
                for (const auto& [start, end] : entry.parts) {
                    // Only the bytes that are still the GPU's (as TryPrefetched).
                    gpu_modified_ranges.ForEachInRange(start, end - start, [&](VAddr s, VAddr e) {
                        WriteBackGpuData(std::bit_cast<u8*>(s), staging + offset + (s - start), e - s);
                    });
                    offset += Common::AlignUp(end - start, 16);
                }
            }
            return;
        }
        if (!slot) {
            return;
        }
        for (const auto& copy : copies) {
            const VAddr start = std::max<VAddr>(arena->cpu_addr + copy.srcOffset, at);
            const VAddr end =
                std::min<VAddr>(arena->cpu_addr + copy.srcOffset + copy.size, at + TRACKER_BYTES_PER_PAGE);
            if (start >= end) {
                continue;
            }
            const u64 from = copy.dstOffset + (start - (arena->cpu_addr + copy.srcOffset));
            // WriteBackGpuData, not a plain store: it leaves the headers and list links of U3's
            // freed heap blocks alone (the heap reuses a freed block at once); storing GPU data over
            // them corrupted the heap.
            WriteBackGpuData(std::bit_cast<u8*>(start), slot->staging.mapped_data.data() + from,
                             end - start);
        }
    };
    // The pages whose GPU data is in guest memory now stop being GPU data, unless a write was
    // marked on them meanwhile; the faulting range becomes the guest's (writable).
    bool settled = true;
    memory_tracker->WithRegionLocked(
        window_start, window_end - window_start, [&](RegionManager& manager) {
            // A DownloadMemory that began since the check above stores its older copy later,
            // unconditionally: leave the pages to the ordered path.
            if (strict && downloads_in_flight.load(std::memory_order_seq_cst) != 0) {
                settled = false;
                return;
            }
            for (const auto& candidate : pages) {
                const bool faulting = candidate.at >= page && candidate.at < page + length;
                const u64 offset = candidate.at - manager.GetCpuAddr();
                if (!manager.IsRegionModified<Type::GPU>(offset, TRACKER_BYTES_PER_PAGE)) {
                    continue; // read back by someone else meanwhile: the guest's data is newer
                }
                if (manager.LatestGpuWriteTick(candidate.at, TRACKER_BYTES_PER_PAGE) !=
                    candidate.tick) {
                    settled &= !faulting;
                    continue; // newer GPU data than the copy
                }
                if (!faulting &&
                    manager.IsRegionModified<Type::CPU>(offset, TRACKER_BYTES_PER_PAGE)) {
                    continue; // a neighbour with guest data waiting for upload: not overwritten
                }
                store_page(candidate.at);
                gpu_modified_ranges.Subtract(candidate.at, TRACKER_BYTES_PER_PAGE);
                manager.ChangeRegionState<Type::GPU, false>(candidate.at, TRACKER_BYTES_PER_PAGE);
            }
            if (settled) {
                manager.ChangeRegionState<Type::CPU, true>(device_addr, size);
            }
        });
    if (slot) {
        side.Release(slot);
    }
    if (from_prefetch) {
        for (const auto& candidate : pages) {
            prefetch_latest.erase(candidate.at);
            auto& hits = prefetch_hits[candidate.at];
            hits = static_cast<u8>(std::min<u32>(hits + 1u, 8u));
        }
        prefetch_served.fetch_add(pages.size(), std::memory_order_relaxed);
        prefetch_lock.unlock();
    } else if (settled && PrefetchEnabled()) {
        NotePrefetchCandidate(page, length); // recurring: copied ahead from now on
    }
    if (!settled) {
        return false;
    }
    BbStats::gpu_side_downloads.fetch_add(1, std::memory_order_relaxed);
    BbStats::gpu_side_download_ns.fetch_add(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                             start_time)
            .count(),
        std::memory_order_relaxed);
    BbStats::fault_thread_read_backs.fetch_add(1, std::memory_order_relaxed);
    return true;
}

extern "C" int runtime_memory_read_backing(uintptr_t address, void* out, uint64_t size);

/// GPU thread: stores the read-back of the pages that are still the GPU's and hands them back.
/// A page the GPU wrote again after the submission keeps its GPU data; if that is a page the
/// fault needs, false: the caller reads back again, synchronously. A page handed back by
/// another path meanwhile is left alone (the guest's data there is newer).
bool BufferCache::FinishSideDownload(SideTicket& ticket, VAddr fault_page, u64 fault_length) {
    boost::container::small_vector<VAddr, 16> owned;
    bool fault_ok = true;
    const bool discard = ticket.async && AsyncStrict() && ticket.slot && !ticket.pages.empty() &&
                         TicketTouched(ticket.pages.front());
    if (discard) {
        trace_counts[6].fetch_add(1, std::memory_order_relaxed);
        fault_ok = false;
    }
    for (const VAddr at : discard ? std::span<const VAddr>{} :
                                    std::span<const VAddr>(ticket.pages.data(), ticket.pages.size())) {
        if (!memory_tracker->IsRegionGpuModified(at, TRACKER_BYTES_PER_PAGE)) {
            trace_counts[3].fetch_add(1, std::memory_order_relaxed);
            continue; // handed back meanwhile
        }
        const bool faulting = at >= fault_page && at < fault_page + fault_length;
        if (!faulting && memory_tracker->IsRegionCpuModified(at, TRACKER_BYTES_PER_PAGE)) {
            trace_counts[4].fetch_add(1, std::memory_order_relaxed);
            continue; // a neighbour with guest data waiting for upload: not overwritten
        }
        if (memory_tracker->LatestGpuWriteTick(at, TRACKER_BYTES_PER_PAGE) > ticket.write_tick) {
            trace_counts[5].fetch_add(1, std::memory_order_relaxed);
            if (at >= fault_page && at < fault_page + fault_length) {
                fault_ok = false;
            }
            continue; // newer GPU data than the copy
        }
        owned.push_back(at);
    }
    // bbport diagnosis: BB_ASYNC_VERIFY=1 — before an async read-back hands pages back, a second
    // copy of them, taken after all work recorded so far, is compared with it: a difference is
    // GPU data the tracking missed (stale data about to reach the guest).
    static const bool verify = [] {
        const char* env = std::getenv("BB_ASYNC_VERIFY");
        return env && env[0] == '1';
    }();
    if (verify && ticket.async && ticket.slot && ticket.total && !owned.empty()) {
        if (auto* check = side_queue->Acquire()) {
            scheduler.Flush();
            const u64 wait_tick = scheduler.CurrentTick() - 1;
            auto& side = *side_queue;
            Vulkan::Check(side.device.resetCommandPool(*check->pool));
            Vulkan::Check(
                check->cmdbuf.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}));
            check->cmdbuf.copyBuffer(ticket.arena->Handle(), check->staging.Handle(),
                                     ticket.copies);
            const vk::MemoryBarrier2 to_host = {
                .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eHost,
                .dstAccessMask = vk::AccessFlagBits2::eHostRead,
            };
            check->cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &to_host});
            Vulkan::Check(check->cmdbuf.end());
            const vk::Semaphore timeline = scheduler.GetWorkSemaphore()->Handle();
            const vk::PipelineStageFlags wait_stage = vk::PipelineStageFlagBits::eTransfer;
            const vk::TimelineSemaphoreSubmitInfo timeline_info = {
                .waitSemaphoreValueCount = 1,
                .pWaitSemaphoreValues = &wait_tick,
            };
            const vk::SubmitInfo submit = {
                .pNext = &timeline_info,
                .waitSemaphoreCount = 1,
                .pWaitSemaphores = &timeline,
                .pWaitDstStageMask = &wait_stage,
                .commandBufferCount = 1,
                .pCommandBuffers = &check->cmdbuf,
            };
            {
                std::scoped_lock submit_lock{side.submit_mutex};
                Vulkan::Check(side.queue.submit(submit, *check->fence));
            }
            Vulkan::Check(side.device.waitForFences(*check->fence, true, UINT64_MAX));
            Vulkan::Check(side.device.resetFences(*check->fence));
            check->staging.Invalidate(0, ticket.total);
            const u8* first = ticket.slot->staging.mapped_data.data();
            const u8* second = check->staging.mapped_data.data();
            const bool touched = TicketTouched(ticket.pages.front());
            static std::atomic<u64> checked{0}, stale{0};
            static std::atomic<u32> prints{0};
            for (const auto& copy : ticket.copies) {
                const VAddr start = ticket.arena->cpu_addr + copy.srcOffset;
                const VAddr end = start + copy.size;
                for (VAddr at = start; at < end;) {
                    const VAddr page = Common::AlignDown(at, TRACKER_BYTES_PER_PAGE);
                    const VAddr part_end = std::min<VAddr>(end, page + TRACKER_BYTES_PER_PAGE);
                    if (std::ranges::find(owned, page) != owned.end()) {
                        const u64 offset = copy.dstOffset + (at - start);
                        u64 differ = 0, first_diff = ~0ull;
                        for (u64 i = 0; i < part_end - at; ++i) {
                            if (first[offset + i] != second[offset + i]) {
                                ++differ;
                                first_diff = std::min(first_diff, i);
                            }
                        }
                        checked.fetch_add(1, std::memory_order_relaxed);
                        if (differ) {
                            stale.fetch_add(1, std::memory_order_relaxed);
                            if (prints.fetch_add(1, std::memory_order_relaxed) < 400) {
                                const bool faulting = page >= fault_page &&
                                                      page < fault_page + fault_length;
                                std::printf(
                                    "Async verify: STALE %s page %#llx: %llu of %llu bytes differ "
                                    "from %#llx, touched %d, write tick %llu, page tick now %llu, "
                                    "%.2f ms after submit (%llu stale of %llu pages so far)\n",
                                    faulting ? "fault" : "neighbour",
                                    (unsigned long long)page, (unsigned long long)differ,
                                    (unsigned long long)(part_end - at),
                                    (unsigned long long)(at + first_diff), int(touched),
                                    (unsigned long long)ticket.write_tick,
                                    (unsigned long long)memory_tracker->LatestGpuWriteTick(
                                        page, TRACKER_BYTES_PER_PAGE),
                                    std::chrono::duration<double, std::milli>(
                                        std::chrono::steady_clock::now() - ticket.start)
                                        .count(),
                                    (unsigned long long)stale.load(),
                                    (unsigned long long)checked.load());
                            }
                        }
                    }
                    at = part_end;
                }
            }
            side_queue->Release(check);
        }
    }
    // bbport: each owned page is checked again, stored and handed back in one step under its
    // region's lock (as drakolordx7's 792620c7). The checks above ran unlocked: meanwhile a guest
    // thread's ReadBackOnFaultThread may have settled the page and the guest written it, and
    // storing this copy then put GPU data over a guest pointer (U3 rooftop route: a read of
    // 0xffffffffffffffff, the pointer field holding floats). BB_FINISH_LOCKED=0: as before.
    static const bool finish_locked = [] {
        const char* env = std::getenv("BB_FINISH_LOCKED");
        return !(env && env[0] == '0');
    }();
    const u8* staging = ticket.slot && ticket.total ? ticket.slot->staging.mapped_data.data()
                                                    : nullptr;
    const auto store_page = [&](VAddr page) {
        if (!staging) {
            return;
        }
        for (const auto& copy : ticket.copies) {
            // A copy can span pages: only its part in this page.
            const VAddr start = ticket.arena->cpu_addr + copy.srcOffset;
            const VAddr begin = std::max<VAddr>(start, page);
            const VAddr end = std::min<VAddr>(start + copy.size, page + TRACKER_BYTES_PER_PAGE);
            if (begin < end) {
                WriteBackGpuData(std::bit_cast<u8*>(begin), staging + copy.dstOffset + (begin - start),
                                 end - begin);
            }
        }
    };
    if (finish_locked) {
        for (const VAddr at : owned) {
            const bool faulting = at >= fault_page && at < fault_page + fault_length;
            bool settled = false;
            memory_tracker->WithRegionLocked(at, TRACKER_BYTES_PER_PAGE, [&](RegionManager& manager) {
                const u64 offset = at - manager.GetCpuAddr();
                if (!manager.IsRegionModified<Type::GPU>(offset, TRACKER_BYTES_PER_PAGE)) {
                    settled = true; // handed back meanwhile: the guest's data is newer
                    return;
                }
                if ((!faulting &&
                     manager.IsRegionModified<Type::CPU>(offset, TRACKER_BYTES_PER_PAGE)) ||
                    manager.LatestGpuWriteTick(at, TRACKER_BYTES_PER_PAGE) > ticket.write_tick) {
                    return;
                }
                store_page(at);
                gpu_modified_ranges.Subtract(at, TRACKER_BYTES_PER_PAGE);
                manager.ChangeRegionState<Type::GPU, false>(at, TRACKER_BYTES_PER_PAGE);
                settled = true;
            });
            if (faulting && !settled) {
                fault_ok = false;
            }
        }
    } else {
        for (const VAddr at : owned) {
            store_page(at);
        }
        for (const VAddr at : owned) {
            gpu_modified_ranges.Subtract(at, TRACKER_BYTES_PER_PAGE);
            memory_tracker->UnmarkRegionAsGpuModified(at, TRACKER_BYTES_PER_PAGE);
        }
    }
    if (AsyncAccessTracking()) {
        TraceFinish(ticket.slot && !ticket.pages.empty() ? ticket.pages.front() : 0,
                    std::span<const VAddr>(owned.data(), owned.size()), ticket.async);
    }
    if (ticket.slot) {
        side_queue->Release(ticket.slot);
        ticket.slot = nullptr;
    }
    BbStats::gpu_side_download_ns.fetch_add(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                             ticket.start)
            .count(),
        std::memory_order_relaxed);
    return fault_ok;
}

// bbport: on by default since perf12 (BB_PREFETCH_READBACK=0: off). U3 Caravan horse ride (the game's
// bone matrix copy rewrites its compute skinning ring, ~6.5k read-backs/s served from the prefetch,
// ~19 us instead of ~95 per fault): +4.2% mean on a fast CPU, +19.5% mean and +14.1% lowest 20 s on
// 8 threads at 60%; market route +1.4% / +0.5%.
static bool PrefetchEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_PREFETCH_READBACK");
        return !(env && env[0] == '0');
    }();
    return enabled;
}


/// GPU thread, after a side queue read-back of these pages: they count as recurring once seen
/// twice within a few seconds.
void BufferCache::NotePrefetchCandidate(VAddr page, u64 length) {
    if (!PrefetchEnabled()) {
        return;
    }
    std::scoped_lock lock{prefetch_mutex};
    for (VAddr at = page; at < page + length; at += TRACKER_BYTES_PER_PAGE) {
        if (prefetch_hits.size() >= 4096 && !prefetch_hits.contains(at)) {
            break;
        }
        auto& hits = prefetch_hits[at];
        hits = static_cast<u8>(std::min<u32>(hits + 1u, 8u));
    }
}

/// Draw scheduler submission (Rasterizer::OnSubmit, the command buffer still open): copies the
/// GPU bytes of the recurring pages written by this command buffer (or before it, not copied
/// yet) to a staging buffer after all its work.
void BufferCache::PrefetchRecurringPages() {
    if (!PrefetchEnabled()) {
        return;
    }
    static const bool diag = [] {
        const char* env = std::getenv("BB_PERF_DIAG");
        return env && env[0] == '1';
    }();
    std::scoped_lock lock{prefetch_mutex};
    const auto now = std::chrono::steady_clock::now();
    if (now >= prefetch_decay_at) {
        // Every 2 s the counts halve: pages that stopped faulting drop out.
        prefetch_decay_at = now + std::chrono::seconds(2);
        std::erase_if(prefetch_hits, [](auto& entry) {
            entry.second >>= 1;
            return entry.second == 0;
        });
        if (diag) {
            static auto window = now;
            if (now - window >= std::chrono::seconds(5)) {
                const double s = std::chrono::duration<double>(now - window).count();
                std::printf("Prefetched read-backs: %.0f/s served, %.0f/s missed; %.0f pages/s "
                            "(%.0f KiB/s) copied; %zu recurring pages\n",
                            prefetch_served.exchange(0) / s, prefetch_missed.exchange(0) / s,
                            prefetch_copied_pages.exchange(0) / s,
                            prefetch_copied_bytes.exchange(0) / 1024.0 / s, prefetch_hits.size());
                window = now;
            }
        }
    }
    if (prefetch_hits.empty()) {
        return;
    }
    // The command buffer being recorded signals this tick: this runs from Rasterizer::OnSubmit,
    // before the Flush that submits it (SubmitExecution's NextTick returns the current tick, then
    // moves on). CurrentTick() - 1 was the command buffer before it: its tick counted as done one
    // submission before the copies ran (the 12% stale serves of 2026-11-18), and pages written in
    // that one (write tick = this tick) were left for the next batch.
    const u64 tick = scheduler.CurrentTick();
    if (prefetch_batches.empty()) {
        for (u32 i = 0; i < PrefetchBatch::NumBatches; ++i) {
            prefetch_batches.push_back(std::make_unique<PrefetchBatch>(instance));
        }
    }
    // The oldest batch whose copies the GPU has run (only the GPU thread reads them).
    PrefetchBatch* batch = nullptr;
    for (auto& candidate : prefetch_batches) {
        if ((candidate->tick == 0 || PrefetchLanded(*candidate)) &&
            (!batch || candidate->tick < batch->tick)) {
            batch = candidate.get();
        }
    }
    if (!batch) {
        return; // all in flight
    }
    for (const auto& entry : batch->entries) {
        if (auto it = prefetch_latest.find(entry.page);
            it != prefetch_latest.end() && it->second.batch == batch) {
            prefetch_latest.erase(it);
        }
    }
    batch->entries.clear();
    batch->tick = 0;
    batch->landed = false;
    batch->invalidated = false;

    struct ArenaCopies {
        const Buffer* arena;
        boost::container::small_vector<vk::BufferCopy, 16> copies;
    };
    boost::container::small_vector<ArenaCopies, 4> by_arena;
    u64 total = 0;
    for (const auto& [page, hits] : prefetch_hits) {
        if (hits < 2 || !memory_tracker->IsRegionGpuModified(page, TRACKER_BYTES_PER_PAGE)) {
            continue;
        }
        const u64 write_tick = memory_tracker->LatestGpuWriteTick(page, TRACKER_BYTES_PER_PAGE);
        if (write_tick > tick) {
            continue; // marked for the next command buffer
        }
        if (auto it = prefetch_latest.find(page);
            it != prefetch_latest.end() && it->second.batch->tick >= write_tick) {
            continue; // a copy at least as new is on its way or ready
        }
        PrefetchBatch::Entry entry{.page = page, .parts = {}, .offset = total};
        u64 size = 0;
        gpu_modified_ranges.ForEachInRange(page, TRACKER_BYTES_PER_PAGE,
                                           [&](VAddr start, VAddr end) {
                                               entry.parts.emplace_back(start, end);
                                               size += Common::AlignUp(end - start, 16);
                                           });
        if (entry.parts.empty() || total + size > PrefetchBatch::MarkSpace) {
            continue;
        }
        const u64 block = page >> block_shift;
        const Buffer* arena = GetArena(block, block);
        ArenaCopies* target = nullptr;
        for (auto& candidate : by_arena) {
            if (candidate.arena == arena) {
                target = &candidate;
            }
        }
        if (!target) {
            target = &by_arena.emplace_back(ArenaCopies{arena, {}});
        }
        u64 dst = total;
        for (const auto& [start, end] : entry.parts) {
            target->copies.push_back(vk::BufferCopy{
                .srcOffset = start - arena->cpu_addr,
                .dstOffset = dst,
                .size = end - start,
            });
            dst += Common::AlignUp(end - start, 16);
        }
        total = dst;
        prefetch_latest[page] = PrefetchRef{batch, static_cast<u32>(batch->entries.size())};
        batch->entries.push_back(std::move(entry));
    }
    if (batch->entries.empty()) {
        return;
    }
    batch->tick = tick;
    scheduler.EndRendering();
    const auto cmdbuf = scheduler.CommandBuffer();
    const vk::MemoryBarrier2 before = {
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &before});
    for (const auto& [arena, copies] : by_arena) {
        cmdbuf.copyBuffer(arena->Handle(), batch->staging.Handle(), copies);
    }
    // The batch's tick after its copies: the copies are in host memory once it is (Landed).
    const vk::MemoryBarrier2 copied = {
        .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &copied});
    cmdbuf.fillBuffer(batch->staging.Handle(), PrefetchBatch::MarkOffset, 4, u32(tick));
    const vk::MemoryBarrier2 to_host = {
        .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eHost,
        .dstAccessMask = vk::AccessFlagBits2::eHostRead,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &to_host});
    prefetch_copied_pages.fetch_add(batch->entries.size(), std::memory_order_relaxed);
    prefetch_copied_bytes.fetch_add(total, std::memory_order_relaxed);
}

/// GPU thread, a guest write fault on pages with GPU data: true when every such page has a
/// finished copy newer than its last GPU write; their bytes are stored and they stop being GPU
/// data. False: nothing changed, the side queue reads them back.
bool BufferCache::TryPrefetched(VAddr page, u64 length) {
    if (!PrefetchEnabled()) {
        return false;
    }
    std::scoped_lock lock{prefetch_mutex};
    boost::container::small_vector<std::pair<VAddr, PrefetchRef>, 4> found;
    for (VAddr at = page; at < page + length; at += TRACKER_BYTES_PER_PAGE) {
        if (!memory_tracker->IsRegionGpuModified(at, TRACKER_BYTES_PER_PAGE)) {
            continue;
        }
        const auto it = prefetch_latest.find(at);
        if (it == prefetch_latest.end()) {
            if (prefetch_hits.contains(at)) {
                prefetch_missed.fetch_add(1, std::memory_order_relaxed);
            }
            return false;
        }
        PrefetchBatch* batch = it->second.batch;
        if (memory_tracker->LatestGpuWriteTick(at, TRACKER_BYTES_PER_PAGE) > batch->tick ||
            !PrefetchLanded(*batch)) {
            prefetch_missed.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        found.emplace_back(at, it->second);
    }
    if (found.empty()) {
        return false;
    }
    for (const auto& [at, ref] : found) {
        PrefetchBatch* batch = ref.batch;
        if (!batch->invalidated) {
            batch->staging.Invalidate(0, PrefetchBatch::StagingSize);
            batch->invalidated = true;
        }
        const auto& entry = batch->entries[ref.entry];
        const u8* staging = batch->staging.mapped_data.data();
        u64 offset = entry.offset;
        for (const auto& [start, end] : entry.parts) {
            // Only the bytes that are still the GPU's: a part handed back meanwhile holds newer
            // guest data.
            gpu_modified_ranges.ForEachInRange(start, end - start, [&](VAddr s, VAddr e) {
                WriteBackGpuData(std::bit_cast<u8*>(s), staging + offset + (s - start), e - s);
            });
            offset += Common::AlignUp(end - start, 16);
        }
        gpu_modified_ranges.Subtract(at, TRACKER_BYTES_PER_PAGE);
        memory_tracker->UnmarkRegionAsGpuModified(at, TRACKER_BYTES_PER_PAGE);
        prefetch_latest.erase(at);
        auto& hits = prefetch_hits[at];
        hits = static_cast<u8>(std::min<u32>(hits + 1u, 8u));
    }
    prefetch_served.fetch_add(found.size(), std::memory_order_relaxed);
    return true;
}

// bbport: deferred raycaster copies (see landing_gate.h; after drakolordx7's upstream PR #397). The
// guest part of the copy is made at the dispatch; the GPU-written bytes of the source land in the
// destination on a worker thread once the GPU work that wrote them has completed, in registration
// order.
struct BufferCache::Landing {
    u64 seq{};
    u64 tick{};
    vk::Buffer buffer;
    boost::container::small_vector<vk::BufferCopy, 4> copies; ///< dstOffset: in the side staging
    boost::container::small_vector<VAddr, 4> targets;         ///< guest address of each copy
    /// A shared page's GPU bytes (ShareGpuPage): the guest's bytes there when the page was
    /// handed over (same layout as the staging); a byte that differs at landing is the guest's.
    bool shared{false};
    std::vector<u8> before;
};

// bbport: a shared page's guest and GPU bytes are told apart by comparing with the guest's
// bytes at the handover, and a rewritten value can match them in some bytes: merged byte by
// byte, a pointer or T# came out half the guest's, half the GPU's (U3 chapter 2, leaving the
// museum: texture addresses with a stray top byte, then a crash). They are not mixed within
// an aligned 32-byte block (a T#; V#s, pointers and matrix rows fit too): a block with any
// byte changed is the guest's. Calls f(offset, bytes) for each run of blocks whose state is
// `changed`.
template <typename F>
static void ForEachSharedBlockRun(VAddr base, const u8* now, const u8* before, u64 size,
                                  bool changed, F&& f) {
    static constexpr u64 Block = 32;
    const auto block_end = [&](u64 at) {
        return std::min<u64>(size, Common::AlignUp(base + at + 1, Block) - base);
    };
    const auto differs = [&](u64 at, u64 end) {
        return std::memcmp(now + at, before + at, end - at) != 0;
    };
    for (u64 at = 0; at < size;) {
        const u64 end = block_end(at);
        if (differs(at, end) != changed) {
            at = end;
            continue;
        }
        u64 run_end = end;
        while (run_end < size) {
            const u64 next = block_end(run_end);
            if (differs(run_end, next) != changed) {
                break;
            }
            run_end = next;
        }
        f(at, run_end - at);
        at = run_end;
    }
}

static bool SharedWritesEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_SHARED_WRITES");
        return !(env && env[0] == '0');
    }();
    return enabled;
}

bool BufferCache::ShareGpuPage(VAddr page, u64 length) {
    if (!SharedWritesEnabled() || !side_queue || land_stopping.load(std::memory_order_acquire)) {
        return false;
    }
    const u64 first_block = page >> block_shift;
    const u64 last_block = (page + length - 1) >> block_shift;
    const Buffer* arena = GetArena(first_block, last_block);
    if (!arena || page < arena->cpu_addr || page + length > arena->cpu_addr + arena->size_bytes) {
        return false;
    }
    auto landing = std::make_shared<Landing>();
    landing->buffer = arena->Handle();
    landing->shared = true;
    u64 total = 0;
    gpu_modified_ranges.ForEachInRange(page, length, [&](VAddr start, VAddr end) {
        // Bytes already on their way back (an earlier write into the page) are left out.
        shared_gpu_ranges.ForEachNotInRange(start, end - start, [&](VAddr lo, u64 size) {
            total = Common::AlignUp(total, 64);
            landing->copies.push_back(vk::BufferCopy{
                .srcOffset = lo - arena->cpu_addr,
                .dstOffset = total,
                .size = size,
            });
            landing->targets.push_back(lo);
            total += size;
        });
    });
    if (landing->copies.empty()) {
        // Every GPU byte of the page is on its way back already.
        return shared_gpu_ranges.Intersects(page, length);
    }
    if (total > SideQueue::StagingSize) {
        return false;
    }
    // The landing waits on the timeline for the writing work, which must be submitted to signal
    // it (as in BeginSideDownload).
    const u64 tick = memory_tracker->LatestGpuWriteTick(page, length);
    if (tick == 0) {
        return false;
    }
    for (int flushes = 0; scheduler.CurrentTick() <= tick; ++flushes) {
        if (flushes == 2) {
            return false;
        }
        scheduler.Flush();
    }
    landing->tick = tick;
    landing->before.resize(total);
    for (size_t i = 0; i < landing->copies.size(); ++i) {
        memory->CopySparseMemory(landing->targets[i],
                                 landing->before.data() + landing->copies[i].dstOffset,
                                 landing->copies[i].size);
    }
    {
        std::scoped_lock lk{landing_mutex};
        if (landing_stop) {
            return false;
        }
        landing->seq = ++landing_registered_seq;
        landing_registered.store(landing->seq, std::memory_order_release);
        for (size_t i = 0; i < landing->copies.size(); ++i) {
            shared_gpu_ranges.Add(landing->targets[i], landing->copies[i].size);
            const u8* before = landing->before.data() + landing->copies[i].dstOffset;
            shared_before[landing->targets[i]].assign(before, before + landing->copies[i].size);
        }
        landing_queue.push_back(std::move(landing));
        if (!landing_thread.joinable()) {
            landing_thread = std::thread([this] { LandingWorker(); });
        }
    }
    landing_cv.notify_one();
    return true;
}

/// bbport diagnosis (BB_PERF_DIAG=1): landed shared pages, those the GPU wrote again after the
/// landing's work, and of those the ones marked CPU-modified (an upload takes the whole page
/// from guest memory, over the GPU's newer bytes), every 5 s. nullopt: a page not written again.
/// bbport: video memory bound into the buffer arenas so far (never given back: diagnosis of
/// memory growth over long sessions, printed with the shared landings).
static std::atomic<u64> g_resident_buffer_bytes{0};

static void NoteSharedRewrite(std::optional<bool> cpu_modified) {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_PERF_DIAG");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    static u64 landed = 0, rewritten = 0, at_risk = 0;
    static auto window = std::chrono::steady_clock::now();
    ++landed;
    rewritten += cpu_modified.has_value();
    at_risk += cpu_modified.value_or(false);
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5)) {
        return;
    }
    window = now;
    std::printf("Shared landings: %llu pages in 5 s, %llu written again by the GPU, %llu of them "
                "CPU-modified; buffer memory resident %llu MiB\n",
                static_cast<unsigned long long>(landed), static_cast<unsigned long long>(rewritten),
                static_cast<unsigned long long>(at_risk),
                static_cast<unsigned long long>(g_resident_buffer_bytes.load() >> 20));
    landed = rewritten = at_risk = 0;
}

void BufferCache::DrainSharedLandings() {
    if (!shared_landed_pending.load(std::memory_order_acquire)) {
        return;
    }
    std::vector<SharedLanded> landed;
    {
        std::scoped_lock lk{shared_landed_mutex};
        landed.swap(shared_landed);
        shared_landed_pending.store(false, std::memory_order_relaxed);
    }
    for (const auto& done : landed) {
        for (const auto& [start, end, guest_kept] : done.ranges) {
            shared_gpu_ranges.Subtract(start, end - start);
            shared_before.erase(start);
            for (VAddr page = Common::AlignDown(start, TRACKER_BYTES_PER_PAGE); page < end;
                 page += TRACKER_BYTES_PER_PAGE) {
                // The GPU wrote the page again after the landing's work: its data stays the GPU's.
                // Not marked CPU-modified either: uploads take whole pages, and guest memory
                // holds the landing's older GPU bytes (the guest's own writes there reached the
                // GPU through the shared uploads, or fault again).
                if (memory_tracker->LatestGpuWriteTick(page, TRACKER_BYTES_PER_PAGE) > done.tick) {
                    NoteSharedRewrite(
                        memory_tracker->IsRegionCpuModified(page, TRACKER_BYTES_PER_PAGE));
                    continue;
                }
                NoteSharedRewrite(std::nullopt);
                const VAddr lo = std::max(start, page);
                const VAddr hi = std::min<VAddr>(end, page + TRACKER_BYTES_PER_PAGE);
                // Guest bytes kept over the GPU's: an upload since the handover left them out.
                if (guest_kept) {
                    memory_tracker->MarkRegionAsCpuModified(lo, hi - lo);
                }
                gpu_modified_ranges.Subtract(lo, hi - lo);
                if (!gpu_modified_ranges.Intersects(page, TRACKER_BYTES_PER_PAGE)) {
                    memory_tracker->UnmarkRegionAsGpuModified(page, TRACKER_BYTES_PER_PAGE);
                }
            }
        }
    }
}

bool BufferCache::DeferGuestCopy(VAddr src, VAddr dst, u64 size) {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_SCALAR_COPY64_DEFER");
        return !(env && env[0] == '0');
    }();
    if (!enabled || !side_queue || land_stopping.load(std::memory_order_acquire) || size == 0 ||
        size > SideQueue::StagingSize / 2 || !memory->IsValidGpuMapping(src, size) ||
        !memory->IsValidGpuMapping(dst, size)) {
        return false;
    }
    const u64 first_block = src >> block_shift;
    const u64 last_block = (src + size - 1) >> block_shift;
    const Buffer* arena = GetArena(first_block, last_block);
    if (!arena || src < arena->cpu_addr || src + size > arena->cpu_addr + arena->size_bytes) {
        return false;
    }
    auto landing = std::make_shared<Landing>();
    landing->buffer = arena->Handle();
    u64 total = 0;
    gpu_modified_ranges.ForEachInRange(src, size, [&](VAddr start, VAddr end) {
        total = Common::AlignUp(total, 64);
        landing->copies.push_back(vk::BufferCopy{
            .srcOffset = start - arena->cpu_addr,
            .dstOffset = total,
            .size = end - start,
        });
        landing->targets.push_back(dst + (start - src));
        total += end - start;
    });
    if (landing->copies.empty() || total > SideQueue::StagingSize) {
        return false;
    }
    // The tick of the work that wrote the source. Everything is recorded by now (the dispatch
    // follows a drain of the draw pipe), so a write marked for the next tick is in the open
    // command buffer; that one is submitted here, so the tick completes without anybody waiting
    // for something else to submit it.
    u64 tick = memory_tracker->LatestGpuWriteTick(src, size);
    if (tick != 0) {
        tick = std::min(tick, scheduler.CurrentTick());
        if (tick >= scheduler.CurrentTick()) {
            scheduler.Flush();
        }
    }
    if (tick == 0) {
        return false; // page flags and written ranges disagree: nothing says when it lands
    }
    landing->tick = tick;
    // The guest part of the copy now; the GPU-written bytes follow when they have landed.
    memory->TryWriteBacking(reinterpret_cast<void*>(dst), reinterpret_cast<const void*>(src), size);
    {
        std::scoped_lock lk{landing_mutex};
        if (landing_stop) {
            return false;
        }
        landing->seq = ++landing_registered_seq;
        landing_registered.store(landing->seq, std::memory_order_release);
        landing_queue.push_back(std::move(landing));
        if (!landing_thread.joinable()) {
            landing_thread = std::thread([this] { LandingWorker(); });
        }
    }
    landing_cv.notify_one();
    return true;
}

/// Waits for the GPU to reach `tick`, in slices, so that the shutdown can cancel it. False when
/// cancelled or when the wait failed for a reason other than a lost device (which ends the game,
/// like the other GPU waits do).
bool BufferCache::WaitLandingTick(u64 tick) {
    auto& semaphore = *scheduler.GetWorkSemaphore();
    if (semaphore.IsFree(tick)) {
        return true;
    }
    semaphore.Refresh();
    if (semaphore.IsFree(tick)) {
        return true;
    }
    const vk::Device device = instance.GetDevice();
    const vk::Semaphore handle = semaphore.Handle();
    const vk::SemaphoreWaitInfo wait_info = {
        .semaphoreCount = 1,
        .pSemaphores = &handle,
        .pValues = &tick,
    };
    const auto begin = std::chrono::steady_clock::now();
    bool reported = false;
    while (!land_stopping.load(std::memory_order_acquire)) {
        const vk::Result result = device.waitSemaphores(&wait_info, 20'000'000ull);
        if (result == vk::Result::eSuccess) {
            semaphore.Refresh();
            return true;
        }
        if (result == vk::Result::eErrorDeviceLost) {
            Vulkan::DeviceLost(device);
        }
        if (result != vk::Result::eTimeout) {
            std::printf("Landing: waiting for tick %llu failed (%s); the copy lands without data\n",
                        static_cast<unsigned long long>(tick), vk::to_string(result).c_str());
            return false;
        }
        if (!reported && std::chrono::steady_clock::now() - begin > std::chrono::seconds(5)) {
            reported = true;
            char game_frame[96];
            std::printf("GPU stall: the landing thread waits 5 s for tick %llu (%s)\n",
                        static_cast<unsigned long long>(tick),
                        Libraries::VideoOut::GameFrameText(game_frame, sizeof(game_frame), true));
        }
    }
    return false;
}

// BB_LANDING_UNMAP_WAIT=0: an unmap does not wait for a landing that is writing into its range (code review A2),
// and landings do not mark themselves (one lock and wake-up each); for A/B.
static bool LandingUnmapWait() {
    static const bool on = [] {
        const char* env = std::getenv("BB_LANDING_UNMAP_WAIT");
        return !(env && env[0] == '0');
    }();
    return on;
}

void BufferCache::ForgetUnmapped(VAddr device_addr, u64 size) {
    {
        std::unique_lock lk{landing_mutex};
        if (landing_registered_seq > landing_done_seq) {
            unmapped_while_landing.push_back(
                {device_addr, device_addr + size, landing_registered_seq});
        }
        // A landing past its unmapped check writes its targets without looking again: the
        // range leaves only after it (CPU work, no GPU wait; code review A2).
        const auto merging_here = [&] {
            if (!landing_merging) {
                return false;
            }
            for (size_t i = 0; i < landing_merging->targets.size(); ++i) {
                const VAddr target = landing_merging->targets[i];
                if (target < device_addr + size &&
                    device_addr < target + landing_merging->copies[i].size) {
                    return true;
                }
            }
            return false;
        };
        if (LandingUnmapWait()) {
            landing_done_cv.wait(lk, [&] { return !merging_here(); });
        }
    }
    // After the wait: a landing that merged meanwhile reported its ranges, dropped here.
    DrainSharedLandings();
    gpu_modified_ranges.Subtract(device_addr, size);
    shared_gpu_ranges.Subtract(device_addr, size);
    for (auto it = shared_before.lower_bound(device_addr);
         it != shared_before.end() && it->first < device_addr + size;) {
        it = shared_before.erase(it);
    }
    memory_tracker->UnmarkRegionAsGpuModified(device_addr, size);
}

bool BufferCache::ExecuteLanding(Landing& landing) {
    auto& side = *side_queue;
    if (!WaitLandingTick(landing.tick)) {
        return false;
    }
    u64 total = 0;
    for (const auto& copy : landing.copies) {
        total = std::max(total, copy.dstOffset + copy.size);
    }
    // A slot of the side queue (the read-backs of guest write faults use the others).
    SideQueue::Slot* slot = nullptr;
    while (!(slot = side.Acquire())) {
        if (land_stopping.load(std::memory_order_acquire)) {
            return false;
        }
        std::this_thread::yield();
    }
    Vulkan::Check(side.device.resetCommandPool(*slot->pool));
    Vulkan::Check(slot->cmdbuf.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}));
    slot->cmdbuf.copyBuffer(landing.buffer, slot->staging.Handle(), landing.copies);
    const vk::MemoryBarrier2 to_host = {
        .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eHost,
        .dstAccessMask = vk::AccessFlagBits2::eHostRead,
    };
    slot->cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &to_host});
    Vulkan::Check(slot->cmdbuf.end());
    const vk::Semaphore timeline = scheduler.GetWorkSemaphore()->Handle();
    const vk::PipelineStageFlags wait_stage = vk::PipelineStageFlagBits::eTransfer;
    const u64 wait_value = landing.tick;
    const vk::TimelineSemaphoreSubmitInfo timeline_info = {
        .waitSemaphoreValueCount = 1,
        .pWaitSemaphoreValues = &wait_value,
    };
    const vk::SubmitInfo submit = {
        .pNext = &timeline_info,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &timeline,
        .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 1,
        .pCommandBuffers = &slot->cmdbuf,
    };
    {
        std::scoped_lock submit_lock{side.submit_mutex};
        Vulkan::Check(side.queue.submit(submit, *slot->fence));
    }
    // The tick has been reached, so the copy is short. In slices anyway: at shutdown it gets
    // half a second more.
    u32 slices_after_stop = 0;
    for (;;) {
        const vk::Result result = side.device.waitForFences(*slot->fence, true, 20'000'000ull);
        if (result == vk::Result::eSuccess) {
            break;
        }
        if (result == vk::Result::eErrorDeviceLost) {
            Vulkan::DeviceLost(side.device);
        }
        if (result != vk::Result::eTimeout) {
            Vulkan::Check(result);
        }
        if (land_stopping.load(std::memory_order_acquire) && ++slices_after_stop > 25) {
            return false; // the slot stays taken: its copy may still be running
        }
    }
    Vulkan::Check(side.device.resetFences(*slot->fence));
    slot->staging.Invalidate(0, total);
    // Targets the guest unmapped after this landing was registered get nothing (ForgetUnmapped).
    // From this snapshot on, an unmap of a target waits until the writes below are done
    // (landing_merging): a VA mapped again meanwhile must not get this landing's old bytes.
    std::vector<std::pair<VAddr, VAddr>> gone;
    {
        std::scoped_lock lk{landing_mutex};
        for (const auto& range : unmapped_while_landing) {
            if (range.seq >= landing.seq) {
                gone.emplace_back(range.lo, range.hi);
            }
        }
        if (LandingUnmapWait()) {
            landing_merging = &landing;
        }
    }
    // Calls `land(target, offset into the copy, size)` for the pieces of copy i still mapped.
    const auto for_each_mapped = [&gone, &landing](size_t i, auto&& land) {
        const VAddr target = landing.targets[i];
        const VAddr target_end = target + landing.copies[i].size;
        const auto hits = [&](const auto& range) {
            return target < range.second && range.first < target_end;
        };
        if (!std::ranges::any_of(gone, hits)) {
            land(target, u64{0}, target_end - target);
            return;
        }
        // Rare (an unmap during the landing): the pieces between the unmapped ranges.
        std::vector<std::pair<VAddr, VAddr>> cut;
        for (const auto& range : gone) {
            if (hits(range)) {
                cut.emplace_back(std::max(range.first, target), std::min(range.second, target_end));
            }
        }
        std::ranges::sort(cut);
        VAddr at = target;
        for (const auto& [lo, hi] : cut) {
            if (lo > at) {
                land(at, at - target, lo - at);
            }
            at = std::max(at, hi);
        }
        if (at < target_end) {
            land(at, at - target, target_end - at);
        }
    };
    if (landing.shared) {
        // Only the bytes the guest has not rewritten since the page was handed over.
        SharedLanded done{.tick = landing.tick};
        std::vector<u8> now;
        for (size_t i = 0; i < landing.copies.size(); ++i) {
            // Unmapped pieces report nothing: ForgetUnmapped dropped their state already, and a
            // landing registered there after a new map must keep its own (code review A1).
            for_each_mapped(i, [&](VAddr target, u64 offset, u64 size) {
                const u8* gpu =
                    slot->staging.mapped_data.data() + landing.copies[i].dstOffset + offset;
                const u8* before = landing.before.data() + landing.copies[i].dstOffset + offset;
                now.resize(size);
                memory->CopySparseMemory(target, now.data(), size);
                const bool guest_kept = std::memcmp(now.data(), before, size) != 0;
                // The guest keeps writing these pages: each word is replaced only if it still
                // holds the handover's value (compared and written at once).
                ForEachSharedBlockRun(target, now.data(), before, size, false,
                                      [&](u64 at, u64 bytes) {
                                          memory->TryMergeBacking(
                                              reinterpret_cast<void*>(target + at), before + at,
                                              gpu + at, bytes);
                                      });
                done.ranges.push_back({target, target + size, guest_kept});
            });
        }
        std::scoped_lock lk{shared_landed_mutex};
        shared_landed.push_back(std::move(done));
        shared_landed_pending.store(true, std::memory_order_release);
    } else {
        for (size_t i = 0; i < landing.copies.size(); ++i) {
            for_each_mapped(i, [&](VAddr target, u64 offset, u64 size) {
                memory->TryWriteBacking(reinterpret_cast<void*>(target),
                                        slot->staging.mapped_data.data() +
                                            landing.copies[i].dstOffset + offset,
                                        size);
            });
        }
    }
    if (LandingUnmapWait()) {
        {
            std::scoped_lock lk{landing_mutex};
            landing_merging = nullptr;
        }
        landing_done_cv.notify_all();
    }
    side.Release(slot);
    return true;
}

void BufferCache::LandingWorker() {
    Common::SetCurrentThreadName("bb:Landing");
    std::unique_lock lk{landing_mutex};
    for (;;) {
        landing_cv.wait(lk, [&] {
            return landing_stop || !landing_queue.empty() ||
                   (!gated_labels.empty() && gated_labels.front().seq <= landing_done_seq);
        });
        if (landing_stop) {
            break;
        }
        if (!gated_labels.empty() && gated_labels.front().seq <= landing_done_seq) {
            auto fn = std::move(gated_labels.front().fn);
            gated_labels.pop_front();
            gate_running = true;
            lk.unlock();
            fn();
            lk.lock();
            gate_running = false;
            gate_outstanding.fetch_sub(1, std::memory_order_release);
            continue;
        }
        const auto landing = std::move(landing_queue.front());
        landing_queue.pop_front();
        lk.unlock();
        // Lands without data when cancelled at shutdown or when the wait for the GPU failed:
        // the labels behind it go on either way.
        ExecuteLanding(*landing);
        lk.lock();
        landing_done_seq = landing->seq;
        std::erase_if(unmapped_while_landing,
                      [this](const UnmappedRange& range) { return range.seq <= landing_done_seq; });
        landing_done.store(landing->seq, std::memory_order_release);
        landing_done_cv.notify_all();
    }
    // Shutdown: what is still pending is dropped, nobody waits for it any more.
    landing_queue.clear();
    gated_labels.clear();
    gate_outstanding.store(0, std::memory_order_release);
    landing_done_seq = landing_registered_seq;
    landing_done.store(landing_done_seq, std::memory_order_release);
    landing_done_cv.notify_all();
    landing_exited.store(true, std::memory_order_release);
}

BufferCache::~BufferCache() {
    StopLanding();
    // fix/4gall-review: the sparse page table's slices, once the GPU is done with the table.
    if (!bda_slice_memory.empty() &&
        Vulkan::Scheduler::WaitDeviceIdle(instance.GetDevice()) == vk::Result::eSuccess) {
        bda_pagetable_buffer.reset();
        for (const vk::DeviceMemory memory : bda_slice_memory) {
            instance.GetDevice().freeMemory(memory);
            Vulkan::Vram::buffer_bytes.fetch_sub(bda_slice_bytes, std::memory_order_relaxed);
        }
        bda_slice_memory.clear();
    }
}

void BufferCache::StopLanding() {
    // Stop first: nothing new goes to the landing thread, and the waits on it (its wait for the
    // GPU, the guest-visible labels waiting behind a landing) let go.
    const auto stop_begin = std::chrono::steady_clock::now();
    land_stopping.store(true, std::memory_order_release);
    land_instance.store(nullptr, std::memory_order_release);
    u64 dropped_copies = 0;
    size_t dropped_labels = 0;
    {
        std::scoped_lock lk{landing_mutex};
        landing_stop = true;
        dropped_copies = landing_registered_seq - landing_done_seq;
        dropped_labels = gated_labels.size();
    }
    landing_cv.notify_all();
    landing_done_cv.notify_all();
    if (landing_thread.joinable()) {
        // The thread leaves its waits within a slice (20 ms). If it is stuck in the driver
        // anyway the process must still end: this runs from the exit of the game.
        for (int ms = 0; ms < 3000 && !landing_exited.load(std::memory_order_acquire); ++ms) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (landing_exited.load(std::memory_order_acquire)) {
            landing_thread.join();
            if (dropped_copies != 0 || dropped_labels != 0) {
                std::printf("Landing thread stopped: %llu copies and %zu labels were still pending "
                            "(%lld ms)\n",
                            static_cast<unsigned long long>(dropped_copies), dropped_labels,
                            static_cast<long long>(
                                std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - stop_begin)
                                    .count()));
            }
        } else {
            std::printf("Landing thread did not stop within 3 s: ending the process\n");
            std::fflush(nullptr);
            runtime_output_flush();
            std::_Exit(0);
        }
    }
}

bool BufferCache::LandingGateActive() const {
    return PendingLanding() != 0 || gate_outstanding.load(std::memory_order_acquire) != 0;
}

u64 BufferCache::PendingLanding() const {
    const u64 registered = landing_registered.load(std::memory_order_acquire);
    return registered > landing_done.load(std::memory_order_acquire) ? registered : 0;
}

void BufferCache::WaitLanding(u64 seq) {
    if (seq == 0 || landing_done.load(std::memory_order_acquire) >= seq) {
        return;
    }
    std::unique_lock lk{landing_mutex};
    // Released at shutdown as well; a stall is reported, not ended (the landing thread waits for
    // the GPU, which ends the game when the device is lost).
    const auto done = [&] { return landing_stop || landing_done_seq >= seq; };
    if (!landing_done_cv.wait_for(lk, std::chrono::seconds(5), done)) {
        char game_frame[96];
        std::printf("GPU stall: a label waits 5 s for the landing of copy %llu (%s)\n",
                    static_cast<unsigned long long>(seq),
                    Libraries::VideoOut::GameFrameText(game_frame, sizeof(game_frame), true));
        landing_done_cv.wait(lk, done);
    }
}

bool BufferCache::LandingClear(u64 seq) {
    std::scoped_lock lk{landing_mutex};
    return landing_stop || (seq <= landing_done_seq && gated_labels.empty() && !gate_running);
}

void BufferCache::RunAfterLanding(u64 seq, std::function<void()> fn) {
    {
        std::unique_lock lk{landing_mutex};
        if (landing_stop || (seq <= landing_done_seq && gated_labels.empty() && !gate_running)) {
            lk.unlock();
            fn();
            return;
        }
        gated_labels.push_back({seq, std::move(fn)});
        gate_outstanding.fetch_add(1, std::memory_order_release);
    }
    landing_cv.notify_one();
}

namespace LandingGate {
u64 Pending() {
    auto* cache = land_instance.load(std::memory_order_acquire);
    return cache ? cache->PendingLanding() : 0;
}
bool Active() {
    auto* cache = land_instance.load(std::memory_order_acquire);
    return cache && cache->LandingGateActive();
}
void Wait(u64 seq) {
    if (auto* cache = land_instance.load(std::memory_order_acquire)) {
        cache->WaitLanding(seq);
    }
}
void Run(u64 seq, std::function<void()> fn) {
    if (auto* cache = land_instance.load(std::memory_order_acquire)) {
        cache->RunAfterLanding(seq, std::move(fn));
    } else {
        fn();
    }
}
bool Stopped() {
    return land_stopping.load(std::memory_order_acquire);
}
bool Clear(u64 seq) {
    auto* cache = land_instance.load(std::memory_order_acquire);
    return !cache || cache->LandingClear(seq);
}
} // namespace LandingGate

void BufferCache::ForceUpload(VAddr device_addr, u64 size) {
    if (!IsRegionGpuModified(device_addr, size)) {
        memory_tracker->MarkRegionAsCpuModified(device_addr, size);
    }
}

namespace {
/// bbport: the guest frame (g_guest_frames) in which the GPU last bound each 4 KiB page of the
/// GPU heap window, read or written (BufferCache::ObtainBuffer). GPU data still in use, such as
/// buffers a compute shader made once and every frame draws from, is never taken for dead.
constexpr VAddr GpuUseLow = 0x1000000000ull, GpuUseHigh = 0x1200000000ull;
std::unique_ptr<u32[]> gpu_use_frame{new u32[(GpuUseHigh - GpuUseLow) >> 12]{}};

void NoteGpuUse(VAddr address, u64 size) {
    const VAddr begin = std::max(address, GpuUseLow);
    const VAddr end = std::min(address + size, GpuUseHigh);
    if (begin >= end) {
        return;
    }
    const u32 frame = g_guest_frames.load(std::memory_order_relaxed);
    for (u64 page = (begin - GpuUseLow) >> 12, last = (end - 1 - GpuUseLow) >> 12; page <= last;
         ++page) {
        gpu_use_frame[page] = frame;
    }
}

// bbport diagnosis: the latest resolutions of CPU writes to pages holding GPU data, printed on
// a GPU crash for the buffers the crashed command read (BB_GPU_CHECKPOINTS=1).
struct FaultEvent {
    VAddr page;
    u32 length;
    u32 frame;
    u32 gpu_write;
    u32 gpu_use;
    u32 kind; // 1 dropped, 3 read back, 4 read back on the side queue (2: merged, removed)
};
constexpr u64 FaultHistorySize = 1u << 16;
std::unique_ptr<FaultEvent[]> fault_history;
std::atomic<u64> fault_events{0};

/// bbport diagnosis (BB_PERF_DIAG=1): side queue read-backs of write faults split by whether the
/// write lands on GPU-written bytes or only next to them, and whether the GPU work that wrote the
/// page had finished at the fault.
void NoteFaultSplit(bool on_gpu_bytes, bool work_done, std::chrono::steady_clock::duration waited,
                    bool shared = false) {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_PERF_DIAG");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    static std::array<u64, 5> count{}, ns{};
    static auto window = std::chrono::steady_clock::now();
    const u32 kind = shared ? 4 : (on_gpu_bytes ? 2 : 0) | (work_done ? 1 : 0);
    ++count[kind];
    ns[kind] += std::chrono::duration_cast<std::chrono::nanoseconds>(waited).count();
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5)) {
        return;
    }
    const double seconds = std::chrono::duration<double>(now - window).count();
    window = now;
    std::printf("Fault split: next to GPU bytes: work done %.0f/s %.1f ms/s, in flight %.0f/s "
                "%.1f ms/s; on GPU bytes: work done %.0f/s %.1f ms/s, in flight %.0f/s %.1f ms/s; shared (no wait) %.0f/s "
                "%.1f ms/s\n",
                count[1] / seconds, ns[1] / 1e6 / seconds, count[0] / seconds,
                ns[0] / 1e6 / seconds, count[3] / seconds, ns[3] / 1e6 / seconds,
                count[2] / seconds, ns[2] / 1e6 / seconds, count[4] / seconds,
                ns[4] / 1e6 / seconds);
    count = {};
    ns = {};
}

/// bbport diagnosis (BB_PERF_DIAG=1): every 5 s, the 64 KiB regions whose guest writes waited
/// for a side queue read-back most often, with the time waited and how many guest frames ago the
/// GPU wrote / last used the faulting page.
void NoteSideDownload(VAddr page, std::chrono::steady_clock::duration waited, u32 write_age,
                      u32 use_age) {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_PERF_DIAG");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    struct Stat {
        VAddr region;
        u32 count;
        u64 ns;
        u32 min_write_age, max_write_age, min_use_age;
    };
    static std::array<Stat, 64> stats{};
    static u64 total = 0, total_ns = 0;
    static auto window = std::chrono::steady_clock::now();
    const VAddr region = page & ~VAddr{0xFFFF};
    const u64 ns = std::chrono::duration_cast<std::chrono::nanoseconds>(waited).count();
    ++total;
    total_ns += ns;
    auto slot = std::ranges::find_if(stats, [&](const Stat& s) { return s.count && s.region == region; });
    if (slot == stats.end()) {
        slot = std::ranges::min_element(stats, {}, &Stat::count);
        *slot = {region, 0, 0, write_age, write_age, use_age};
    }
    ++slot->count;
    slot->ns += ns;
    slot->min_write_age = std::min(slot->min_write_age, write_age);
    slot->max_write_age = std::max(slot->max_write_age, write_age);
    slot->min_use_age = std::min(slot->min_use_age, use_age);
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5)) {
        return;
    }
    const double seconds = std::chrono::duration<double>(now - window).count();
    window = now;
    std::printf("Side read-backs: %.0f/s, %.1f ms/s waited\n", total / seconds,
                total_ns / 1e6 / seconds);
    std::ranges::sort(stats, std::greater{}, &Stat::count);
    for (u32 i = 0; i < 10 && stats[i].count; ++i) {
        const auto& s = stats[i];
        std::printf("  %#llx: %.1f/s, %.0f us each, GPU wrote %u-%u frames ago, used %u ago\n",
                    static_cast<unsigned long long>(s.region), s.count / seconds,
                    s.ns / 1e3 / s.count, s.min_write_age, s.max_write_age, s.min_use_age);
    }
    stats = {};
    total = total_ns = 0;
}

void NoteFault(VAddr page, u64 length, u32 frame, u32 gpu_write, u32 gpu_use, u32 kind) {
    if (!fault_history) {
        return;
    }
    const u64 n = fault_events.fetch_add(1, std::memory_order_relaxed);
    fault_history[n % FaultHistorySize] = {page, static_cast<u32>(length), frame, gpu_write,
                                           gpu_use, kind};
}

/// The latest frame the GPU bound a page of the range; outside the window: now (in use).
u32 LastGpuUse(VAddr address, u64 size) {
    if (address < GpuUseLow || address + size > GpuUseHigh) {
        return g_guest_frames.load(std::memory_order_relaxed);
    }
    u32 latest = 0;
    for (u64 page = (address - GpuUseLow) >> 12, last = (address + size - 1 - GpuUseLow) >> 12;
         page <= last; ++page) {
        latest = std::max(latest, gpu_use_frame[page]);
    }
    return latest;
}
} // namespace

} // namespace VideoCore

// bbport: U3 frees a cloth simulation's buffers right after its last dispatch and its heap reuses
// the memory at once, keeping its free list in the freed block. The buffers' GPU data stayed
// recorded (a writable binding marks the whole bound range), and a later fault on the page read
// it back over the list where the guest's new bytes equalled the old ones (the merge, since
// removed, kept the GPU's bytes there): the next allocation crashed (image+0x4944cb). With exact
// read-backs before a page opens this should not happen any more; the guard stays as a safety
// net (BB_U3_FREE_HOOK=0: off). Frees are noted in a
// lock-free ring (a level change frees thousands of blocks; a lock per free stalled the game
// thread and characters fell through the floor); read-backs walk the noted blocks and leave out
// the header and list links of those still free. The rest of a freed block keeps the GPU's
// data, as on the console: U3 still reads some freed buffers on the GPU.
namespace {
struct FreedNote {
    std::atomic<u64> sequence{0}; // index + 1 once written
    VAddr start = 0, end = 0;
    u32 frame = 0;
};
constexpr u64 FreedNoteCount = 4096;
constexpr u32 FreedNoteFrames = 8;
std::array<FreedNote, FreedNoteCount> freed_notes;
std::atomic<u64> freed_head{0};
std::atomic<u32> freed_last_frame{0};
} // namespace

extern "C" void bbgpu_note_guest_free(uintptr_t address, uint64_t size) {
    const u64 index = freed_head.fetch_add(1, std::memory_order_relaxed);
    auto& note = freed_notes[index % FreedNoteCount];
    const u32 frame = VideoCore::g_guest_frames.load(std::memory_order_relaxed);
    note.sequence.store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    note.start = address;
    note.end = address + size;
    note.frame = frame;
    note.sequence.store(index + 1, std::memory_order_release);
    freed_last_frame.store(frame, std::memory_order_relaxed);
}

namespace VideoCore {

void BufferCache::WriteBackGpuData(u8* dst, const u8* data, u64 size) {
    const u32 frame = g_guest_frames.load(std::memory_order_relaxed);
    const u64 head = freed_head.load(std::memory_order_acquire);
    if (head == 0 || frame - freed_last_frame.load(std::memory_order_relaxed) > FreedNoteFrames) {
        memory->TryWriteBacking(dst, data, size);
        return;
    }
    const VAddr start = reinterpret_cast<VAddr>(dst);
    const VAddr end = start + size;
    boost::container::small_vector<std::pair<VAddr, VAddr>, 4> skip;
    // U3's heap blocks: a 16-byte header with the block's size at +4 (header included;
    // positive while free, negative while allocated), the next block right after. A noted
    // range is walked block by block (a freed block may have been split or merged since); the
    // header and list links (next, previous) of the free blocks in it are the heap's.
    constexpr s32 MaxBlock = 64 << 20;
    for (u64 index = head > FreedNoteCount ? head - FreedNoteCount : 0; index < head; ++index) {
        const auto& note = freed_notes[index % FreedNoteCount];
        if (note.sequence.load(std::memory_order_acquire) != index + 1) {
            continue;
        }
        const VAddr note_start = note.start, note_end = note.end;
        const u32 note_frame = note.frame;
        if (note.sequence.load(std::memory_order_acquire) != index + 1 ||
            frame - note_frame > FreedNoteFrames || note_start - 0x10 >= end ||
            note_end + 0x10 <= start) {
            continue;
        }
        for (VAddr at = note_start - 0x10; at <= note_end && at < end;) {
            s32 block_size;
            if (!runtime_memory_read_backing(at + 4, &block_size, 4)) {
                break;
            }
            const s32 length = block_size < 0 ? -block_size : block_size;
            if (length < 0x20 || length > MaxBlock || (length & 0xf) != 0) {
                break;
            }
            if (block_size > 0 && at + 0x20 > start && at < end) {
                skip.emplace_back(std::max(at, start), std::min<VAddr>(at + 0x20, end));
            }
            at += length;
        }
    }
    if (skip.empty()) {
        memory->TryWriteBacking(dst, data, size);
        return;
    }
    std::sort(skip.begin(), skip.end());
    VAddr cursor = start;
    for (const auto& [skip_start, skip_end] : skip) {
        if (skip_start > cursor) {
            memory->TryWriteBacking(reinterpret_cast<void*>(cursor), data + (cursor - start),
                                    skip_start - cursor);
        }
        cursor = std::max(cursor, skip_end);
    }
    if (end > cursor) {
        memory->TryWriteBacking(reinterpret_cast<void*>(cursor), data + (cursor - start), end - cursor);
    }
}

void BufferCache::InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks) {
    ForgetStreamCopies();
    {
        // bbport diagnosis: the thread of guest writes over BB_GPU_WRITE_WATCH's 64 KiB.
        static const VAddr watch = [] {
            const char* env = std::getenv("BB_GPU_WRITE_WATCH");
            return env ? static_cast<VAddr>(std::strtoull(env, nullptr, 16)) : VAddr{0};
        }();
        static std::atomic<u32> thread_prints{0};
        if (watch && device_addr < watch + 0x10000 && watch < device_addr + size &&
            thread_prints.fetch_add(1, std::memory_order_relaxed) < 12) {
            std::printf("GPU write watch: write at %#llx from thread '%s'%s\n",
                        static_cast<unsigned long long>(device_addr),
                        Common::GetCurrentThreadName().c_str(), assume_locks ? " (GPU side)" : "");
        }
    }
    memory_tracker->InvalidateRegion(device_addr, size, [this, device_addr, size, assume_locks] {
        // bbport: a guest write to a page holding GPU data read that data back first, which
        // waits for the whole GPU queue (U3's Cartagena square: ~70 times a second, 5-20 ms each,
        // the writing game thread stopped). Now the GPU's
        // data is read back on a second queue, which waits on the GPU for the work that
        // wrote the page only (DownloadOnSideQueue, BB_SIDE_DOWNLOAD=0: off). The page becomes
        // accessible only with the GPU's data in it: the guest may read that data next (the same
        // rings hand out neighbouring blocks, and its fences are written when the commands are
        // recorded, before the GPU ran them). Making the page writable at once and merging at
        // the next upload left those bytes stale until then (U3's London bar fight crashed on
        // one) and dropped guest writes of a byte's old value.
        // BB_DEAD_GPU_FRAMES=N (diagnosis): GPU data written and not bound for N guest frames is
        // dropped as dead. Wrong for state a solver keeps between runs and idles over a few
        // frames (U3's cloth at ~80 FPS: the GPU hung in its solver, device lost).
        static const u32 dead_frames = [] {
            const char* env = std::getenv("BB_DEAD_GPU_FRAMES");
            return env ? static_cast<u32>(std::strtoul(env, nullptr, 10)) : 0u;
        }();
        const VAddr page = Common::AlignDown(device_addr, TRACKER_BYTES_PER_PAGE);
        const u64 length = Common::AlignUp(device_addr + size, TRACKER_BYTES_PER_PAGE) - page;
        // Decided on the GPU thread, where GPU writes are recorded: none can come in between.
        auto resolve = [this, page, length, device_addr, size] {
            // bbport diagnosis: guest writes over BB_GPU_WRITE_WATCH's 64 KiB (see ObtainBuffer).
            static const VAddr watch = [] {
                const char* env = std::getenv("BB_GPU_WRITE_WATCH");
                return env ? static_cast<VAddr>(std::strtoull(env, nullptr, 16)) : VAddr{0};
            }();
            static std::atomic<u32> fault_prints{0};
            if (watch && device_addr < watch + 0x10000 && watch < device_addr + size &&
                fault_prints.fetch_add(1, std::memory_order_relaxed) < 40) {
                std::printf("GPU write watch: guest write fault at %#llx+%#llx\n",
                            static_cast<unsigned long long>(device_addr),
                            static_cast<unsigned long long>(size));
            }
            const u32 frames = g_guest_frames.load(std::memory_order_relaxed);
            const u32 gpu_write = memory_tracker->LatestGpuWriteFrame(page, length);
            const u32 gpu_use = LastGpuUse(page, length);
            const auto side_start = std::chrono::steady_clock::now();
            // bbport diagnosis (BB_FAULT_REGIONS=1): faults by 1 MiB region every 5 s, with
            // how many frames ago the GPU last wrote the page.
            static const bool fault_regions = [] {
                const char* env = std::getenv("BB_FAULT_REGIONS");
                return env && env[0] == '1';
            }();
            if (fault_regions) {
                static std::map<VAddr, std::array<u64, 3>> regions; // count, gpu written this/last frame
                static auto window = std::chrono::steady_clock::now();
                auto& r = regions[page >> 20];
                ++r[0];
                r[1] += frames == gpu_write;
                r[2] += frames == gpu_write + 1;
                if (side_start - window >= std::chrono::seconds(5)) {
                    std::string line;
                    for (const auto& [region, c] : regions) {
                        if (c[0] >= 50) {
                            line += fmt::format(" {:#x}:{:.0f}/s({:.0f}% same frame,{:.0f}% previous)",
                                                region << 20, c[0] / 5.0, 100.0 * c[1] / c[0],
                                                100.0 * c[2] / c[0]);
                        }
                    }
                    std::printf("Fault regions:%s\n", line.c_str());
                    regions.clear();
                    window = side_start;
                }
            }
            const bool on_gpu_bytes = gpu_modified_ranges.Intersects(device_addr, size);
            const bool work_done =
                scheduler.IsFree(memory_tracker->LatestGpuWriteTick(page, length));
            DrainSharedLandings();
            // Shared: GPU bytes still being written, or on GPU bytes already on their way back
            // (the landing keeps what the guest writes there and uploads take it).
            bool on_pending_only = true;
            gpu_modified_ranges.ForEachInRange(device_addr, size, [&](VAddr start, VAddr end) {
                on_pending_only = on_pending_only && shared_gpu_ranges.Contains(start, end - start);
            });
            if ((!work_done || (on_gpu_bytes && on_pending_only)) && ShareGpuPage(page, length)) {
                memory_tracker->MarkRegionAsCpuModified(device_addr, size);
                NoteFaultSplit(false, false, std::chrono::steady_clock::now() - side_start, true);
                return;
            }
            if (DownloadOnSideQueue(page, length)) {
                NoteFaultSplit(on_gpu_bytes, work_done,
                               std::chrono::steady_clock::now() - side_start);
                memory_tracker->MarkRegionAsCpuModified(device_addr, size);
                BbStats::gpu_side_downloads.fetch_add(1, std::memory_order_relaxed);
                NoteFault(page, length, frames, gpu_write, gpu_use, 4);
                NoteSideDownload(page, std::chrono::steady_clock::now() - side_start,
                                 frames - gpu_write, frames - gpu_use);
                return;
            }
            if (dead_frames && frames >= dead_frames && gpu_write <= frames - dead_frames &&
                gpu_use <= frames - dead_frames) {
                gpu_modified_ranges.Subtract(page, length);
                memory_tracker->UnmarkRegionAsGpuModified(page, length);
                memory_tracker->MarkRegionAsCpuModified(device_addr, size);
                BbStats::dead_gpu_drops.fetch_add(1, std::memory_order_relaxed);
                NoteFault(page, length, frames, gpu_write, gpu_use, 1);
                return;
            }
            ReadMemory(device_addr, size, true, true);
            BbStats::gpu_read_backs.fetch_add(1, std::memory_order_relaxed);
            NoteFault(page, length, frames, gpu_write, gpu_use, 3);
        };
        // bbport: a guest thread waits for its own side queue read-back (BB_ASYNC_SIDE_DOWNLOAD=1;
        // default off: the GPU thread waits, as before. While a read-back is in flight the GPU
        // thread read stale guest memory for later draws: one-frame geometry spikes in U3's pub). The GPU thread submits the copy and
        // goes on; the guest thread waits for it and stores the data; the GPU thread then hands
        // the pages back unless it wrote one of them meanwhile (then the synchronous path). In
        // U3's Cartagena square the GPU thread spent ~40% waiting for these read-backs.
        static const bool async_side = [] {
            const char* env = std::getenv("BB_ASYNC_SIDE_DOWNLOAD");
            return env && env[0] == '1';
        }();
        static const bool ordered = [] {
            const char* env = std::getenv("BB_ORDERED_FAULTS");
            return !(env && env[0] == '0');
        }();
        if (assume_locks) {
            resolve();
        } else if (ReadBackOnFaultThread(device_addr, size)) {
            // read back on this thread (che2281337): nothing more to do
        } else if (!async_side && ordered) {
            liverpool->SendOrderedCommand(std::move(resolve));
        } else if (!async_side) {
            liverpool->SendCommand<true>(std::move(resolve));
        } else {
            SideTicket ticket;
            ticket.async = true;
            bool started = false;
            u32 frames = 0, gpu_write = 0, gpu_use = 0;
            const auto side_start = std::chrono::steady_clock::now();
            // BB_ASYNC_DRAIN_BEGIN=1 (diagnosis): the draws already queued run first, so writes
            // they make to these pages are recorded before the read-back is chosen.
            static const bool drain_begin = [] {
                const char* env = std::getenv("BB_ASYNC_DRAIN_BEGIN");
                return env && env[0] == '1';
            }();
            liverpool->SendCommand<true>([&] {
                if (drain_begin && Vulkan::g_drain_draw_pipe) {
                    Vulkan::g_drain_draw_pipe();
                }
                frames = g_guest_frames.load(std::memory_order_relaxed);
                gpu_write = memory_tracker->LatestGpuWriteFrame(page, length);
                gpu_use = LastGpuUse(page, length);
                started = BeginSideDownload(page, length, ticket);
                if (!started) {
                    resolve();
                } else {
                    g_async_stalled.fetch_add(1, std::memory_order_relaxed);
                }
            });
            if (started) {
                WaitSideDownload(ticket);
                liverpool->SendCommand<true>([&] {
                    // Draws queued for the recording thread while the guest waited expect the
                    // GPU's data in these pages: they run before the pages are the guest's
                    // again (else they upload what the guest writes next: one-frame spikes).
                    if (Vulkan::g_drain_draw_pipe) {
                        Vulkan::g_drain_draw_pipe();
                    }
                    struct Unstall {
                        ~Unstall() { g_async_stalled.fetch_sub(1, std::memory_order_relaxed); }
                    } unstall;
                    if (!FinishSideDownload(ticket, page, length)) {
                        resolve(); // the GPU wrote a page meanwhile: decide again
                        return;
                    }
                    memory_tracker->MarkRegionAsCpuModified(device_addr, size);
                    BbStats::gpu_side_downloads.fetch_add(1, std::memory_order_relaxed);
                    NoteFault(page, length, frames, gpu_write, gpu_use, 4);
                    NoteSideDownload(page, std::chrono::steady_clock::now() - side_start,
                                     frames - gpu_write, frames - gpu_use);
                });
            }
        }
    });
}

/// bbport diagnosis: starts the fault history (BB_GPU_CHECKPOINTS=1).
void EnableFaultHistory() {
    fault_history = std::make_unique<FaultEvent[]>(FaultHistorySize);
}

/// bbport diagnosis: the recorded fault resolutions on pages of [address, address + size),
/// newest first.
void PrintFaultHistory(VAddr address, u64 size) {
    if (!fault_history) {
        return;
    }
    static constexpr const char* kinds[] = {"?", "dropped", "merged", "read back",
                                            "read back on the side queue"};
    const u64 total = fault_events.load();
    const u64 oldest = total > FaultHistorySize ? total - FaultHistorySize : 0;
    const u32 now = g_guest_frames.load();
    u32 printed = 0;
    for (u64 n = total; n > oldest && printed < 12; --n) {
        const auto& e = fault_history[(n - 1) % FaultHistorySize];
        if (e.page < address + size && address < e.page + e.length) {
            std::printf("GPU crash:       page 0x%llx+0x%x %s %u frames ago (GPU write frame %u, "
                        "last bound %u, fault frame %u)\n",
                        static_cast<unsigned long long>(e.page), e.length, kinds[std::min<u32>(e.kind, 4)],
                        now - e.frame, e.gpu_write, e.gpu_use, e.frame);
            ++printed;
        }
    }
}

// bbport: the game fills its per-frame buffers (constants, skinning output) sequentially and
// every 4 KiB page cost a protection fault (~110k/s in Hunter's Nightmare, a fifth of each
// render worker's time in the kernel). A fault unprotects the aligned window around it instead;
// pages marked CPU-modified without being written only cost an upload when bound.
// Item: context = BufferCache, source = guest address, destination = host pointer, size,
// extra = the Buffer whose mapping holds the destination (flushed after the copy).
extern "C" void BbLateWriteNote(u64 address, u64 size); // diagnosis, vk_rasterizer.cpp (BB_LATE_WRITE_CHECK)
void BufferCache::RunGuestCopy(const BbCopy::Item& item) {
    auto* cache = static_cast<BufferCache*>(item.context);
    auto* dst = reinterpret_cast<u8*>(item.destination);
    cache->memory->CopySparseMemory(item.source, dst, item.size);
    BbLateWriteNote(item.source, item.size);
    auto* buffer = reinterpret_cast<Buffer*>(item.extra);
    buffer->Flush(dst - buffer->mapped_data.data(), item.size);
}

// Small guest copies run on the recording thread (it spins for work: no wakeup, and it is
// idle most of the time); PoolSmallCopies (toggle 524288) batches them for the copy threads.
void BufferCache::SmallGuestCopy(const BbCopy::Item& item) {
    if (scheduler.IsRecordingDeferred() && !BbToggle::Disabled(BbToggle::PoolSmallCopies)) {
        scheduler.RecordHostCopy([item] { item.run(item); });
        return;
    }
    BbCopy::QueueCopy(item);
}

void BufferCache::ExtendWriteFault(VAddr device_addr) {
    static const u64 window = [] {
        const char* env = std::getenv("BB_FAULT_WINDOW");
        const u64 kib = env ? std::strtoull(env, nullptr, 10) : 256;
        return std::bit_ceil(std::clamp<u64>(kib, 4, 1024)) * 1024;
    }();
    if (window <= TRACKER_BYTES_PER_PAGE || BbToggle::Disabled(BbToggle::FaultWindow)) {
        return;
    }
    memory_tracker->ExtendWriteFault(Common::AlignDown(device_addr, window), window);
}

void BufferCache::ReadMemory(VAddr device_addr, u64 size, bool is_write, bool assume_locks) {
    const auto flush_request = [this, device_addr, size, is_write] {
        const u32 first_block = device_addr >> block_shift;
        const u32 last_block = (device_addr + size - 1) >> block_shift;
        const auto* arena = GetArena(first_block, last_block);

        // GPU-modified ranges come as many small scattered islands,
        // so the download is widened to a window around the request
        constexpr u64 WindowSize = 512_KB;
        const VAddr arena_end = arena->cpu_addr + arena->size_bytes;
        const VAddr window_start =
            std::max<VAddr>(Common::AlignDown(device_addr, WindowSize), arena->cpu_addr);
        const VAddr window_end = std::min<VAddr>(
            std::max<VAddr>(window_start + WindowSize, device_addr + size), arena_end);
        DownloadMemory(arena, window_start, window_end - window_start);
        if (is_write) {
            memory_tracker->MarkRegionAsCpuModified(device_addr, size);
        }
    };
    if (assume_locks) {
        flush_request();
    } else {
        liverpool->SendCommand<true>(std::move(flush_request));
    }
}

void BufferCache::ReadBackLater(VAddr device_addr, u32 size) {
    if (!IsRegionGpuModified(device_addr, size)) {
        return; // guest memory holds the latest data
    }
    // Copies still waiting are dropped past this many (the GPU ran far behind).
    if (late_read_backs.size() >= 32) {
        staging_pool.FreeDeferred(late_read_backs.front().staging);
        late_read_backs.erase(late_read_backs.begin());
    }
    const u32 first_block = device_addr >> block_shift;
    const u32 last_block = (device_addr + size - 1) >> block_shift;
    const auto* arena = GetArena(first_block, last_block);
    const auto staging = staging_pool.Request(size, VideoCore::MemoryType::HostCached, 0, true);
    const vk::BufferCopy copy{
        .srcOffset = device_addr - arena->cpu_addr,
        .dstOffset = staging.offset,
        .size = size,
    };
    runtime.CopyBuffer(arena, staging.buffer, std::span(&copy, 1));
    late_read_backs.push_back({staging, scheduler.CurrentTick(), device_addr, size});
}

void BufferCache::CompleteReadBacks() {
    std::erase_if(late_read_backs, [this](const LateReadBack& entry) {
        if (!scheduler.IsFree(entry.tick)) {
            return false;
        }
        entry.staging.buffer->Invalidate(entry.staging.offset, entry.size);
        // BB_READBACK_SMALL_LOG=1: the first values with what guest memory held before.
        static const bool log = [] {
            const char* env = std::getenv("BB_READBACK_SMALL_LOG");
            return env && env[0] == '1';
        }();
        static int logged = 0;
        if (log && logged < 12 && entry.size >= 16) {
            ++logged;
            float was[4], now[4];
            std::memcpy(was, std::bit_cast<const void*>(entry.address), sizeof(was));
            std::memcpy(now, entry.staging.mapped, sizeof(now));
            std::printf("Late read-back: %#llx was %g %g %g %g, now %g %g %g %g\n",
                        static_cast<unsigned long long>(entry.address), was[0], was[1], was[2],
                        was[3], now[0], now[1], now[2], now[3]);
        }
        // bbport: only the pages that still hold GPU data, checked under their region's lock.
        // The copy was taken when the dispatch was recorded; a fault read back since (the
        // faulting thread or the ordered path) may have handed a page to the guest, which wrote
        // it: storing the older copy then put GPU data over guest pointers (U3 rooftop route, a
        // 10 KiB store from this thread 2 ms after the faulting thread settled the page).
        // BB_LATE_READBACK_CHECK=0: the whole copy, as before.
        static const bool check = [] {
            const char* env = std::getenv("BB_LATE_READBACK_CHECK");
            return !(env && env[0] == '0');
        }();
        if (!check) {
            WriteBackGpuData(std::bit_cast<u8*>(entry.address), entry.staging.mapped, entry.size);
        } else {
            const VAddr end = entry.address + entry.size;
            for (VAddr page = Common::AlignDown(entry.address, TRACKER_BYTES_PER_PAGE); page < end;
                 page += TRACKER_BYTES_PER_PAGE) {
                const VAddr begin = std::max<VAddr>(page, entry.address);
                const VAddr part_end = std::min<VAddr>(page + TRACKER_BYTES_PER_PAGE, end);
                const bool locked = memory_tracker->WithRegionLocked(
                    page, TRACKER_BYTES_PER_PAGE, [&](RegionManager& manager) {
                        if (manager.IsRegionModified<Type::GPU>(page - manager.GetCpuAddr(),
                                                               TRACKER_BYTES_PER_PAGE)) {
                            WriteBackGpuData(std::bit_cast<u8*>(begin),
                                             entry.staging.mapped + (begin - entry.address),
                                             part_end - begin);
                        }
                    });
                if (!locked && memory_tracker->IsRegionGpuModified(page, TRACKER_BYTES_PER_PAGE)) {
                    WriteBackGpuData(std::bit_cast<u8*>(begin),
                                     entry.staging.mapped + (begin - entry.address),
                                     part_end - begin);
                }
            }
        }
        staging_pool.FreeDeferred(entry.staging);
        return true;
    });
}

void BufferCache::DownloadMemory(const Buffer* arena, VAddr device_addr, u64 size) {
    // Its ranges are chosen here and stored after the GPU finished, unconditionally: a faulting
    // thread that settled one of these pages in between had its guest's writes overwritten (U3
    // rooftop route, a 10 KiB store from bb:DrawRec 2 ms after). It backs off while this runs.
    downloads_in_flight.fetch_add(1, std::memory_order_seq_cst);
    struct InFlight {
        std::atomic<u32>& count;
        ~InFlight() { count.fetch_sub(1, std::memory_order_seq_cst); }
    } in_flight{downloads_in_flight};
    boost::container::small_vector<vk::BufferCopy, 1> copies;
    u64 total_size_bytes = 0;
    const VAddr arena_base = arena->cpu_addr;
    memory_tracker->ForEachDownloadRange<false>(device_addr, size, [&](u64 address, u64 size) {
        const auto add_download = [&](VAddr start, VAddr end) {
            const u64 new_offset = start - arena_base;
            const u64 new_size = end - start;
            copies.push_back(vk::BufferCopy{
                .srcOffset = new_offset,
                .dstOffset = total_size_bytes,
                .size = new_size,
            });
            // Align up to avoid cache conflicts
            constexpr u64 align = 64ULL;
            constexpr u64 mask = ~(align - 1ULL);
            total_size_bytes += (new_size + align - 1) & mask;
        };
        gpu_modified_ranges.ForEachInRange(address, size, add_download);
        gpu_modified_ranges.Subtract(address, size);
    });
    if (total_size_bytes == 0) {
        return;
    }
    const auto download = staging_pool.Request(total_size_bytes, VideoCore::MemoryType::HostCached);
    for (auto& copy : copies) {
        copy.dstOffset += download.offset;
    }
    runtime.CopyBuffer(arena, download.buffer, copies);
    scheduler.Finish();

    download.buffer->Invalidate(download.offset, download.size);
    // bbport diagnosis: BB_DOWNLOAD_CHECK=1 — GPU data written back over guest bytes that differ
    // and lie in pages the guest may have written since the last upload (CPU-modified).
    static const bool download_check = [] {
        const char* env = std::getenv("BB_DOWNLOAD_CHECK");
        return env && env[0] == '1';
    }();
    for (const auto& copy : copies) {
        auto* dst_addr = std::bit_cast<u8*>(arena_base + copy.srcOffset);
        const u8* data = download.mapped + (copy.dstOffset - download.offset);
        if (download_check) {
            const VAddr address = reinterpret_cast<VAddr>(dst_addr);
            const bool cpu_modified = memory_tracker->IsRegionCpuModified(address, copy.size);
            const bool differs = std::memcmp(dst_addr, data, copy.size) != 0;
            static std::atomic<u32> reports{0};
            if (differs && cpu_modified && reports.fetch_add(1) < 300) {
                std::printf("Download check: %#llx (%llu bytes) written back over CPU-modified "
                            "guest data that differs (request %#llx, %llu bytes)\n",
                            static_cast<unsigned long long>(address),
                            static_cast<unsigned long long>(copy.size),
                            static_cast<unsigned long long>(device_addr),
                            static_cast<unsigned long long>(size));
            }
        }
        // Diagnosis (U2 train flicker, 2026-11-02): BB_DOWNLOAD_LOG=<file>: every read-back that changes guest bytes
        // (CPU-modified or not: copies made through the backing view raise no fault), "time us, address, size,
        // request address, first changed offset: guest > GPU".
        static std::FILE* download_log = [] {
            const char* path = std::getenv("BB_DOWNLOAD_LOG");
            return path && *path ? std::fopen(path, "w") : nullptr;
        }();
        if (download_log) {
            const u8* guest = dst_addr;
            for (u64 b = 0; b + 4 <= copy.size; b += 4) {
                if (std::memcmp(guest + b, data + b, 4) != 0) {
                    u32 was, is;
                    std::memcpy(&was, guest + b, 4);
                    std::memcpy(&is, data + b, 4);
                    std::fprintf(download_log, "%lld %llx %llu %llx +%llx:%08x>%08x\n",
                                 static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                            std::chrono::steady_clock::now().time_since_epoch())
                                                            .count()),
                                 static_cast<unsigned long long>(reinterpret_cast<VAddr>(dst_addr)),
                                 static_cast<unsigned long long>(copy.size),
                                 static_cast<unsigned long long>(device_addr),
                                 static_cast<unsigned long long>(b), was, is);
                    break;
                }
            }
        }
        WriteBackGpuData(dst_addr, data, copy.size);
    }
    memory_tracker->UnmarkRegionAsGpuModified(device_addr, size);
}

namespace {
// bbport: BB_BUFFER_STATS=1 — how buffer bindings reach the GPU, by guest region (256 MiB),
// printed every 5 s: small read-only copies into the stream buffer, arena bindings, and the
// bytes those re-upload after CPU writes. Input for engine-level short paths.
struct BufferStats {
    struct Region {
        u64 stream_count{}, stream_bytes{}, arena_count{}, arena_bytes{}, upload_bytes{};
    };
    std::map<u64, Region> regions;
    /// Hot window: frame of the last binding per 64 KiB block, and the distribution of the
    /// frames between uses (1, 2, 3, 4, 5-8, 9-16, 17+): the ring's reuse distance.
    std::unordered_map<u64, u64> last_use;
    std::array<u64, 7> reuse{};
    std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
    u64 calls = 0;
};
/// 256 MiB regions; 1 MiB inside the hot 0x104xxxxxxx window (the engine's frame data).
BufferStats& Stats();
void NoteHotUse(VAddr address, u32 size) {
    if ((address >> 28) != 0x104) {
        return;
    }
    auto& st = Stats();
    const u64 frame = BbStats::gpu_frames.load(std::memory_order_relaxed);
    for (u64 block = address >> 16; block <= (address + size - 1) >> 16; ++block) {
        auto [it, inserted] = st.last_use.try_emplace(block, frame);
        if (!inserted && it->second != frame) {
            const u64 d = frame - it->second;
            ++st.reuse[d <= 4 ? d - 1 : d <= 8 ? 4 : d <= 16 ? 5 : 6];
            it->second = frame;
        }
    }
}
u64 RegionKey(VAddr address) {
    return (address >> 28) == 0x104 ? (address >> 20) | (1ull << 40) : address >> 28;
}
bool BufferStatsEnabled() {
    static const bool enabled = [] {
        const char* value = std::getenv("BB_BUFFER_STATS");
        return value && value[0] == '1';
    }();
    return enabled;
}
BufferStats& Stats() {
    static BufferStats stats;
    return stats;
}
void PrintBufferStats() {
    auto& st = Stats();
    if ((++st.calls & 4095) != 0) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - st.window).count();
    if (seconds < 5.0) {
        return;
    }
    std::printf("Buffer stats (%.1f s, per second): region, stream copies/bytes, arena bindings, "
                "re-uploaded bytes\n", seconds);
    std::printf("  hot window reuse distance in frames (1,2,3,4,5-8,9-16,17+): %llu %llu %llu %llu "
                "%llu %llu %llu\n",
                (unsigned long long)st.reuse[0], (unsigned long long)st.reuse[1],
                (unsigned long long)st.reuse[2], (unsigned long long)st.reuse[3],
                (unsigned long long)st.reuse[4], (unsigned long long)st.reuse[5],
                (unsigned long long)st.reuse[6]);
    st.reuse = {};
    for (const auto& [region, r] : st.regions) {
        const u64 base = (region >> 40) ? (region & ((1ull << 40) - 1)) << 20 : region << 28;
        if ((region >> 40) && r.stream_bytes + r.upload_bytes < 1e6 * seconds) {
            continue; // quiet MiB of the hot window
        }
        std::printf("  %#012llx: %8.0f copies %8.2f MB, %8.0f arena %8.2f MB bound, %8.2f MB uploads\n",
                    static_cast<unsigned long long>(base), r.stream_count / seconds,
                    r.stream_bytes / seconds / 1e6, r.arena_count / seconds,
                    r.arena_bytes / seconds / 1e6,
                    r.upload_bytes / seconds / 1e6);
    }
    st.regions.clear();
    st.window = now;
}
} // namespace

namespace {
// bbport diagnosis: BB_STABLE_CHECK=1 — guest data bound read-only should not change before the
// end-of-pipe fence after the draws that read it. A sample of each binding (four 64-byte
// pieces) is hashed when it is bound and again at that fence; ranges that changed are printed:
// the guest wrote them while the GPU could still read them, or finished them only after.
struct StableBinding {
    u32 size;
    u64 hash;
};
std::mutex stable_mutex;
std::unordered_map<VAddr, StableBinding> stable_bindings;
u64 stable_checked = 0, stable_changed = 0, stable_printed = 0;
auto stable_window = std::chrono::steady_clock::now();

bool StableCheckEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_STABLE_CHECK");
        return env && env[0] == '1';
    }();
    return enabled;
}

u64 SampleHash(VAddr address, u32 size) {
    const auto* bytes = reinterpret_cast<const u8*>(address);
    const u32 piece = std::min<u32>(size, 64);
    const u32 offsets[4] = {0, size / 3, size / 3 * 2, size - piece};
    u64 hash = 1469598103934665603ull;
    for (const u32 offset : offsets) {
        for (u32 i = 0; i < piece; ++i) {
            hash = (hash ^ bytes[offset + i]) * 1099511628211ull;
        }
    }
    return hash;
}
} // namespace

// bbport diagnosis: BB_CLOBBER_CHECK=1 — guest memory copied to the GPU over bytes the GPU wrote
// that were never read back (skinned vertices: guest memory holds zeros there).
static bool ClobberCheckEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_CLOBBER_CHECK");
        return env && env[0] == '1';
    }();
    return enabled;
}

static void ReportClobber(const char* path, VAddr address, u64 size, VAddr binding, u64 binding_size,
                          bool is_written) {
    static std::atomic<u32> reports{0};
    if (reports.fetch_add(1, std::memory_order_relaxed) < 300) {
        std::printf("Clobber check: %s %#llx (%llu bytes) over GPU-written data, binding %#llx "
                    "(%llu bytes, %s)\n",
                    path, static_cast<unsigned long long>(address),
                    static_cast<unsigned long long>(size), static_cast<unsigned long long>(binding),
                    static_cast<unsigned long long>(binding_size), is_written ? "written" : "read");
    }
}

void BufferCache::CheckStableBindings() {
    if (!StableCheckEnabled()) {
        return;
    }
    std::scoped_lock lk{stable_mutex};
    for (const auto& [address, binding] : stable_bindings) {
        ++stable_checked;
        if (!memory->IsValidGpuMapping(address, binding.size) ||
            IsRegionGpuModified(address, binding.size)) {
            continue;
        }
        if (SampleHash(address, binding.size) != binding.hash) {
            ++stable_changed;
            if (stable_printed++ < 300) {
                std::printf("Stable check: %#llx (%u bytes) changed before its fence\n",
                            static_cast<unsigned long long>(address), binding.size);
            }
        }
    }
    stable_bindings.clear();
    const auto now = std::chrono::steady_clock::now();
    if (now - stable_window >= std::chrono::seconds(5)) {
        std::printf("Stable check: %llu of %llu bindings changed before their fence (5 s)\n",
                    static_cast<unsigned long long>(stable_changed),
                    static_cast<unsigned long long>(stable_checked));
        stable_checked = stable_changed = 0;
        stable_window = now;
    }
}

/// bbport diagnosis (BB_OBTAIN_STATS=1): written arena requests by part, every 5 s: arena and
/// residency, SynchronizeMemory, the GPU-modified mark.
static std::array<std::atomic<u64>, 4> g_obtain_written{};
static bool ObtainStatsOn() {
    static const bool on = [] {
        const char* env = std::getenv("BB_OBTAIN_STATS");
        return env && env[0] == '1';
    }();
    return on;
}
static void ObtainStatsPrint() {
    static std::atomic<u64> calls{0};
    if ((calls.fetch_add(1, std::memory_order_relaxed) & 1023) != 0) {
        return;
    }
    static auto window = std::chrono::steady_clock::now();
    static const u64 start_tsc = __rdtsc();
    static auto start_time = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5)) {
        return;
    }
    window = now;
    const double seconds = std::chrono::duration<double>(now - start_time).count();
    const double tsc_per_us = (__rdtsc() - start_tsc) / seconds / 1e6;
    const u64 n = g_obtain_written[3].exchange(0);
    const u64 a = g_obtain_written[0].exchange(0), b = g_obtain_written[1].exchange(0),
              c = g_obtain_written[2].exchange(0);
    if (n) {
        std::printf("Obtain written: %.0f/s; per call arena+resident %.2f us, sync %.2f us, mark "
                    "%.2f us\n",
                    n / 5.0, a / tsc_per_us / n, b / tsc_per_us / n, c / tsc_per_us / n);
    }
}

extern "C" bool BbEopTraceOn();
extern "C" void BbEopTraceRead(u64 address, u64 size, const char* path);

std::pair<const Buffer*, u64> BufferCache::ObtainBuffer(VAddr device_addr, u32 size,
                                                        bool is_written, bool is_texel_buffer,
                                                        u64 stream_limit) {
    const bool stats = BufferStatsEnabled();
    if (stats) {
        PrintBufferStats();
        NoteHotUse(device_addr, size);
    }
    NoteGpuUse(device_addr, size);
    static const bool eop_trace = BbEopTraceOn(); // perf11: read once (a call into liverpool.cpp per obtain)
    if (eop_trace && !is_written) {
        BbEopTraceRead(device_addr, size,
                       IsRegionGpuModified(device_addr, size) ? "buffer bind (GPU data)" : "buffer bind");
    }
    if (StableCheckEnabled() && !is_written && size >= 16 &&
        memory->IsValidGpuMapping(device_addr, size) && !IsRegionGpuModified(device_addr, size)) {
        std::scoped_lock lk{stable_mutex};
        stable_bindings.try_emplace(device_addr, StableBinding{size, SampleHash(device_addr, size)});
    }
    // For read-only buffers use device local stream buffer to reduce renderpass breaks.
    if (!is_written && size <= stream_limit && !IsRegionGpuModified(device_addr, size)) {
        NoteAsyncAccess("stream buffer", device_addr, size, false, true);
        if (ClobberCheckEnabled() && gpu_modified_ranges.Intersects(device_addr, size)) {
            ReportClobber("stream copy", device_addr, size, device_addr, size, false);
        }
        if (stats) {
            auto& region = Stats().regions[RegionKey(device_addr)];
            ++region.stream_count;
            region.stream_bytes += size;
        }
        // bbport: the same range streamed earlier into this command buffer, with nothing known
        // to have written guest memory since: that copy is still there (the stream buffer keeps
        // a region until the GPU has passed its tick, and this use has the same tick).
        const bool memo = !BbToggle::Disabled(BbToggle::StreamCopyMemo);
        const u64 tick = scheduler.CurrentTick();
        const u64 epoch = stream_memo_epoch.load(std::memory_order_relaxed);
        auto& entry = stream_memo[((device_addr >> 4) ^ (device_addr >> 12) ^ size) & 255];
        if (memo && entry.address == device_addr && entry.size == size && entry.tick == tick &&
            entry.lap == stream_buffer.Laps() && entry.epoch == epoch) {
            return {&stream_buffer, entry.offset};
        }
        const auto remember = [&](u64 offset) {
            if (memo) {
                entry = {device_addr, size, offset, tick, stream_buffer.Laps(), epoch};
            }
        };
        // bbport: the guest data is copied on a copy thread, started now; submission and
        // guest-visible fences wait for it (Scheduler::WaitHostCopies).
        if (!stream_buffer.mapped_data.empty() &&
            !BbToggle::Disabled(BbToggle::DeferredStreamCopies)) {
            if (const auto offset = stream_buffer.Reserve(size, instance.UniformMinAlignment())) {
                SmallGuestCopy({
                    .run = &RunGuestCopy,
                    .context = this,
                    .source = device_addr,
                    .destination = reinterpret_cast<u64>(stream_buffer.mapped_data.data() + *offset),
                    .size = size,
                    .extra = reinterpret_cast<u64>(static_cast<Buffer*>(&stream_buffer)),
                });
                remember(*offset);
                return {&stream_buffer, *offset};
            }
        }
        const auto [data, offset] = stream_buffer.Map(size, instance.UniformMinAlignment());
        memory->CopySparseMemory(device_addr, data, size);
        stream_buffer.Commit();
        remember(offset);
        return {&stream_buffer, offset};
    }
    const bool timed = is_written && ObtainStatsOn();
    u64 t_last = timed ? __rdtsc() : 0;
    const auto t_section = [&](u32 s) {
        if (timed) {
            const u64 now = __rdtsc();
            g_obtain_written[s].fetch_add(now - t_last, std::memory_order_relaxed);
            t_last = now;
        }
    };
    const u64 first_block = device_addr >> block_shift;
    const u64 last_block = (device_addr + size - 1) >> block_shift;
    const auto* arena = GetArena(first_block, last_block);
    if (device_addr < arena->cpu_addr || device_addr + size > arena->cpu_addr + arena->size_bytes) {
        std::printf("Buffer cache: request 0x%llx+0x%x outside its arena 0x%llx-0x%llx\n",
                    static_cast<unsigned long long>(device_addr), size,
                    static_cast<unsigned long long>(arena->cpu_addr),
                    static_cast<unsigned long long>(arena->cpu_addr + arena->size_bytes));
    }
    EnsureResident(arena, first_block, last_block);
    if (AsyncAccessTracking()) {
        NoteAsyncAccess(is_texel_buffer ? "texel buffer" : "buffer", device_addr, size, is_written,
                        memory_tracker->IsRegionCpuModified(device_addr, size));
    }
    const u64 uploaded_before = BbStats::buffer_upload_bytes.load(std::memory_order_relaxed);
    // bbport diagnosis: BB_MISSED_WRITE_CHECK=1 — read-only buffers whose guest bytes changed
    // since their last use while the page tracker saw no CPU write (the GPU keeps old data).
    static const bool missed_write_check = [] {
        const char* env = std::getenv("BB_MISSED_WRITE_CHECK");
        return env && env[0] == '1';
    }();
    // Per 4 KiB page, the part inside the binding (edge pages too): pages the tracker holds
    // CPU-modified are uploaded now, the others must still match their bytes at the last check.
    const bool check_missed = missed_write_check && !is_written && size <= 4_MB &&
                              memory->IsValidGpuMapping(device_addr, size) &&
                              !IsRegionGpuModified(device_addr, size);
    const VAddr check_begin = Common::AlignDown(device_addr, TRACKER_BYTES_PER_PAGE);
    const VAddr check_end = Common::AlignUp(device_addr + size, TRACKER_BYTES_PER_PAGE);
    std::vector<bool> clean_pages;
    if (check_missed) {
        for (VAddr page = check_begin; page < check_end; page += TRACKER_BYTES_PER_PAGE) {
            clean_pages.push_back(!memory_tracker->IsRegionCpuModified(page, TRACKER_BYTES_PER_PAGE));
        }
    }
    t_section(0);
    SynchronizeMemory(arena, device_addr, size, is_written, is_texel_buffer);
    t_section(1);
    if (check_missed) {
        static std::mutex missed_mutex;
        static std::unordered_map<VAddr, std::pair<u64, u64>> part_hash; // start -> (length, hash)
        static u64 checked = 0, missed = 0, missed_window = 0, missed_edge = 0;
        static auto window = std::chrono::steady_clock::now();
        std::scoped_lock lk{missed_mutex};
        size_t index = 0;
        for (VAddr page = check_begin; page < check_end; page += TRACKER_BYTES_PER_PAGE, ++index) {
            const VAddr part_start = std::max<VAddr>(page, device_addr);
            const VAddr part_end = std::min<VAddr>(page + TRACKER_BYTES_PER_PAGE, device_addr + size);
            const u64 length = part_end - part_start;
            const u64 hash = XXH3_64bits(reinterpret_cast<const void*>(part_start), length);
            ++checked;
            auto [it, inserted] = part_hash.try_emplace(part_start, length, hash);
            if (!inserted && it->second.first == length && it->second.second != hash &&
                clean_pages[index]) {
                const bool edge = length != TRACKER_BYTES_PER_PAGE;
                ++missed_window;
                missed_edge += edge;
                if (missed++ < 300) {
                    std::printf("Missed write: %#llx (%llu bytes, %s page, offset %llu) of "
                                "read-only buffer %#llx (%u bytes) changed with no CPU write "
                                "tracked\n",
                                static_cast<unsigned long long>(part_start),
                                static_cast<unsigned long long>(length), edge ? "edge" : "whole",
                                static_cast<unsigned long long>(part_start - device_addr),
                                static_cast<unsigned long long>(device_addr), size);
                }
            }
            it->second = {length, hash};
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - window >= std::chrono::seconds(5)) {
            std::printf("Missed write: %llu of %llu page checks, %llu on edge pages so far (5 s)\n",
                        static_cast<unsigned long long>(missed_window),
                        static_cast<unsigned long long>(checked),
                        static_cast<unsigned long long>(missed_edge));
            checked = missed_window = 0;
            window = now;
        }
    }
    if (stats) {
        auto& region = Stats().regions[RegionKey(device_addr)];
        ++region.arena_count;
        region.arena_bytes += size;
        region.upload_bytes +=
            BbStats::buffer_upload_bytes.load(std::memory_order_relaxed) - uploaded_before;
    }
    if (is_written) {
        gpu_modified_ranges.Add(device_addr, size);
        if (timed) {
            t_section(2);
            g_obtain_written[3].fetch_add(1, std::memory_order_relaxed);
            ObtainStatsPrint();
        }
        // bbport diagnosis: BB_GPU_WRITE_WATCH=<hex address>: who marks GPU writes over it
        // (bb-probe.exe offsets of the two callers; llvm-symbolizer at 0x140000000 + offset).
        static const VAddr watch = [] {
            const char* env = std::getenv("BB_GPU_WRITE_WATCH");
            return env ? static_cast<VAddr>(std::strtoull(env, nullptr, 16)) : VAddr{0};
        }();
        static std::atomic<u32> watch_prints{0};
        if (watch && device_addr < watch + 0x10000 && watch < device_addr + size &&
            watch_prints.fetch_add(1, std::memory_order_relaxed) < 40) {
            const auto base = reinterpret_cast<uintptr_t>(&__ImageBase);
            std::printf("GPU write watch: %#llx+%#x written; callers %#llx %#llx\n",
                        static_cast<unsigned long long>(device_addr), size,
                        static_cast<unsigned long long>(
                            reinterpret_cast<uintptr_t>(__builtin_return_address(0)) - base),
                        static_cast<unsigned long long>(
                            reinterpret_cast<uintptr_t>(__builtin_return_address(1)) - base));
        }
    }
    return {arena, arena->Offset(device_addr)};
}

namespace {
/// fix/upload-wait diagnosis (BB_HITCH_MS): a guest memory copy of 16 MiB or more on the copy
/// threads reports when its last piece is done: time from the request, until the first piece
/// began, and the copying summed over the threads.
struct BigCopyTimer {
    using Clock = std::chrono::steady_clock;
    const char* what = "";
    Clock::time_point queued = Clock::now();
    std::atomic<s64> first_start{0};
    std::atomic<u64> busy_ns{0};
    std::atomic<u64> left{0};
    u64 size = 0;

    /// pieces: how many End calls report the copy done; Add raises it while pieces are queued.
    static std::shared_ptr<BigCopyTimer> Make(const char* what, u64 size, u64 pieces) {
        static const bool on = std::getenv("BB_HITCH_MS") != nullptr;
        if (!on || size < (16ull << 20) || pieces == 0) {
            return {};
        }
        auto timer = std::make_shared<BigCopyTimer>();
        timer->what = what;
        timer->size = size;
        timer->left = pieces;
        return timer;
    }
    void Add() {
        left.fetch_add(1, std::memory_order_relaxed);
    }
    Clock::time_point Begin() {
        const auto start = Clock::now();
        s64 expected = 0;
        first_start.compare_exchange_strong(expected, (start - queued).count() + 1,
                                            std::memory_order_relaxed);
        return start;
    }
    void End(Clock::time_point start) {
        busy_ns.fetch_add(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count(),
            std::memory_order_relaxed);
        Release();
    }
    /// One piece done (End), or the queuing thread's own count given back (Make(..., 1) + Add).
    void Release() {
        if (left.fetch_sub(1, std::memory_order_acq_rel) != 1) {
            return;
        }
        static std::atomic<u32> lines{0};
        if (lines.fetch_add(1, std::memory_order_relaxed) >= 300) {
            return;
        }
        const double total = std::chrono::duration<double, std::milli>(Clock::now() - queued).count();
        const s64 first = first_start.load();
        const double to_first =
            first ? std::chrono::duration<double, std::milli>(Clock::duration(first - 1)).count()
                  : 0.0;
        std::printf("Big copy (%s): %.1f MiB done %.1f ms after the request (first piece began "
                    "after %.1f ms), %.1f ms of copying summed (%.2f GB/s per thread)\n",
                    what, size / 1048576.0, total, to_first, busy_ns.load() / 1e6,
                    size / std::max<double>(static_cast<double>(busy_ns.load()), 1.0));
    }
};
} // namespace

std::pair<const Buffer*, u64> BufferCache::ObtainBufferForImage(VAddr device_addr, u32 size) {
    if (IsRegionGpuModified(device_addr, size)) {
        return ObtainBuffer(device_addr, size, false);
    }
    const auto staging = staging_pool.Request(size, VideoCore::MemoryType::HostUncached,
                                              instance.StorageMinAlignment());
    if (!BbToggle::Disabled(BbToggle::DeferredUploads)) {
        // bbport: texture data is copied on the copy threads (streaming: 100+ MB per frame);
        // the upload reads the staging only after submission, which waits for the copies.
        constexpr u64 Chunk = 1_MB;
        std::shared_ptr<BigCopyTimer> big =
            BigCopyTimer::Make("image", staging.size, (staging.size + Chunk - 1) / Chunk);
        for (u64 offset = 0; offset < staging.size; offset += Chunk) {
            const BbCopy::Item item{
                .run = &RunGuestCopy,
                .context = this,
                .source = device_addr + offset,
                .destination = reinterpret_cast<u64>(staging.mapped + offset),
                .size = std::min(Chunk, staging.size - offset),
                .extra = reinterpret_cast<u64>(staging.buffer),
            };
            if (staging.size < Chunk) {
                SmallGuestCopy(item);
            } else if (big) {
                BbCopy::Async([item, big] {
                    const auto start = big->Begin();
                    item.run(item);
                    big->End(start);
                });
            } else {
                BbCopy::Async([item] { item.run(item); });
            }
        }
        return {staging.buffer, staging.offset};
    }
    memory->CopySparseMemory(device_addr, staging.mapped, staging.size);
    staging.Flush();
    return {staging.buffer, staging.offset};
}

bool BufferCache::IsRegionCpuModified(VAddr addr, size_t size) {
    return memory_tracker->IsRegionCpuModified(addr, size);
}

bool BufferCache::IsRegionGpuModified(VAddr addr, size_t size) {
    return memory_tracker->IsRegionGpuModified(addr, size);
}

u64 BufferCache::WriteEpoch(VAddr addr, size_t size) {
    return memory_tracker->WriteEpoch(addr, size);
}

void BufferCache::ProcessFaultBuffer() {
    fault_manager->ProcessFaultBuffer();
}

void BufferCache::SynchronizeDmaBuffers() {
    for (const auto& range : resident_ranges) {
        const u64 page = range.start >> (arena_page_bits - block_shift);
        const VAddr device_addr = range.start << block_shift;
        const u64 size = (range.end - range.start) << block_shift;
        SynchronizeMemory(address_space[page], device_addr, size, false, false);
    }
}

const Buffer* BufferCache::GetArena(u64 first_block, u64 last_block) {
    TouchArenaWindows(first_block, last_block); // in use (ReclaimArenaMemory)
    const u64 first_page = first_block >> blocks_per_arena_page_shift;
    const u64 last_page = last_block >> blocks_per_arena_page_shift;
    ASSERT_MSG(last_page - first_page <= 1,
               "Buffer request cannot span more than two VA arena pages");

    const auto* first_arena = address_space[first_page];
    const auto* last_arena = address_space[last_page];
    if (first_arena == last_arena) {
        if (!first_arena) {
            const u64 base_block = Common::AlignDownPow2<u64>(first_block, blocks_per_arena_page);
            const u64 num_pages = last_page - first_page + 1;
            const auto* new_arena =
                &arenas.emplace_back(instance, base_block << block_shift,
                                     num_pages << arena_page_bits, MemoryType::Sparse);
            arena_count.store(arenas.size(), std::memory_order_relaxed);
            CheckArenaAlignment(new_arena->BufferDeviceAddress(), block_shift);
            address_space[first_page] = new_arena;
            address_space[last_page] = new_arena;
            BackPageTable(new_arena);
        }
        return address_space[first_page];
    }

    std::printf("Buffer cache: migrating arena for blocks 0x%llx-0x%llx\n",
                static_cast<unsigned long long>(first_block << block_shift),
                static_cast<unsigned long long>((last_block + 1) << block_shift));

    const u64 first_addr = first_arena ? first_arena->cpu_addr : (first_page << arena_page_bits);
    const u64 first_size = first_arena ? first_arena->size_bytes : arena_page_size;
    const u64 last_size = last_arena ? last_arena->size_bytes : arena_page_size;

    const u64 base_block = first_addr >> block_shift;
    const u64 total_size = first_size + last_size;
    const u64 end_block = (first_addr + total_size) >> block_shift;
    auto* new_arena = &arenas.emplace_back(instance, first_addr, total_size, MemoryType::Sparse);
    arena_count.store(arenas.size(), std::memory_order_relaxed);
    CheckArenaAlignment(new_arena->BufferDeviceAddress(), block_shift);
    auto* bind = BindsForArena(new_arena);
    resident_ranges.ForEachInRange(base_block, end_block, [&](const Backing& backing) {
        const u64 start = std::max(base_block, backing.start);
        const u64 end = std::min(end_block, backing.end);
        bind->binds.push_back(vk::SparseMemoryBind{
            .resourceOffset = (start - base_block) << block_shift,
            .size = (end - start) << block_shift,
            .memory = backing.memory,
            .memoryOffset = (backing.offset + (start - backing.start)) << block_shift,
        });
    });

    u64 base_page = first_addr >> arena_page_bits;
    for (u32 page = 0; page < (first_size >> arena_page_bits); ++page) {
        address_space[base_page + page] = new_arena;
    }
    base_page = last_page;
    for (u32 page = 0; page < (last_size >> arena_page_bits); ++page) {
        address_space[base_page + page] = new_arena;
    }
    BackPageTable(new_arena);
    return new_arena;
}

void BufferCache::BackPageTable(const Buffer* arena) {
    if (!bda_sparse) {
        return;
    }
    const u64 first = arena->cpu_addr >> arena_page_bits;
    const u64 end = (arena->cpu_addr + arena->size_bytes) >> arena_page_bits;
    for (u64 page = first; page < end && page < MAX_ARENA_PAGES; ++page) {
        if (bda_backed[page]) {
            continue;
        }
        auto [result, memory] = instance.GetDevice().allocateMemory(vk::MemoryAllocateInfo{
            .allocationSize = bda_slice_bytes,
            .memoryTypeIndex = arena_memory_type_index,
        });
        ASSERT_MSG(result == vk::Result::eSuccess, "BDA page table memory: {}",
                   vk::to_string(result));
        bda_backed[page] = true;
        bda_slice_memory.push_back(memory);
        Vulkan::Vram::buffer_bytes.fetch_add(bda_slice_bytes, std::memory_order_relaxed);
        // Bound before the next submission (SubmitPendingArenaBinds), which runs the fill.
        BindsForArena(bda_pagetable_buffer.get())
            ->binds.push_back(vk::SparseMemoryBind{
                .resourceOffset = page * bda_slice_bytes,
                .size = bda_slice_bytes,
                .memory = memory,
                .memoryOffset = 0,
            });
        NoteOffThread("BackPageTable"); // (device-loss build)
        NoteArenaEvent('P', page, page + 1);
        BdaTableBarrier(scheduler, true);
        runtime.FillBuffer(bda_pagetable_buffer.get(), page * bda_slice_bytes, bda_slice_bytes, 0u);
        BdaTableBarrier(scheduler, false);
    }
}

u64 BufferCache::AllocateArenaMemory(u64 size, vk::DeviceMemory& memory) {
    // bbport: one vkAllocateMemory per resident range ran into the driver's limit on the number
    // of allocations (4096 on NVIDIA and AMD; over 2000 after a few minutes of U2's prologue):
    // the ranges are carved out of larger chunks now (they are never freed, so a bump pointer
    // does). When the card has no room (the driver's budget, BB_TEST_VRAM_MB) the chunks come
    // from system memory instead of failing: the GPU reads them over PCIe, slower but alive.
    const bool tight = Vulkan::Vram::TestLimit() != 0 || instance.GetTotalMemoryBudget() < 5_GB;
    const u64 chunk_size = Vulkan::Vram::Legacy() ? size : tight ? 16_MB : 64_MB;
    const auto carve = [&](bool host) -> std::optional<u64> {
        for (ArenaChunk& chunk : arena_chunks) {
            if (chunk.host == host && chunk.size - chunk.used >= size) {
                memory = chunk.memory;
                const u64 offset = chunk.used;
                chunk.used += size;
                return offset;
            }
        }
        return std::nullopt;
    };
    if (const auto offset = carve(false)) {
        return *offset;
    }
    if (host_arena_active) {
        if (const auto offset = carve(true)) {
            return *offset;
        }
    }
    vk::MemoryAllocateInfo alloc_info = {
        .allocationSize = std::max(size, chunk_size),
        .memoryTypeIndex = arena_memory_type_index,
    };
    vk::Result result = vk::Result::eErrorOutOfDeviceMemory;
    if (!host_arena_active) {
        for (const u64 try_size : {std::max(size, chunk_size), size}) {
            alloc_info.allocationSize = try_size;
            if (!Vulkan::Vram::Allows(try_size)) {
                continue;
            }
            const auto r = instance.GetDevice().allocateMemory(alloc_info);
            result = r.result;
            if (result == vk::Result::eSuccess) {
                arena_chunks.push_back({r.value, try_size, size, false});
                Vulkan::Vram::arena_bytes.fetch_add(try_size, std::memory_order_relaxed);
                Vulkan::Vram::arena_count.fetch_add(1, std::memory_order_relaxed);
                memory = r.value;
                return 0;
            }
        }
    }
    Vulkan::Vram::failed_allocs.fetch_add(1, std::memory_order_relaxed);
    Vulkan::Vram::urgent.store(true, std::memory_order_relaxed);
    if (arena_host_memory_type_index == ~0u && !Vulkan::Vram::Strict() && !host_arena_active) {
        // Sparse binds cannot use system memory on this driver (NVIDIA): go over the budget and
        // let the driver page (the simulated card, BB_TEST_VRAM_MB, is let through here).
        alloc_info.allocationSize = std::max(size, chunk_size);
        const auto r = instance.GetDevice().allocateMemory(alloc_info);
        if (r.result == vk::Result::eSuccess) {
            arena_chunks.push_back({r.value, alloc_info.allocationSize, size, false});
            Vulkan::Vram::arena_bytes.fetch_add(alloc_info.allocationSize,
                                                std::memory_order_relaxed);
            Vulkan::Vram::arena_count.fetch_add(1, std::memory_order_relaxed);
            Vulkan::Vram::recovered_allocs.fetch_add(1, std::memory_order_relaxed);
            memory = r.value;
            return 0;
        }
        result = r.result;
    }
    ASSERT_MSG(arena_host_memory_type_index != ~0u && !Vulkan::Vram::Legacy(),
               "Failed allocating arena memory: vk::Result={}", vk::to_string(result));
    alloc_info.memoryTypeIndex = arena_host_memory_type_index;
    alloc_info.allocationSize = std::max(size, chunk_size);
    host_arena_active = true;
    Vulkan::Vram::host_fallbacks.fetch_add(1, std::memory_order_relaxed);
    Vulkan::Vram::urgent.store(true, std::memory_order_relaxed);
    const auto host_memory = Vulkan::Check(instance.GetDevice().allocateMemory(alloc_info));
    arena_chunks.push_back({host_memory, alloc_info.allocationSize, size, true});
    const u64 host_total =
        Vulkan::Vram::arena_host_bytes.fetch_add(alloc_info.allocationSize) +
        alloc_info.allocationSize;
    std::printf("Buffer cache: no video memory for %llu MiB of arena (%s), using system memory "
                "(%llu MiB there so far)\n",
                static_cast<unsigned long long>(size >> 20), vk::to_string(result).c_str(),
                static_cast<unsigned long long>(host_total >> 20));
    memory = host_memory;
    return 0;
}

void BufferCache::EnsureResident(const Buffer* arena, u64 first_block, u64 last_block) {
    u32 resident_blocks{};
    IntervalList bind_ranges;
    resident_ranges.ForEachGap(first_block, last_block + 1, [&](u64 start, u64 end) {
        resident_blocks += end - start;
        bind_ranges.Add({start, end});
    });

    if (bind_ranges.Empty()) {
        return;
    }
    NoteOffThread("EnsureResident"); // (device-loss build)
    NoteArenaEvent('R', first_block, last_block + 1);
    BbStats::Timer timer{BbStats::t_resident};

    // bbport (ReclaimArenaMemory): memory given back is bound again first, new memory only for
    // what it does not cover; unbinds of these ranges still pending (given back and used again
    // before they were submitted) are dropped.
    struct Piece {
        u64 start, end;
        vk::DeviceMemory memory;
        u64 offset;
    };
    boost::container::small_vector<Piece, 8> pieces;
    boost::container::small_vector<std::pair<u64, u64>, 8> fresh;
    u64 fresh_blocks = 0;
    for (const auto& range : bind_ranges) {
        if (has_pending_unbinds || !deferred_unbinds.empty()) {
            TrimPendingUnbinds(arena, range.start, range.end);
        }
        // Ranges given back whose unbinds still wait for the GPU keep their own memory (still
        // bound there): work in flight may still read them, and other memory would hold other
        // data. It is taken out of the batch, which no longer frees it.
        boost::container::small_vector<Backing, 4> kept;
        for (auto& batch : deferred_unbinds) {
            for (size_t i = 0; i < batch.pieces.size();) {
                const Backing piece = batch.pieces[i];
                const u64 a = std::max(piece.start, range.start);
                const u64 b = std::min(piece.end, range.end);
                if (a >= b) {
                    ++i;
                    continue;
                }
                kept.push_back(piece.SubRange(a, b));
                batch.pieces.erase(batch.pieces.begin() + i);
                if (piece.start < a) {
                    batch.pieces.push_back(piece.SubRange(piece.start, a));
                }
                if (b < piece.end) {
                    batch.pieces.push_back(piece.SubRange(b, piece.end));
                }
            }
        }
        std::ranges::sort(kept, {}, &Backing::start);
        u64 start = range.start;
        const auto fill = [&](u64 end) {
            while (start < end && !free_runs.empty()) {
                auto& run = free_runs.back();
                const u64 count = std::min(run.blocks, end - start);
                pieces.push_back({start, start + count, run.memory, run.offset});
                run.offset += count << block_shift;
                run.blocks -= count;
                if (!run.blocks) {
                    free_runs.pop_back();
                }
                start += count;
            }
            if (start < end) {
                fresh.emplace_back(start, end);
                fresh_blocks += end - start;
                start = end;
            }
        };
        for (const auto& own : kept) {
            fill(own.start);
            pieces.push_back({own.start, own.end, own.memory, own.offset << block_shift});
            start = own.end;
        }
        fill(range.end);
    }
    vk::DeviceMemory device_memory{};
    if (fresh_blocks) {
        // From a chunk (AllocateArenaMemory: the driver limits the number of allocations,
        // and small cards fall back to memory over budget instead of failing).
        u64 fresh_offset = AllocateArenaMemory(fresh_blocks << block_shift, device_memory);
        for (const auto& [start, end] : fresh) {
            pieces.push_back({start, end, device_memory, fresh_offset});
            fresh_offset += (end - start) << block_shift;
        }
    }
    resident_in_use_blocks += resident_blocks;
    static const bool arena_log = [] {
        const char* env = std::getenv("BB_ARENA_LOG");
        return env && env[0] == '1';
    }();
    if (arena_log) {
        char thread_name[64] = "?";
#ifdef _WIN32
        PWSTR description = nullptr;
        if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &description)) && description) {
            WideCharToMultiByte(CP_UTF8, 0, description, -1, thread_name, sizeof(thread_name), nullptr,
                                nullptr);
            LocalFree(description);
        }
#endif
        std::printf("Arena: thread '%s'\n", thread_name);
        std::printf("Arena: memory 0x%llx (%u blocks) for guest 0x%llx-0x%llx, arena 0x%llx, %s, "
                    "pending binds %zu\n",
                    static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(
                        static_cast<VkDeviceMemory>(device_memory))),
                    resident_blocks, static_cast<unsigned long long>(first_block << block_shift),
                    static_cast<unsigned long long>((last_block + 1) << block_shift),
                    static_cast<unsigned long long>(arena->cpu_addr),
                    AmdGpu::Liverpool::OnProcessorThread() ? "GPU thread" : "OTHER THREAD",
                    pending_binds.size());
    }

    boost::container::small_vector<vk::BufferCopy, 8> copies;
    const auto staging =
        staging_pool.Request(resident_blocks * sizeof(vk::DeviceAddress), MemoryType::HostUncached, 16);

    ArenaBinds* binds = BindsForArena(arena);
    auto* bda_addrs = reinterpret_cast<vk::DeviceAddress*>(staging.mapped);
    u64 offset = staging.offset;
    for (const auto& range : pieces) {
        Backing backing;
        backing.start = range.start;
        backing.end = range.end;
        backing.memory = range.memory;
        backing.offset = range.offset >> block_shift;
        resident_ranges.Add(backing);
        g_resident_buffer_bytes.fetch_add((range.end - range.start) << block_shift,
                                          std::memory_order_relaxed);

        LOG_INFO(Render, "Making range start={}, end={} resident", backing.start, backing.end);

        const auto& bind = binds->binds.emplace_back(vk::SparseMemoryBind{
            .resourceOffset = (range.start << block_shift) - arena->cpu_addr,
            .size = (range.end - range.start) << block_shift,
            .memory = range.memory,
            .memoryOffset = range.offset,
        });
        if ((range.start << block_shift) < arena->cpu_addr ||
            bind.resourceOffset + bind.size > arena->size_bytes) {
            std::printf("Buffer cache: resident range 0x%llx-0x%llx outside its arena 0x%llx-0x%llx "
                        "(request blocks 0x%llx-0x%llx)\n",
                        static_cast<unsigned long long>(range.start << block_shift),
                        static_cast<unsigned long long>(range.end << block_shift),
                        static_cast<unsigned long long>(arena->cpu_addr),
                        static_cast<unsigned long long>(arena->cpu_addr + arena->size_bytes),
                        static_cast<unsigned long long>(first_block << block_shift),
                        static_cast<unsigned long long>((last_block + 1) << block_shift));
        }
        for (u32 block = 0; block < bind.size; block += block_size) {
            *(bda_addrs++) = arena->BufferDeviceAddress() + bind.resourceOffset + block;
        }
        const u64 copy_size = (backing.end - backing.start) * sizeof(vk::DeviceAddress);
        copies.emplace_back(offset, backing.start * sizeof(vk::DeviceAddress), copy_size);
        offset += copy_size;
    }

    staging.Flush();
    BdaTableBarrier(scheduler, true);
    runtime.CopyBuffer(staging.buffer, bda_pagetable_buffer.get(), copies);
    BdaTableBarrier(scheduler, false);
}

namespace {
/// fix/similar-uploads: the range the obtain running on this thread hands to a GPU write that
/// overwrites all of it (BufferCache::ObtainBufferOverwritten); its bytes are not uploaded.
thread_local VAddr t_overwrite_lo = 0, t_overwrite_hi = 0;
std::atomic<u64> g_discarded_bytes{0}, g_discard_obtains{0};
} // namespace

std::pair<const Buffer*, u64> BufferCache::ObtainBufferOverwritten(VAddr device_addr, u32 size,
                                                                   bool is_texel_buffer) {
    static const bool on = [] {
        const char* env = std::getenv("BB_DISCARD_OBTAIN");
        return !(env && env[0] == '0');
    }();
    if (on && size) {
        t_overwrite_lo = device_addr;
        t_overwrite_hi = device_addr + size;
    }
    SCOPE_EXIT {
        t_overwrite_lo = t_overwrite_hi = 0;
    };
    // BB_UPLOAD_TOP diagnosis: the bytes not uploaded, every 5 s.
    static const bool log = std::getenv("BB_UPLOAD_TOP") != nullptr;
    if (log) {
        g_discard_obtains.fetch_add(1, std::memory_order_relaxed);
        static std::mutex log_mutex;
        static auto window = std::chrono::steady_clock::now();
        std::scoped_lock lk{log_mutex};
        if (const auto now = std::chrono::steady_clock::now(); now - window >= std::chrono::seconds(5)) {
            window = now;
            std::printf("Overwritten obtains (5 s): %llu, %.1f MiB of CPU-modified pages not uploaded\n",
                        static_cast<unsigned long long>(g_discard_obtains.exchange(0)),
                        g_discarded_bytes.exchange(0) / 1048576.0);
        }
    }
    return ObtainBuffer(device_addr, size, true, is_texel_buffer);
}

bool BufferCache::SynchronizeMemory(const Buffer* arena, VAddr device_addr, u32 size,
                                    bool is_written, bool is_texel_buffer) {
    boost::container::small_vector<vk::BufferCopy, 4> copies;
    size_t total_size_bytes{};
    const Buffer* src_buffer{};
    DrainSharedLandings();
    const auto add_upload_part = [&](VAddr addr, u64 size) {
        if (ClobberCheckEnabled() && gpu_modified_ranges.Intersects(addr, size)) {
            ReportClobber("upload", addr, size, device_addr, size, is_written);
        }
        // A shared page's GPU bytes are not uploaded before they have landed (ShareGpuPage),
        // except those the guest has changed since: the GPU gets them now, as it got the whole
        // page after a read-back.
        if (shared_gpu_ranges.Intersects(addr, size)) {
            const auto add = [&](VAddr lo, u64 part) {
                copies.emplace_back(total_size_bytes, lo, part);
                total_size_bytes += part;
            };
            shared_gpu_ranges.ForEachNotInRange(addr, size, add);
            std::vector<u8> now;
            shared_gpu_ranges.ForEachInRange(addr, size, [&](VAddr lo, VAddr hi) {
                auto it = shared_before.upper_bound(lo);
                if (it != shared_before.begin()) {
                    --it;
                }
                for (; it != shared_before.end() && it->first < hi; ++it) {
                    const VAddr piece_end = it->first + it->second.size();
                    const VAddr from = std::max(lo, it->first);
                    const VAddr to = std::min<VAddr>(hi, piece_end);
                    if (from >= to) {
                        continue;
                    }
                    now.resize(to - from);
                    memory->CopySparseMemory(from, now.data(), to - from);
                    const u8* before = it->second.data() + (from - it->first);
                    ForEachSharedBlockRun(from, now.data(), before, to - from, true,
                                          [&](u64 at, u64 bytes) { add(from + at, bytes); });
                }
            });
            return;
        }
        copies.emplace_back(total_size_bytes, addr, size);
        total_size_bytes += size;
    };
    // fix/similar-uploads: the part a GPU write overwrites next is not uploaded (its pages change
    // state as uploaded ones do); the rest of each piece is.
    const VAddr skip_lo = is_written ? t_overwrite_lo : 0;
    const VAddr skip_hi = is_written ? t_overwrite_hi : 0;
    const auto add_upload = [&](VAddr addr, u64 size) {
        const VAddr end = addr + size;
        if (skip_hi <= skip_lo || end <= skip_lo || addr >= skip_hi) {
            add_upload_part(addr, size);
            return;
        }
        if (addr < skip_lo) {
            add_upload_part(addr, skip_lo - addr);
        }
        if (end > skip_hi) {
            add_upload_part(skip_hi, end - skip_hi);
        }
        g_discarded_bytes.fetch_add(std::min(end, skip_hi) - std::max(addr, skip_lo),
                                    std::memory_order_relaxed);
    };
    memory_tracker->ForEachUploadRange(
        device_addr, size, is_written,
        [&](u64 addr, u64 size) {
            add_upload(addr, size);
        },
        [&] { src_buffer = UploadCopies(arena, copies, total_size_bytes); });

    if (src_buffer) {
        runtime.CopyBuffer(src_buffer, arena, copies);
    }
    if (is_texel_buffer && !is_written) {
        return SynchronizeMemoryFromImage(arena, device_addr, size);
    }
    return false;
}

const Buffer* BufferCache::UploadCopies(const Buffer* arena, std::span<vk::BufferCopy> copies,
                                        size_t total_size_bytes) {
    if (copies.empty()) {
        return nullptr;
    }
    BbStats::buffer_upload_bytes.fetch_add(total_size_bytes, std::memory_order_relaxed);
    const auto staging = staging_pool.Request(total_size_bytes, MemoryType::HostUncached);
    // bbport: the guest memory is copied into staging on the copy threads, started now in
    // groups of about 1 MiB; submission and guest-visible fences wait for them
    // (Scheduler::WaitHostCopies).
    if (!BbToggle::Disabled(BbToggle::DeferredUploads) && total_size_bytes < 1_MB) {
        // Small uploads join the calling thread's batch.
        for (auto& copy : copies) {
            SmallGuestCopy({
                .run = &RunGuestCopy,
                .context = this,
                .source = copy.dstOffset,
                .destination = reinterpret_cast<u64>(staging.mapped + copy.srcOffset),
                .size = copy.size,
                .extra = reinterpret_cast<u64>(staging.buffer),
            });
            copy.srcOffset += staging.offset;
            copy.dstOffset -= arena->cpu_addr;
        }
        return staging.buffer;
    }
    if (!BbToggle::Disabled(BbToggle::DeferredUploads)) {
        struct HostCopy {
            VAddr source;
            u8* destination;
            u64 size;
        };
        using Group = boost::container::small_vector<HostCopy, 8>;
        auto group = std::make_shared<Group>();
        u64 group_bytes = 0;
        // fix/upload-wait diagnosis (BB_HITCH_MS): its own count until every group is queued.
        std::shared_ptr<BigCopyTimer> big =
            BigCopyTimer::Make("buffer sync", total_size_bytes, 1);
        const auto launch = [&] {
            if (big) {
                big->Add();
            }
            BbCopy::Async([group, memory = memory, staging, big] {
                const auto start = big ? big->Begin() : BigCopyTimer::Clock::time_point{};
                for (const auto& copy : *group) {
                    memory->CopySparseMemory(copy.source, copy.destination, copy.size);
                }
                staging.Flush();
                if (big) {
                    big->End(start);
                }
            });
        };
        for (auto& copy : copies) {
            group->push_back({copy.dstOffset, staging.mapped + copy.srcOffset, copy.size});
            group_bytes += copy.size;
            copy.srcOffset += staging.offset;
            copy.dstOffset -= arena->cpu_addr;
            if (group_bytes >= 1_MB) {
                launch();
                group = std::make_shared<Group>();
                group_bytes = 0;
            }
        }
        if (!group->empty()) {
            launch();
        }
        if (big) {
            big->Release();
        }
        return staging.buffer;
    }
    const auto copy = [&](std::size_t i) {
        memory->CopySparseMemory(copies[i].dstOffset, staging.mapped + copies[i].srcOffset,
                                 copies[i].size);
    };
    if (total_size_bytes >= 2_MB && copies.size() > 1) {
        BbCopy::ParallelFor(copies.size(), copy);
    } else {
        for (std::size_t i = 0; i < copies.size(); ++i) {
            copy(i);
        }
    }
    for (auto& copy : copies) {
        copy.srcOffset += staging.offset;
        copy.dstOffset -= arena->cpu_addr;
    }
    staging.Flush();
    return staging.buffer;
}

namespace {
/// The copies that read an image back for tiling into the arena at its address: every mip up to
/// the first one that would end past the arena.
boost::container::small_vector<vk::BufferImageCopy, 8> TilingCopies(const Image& image,
                                                                    u64 arena_offset,
                                                                    u64 arena_size) {
    boost::container::small_vector<vk::BufferImageCopy, 8> buffer_copies;
    for (u32 mip = 0; mip < image.info.resources.levels; mip++) {
        const auto& mip_info = image.info.mips_layout[mip];
        const u32 width = std::max(image.info.size.width >> mip, 1u);
        const u32 height = std::max(image.info.size.height >> mip, 1u);
        const u32 depth = std::max(image.info.size.depth >> mip, 1u);
        if (arena_offset + mip_info.offset + mip_info.size > arena_size) {
            break;
        }
        buffer_copies.push_back(vk::BufferImageCopy{
            .bufferOffset = mip_info.offset,
            .bufferRowLength = mip_info.pitch,
            .bufferImageHeight = mip_info.height,
            .imageSubresource{
                .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                .mipLevel = mip,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {width, height, depth},
        });
    }
    return buffer_copies;
}
} // namespace

bool BufferCache::SyncImageToBuffer(VAddr addr, u32 size) {
    const ImageId image_id = texture_cache.FindImageFromRange(addr, size);
    if (!image_id) {
        return false;
    }
    // An HTILE surface is filled, not tiled (SynchronizeMemoryFromImage): uploaded as before.
    if (texture_cache.IsMeta(addr)) {
        const auto [arena, offset] = ObtainBuffer(addr, size, true);
        return SynchronizeMemoryFromImage(arena, addr, size);
    }
    // fix/4gall-review: the image found here is the one tiled below, with no second lookup and
    // no miss memo (keyed by the registry generation only, while the lookup also filters on the
    // image's GPU-written state, which changes without a new generation): the upload skipped
    // below is decided only once the tiling is certain to run.
    Image& image = texture_cache.GetImage(image_id);
    const Buffer* arena = GetArena(addr >> block_shift, (addr + size - 1) >> block_shift);
    auto buffer_copies = TilingCopies(image, arena->Offset(addr), arena->size_bytes);
    // fix/similar-uploads: a tiled image is tiled over the start of the range in full right after
    // (TileManager::TileImage: guest_size bytes in whole groups of 64 elements), so that part is
    // not uploaded first; a linear image's rows leave the pitch padding as it was, so it is
    // uploaded as before. Only when every mip lies inside the arena (otherwise the tiling stops
    // early), and only for single-sample, non-volume images (the full coverage holds for
    // contiguous 2D mips; thick and MSAA tiling are not known to write every byte).
    u64 covered = 0;
    {
        const auto& info = image.info;
        const u64 element = info.num_bits / 8;
        if (!buffer_copies.empty() && info.guest_address == addr && info.props.is_tiled &&
            element && info.num_samples == 1 && !info.props.is_volume &&
            addr + info.guest_size <= arena->cpu_addr + arena->size_bytes) {
            const u64 tiled = info.guest_size / element / 64 * 64 * element;
            covered = std::min<u64>(size, tiled);
        }
    }
    const auto [obtained, offset] = covered ? ObtainBufferOverwritten(addr, static_cast<u32>(covered))
                                            : ObtainBuffer(addr, size, true);
    if (covered && covered < size) {
        // The rest of the range, uploaded as before.
        (void)ObtainBuffer(addr + covered, static_cast<u32>(size - covered), true);
    }
    if (buffer_copies.empty()) {
        return false;
    }
    TileImageToBuffer(obtained, addr, size, image, buffer_copies);
    return true;
}

bool BufferCache::SynchronizeMemoryFromImage(const Buffer* arena, VAddr device_addr, u32 size) {
    if (auto type = texture_cache.IsMeta(device_addr)) {
        if (*type == TextureCache::MetaType::HTile) {
            static constexpr u32 ZmaskUncompressed = 0xf;
            runtime.FillBuffer(arena, arena->Offset(device_addr), size, ZmaskUncompressed);
            return true;
        } else {
            LOG_WARNING(Render_Vulkan, "Unhandled metadata type {}", magic_enum::enum_name(*type));
        }
    }
    // bbport: most texel buffers alias no image; remember misses until images change.
    const u64 generation = texture_cache.RegistryGeneration();
    auto& miss = image_miss_cache[((device_addr >> 6) ^ size * 0x9E3779B1u) % image_miss_cache.size()];
    if (miss.address == device_addr && miss.size == size && miss.generation == generation &&
        !BbToggle::Disabled(BbToggle::TextureBindingMemo)) {
        return false;
    }
    const ImageId image_id = texture_cache.FindImageFromRange(device_addr, size);
    if (!image_id) {
        miss = {device_addr, size, generation};
        return false;
    }
    Image& image = texture_cache.GetImage(image_id);
    auto buffer_copies = TilingCopies(image, arena->Offset(device_addr), arena->size_bytes);
    if (buffer_copies.empty()) {
        return false;
    }
    TileImageToBuffer(arena, device_addr, size, image, buffer_copies);
    return true;
}

void BufferCache::TileImageToBuffer(const Buffer* arena, VAddr device_addr, u32 size, Image& image,
                                    std::span<vk::BufferImageCopy> buffer_copies) {
    // bbport: the lookups before only read what the texture binding helper leaves alone; the
    // copy below changes image state, so the helper finishes first.
    runtime.BeforeImageAccess();
    ASSERT_MSG(device_addr == image.info.guest_address,
               "Texel buffer aliases image subresources {:x} : {:x}", device_addr,
               image.info.guest_address);
    const u64 arena_offset = arena->Offset(device_addr);
    // bbport: the whole image is written back (TileImage: guest_size bytes from its start), but
    // the caller made only the bound range [device_addr, device_addr + size) resident. A larger
    // image's tail could still be unbacked in the sparse arena: the tiling shader wrote there and
    // the device was lost ("write to an invalid address", the rare U3 start-up crash: checkpoints
    // put the last dispatch at a 3440x1440 tiling, 2026-11-05). The written range is made resident
    // first; its bind goes with the next submit, which waits for it. BB_TILE_RESIDENT=0: off.
    static const bool tile_resident = [] {
        const char* env = std::getenv("BB_TILE_RESIDENT");
        return !(env && env[0] == '0');
    }();
    if (tile_resident) {
        const u64 room = arena->size_bytes - arena_offset;
        const u64 written = std::min<u64>(image.info.guest_size, room);
        if (written > size) {
            const u64 first_block = device_addr >> block_shift;
            const u64 last_block = (device_addr + written - 1) >> block_shift;
            u64 missing = 0;
            resident_ranges.ForEachGap(first_block, last_block + 1,
                                       [&](u64 start, u64 end) { missing += end - start; });
            if (missing) {
                static std::atomic<u32> reported{0};
                const u32 n = reported.fetch_add(1, std::memory_order_relaxed);
                if (n < 20 || (n % 100) == 0) {
                    std::printf("Tiling: image 0x%llx (%llu KiB) written back over a %u KiB "
                                "binding: %llu blocks of it made resident first (%u so far)\n",
                                static_cast<unsigned long long>(device_addr),
                                static_cast<unsigned long long>(written >> 10), size >> 10,
                                static_cast<unsigned long long>(missing), n + 1);
                    std::fflush(stdout);
                }
                EnsureResident(arena, first_block, last_block);
            }
        }
    }
    auto& tile_manager = texture_cache.GetTileManager();
    tile_manager.TileImage(image, buffer_copies, arena, arena_offset);
}

// bbport fix/bda-32bit-halves: get_bda_pointer ORs the in-page offset into the entry's low half,
// which equals the add only while every arena's GPU address is block aligned. Checked per arena.
static void CheckArenaAlignment(u64 gpu, u32 block_shift) {
    if (gpu & ((u64{1} << block_shift) - 1)) {
        std::printf("Buffer cache: ERROR arena GPU address 0x%llx is not %u-byte aligned: shader "
                    "reads from it are wrong\n",
                    static_cast<unsigned long long>(gpu), 1u << block_shift);
    }
}

void BufferCache::DumpArenas(bool with_ranges) const {
    std::printf("GPU crash: BDA page table at GPU 0x%llx, %llu arenas, block %u bytes\n",
                static_cast<unsigned long long>(bda_pagetable_buffer->BufferDeviceAddress()),
                static_cast<unsigned long long>(arena_count.load(std::memory_order_relaxed)),
                1u << block_shift);
    // At a stall (the game still running, stage A may be adding arenas) only the count: the
    // deque is not walked. The loss report lists them.
    if (with_ranges) {
        for (const auto& arena : arenas) {
            const u64 gpu = arena.BufferDeviceAddress();
            std::printf("GPU crash: arena guest 0x%llx-0x%llx = GPU 0x%llx-0x%llx\n",
                        static_cast<unsigned long long>(arena.cpu_addr),
                        static_cast<unsigned long long>(arena.cpu_addr + arena.size_bytes),
                        static_cast<unsigned long long>(gpu),
                        static_cast<unsigned long long>(gpu + arena.size_bytes));
        }
    }
    // bbport (device-loss build): the arena events, the off-thread table writes, the memory
    // counters; at a stall (the game still running) nothing that walks the caches' trees.
    const s64 now = SteadyNowNs();
    const u64 events = arena_event_count.load(std::memory_order_relaxed);
    std::printf("GPU crash: off-GPU-thread page table writes: %llu; last %llu arena events "
                "(R resident, G give-back, W/U watch, P table slice, S sparse submit):\n",
                static_cast<unsigned long long>(off_thread_table_writes.load()),
                static_cast<unsigned long long>(std::min<u64>(events, 64)));
    for (u64 i = events > 64 ? events - 64 : 0; i < events; ++i) { // (kept: 128; printed: 64)
        const ArenaEvent& e = arena_events[i % ArenaEventRing];
        // (P: table page index, S: arenas with binds; the others: guest block ranges)
        const bool blocks = e.kind != 'P' && e.kind != 'S';
        std::printf("GPU crash:   %c %s 0x%llx-0x%llx tick %llu thread %u -%.2f s\n", e.kind,
                    blocks ? "guest" : "n",
                    static_cast<unsigned long long>(blocks ? e.first_block << block_shift : e.first_block),
                    static_cast<unsigned long long>(blocks ? e.end_block << block_shift : e.end_block),
                    static_cast<unsigned long long>(e.tick), e.thread, double(now - e.ns) / 1e9);
    }
    namespace V = Vulkan::Vram;
    const auto mib = [](const std::atomic<u64>& v) {
        return static_cast<unsigned long long>(v.load(std::memory_order_relaxed) >> 20);
    };
    const auto n = [](const std::atomic<u64>& v) {
        return static_cast<unsigned long long>(v.load(std::memory_order_relaxed));
    };
    std::printf("GPU crash: memory: images %llu MiB (%llu), arenas %llu MiB (host %llu MiB), "
                "buffers %llu MiB; evictions %llu (%llu MiB), made again %llu, emergency %llu, "
                "failed allocs %llu, host fallbacks %llu, GC passes %llu, load cleanups %llu\n",
                mib(V::image_bytes), n(V::image_count), mib(V::arena_bytes),
                mib(V::arena_host_bytes), mib(V::buffer_bytes), n(V::evictions),
                mib(V::evicted_bytes), n(V::recreated), n(V::reclaims), n(V::failed_allocs),
                n(V::host_fallbacks), n(V::gc_passes), n(V::load_cleanups));
    if (VmaAllocator allocator = instance.GetAllocator()) {
        const VkPhysicalDeviceMemoryProperties* props = nullptr;
        vmaGetMemoryProperties(allocator, &props);
        VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
        vmaGetHeapBudgets(allocator, budgets);
        for (u32 h = 0; props && h < props->memoryHeapCount; ++h) {
            std::printf("GPU crash: heap %u%s: usage %llu MiB of budget %llu MiB (VMA blocks %llu MiB)\n",
                        h, props->memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT ? " (device)" : "",
                        static_cast<unsigned long long>(budgets[h].usage >> 20),
                        static_cast<unsigned long long>(budgets[h].budget >> 20),
                        static_cast<unsigned long long>(budgets[h].statistics.blockBytes >> 20));
        }
    }
    if (!with_ranges) {
        return;
    }
    // bbport (device-loss build): the first 16 resident ranges, the total, then those within
    // 16 MiB of each LOW32 candidate (at most 4 candidates, 40 ranges each).
    const auto print_range = [&](const Backing& backing) {
        std::printf("GPU crash: resident guest 0x%llx-0x%llx\n",
                    static_cast<unsigned long long>(backing.start << block_shift),
                    static_cast<unsigned long long>(backing.end << block_shift));
    };
    u64 ranges = 0;
    resident_ranges.ForEachInRange(0, ~u64{0} >> block_shift, [&](const Backing& backing) {
        if (ranges++ < 16) {
            print_range(backing);
        }
    });
    std::printf("GPU crash: %llu resident ranges\n", static_cast<unsigned long long>(ranges));
    constexpr u64 window = 16ull << 20;
    for (const VAddr candidate : low32_candidates) {
        const u64 lo = (candidate > window ? candidate - window : 0) >> block_shift;
        const u64 hi = (candidate + window) >> block_shift;
        std::printf("GPU crash: resident ranges within 16 MiB of LOW32 candidate guest 0x%llx:\n",
                    static_cast<unsigned long long>(candidate));
        u32 nearby = 0;
        resident_ranges.ForEachInRange(lo, hi, [&](const Backing& backing) {
            if (nearby++ < 40) {
                print_range(backing);
            }
        });
        std::printf("GPU crash:   %u ranges there%s\n", nearby,
                    nearby > 40 ? " (first 40 printed)" : "");
    }
}

void BufferCache::CheckLow32(u64 fault_address) const {
    if (fault_address >> 32) {
        return;
    }
    const s64 now = SteadyNowNs();
    std::unique_lock lk{give_back_mutex, std::try_to_lock}; // (never wait in a crash report)
    bool matched = false;
    for (const auto& arena : arenas) {
        const u64 ag = arena.BufferDeviceAddress();
        const u64 high = ag & ~u64{0xFFFFFFFF};
        for (const u64 candidate : {high + fault_address, high + fault_address + (u64{1} << 32)}) {
            if (candidate < ag || candidate >= ag + arena.size_bytes) {
                continue;
            }
            matched = true;
            const VAddr guest = arena.cpu_addr + (candidate - ag);
            const u64 block = guest >> block_shift;
            bool resident = false;
            resident_ranges.ForEachInRange(block, block + 1, [&](const Backing& backing) {
                resident |= backing.start <= block && block < backing.end;
            });
            char watched = '?', released = '?';
            char last[64] = "unknown (busy)";
            if (lk.owns_lock()) {
                watched = released = 'N';
                std::snprintf(last, sizeof(last), "never");
                auto it = give_back_notes.upper_bound(block);
                if (it != give_back_notes.begin() && block < (--it)->second.end_block) {
                    watched = it->second.watched ? 'Y' : 'N';
                    if (it->second.released_ns) {
                        released = 'Y';
                        std::snprintf(last, sizeof(last), "last release %.2f s before the loss",
                                      double(now - it->second.released_ns) / 1e9);
                    }
                }
            }
            std::printf("GPU crash: LOW32 arena guest 0x%llx gpu 0x%llx -> candidate gpu 0x%llx "
                        "guest 0x%llx block resident=%c table entry unknown (no CPU copy) "
                        "watched=%c released=%c (%s)\n",
                        static_cast<unsigned long long>(arena.cpu_addr),
                        static_cast<unsigned long long>(ag),
                        static_cast<unsigned long long>(candidate),
                        static_cast<unsigned long long>(guest), resident ? 'Y' : 'N', watched,
                        released, last);
            if (low32_candidates.size() < 4) {
                low32_candidates.push_back(guest);
            }
        }
    }
    if (!matched) {
        std::printf("GPU crash: LOW32 no arena block matches 0x%llx -> not a cut BDA address\n",
                    static_cast<unsigned long long>(fault_address));
    }
}

void BufferCache::SubmitPendingArenaBinds(Vulkan::SubmitInfo& info) {
    QueueFinishedUnbinds();
    if (pending_binds.empty()) {
        return;
    }
    NoteArenaEvent('S', pending_binds.size(), 0); // (device-loss build: first = arenas bound)

    std::vector<vk::SparseBufferMemoryBindInfo> buffer_binds;
    buffer_binds.reserve(pending_binds.size());

    for (const auto& binds : pending_binds) {
        // bbport: ReclaimArenaMemory's TrimPendingUnbinds can empty an arena's list; a bind info
        // with no binds is invalid and the driver dropped the whole submission with its signal:
        // the graphics queue waited for it for ever (freeze, 2026-10-24).
        if (binds.binds.empty()) {
            continue;
        }
        buffer_binds.emplace_back(vk::SparseBufferMemoryBindInfo{
            .buffer = binds.arena->Handle(),
            .bindCount = static_cast<u32>(binds.binds.size()),
            .pBinds = binds.binds.data(),
        });
    }

    if (buffer_binds.empty()) {
        pending_binds.clear();
        if (has_pending_unbinds) {
            has_pending_unbinds = false;
            free_runs.insert(free_runs.end(), quarantined_runs.begin(), quarantined_runs.end());
            quarantined_runs.clear();
        }
        return;
    }
    const u64 signal_tick = memory_semaphore.NextTick();
    const auto signal_sema = memory_semaphore.Handle();

    const vk::TimelineSemaphoreSubmitInfo timeline_si = {
        .signalSemaphoreValueCount = 1u,
        .pSignalSemaphoreValues = &signal_tick,
    };

    const vk::BindSparseInfo sparse_info = {
        .pNext = &timeline_si,
        .bufferBindCount = static_cast<u32>(buffer_binds.size()),
        .pBufferBinds = buffer_binds.data(),
        .signalSemaphoreCount = 1u,
        .pSignalSemaphores = &signal_sema,
    };

    info.AddWait(signal_sema, signal_tick);
    // bbport: BB_SPARSE_IDLE=1: the arena's page mappings change only while the GPU runs none of
    // the work submitted before (diagnosis of device-lost faults in freshly bound memory).
    static const bool sparse_idle = [] {
        const char* env = std::getenv("BB_SPARSE_IDLE");
        return env && env[0] == '1';
    }();
    if (sparse_idle) {
        // Called inside Scheduler::SubmitExecution, which holds the submit lock but takes the
        // graphics queue's own lock only around its submit: the recording thread submits to this
        // queue under that lock.
        std::scoped_lock queue_lk{Vulkan::g_graphics_queue_mutex};
        (void)instance.GetGraphicsQueue().waitIdle();
    }
    vk::Result submit_result;
    {
        const auto bind_start = std::chrono::steady_clock::now();
        // the side queue's lock when the sparse queue is the side queue (Instance)
        std::scoped_lock queue_lk{instance.GetSparseQueueMutex()};
        const Vulkan::Vram::SpanTimer bind_timer{Vulkan::Vram::sparse_binds, Vulkan::Vram::sparse_bind_ns,
                                                 Vulkan::Vram::sparse_bind_max_ns};
        submit_result = instance.GetSparseQueue().bindSparse(sparse_info);
        BbStats::sparse_bind_ns.fetch_add(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                                 bind_start).count(),
            std::memory_order_relaxed);
        BbStats::sparse_binds.fetch_add(1, std::memory_order_relaxed);
        for (const auto& b : buffer_binds) {
            BbStats::sparse_bind_ranges.fetch_add(b.bindCount, std::memory_order_relaxed);
            for (u32 i = 0; i < b.bindCount; ++i) {
                BbStats::sparse_bind_bytes.fetch_add(b.pBinds[i].size, std::memory_order_relaxed);
            }
        }
    }
    if (submit_result == vk::Result::eErrorDeviceLost) {
        char game_frame[96];
        std::printf("Device lost during a sparse bind (%s)\n",
                    Libraries::VideoOut::GameFrameText(game_frame, sizeof(game_frame)));
        Vulkan::DeviceLost(instance.GetDevice());
    } else if (submit_result != vk::Result::eSuccess) {
        std::printf("Arena: sparse bind failed (%s), %zu arenas\n",
                    vk::to_string(submit_result).c_str(), buffer_binds.size());
        std::fflush(stdout);
    }
    static const bool arena_log = [] {
        const char* env = std::getenv("BB_ARENA_LOG");
        return env && env[0] == '1';
    }();
    if (arena_log) {
        for (const auto& binds : pending_binds) {
            for (const auto& bind : binds.binds) {
                std::printf("Arena: bound memory 0x%llx+0x%llx at arena 0x%llx offset 0x%llx size 0x%llx "
                            "(tick %llu, %s)\n",
                            static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(
                                static_cast<VkDeviceMemory>(bind.memory))),
                            static_cast<unsigned long long>(bind.memoryOffset),
                            static_cast<unsigned long long>(binds.arena->cpu_addr),
                            static_cast<unsigned long long>(bind.resourceOffset),
                            static_cast<unsigned long long>(bind.size),
                            static_cast<unsigned long long>(signal_tick),
                            vk::to_string(submit_result).c_str());
            }
        }
    }

    pending_binds.clear();
    // bbport (ReclaimArenaMemory): memory whose unbinds are now submitted may be bound elsewhere.
    // fix/4gall-review: not when the bind failed: those unbinds did not happen, so the memory may
    // still be bound where it was. It is never reused then (nor its chunk released: the chunk's
    // carved bytes are no longer all in free runs).
    if (has_pending_unbinds) {
        has_pending_unbinds = false;
        if (submit_result == vk::Result::eSuccess) {
            free_runs.insert(free_runs.end(), quarantined_runs.begin(), quarantined_runs.end());
        } else {
            u64 kept = 0;
            for (const FreeRun& run : quarantined_runs) {
                kept += run.blocks << block_shift;
            }
            std::printf("Arena: %llu KiB given back stays out of use (its unbind failed)\n",
                        static_cast<unsigned long long>(kept >> 10));
            std::fflush(stdout);
        }
        quarantined_runs.clear();
    }
}


void BufferCache::TrimPendingUnbinds(const Buffer* arena, u64 first_block, u64 end_block) {
    const u64 lo = (first_block << block_shift) - arena->cpu_addr;
    const u64 hi = (end_block << block_shift) - arena->cpu_addr;
    const auto trim = [&](ArenaBinds& pending) {
        if (pending.arena != arena) {
            return;
        }
        decltype(pending.binds) kept;
        bool changed = false;
        for (const auto& bind : pending.binds) {
            if (bind.memory || bind.resourceOffset >= hi || bind.resourceOffset + bind.size <= lo) {
                kept.push_back(bind);
                continue;
            }
            changed = true;
            if (bind.resourceOffset < lo) {
                kept.push_back({.resourceOffset = bind.resourceOffset, .size = lo - bind.resourceOffset});
            }
            if (bind.resourceOffset + bind.size > hi) {
                kept.push_back({.resourceOffset = hi, .size = bind.resourceOffset + bind.size - hi});
            }
        }
        if (changed) {
            pending.binds = std::move(kept);
        }
    };
    for (auto& pending : pending_binds) {
        trim(pending);
    }
    // Deferred unbinds of the range go too (its memory is still released with its batch).
    for (auto& batch : deferred_unbinds) {
        for (auto& pending : batch.binds) {
            trim(pending);
        }
    }
}

void BufferCache::QueueFinishedUnbinds() {
    if (deferred_unbinds.empty() || !scheduler.IsFree(deferred_unbinds.front().tick)) {
        return;
    }
    auto it = deferred_unbinds.begin();
    for (; it != deferred_unbinds.end() && scheduler.IsFree(it->tick); ++it) {
        // An arena entry left empty by trimming still frees the runs at the next submission.
        for (const auto& batch : it->binds) {
            auto& pending = BindsForArena(batch.arena)->binds;
            pending.insert(pending.end(), batch.binds.begin(), batch.binds.end());
        }
        for (const auto& piece : it->pieces) {
            quarantined_runs.push_back(
                {piece.memory, piece.offset << block_shift, piece.end - piece.start});
        }
        ++deferred_unbinds_submitted;
    }
    deferred_unbinds.erase(deferred_unbinds.begin(), it);
    has_pending_unbinds = true;
}

u64 BufferCache::WatchArenaBlocks(u64 first_block, u64 end_block, bool watch) {
    boost::container::small_vector<Backing, 8> pieces;
    u64 blocks = 0;
    resident_ranges.ForEachInRange(first_block, end_block, [&](const Backing& backing) {
        const u64 start = std::max(first_block, backing.start);
        const u64 end = std::min(end_block, backing.end);
        if (start < end) {
            pieces.push_back(backing.SubRange(start, end));
            blocks += end - start;
        }
    });
    if (!blocks) {
        return 0;
    }
    NoteOffThread("WatchArenaBlocks"); // (device-loss build)
    NoteArenaEvent(watch ? 'W' : 'U', first_block, end_block);
    boost::container::small_vector<vk::BufferCopy, 8> copies;
    const auto staging =
        staging_pool.Request(blocks * sizeof(vk::DeviceAddress), MemoryType::HostUncached, 16);
    auto* bda_addrs = reinterpret_cast<vk::DeviceAddress*>(staging.mapped);
    u64 offset = staging.offset;
    for (const auto& piece : pieces) {
        const VAddr address = piece.start << block_shift;
        const Buffer* arena = address_space[address >> arena_page_bits];
        ASSERT_MSG(arena && address >= arena->cpu_addr, "Watched arena range outside its arena");
        for (u64 block = piece.start; block < piece.end; ++block) {
            *(bda_addrs++) = (arena->BufferDeviceAddress() + (block << block_shift) - arena->cpu_addr) |
                             (watch ? 1u : 0u);
        }
        const u64 copy_size = (piece.end - piece.start) * sizeof(vk::DeviceAddress);
        copies.emplace_back(offset, piece.start * sizeof(vk::DeviceAddress), copy_size);
        offset += copy_size;
    }
    staging.Flush();
    BdaTableBarrier(scheduler, true);
    runtime.CopyBuffer(staging.buffer, bda_pagetable_buffer.get(), copies);
    BdaTableBarrier(scheduler, false);
    NoteGiveBack(first_block, end_block, false, watch); // (device-loss build)
    return blocks;
}

u64 BufferCache::ReleaseArenaBlocks(u64 first_block, u64 end_block) {
    boost::container::small_vector<Backing, 8> pieces;
    resident_ranges.ForEachInRange(first_block, end_block, [&](const Backing& backing) {
        const u64 start = std::max(first_block, backing.start);
        const u64 end = std::min(end_block, backing.end);
        if (start < end) {
            pieces.push_back(backing.SubRange(start, end));
        }
    });
    if (pieces.empty()) {
        return 0;
    }
    NoteGiveBack(first_block, end_block, true, false); // (device-loss build)
    NoteOffThread("ReleaseArenaBlocks");
    NoteArenaEvent('G', first_block, end_block);
    resident_ranges.Remove(first_block, end_block,
                           [](const Backing& backing, u64 a, u64 b) { return backing.SubRange(a, b); });
    u64 blocks = 0;
    for (const auto& piece : pieces) {
        blocks += piece.end - piece.start;
    }
    // bbport: the unbinds wait until the GPU has finished the command buffer being recorded now
    // (BB_ARENA_UNBIND_DEFER=0: submitted with the next submission, as before). Work already
    // submitted, and draws already in this command buffer, may still read these ranges through
    // their old page table entries: the sparse unbind does not wait for the graphics queue, and
    // a read of unbound memory through a physical pointer can fault the GPU (hang on small
    // cards, where memory is given back sooner; 2026-10-27).
    static const bool defer_unbinds = [] {
        const char* env = std::getenv("BB_ARENA_UNBIND_DEFER");
        return !(env && env[0] == '0');
    }();
    const bool deferred = defer_unbinds;
    if (deferred) {
        const u64 tick = scheduler.CurrentTick();
        if (deferred_unbinds.empty() || deferred_unbinds.back().tick != tick) {
            deferred_unbinds.push_back({.tick = tick});
        }
    }
    // The page table entries of the blocks become 0, as for memory never made resident (shaders
    // reading guest memory directly then see no data instead of another range's).
    boost::container::small_vector<vk::BufferCopy, 8> copies;
    const auto staging =
        staging_pool.Request(blocks * sizeof(vk::DeviceAddress), MemoryType::HostUncached, 16);
    std::memset(staging.mapped, 0, blocks * sizeof(vk::DeviceAddress));
    u64 offset = staging.offset;
    for (const auto& piece : pieces) {
        const VAddr address = piece.start << block_shift;
        const u64 size = (piece.end - piece.start) << block_shift;
        const Buffer* arena = address_space[address >> arena_page_bits];
        ASSERT_MSG(arena && address >= arena->cpu_addr &&
                       address + size <= arena->cpu_addr + arena->size_bytes,
                   "Released arena range outside its arena");
        const vk::SparseMemoryBind unbind = {
            .resourceOffset = address - arena->cpu_addr,
            .size = size,
        };
        const FreeRun run = {piece.memory, piece.offset << block_shift, piece.end - piece.start};
        if (deferred) {
            auto& batch = deferred_unbinds.back();
            auto it = std::ranges::find(batch.binds, arena, &ArenaBinds::arena);
            (it != batch.binds.end() ? *it : batch.binds.emplace_back(arena)).binds.push_back(unbind);
            batch.pieces.push_back(piece);
        } else {
            BindsForArena(arena)->binds.push_back(unbind);
            quarantined_runs.push_back(run);
        }
        // The guest copy is the only one now: the next use uploads it.
        memory_tracker->MarkRegionAsCpuModified(address, size);
        const u64 copy_size = (piece.end - piece.start) * sizeof(vk::DeviceAddress);
        copies.emplace_back(offset, piece.start * sizeof(vk::DeviceAddress), copy_size);
        offset += copy_size;
        g_resident_buffer_bytes.fetch_sub(size, std::memory_order_relaxed);
    }
    // bbport diagnosis: BB_GIVEBACK_TRACE=1 prints each range given back (with the U1 table dump
    // of BB_FAULT_TABLE: was the memory the game read ever given back?).
    static const bool giveback_trace = [] {
        const char* env = std::getenv("BB_GIVEBACK_TRACE");
        return env && env[0] == '1';
    }();
    if (giveback_trace) {
        for (const auto& piece : pieces) {
            std::printf("Give-back: 0x%llx-0x%llx (tick %llu)\n",
                        static_cast<unsigned long long>(piece.start << block_shift),
                        static_cast<unsigned long long>(piece.end << block_shift),
                        static_cast<unsigned long long>(scheduler.CurrentTick()));
        }
    }
    staging.Flush();
    BdaTableBarrier(scheduler, true);
    runtime.CopyBuffer(staging.buffer, bda_pagetable_buffer.get(), copies);
    BdaTableBarrier(scheduler, false);
    has_pending_unbinds |= !deferred;
    resident_in_use_blocks -= blocks;
    released_total_blocks += blocks;
    return blocks;
}

namespace {
/// Arena memory kept free for reuse near the budget: the pressure limit stays this far under the
/// chunks allocated (ReclaimArenaMemory), and chunk release leaves at least this much in free runs
/// (a range made resident again otherwise needs a new chunk: vkAllocateMemory, 10-30 ms).
constexpr u64 ArenaReuseSlack = 128_MB;
} // namespace

void BufferCache::ReleaseFreeArenaChunks() {
    // fix/arena-limit: arena memory given back only went to the arenas' free runs; the chunks it
    // was carved from were never freed, so near the driver's budget the textures got none of it
    // (4 GB horse: 100 MiB in free runs of 506 MiB of chunks). Near the budget (usage_pressure),
    // a chunk whose carved memory is all in free runs goes back to the driver once the sparse queue
    // has done the unbinds submitted so far. Free runs are kept ordered so ranges bound again take
    // memory from the fullest chunks first and the emptiest drain. BB_ARENA_CHUNK_RELEASE=0: off.
    // fix/4gall-review: small cards only (Vram::SmallCard; bigger cards keep their arena memory as
    // before), and the release leaves ArenaReuseSlack in free runs.
    static const bool on = [] {
        const char* env = std::getenv("BB_ARENA_CHUNK_RELEASE");
        return !(env && env[0] == '0');
    }();
    if (!on || !Vulkan::Vram::SmallCard()) {
        return;
    }
    memory_semaphore.Refresh();
    // Chunks released earlier: freed once the unbinds of their memory are done.
    std::erase_if(released_chunks, [&](const ReleasedChunk& chunk) {
        if (!memory_semaphore.IsFree(chunk.unbind_tick)) {
            return false;
        }
        instance.GetDevice().freeMemory(chunk.memory);
        Vulkan::Vram::arena_bytes.fetch_sub(chunk.size, std::memory_order_relaxed);
        Vulkan::Vram::arena_count.fetch_sub(1, std::memory_order_relaxed);
        return true;
    });
    if (free_runs.empty()) {
        return;
    }
    // Free blocks per chunk.
    std::unordered_map<VkDeviceMemory, u64> free_blocks;
    u64 free_bytes = 0;
    for (const FreeRun& run : free_runs) {
        free_blocks[static_cast<VkDeviceMemory>(run.memory)] += run.blocks;
        free_bytes += run.blocks << block_shift;
    }
    if (usage_pressure) {
        u64 released = 0;
        std::erase_if(arena_chunks, [&](const ArenaChunk& chunk) {
            const auto it = free_blocks.find(static_cast<VkDeviceMemory>(chunk.memory));
            if (chunk.host || it == free_blocks.end() || chunk.used == 0 ||
                (it->second << block_shift) < chunk.used) {
                return false;
            }
            const u64 chunk_free = it->second << block_shift;
            if (free_bytes < chunk_free + ArenaReuseSlack) {
                return false; // the reuse slack stays
            }
            free_bytes -= chunk_free;
            std::erase_if(free_runs, [&](const FreeRun& run) { return run.memory == chunk.memory; });
            free_blocks.erase(it);
            // The unbinds that freed it were submitted with a memory semaphore tick up to the last
            // one issued.
            const u64 issued = memory_semaphore.CurrentTick();
            released_chunks.push_back({chunk.memory, chunk.size, issued > 1 ? issued - 1 : 0});
            released += chunk.size;
            return true;
        });
        if (released) {
            static std::atomic<u32> lines{0};
            if (lines.fetch_add(1, std::memory_order_relaxed) < 200) {
                std::printf("GPU: buffer arenas returned %llu MiB of chunks to the driver (all their "
                            "memory given back; near the budget)\n",
                            static_cast<unsigned long long>(released >> 20));
            }
        }
    }
    // The fullest chunks' runs last (EnsureResident takes runs from the back).
    std::ranges::stable_sort(free_runs, std::greater{}, [&](const FreeRun& run) {
        const auto it = free_blocks.find(static_cast<VkDeviceMemory>(run.memory));
        return it == free_blocks.end() ? u64(0) : it->second;
    });
}

void BufferCache::ReclaimArenaMemory() {
    // bbport (after BilalReloaded's port, GPL; his GitHub #95): the arenas only grew. Every range
    // the GPU ever used stayed bound to video memory (U3 moving through areas: 283 -> 818 MiB in
    // 9 minutes, 2026-10-24); on 4-8 GB cards that spills or runs out over a long session. Once
    // the arenas hold more than their limit, 1 MiB windows no arena use touched for
    // BB_ARENA_RECLAIM_AGE_S (default 60) are given back, oldest first, until the arenas hold 3/4
    // of it: only windows without GPU data (GPU-written ranges, shared-write landings in flight,
    // late read-backs) whose last use the GPU has finished; the guest copy is complete there.
    // BB_ARENA_LIMIT_MB (default a quarter of the video memory budget, at least 768; under 8 GiB
    // of budget an eighth, at least 384); BB_ARENA_RECLAIM=0: off.
    // bbport: small cards (2026-11-08 soak, U2 with a checkpoint jump every 150 s): the arenas
    // grew 384 -> 893 MiB in 30 minutes while the limit was 1344 MiB on a 6 GB card, so nothing
    // was ever given back and the card ran towards its budget. Two triggers now:
    //  - the arena limit: under 8 GiB of budget (the port's budget, after the system reserve: 4,
    //    6 and 8 GB cards) max(budget/8, 384 MiB): 448 on 4 GB, 672 on 6 GB, ~800-900 on 8 GB;
    //    U1 and U3 level off at ~750-770 MiB, so on 4-6 GB cards their long-unused windows go too.
    //    Big cards keep max(budget/4, 768 MiB) (3.5 GB on a 16 GB card: never reached).
    //  - the driver's usage (VK_EXT_memory_budget, less the BB_VRAM_SIMULATE_MIB ballast) past
    //    BB_ARENA_USAGE_PCT (default 80; 0: off) of its current budget, on any card (hysteresis:
    //    on above 80%, off below 75%). A give-back does not return memory to the driver (the
    //    chunks stay allocated; the windows go to the free runs, which new ranges use first), so
    //    near the budget its job is to stop the arenas growing: the limit is the allocated chunks
    //    less 128 MiB (at least 256 MiB), which keeps that much free for reuse while long-unused
    //    windows last. 80% leaves room for a level load's burst (+300-400 MiB in the soak) before
    //    the driver starts paging to system memory at 100%.
    // Both only pick windows unused for 60 s; the probation, the deferred unbinds and the GPU-data
    // checks below are the same for either.
    static const bool enabled = [] {
        const char* env = std::getenv("BB_ARENA_RECLAIM");
        return !(env && env[0] == '0');
    }();
    if (!enabled) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < next_reclaim_epoch) {
        return;
    }
    next_reclaim_epoch = now + std::chrono::seconds(2);
    reclaim_epoch = static_cast<u16>(reclaim_epoch + 1);
    if (!reclaim_epoch) {
        reclaim_epoch = 1;
    }
    epoch_start_tick[reclaim_epoch % ReclaimEpochRing] = scheduler.CurrentTick();

    static const u64 limit = [this] {
        u64 mib = 0;
        if (const char* env = std::getenv("BB_ARENA_LIMIT_MB"); env && env[0]) {
            mib = std::strtoull(env, nullptr, 10);
        } else {
            const u64 budget_mib = instance.GetTotalMemoryBudget() >> 20;
            mib = budget_mib < 8192 ? std::max<u64>(384, budget_mib / 8)
                                    : std::max<u64>(768, budget_mib / 4);
        }
        std::printf("GPU: buffer arenas give back memory unused for a while above %llu MiB "
                    "(BB_ARENA_LIMIT_MB; BB_ARENA_RECLAIM=0: off)\n",
                    static_cast<unsigned long long>(mib));
        std::fflush(stdout);
        return std::max<u64>(mib, 16) << 20; // 16..63: stress tests only
    }();
    static const u64 usage_pct = [this] {
        const char* env = std::getenv("BB_ARENA_USAGE_PCT");
        const u64 pct = env && env[0] ? std::strtoull(env, nullptr, 10) : 80;
        if (instance.IsIntegrated() || !instance.CanReportMemoryUsage()) {
            return u64(0);
        }
        return std::min<u64>(pct, 99);
    }();
    // The usage trigger: the driver's usage against its budget now (both without the simulator's
    // ballast), on above usage_pct, off once below usage_pct - 5.
    u64 limit_now = limit;
    u64 target = limit / 4 * 3;
    if (usage_pct > 5) {
        u64 usage = 0, budget = 0;
        instance.QueryMemory(usage, budget); // one driver query for both
        if (budget) {
            const u64 on_at = budget / 100 * usage_pct;
            const u64 off_at = budget / 100 * (usage_pct - 5);
            usage_pressure = usage > on_at || (usage_pressure && usage > off_at);
            if (usage_pressure) {
                constexpr u64 Floor = 256_MB, Slack = ArenaReuseSlack;
                const u64 in_use = resident_in_use_blocks << block_shift;
                u64 chunks = 0;
                for (const ArenaChunk& chunk : arena_chunks) {
                    chunks += chunk.host ? 0 : chunk.size;
                }
                const u64 pressure_limit =
                    std::max<u64>(Floor, chunks > Slack ? chunks - Slack : 0);
                if (pressure_limit < limit_now) {
                    limit_now = pressure_limit;
                    target = std::min(target, pressure_limit);
                }
                if (!usage_pressure_logged) {
                    usage_pressure_logged = true;
                    std::printf("GPU: video memory usage %llu of %llu MiB is past %llu%% of the "
                                "budget: buffer arenas (%llu MiB allocated, %llu bound) give back "
                                "memory unused for a while above %llu MiB, so they reuse it "
                                "rather than grow, until usage is under %llu%% "
                                "(BB_ARENA_USAGE_PCT; 0: off)\n",
                                static_cast<unsigned long long>(usage >> 20),
                                static_cast<unsigned long long>(budget >> 20),
                                static_cast<unsigned long long>(usage_pct),
                                static_cast<unsigned long long>(chunks >> 20),
                                static_cast<unsigned long long>(in_use >> 20),
                                static_cast<unsigned long long>(limit_now >> 20),
                                static_cast<unsigned long long>(usage_pct - 5));
                    std::fflush(stdout);
                }
            }
        }
    }
    reclaim_limit_bytes = limit_now;
    static const u16 age_epochs = [] {
        const char* env = std::getenv("BB_ARENA_RECLAIM_AGE_S");
        const int seconds = env && env[0] ? std::atoi(env) : 60;
        return static_cast<u16>(std::clamp(seconds, 2, 2 * (int(ReclaimEpochRing) - 4)) / 2);
    }();
    const auto gpu_data = [&](VAddr lo, u64 size) {
        bool late = false;
        for (const auto& read_back : late_read_backs) {
            late = late || (read_back.address < lo + size && read_back.address + read_back.size > lo);
        }
        return late || gpu_modified_ranges.Intersects(lo, size) ||
               memory_tracker->IsRegionGpuModified(lo, size) || shared_gpu_ranges.Intersects(lo, size);
    };

    // bbport: windows are given back after a probation (BB_ARENA_PROBATION=0: at once, as
    // before). Shaders also read guest memory through pointers and the page table, which no arena
    // use records: a window read only that way looked unused and was given back, and the next
    // read returned zeros for a frame (U1 followed a garbage pointer: crash after 7 minutes of
    // give-back every 2 s, 2026-10-27). On probation the window's page table entries carry the
    // watch bit: reads go on and report the page like a fault, whose handling uses the window
    // again (GetArena). Windows used since lose the bit and stay; the others are given back once
    // the probation is over and the GPU has finished the work before the last epoch.
    static const u16 probation_epochs = [] {
        const char* env = std::getenv("BB_ARENA_PROBATION");
        if (env && env[0] >= '0' && env[0] <= '9') {
            return static_cast<u16>(std::atoi(env)); // 0: off; N: N epochs of 2 s (stress tests)
        }
        return std::max<u16>(3, age_epochs / 4);
    }();
    // fix/arena-limit diagnosis (BB_VRAM_LOG): every 30 s, what the resident arena memory is: by
    // how long ago its 1 MiB window was last used through an arena, and whether it holds GPU data
    // (GPU-written ranges, the tracker's GPU-modified pages, shared landings, late read-backs).
    static const bool census_log = Vulkan::Vram::Log();
    if (census_log && reclaim_epoch % 15 == 0) {
        // [age bucket][kind]: blocks. Ages: < 10 s, 10-60 s, 60 s or more / never.
        u64 blocks[3][5]{};
        const auto resident_blocks = [&](u64 w) {
            const u64 first = (w << ReclaimWindowBits) >> block_shift;
            const u64 end = ((w + 1) << ReclaimWindowBits) >> block_shift;
            u64 n = 0;
            for (const auto& backing : resident_ranges) {
                const u64 a = std::max<u64>(backing.start, first), b = std::min<u64>(backing.end, end);
                n += b > a ? b - a : 0;
            }
            return n;
        };
        u64 prev = ~u64{0};
        for (const auto& backing : resident_ranges) {
            const u64 first = (backing.start << block_shift) >> ReclaimWindowBits;
            const u64 last = ((backing.end << block_shift) - 1) >> ReclaimWindowBits;
            for (u64 w = first; w <= last; ++w) {
                if (w == prev) {
                    continue;
                }
                prev = w;
                const u16 epoch = window_epoch[w].load(std::memory_order_relaxed);
                const u16 age = static_cast<u16>(reclaim_epoch - epoch);
                const int bucket = epoch && age < 5 ? 0 : epoch && age < 30 ? 1 : 2;
                const VAddr lo = w << ReclaimWindowBits;
                const u64 size = u64(1) << ReclaimWindowBits;
                bool late = false;
                for (const auto& read_back : late_read_backs) {
                    late = late || (read_back.address < lo + size && read_back.address + read_back.size > lo);
                }
                const int kind = gpu_modified_ranges.Intersects(lo, size)            ? 1
                                 : memory_tracker->IsRegionGpuModified(lo, size)    ? 2
                                 : shared_gpu_ranges.Intersects(lo, size)           ? 3
                                 : late                                              ? 4
                                                                                     : 0;
                blocks[bucket][kind] += resident_blocks(w);
            }
        }
        u64 chunks = 0, carved = 0, free_blocks = 0;
        for (const ArenaChunk& chunk : arena_chunks) {
            if (!chunk.host) {
                chunks += chunk.size;
                carved += chunk.used;
            }
        }
        for (const FreeRun& run : free_runs) {
            free_blocks += run.blocks;
        }
        const auto mib = [&](u64 b) { return static_cast<unsigned long long>((b << block_shift) >> 20); };
        std::printf("Arena census: chunks %llu MiB (carved %llu, free runs %llu MiB); resident %llu MiB: "
                    "used <10 s: plain %llu, GPU-written %llu, tracker GPU %llu, shared %llu, late %llu | "
                    "10-60 s: %llu, %llu, %llu, %llu, %llu | 60 s+/never: %llu, %llu, %llu, %llu, %llu\n",
                    static_cast<unsigned long long>(chunks >> 20), static_cast<unsigned long long>(carved >> 20),
                    mib(free_blocks), mib(resident_in_use_blocks), mib(blocks[0][0]), mib(blocks[0][1]),
                    mib(blocks[0][2]), mib(blocks[0][3]), mib(blocks[0][4]), mib(blocks[1][0]),
                    mib(blocks[1][1]), mib(blocks[1][2]), mib(blocks[1][3]), mib(blocks[1][4]),
                    mib(blocks[2][0]), mib(blocks[2][1]), mib(blocks[2][2]), mib(blocks[2][3]),
                    mib(blocks[2][4]));
        std::fflush(stdout);
    }
    const bool over = (resident_in_use_blocks << block_shift) > limit_now;
    u64 released = 0, probation_blocks = 0;
    u32 windows = 0, busy = 0, rescued = 0, watched = 0;
    std::erase_if(probation, [&](const Probation& p) {
        const VAddr lo = p.window << ReclaimWindowBits;
        const u64 size = u64(1) << ReclaimWindowBits;
        const u64 first = lo >> block_shift;
        const u64 end = (lo + size) >> block_shift;
        if (!over || window_epoch[p.window].load(std::memory_order_relaxed) != p.last_epoch) {
            WatchArenaBlocks(first, end, false);
            rescued += over;
            return true;
        }
        const u16 waited = static_cast<u16>(reclaim_epoch - p.since);
        // Reads near the end of the probation are reported a few ticks later (fault processing
        // runs at a submission and is applied once its tick has finished).
        const u64 now_tick = scheduler.CurrentTick();
        if (waited < probation_epochs ||
            !scheduler.IsFree(epoch_start_tick[static_cast<u16>(reclaim_epoch - 1) % ReclaimEpochRing]) ||
            !fault_manager->ReportsApplied(now_tick > 3 ? now_tick - 3 : 0)) {
            probation_blocks += p.blocks;
            return false;
        }
        if (gpu_data(lo, size)) {
            WatchArenaBlocks(first, end, false);
            ++busy;
            return true;
        }
        if (const u64 blocks = ReleaseArenaBlocks(first, end)) {
            released += blocks;
            ++windows;
        }
        return true;
    });
    probation_rescued += rescued;

    ReleaseFreeArenaChunks();
    if ((resident_in_use_blocks << block_shift) <= limit_now) {
        return;
    }

    // Windows with resident memory, the longest unused first.
    std::vector<std::pair<u16, u64>> candidates;
    u64 previous = ~u64{0};
    for (const auto& backing : resident_ranges) {
        const u64 first = (backing.start << block_shift) >> ReclaimWindowBits;
        const u64 last = ((backing.end << block_shift) - 1) >> ReclaimWindowBits;
        for (u64 w = first; w <= last; ++w) {
            if (w == previous) {
                continue;
            }
            previous = w;
            const u16 epoch = window_epoch[w].load(std::memory_order_relaxed);
            const u16 age = static_cast<u16>(reclaim_epoch - epoch);
            // fix/arena-limit: near the driver's budget (usage_pressure) windows unused for 20 s
            // go too (BB_ARENA_PRESSURE_AGE_S; the probation and GPU-data checks are the same).
            // At 4 GB a horse ride held 86-222 MiB of arena memory last used 10-60 s before.
            // fix/4gall-review: small cards only (Vram::SmallCard); bigger cards keep the 60 s.
            static const u16 pressure_age_epochs = [] {
                const char* env = std::getenv("BB_ARENA_PRESSURE_AGE_S");
                const int seconds = env && env[0] ? std::atoi(env) : 20;
                return static_cast<u16>(std::clamp(seconds, 2, 2 * (int(ReclaimEpochRing) - 4)) / 2);
            }();
            const bool short_age = usage_pressure && Vulkan::Vram::SmallCard();
            if (epoch && age < (short_age ? std::min(age_epochs, pressure_age_epochs) : age_epochs)) {
                continue;
            }
            candidates.emplace_back(epoch ? age : u16(0xFFFF), w);
        }
    }
    std::ranges::sort(candidates, std::greater{});

    for (const auto& [age, w] : candidates) {
        if (((resident_in_use_blocks - probation_blocks) << block_shift) <= target) {
            break;
        }
        if (std::ranges::find(probation, w, &Probation::window) != probation.end()) {
            continue;
        }
        const VAddr lo = w << ReclaimWindowBits;
        const u64 size = u64(1) << ReclaimWindowBits;
        // The GPU has finished everything submitted up to the end of the window's last epoch.
        if (const u16 epoch = window_epoch[w].load(std::memory_order_relaxed);
            epoch && age < ReclaimEpochRing - 2 &&
            !scheduler.IsFree(epoch_start_tick[static_cast<u16>(epoch + 1) % ReclaimEpochRing])) {
            ++busy;
            continue;
        }
        if (gpu_data(lo, size)) {
            ++busy;
            continue;
        }
        const u64 first = lo >> block_shift;
        const u64 end = (lo + size) >> block_shift;
        if (probation_epochs) {
            // At most 48 windows (768 pages of 64 KiB) on probation: their reports must fit the
            // fault buffer's 1023 slots per pass next to real faults.
            if (probation.size() >= 48) {
                break;
            }
            if (const u64 blocks = WatchArenaBlocks(first, end, true)) {
                probation.push_back({w, reclaim_epoch, window_epoch[w].load(std::memory_order_relaxed),
                                     blocks});
                probation_blocks += blocks;
                ++watched;
            }
        } else if (const u64 blocks = ReleaseArenaBlocks(first, end)) {
            released += blocks;
            ++windows;
        }
    }
    if (windows || busy || watched || rescued) {
        bb_crash_event("buffer arenas gave back %llu MiB (%llu windows)",
                       (released << block_shift) >> 20, windows);
        std::printf("GPU: buffer arenas gave back %llu MiB (%u windows unused for %u s or more; %u "
                    "kept: GPU data or in use); %llu MiB in use, limit %llu MiB; unbinds after the "
                    "GPU: %llu done, %zu waiting; probation: %u started, %u used again (%llu in "
                    "all), %zu on it\n",
                    static_cast<unsigned long long>((released << block_shift) >> 20), windows,
                    u32(age_epochs) * 2, busy,
                    static_cast<unsigned long long>((resident_in_use_blocks << block_shift) >> 20),
                    static_cast<unsigned long long>(limit_now >> 20),
                    static_cast<unsigned long long>(deferred_unbinds_submitted),
                    deferred_unbinds.size(), watched, rescued,
                    static_cast<unsigned long long>(probation_rescued), probation.size());
        std::fflush(stdout);
    }
}

BufferCache::ArenaStats BufferCache::GetArenaStats(bool ages) {
    ArenaStats st{};
    for (const Buffer& arena : arenas) {
        ++st.arenas;
        st.reserved_bytes += arena.size_bytes;
    }
    for (const ArenaChunk& chunk : arena_chunks) {
        (chunk.host ? st.chunk_host_bytes : st.chunk_bytes) += chunk.size;
        st.chunk_carved_bytes += chunk.used;
    }
    st.bound_bytes = resident_in_use_blocks << block_shift;
    for (const FreeRun& run : free_runs) {
        st.free_run_bytes += run.blocks << block_shift;
    }
    for (const FreeRun& run : quarantined_runs) {
        st.held_bytes += run.blocks << block_shift;
    }
    for (const auto& batch : deferred_unbinds) {
        for (const Backing& piece : batch.pieces) {
            st.held_bytes += (piece.end - piece.start) << block_shift;
        }
    }
    for (const Probation& p : probation) {
        st.probation_bytes += p.blocks << block_shift;
    }
    st.released_total_bytes = released_total_blocks << block_shift;
    st.limit_bytes = reclaim_limit_bytes;
    // The window ages advance in ReclaimArenaMemory (2 s epochs); with BB_ARENA_RECLAIM=0 they
    // stay unknown.
    st.ages_known = reclaim_limit_bytes != 0;
    if (!st.ages_known || !ages) {
        return st;
    }
    constexpr u16 unused_epochs = 30; // 60 s
    const auto gpu_data = [&](VAddr lo, u64 size) {
        bool late = false;
        for (const auto& read_back : late_read_backs) {
            late = late || (read_back.address < lo + size && read_back.address + read_back.size > lo);
        }
        return late || gpu_modified_ranges.Intersects(lo, size) ||
               memory_tracker->IsRegionGpuModified(lo, size) || shared_gpu_ranges.Intersects(lo, size);
    };
    // Bound bytes per 1 MiB window, in address order (resident_ranges is sorted).
    u64 window = ~u64{0}, window_bytes = 0;
    const auto flush = [&] {
        if (window == ~u64{0} || !window_bytes) {
            return;
        }
        const u16 epoch = window_epoch[window].load(std::memory_order_relaxed);
        if (epoch && static_cast<u16>(reclaim_epoch - epoch) < unused_epochs) {
            return;
        }
        st.unused_bytes += window_bytes;
        ++st.unused_windows;
        const VAddr lo = window << ReclaimWindowBits;
        if (gpu_data(lo, u64(1) << ReclaimWindowBits)) {
            st.unused_gpu_bytes += window_bytes;
        }
    };
    for (const auto& backing : resident_ranges) {
        const u64 start = backing.start << block_shift;
        const u64 end = backing.end << block_shift;
        for (u64 at = start; at < end;) {
            const u64 w = at >> ReclaimWindowBits;
            const u64 w_end = std::min(end, (w + 1) << ReclaimWindowBits);
            if (w != window) {
                flush();
                window = w;
                window_bytes = 0;
            }
            window_bytes += w_end - at;
            at = w_end;
        }
    }
    flush();
    return st;
}

} // namespace VideoCore
