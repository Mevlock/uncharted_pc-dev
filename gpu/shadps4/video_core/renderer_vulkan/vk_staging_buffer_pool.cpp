// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "bbport_toggles.h"
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/types.h"
#include "core/devtools/widget/gpu_memory.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/renderer_vulkan/vk_vram.h"

namespace Vulkan {

using VideoCore::MemoryType;

namespace {

// bbport: staging memory is populated (allocated and cleared) by the kernel on first CPU access,
// ~2 ms per 16 MiB block. Streaming bursts a few seconds apart re-created the blocks trimmed
// in between and copies into them ran at 0.3 GB/s (stutter). Blocks now live 30 s idle, the
// upload ring keeps BB_STAGING_KEEP_MB (512) and is populated at startup.
// 2026-11-18: the idle times were counted in TickFrame calls, which come per guest submission
// (~3 per frame in U3), so "30 s" was ~8 s: the dedicated buffers of a texture burst (U3 horse
// ride: 25-67 MB each) were freed ~8 s later (vkFreeMemory, 13-19 ms frames) and allocated
// again at the next burst. Idle times are seconds now, and idle dedicated buffers are also
// kept up to BB_STAGING_KEEP_MB per memory type (the oldest beyond it go after the idle time).
constexpr auto RING_IDLE = std::chrono::seconds(30);
constexpr auto LARGE_IDLE = std::chrono::seconds(30);
constexpr auto EAGER_IDLE = std::chrono::seconds(4);
constexpr u64 PREWARM_BLOCKS = 8;
constexpr u64 LARGE_MIN_GRANULARITY = 64_KB;
constexpr u64 BLOCK_SIZE = 16_MB;

// fix/vram-hitches (on top of the e810e694 restore above: idle times in seconds, idle buffers
// kept up to BB_STAGING_KEEP_MB): uploads over one ring block (a 52-130 MiB texture in U2's
// museum at 4 GB) still took a new host staging buffer when no cached one was within 1.25x of
// the request, and the first such upload of a session always did. The copy threads then wrote
// it into memory touched for the first time at 0.3-0.6 GB/s while the draw thread waited for
// them (the user's 11-28 play: 10 of 23 hitch frames, "uploads 2 (130.2 MiB) ... waits: upload
// copies 207.0 ms", worst 350 ms). Host staging now takes any free buffer up to 4x the request
// (smallest first), and two of LARGE_HOST_PREWARM are made and touched at the start, like the
// ring's blocks. BB_STAGING_LARGE_REUSE=0: neither (the e810e694 behaviour).
constexpr u64 LARGE_HOST_PREWARM = 96_MB;
constexpr u64 LARGE_HOST_PREWARM_COUNT = 2;

bool LargeHostReuse() {
    static const bool on = Vram::OnUnlessZero("BB_STAGING_LARGE_REUSE");
    return on;
}

u64 RoundAllocationSize(u64 size) {
    const u64 step = std::max(std::bit_floor(size) / 4, LARGE_MIN_GRANULARITY);
    return Common::AlignUp(size, step);
}

} // Anonymous namespace

StagingBufferPool::StagingBufferPool(const Instance& instance_, Scheduler& scheduler_)
    : instance{instance_}, scheduler{scheduler_} {
    const char* env = std::getenv("BB_STAGING_KEEP_MB");
    keep_blocks = (env ? std::strtoull(env, nullptr, 10) : 512) * 1_MB / BLOCK_SIZE;
    Ring& ring = rings[u32(MemoryType::HostUncached)];
    for (u64 i = 0; i < PREWARM_BLOCKS; ++i) {
        auto& block = ring.blocks.emplace_back(Block{
            .buffer = std::make_unique<VideoCore::StreamBuffer>(
                instance, scheduler, MemoryType::HostUncached, BLOCK_SIZE),
            .last_used_frame = frame,
            .last_used = now,
        });
        if (!block.buffer->mapped_data.empty()) {
            std::memset(block.buffer->mapped_data.data(), 0, block.buffer->mapped_data.size());
        }
    }
    if (LargeHostReuse()) {
        auto& cache = large_caches[u32(MemoryType::HostUncached)];
        for (u64 i = 0; i < LARGE_HOST_PREWARM_COUNT; ++i) {
            auto& entry = cache.emplace_back(LargeBuffer{
                .buffer = std::make_unique<VideoCore::Buffer>(instance, 0, LARGE_HOST_PREWARM,
                                                              MemoryType::HostUncached,
                                                              "StagingBufferPool:Dedicated"),
                .tick = 0,
                .last_used_frame = frame,
                .held = false,
                .last_used = now,
            });
            if (!entry.buffer->mapped_data.empty()) {
                std::memset(entry.buffer->mapped_data.data(), 0, entry.buffer->mapped_data.size());
            }
        }
    }
}

StagingBufferPool::~StagingBufferPool() = default;

StagingBufferRef StagingBufferPool::Request(u64 size, MemoryType type, u64 alignment,
                                            bool deferred) {
    Ring& ring = rings[u32(type)];
    if (deferred || size > BLOCK_SIZE) {
        return RequestLarge(size, type, deferred);
    }
    return RequestFromRing(ring, size, alignment, type);
}

StagingBufferRef StagingBufferPool::RequestFromRing(Ring& ring, u64 size, u64 alignment,
                                                    MemoryType type) {
    Block* best{};
    u64 best_offset{};
    for (size_t i = 0; i < ring.blocks.size(); ++i) {
        const size_t index = (ring.current + i) % ring.blocks.size();
        Block* block = &ring.blocks[index];
        if (const auto offset = block->buffer->Reserve(size, alignment, false)) {
            ring.current = index;
            best = block;
            best_offset = *offset;
            break;
        }
    }

    if (!best) {
        best = &ring.blocks.emplace_back(Block{
            .buffer =
                std::make_unique<VideoCore::StreamBuffer>(instance, scheduler, type, BLOCK_SIZE),
            .last_used_frame = frame,
            .last_used = now,
        });
        ring.current = ring.blocks.size() - 1;
        best_offset = *best->buffer->Reserve(size, alignment, false);
    }

    auto& buffer = *best->buffer;
    best->last_used_frame = frame;
    best->last_used = now;

    StagingBufferRef ref{
        .buffer = &buffer,
        .offset = best_offset,
        .size = size,
        .type = type,
    };
    if (!buffer.mapped_data.empty()) {
        ref.mapped = buffer.mapped_data.data() + best_offset;
    }
    return ref;
}

StagingBufferRef StagingBufferPool::RequestLarge(u64 size, MemoryType type, bool deferred) {
    auto& cache = large_caches[u32(type)];
    const bool host_reuse = type != MemoryType::DeviceLocal && LargeHostReuse();
    const u64 max_size = host_reuse ? std::max(size * 4, RoundAllocationSize(size))
                                    : std::max(size + size / 4, RoundAllocationSize(size));

    LargeBuffer* best{};
    for (LargeBuffer& entry : cache) {
        const u64 entry_size = entry.buffer->SizeBytes();
        if (entry.held || entry_size < size || entry_size > max_size ||
            !scheduler.IsFree(entry.tick)) {
            continue;
        }
        if (!best || entry_size < best->buffer->SizeBytes()) {
            best = &entry;
        }
    }

    if (!best) {
        best = &cache.emplace_back(LargeBuffer{
            .buffer = std::make_unique<VideoCore::Buffer>(instance, 0, RoundAllocationSize(size),
                                                          type, "StagingBufferPool:Dedicated"),
            .tick = 0,
            .last_used_frame = frame,
            .held = false,
            .last_used = now,
        });
        if (type != MemoryType::DeviceLocal) {
            Vram::staging_large_new.fetch_add(1, std::memory_order_relaxed);
            Vram::staging_large_new_bytes.fetch_add(best->buffer->SizeBytes(), std::memory_order_relaxed);
        }
    } else if (type != MemoryType::DeviceLocal) {
        Vram::staging_large_reused.fetch_add(1, std::memory_order_relaxed);
    }

    best->tick = scheduler.CurrentTick();
    best->last_used_frame = frame;
    best->last_used = now;
    best->held = deferred;

    VideoCore::Buffer& buffer = *best->buffer;
    StagingBufferRef ref{
        .buffer = &buffer,
        .offset = 0,
        .size = size,
        .type = type,
    };
    if (!buffer.mapped_data.empty()) {
        ref.mapped = buffer.mapped_data.data();
    }
    return ref;
}

void StagingBufferPool::FreeDeferred(const StagingBufferRef& ref) {
    auto& cache = large_caches[u32(ref.type)];
    const auto it = std::ranges::find_if(
        cache, [&](const LargeBuffer& entry) { return entry.buffer.get() == ref.buffer; });
    ASSERT_MSG(it != cache.end() && it->held, "FreeDeferred on an allocation that is not held");
    it->held = false;
    it->tick = scheduler.CurrentTick();
    it->last_used_frame = frame;
    it->last_used = now;
}

void StagingBufferPool::TickFrame() {
    ++frame;
    now = Clock::now();
    // bbport: the device-local rings (detiling scratch) hold video memory: on a small card idle
    // blocks go after ~4 s instead of staying (up to 512 MiB) for 30 s. The same on any card while
    // an allocation is over the budget (Vram::urgent, until the texture cache's next collection),
    // as the image recycler then keeps nothing (image.cpp): the keep budget is for cards with room.
    const bool tight = (instance.GetTotalMemoryBudget() < 5_GB ||
                        Vram::urgent.load(std::memory_order_relaxed)) &&
                       !Vram::Legacy();
    for (size_t i = 0; i < rings.size(); ++i) {
        TrimRing(rings[i], tight && i == u32(MemoryType::DeviceLocal));
    }
    for (size_t i = 0; i < large_caches.size(); ++i) {
        TrimLarge(large_caches[i], tight && i == u32(MemoryType::DeviceLocal));
    }
    PublishStats();
}

void StagingBufferPool::TrimRing(Ring& ring, bool eager) {
    auto& blocks = ring.blocks;
    for (size_t i = blocks.size(); i-- > 0;) {
        const Block& block = blocks[i];
        if (blocks.size() <= (eager ? 1 : keep_blocks) ||
            now - block.last_used < (eager ? EAGER_IDLE : RING_IDLE) ||
            !scheduler.IsFree(block.buffer->LastTick())) {
            continue;
        }
        blocks.erase(blocks.begin() + i);
        if (i < ring.current) {
            --ring.current;
        } else if (i == ring.current) {
            ring.current = 0;
        }
    }
    if (ring.current >= blocks.size()) {
        ring.current = 0;
    }
}

void StagingBufferPool::TrimLarge(std::vector<LargeBuffer>& cache, bool eager) {
    const auto idle = [this, eager](const LargeBuffer& entry) {
        return !entry.held && now - entry.last_used >= (eager ? EAGER_IDLE : LARGE_IDLE) &&
               scheduler.IsFree(entry.tick);
    };
    if (eager) {
        std::erase_if(cache, idle);
        return;
    }
    // Idle buffers stay while all the idle ones fit in the keep budget; beyond it the longest
    // idle go first.
    u64 idle_bytes = 0;
    for (const LargeBuffer& entry : cache) {
        if (!entry.held) {
            idle_bytes += entry.buffer->SizeBytes();
        }
    }
    const u64 keep_bytes = keep_blocks * BLOCK_SIZE;
    while (idle_bytes > keep_bytes) {
        auto oldest = cache.end();
        for (auto it = cache.begin(); it != cache.end(); ++it) {
            if (idle(*it) && (oldest == cache.end() || it->last_used < oldest->last_used)) {
                oldest = it;
            }
        }
        if (oldest == cache.end()) {
            break;
        }
        idle_bytes -= oldest->buffer->SizeBytes();
        cache.erase(oldest);
    }
}

void StagingBufferPool::PublishStats() const {
    using namespace Core::Devtools::Widget;
    if (!GpuMemoryViewer::IsEnabled()) {
        return;
    }
    static constexpr std::array<const char*, NUM_TYPES> names = {"DeviceLocal", "HostUncached",
                                                                 "HostCached"};
    GpuMemoryGroup group{.name = "Staging"};
    for (size_t i = 0; i < NUM_TYPES; ++i) {
        u64 bytes = 0;
        for (const Block& block : rings[i].blocks) {
            bytes += block.buffer->SizeBytes();
        }
        for (const LargeBuffer& entry : large_caches[i]) {
            bytes += entry.buffer->SizeBytes();
        }
        if (bytes != 0) {
            group.rows.push_back({.name = names[i], .bytes = bytes});
        }
    }
    GpuMemoryViewer::Publish(std::move(group));
}

} // namespace Vulkan
