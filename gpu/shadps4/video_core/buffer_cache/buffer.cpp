// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <numeric>
#include <string_view>
#include <unordered_map>

#include "common/alignment.h"
#include "common/assert.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/region_definitions.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_vram.h"

#include <vk_mem_alloc.h>

namespace VideoCore {

std::string_view BufferTypeName(MemoryType type) {
    switch (type) {
    case MemoryType::HostUncached:
        return "HostUncached";
    case MemoryType::HostCached:
        return "HostCached";
    case MemoryType::Stream:
        return "Stream";
    case MemoryType::DeviceLocal:
        return "DeviceLocal";
    case MemoryType::Sparse:
        return "Sparse";
    default:
        return "Invalid";
    }
}

/// bbport (from the God of War III port): where the stream buffer lives, BB_STREAM_MEMORY.
/// Every draw copies its small read-only buffers from guest memory into it on the recording
/// thread. "device" (default, shadPS4's choice) is VRAM written through the PCIe BAR; "cached"
/// is cached system memory the GPU reads over PCIe (faster on NVIDIA laptops there); "host" is
/// uncached system memory.
enum class StreamPlacement { Device, Host, Cached };
static StreamPlacement StreamMemory() {
    static const StreamPlacement placement = [] {
        const char* env = std::getenv("BB_STREAM_MEMORY");
        // bbport: BB_STREAM_MEMORY=auto puts the stream buffer and the constant ring (~190 MiB) in
        // cached system memory on a small card (Vram::SmallCard) drawing above 1920x1080. A 4 GB
        // card at 2560x1440 fell into ~55-75 FPS with the constant ring full for good in 2 of 3
        // runs, none of 3 with these buffers in system memory; after a restart (more free commit
        // for the simulator's ballast) no run fell into it either way, so it stays opt-in
        // (2026-10-26). Default: video memory, where the GPU reads them fastest.
        const std::string_view value = env ? env : "device";
        const bool small_card = value == "auto" && Vulkan::Vram::SmallCard() &&
                                Vulkan::Vram::RendersAbove1080p();
        const auto chosen = value == "cached" || small_card ? StreamPlacement::Cached
                            : value == "host"               ? StreamPlacement::Host
                                                            : StreamPlacement::Device;
        std::printf("Stream buffer: %s memory (BB_STREAM_MEMORY=device|cached|host|auto)%s\n",
                    chosen == StreamPlacement::Cached ? "cached system"
                    : chosen == StreamPlacement::Host ? "uncached system"
                                                      : "GPU",
                    small_card ? " (small card)" : "");
        return chosen;
    }();
    return placement;
}

[[nodiscard]] VkMemoryPropertyFlags MemoryUsagePreferredVmaFlags(MemoryType type) {
    if (type == MemoryType::Stream && StreamMemory() == StreamPlacement::Cached) {
        return VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    }
    return type != MemoryType::DeviceLocal ? VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                           : VkMemoryPropertyFlagBits{};
}

[[nodiscard]] VmaAllocationCreateFlags MemoryUsageVmaFlags(MemoryType type) {
    if (type == MemoryType::Stream && StreamMemory() == StreamPlacement::Cached) {
        return VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
    }
    switch (type) {
    case MemoryType::HostUncached:
    case MemoryType::Stream:
        return VMA_ALLOCATION_CREATE_MAPPED_BIT |
               VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
    case MemoryType::HostCached:
        return VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
    case MemoryType::DeviceLocal:
    default:
        return {};
    }
}

[[nodiscard]] VmaMemoryUsage MemoryUsageVma(MemoryType type) {
    if (type == MemoryType::Stream && StreamMemory() != StreamPlacement::Device) {
        return VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    }
    switch (type) {
    case MemoryType::DeviceLocal:
    case MemoryType::Stream:
        return VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    case MemoryType::HostUncached:
    case MemoryType::HostCached:
        return VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    default:
        return VMA_MEMORY_USAGE_UNKNOWN;
    }
}

namespace {
// bbport: every buffer with a device address, alive or destroyed (the last 8192), so a GPU
// crash can name what lived at the faulting address.
struct BdaRecord {
    u64 address, size;
    bool alive;
    char name[40];
    s64 freed_ns; ///< bbport (device-loss build): steady clock time it was destroyed (0: alive)
    u64 prev_alive = NoBdaSeq; ///< older alive record at the same address (sequence), if any
    static constexpr u64 NoBdaSeq = ~u64{0};
};
std::mutex bda_mutex;
std::vector<BdaRecord> bda_records;

s64 NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// O(1) lookup for ForgetBda/ForgetImageBda: address -> sequence of the newest alive record there
// (sequence = index in bda_records + bda_base_seq; base moves on with the front erasures). Older
// alive records at the same address chain through prev_alive, so a forget marks the same record
// the backward scan did. All guarded by bda_mutex.
std::unordered_map<u64, u64> bda_alive;
u64 bda_base_seq = 0;

BdaRecord* BdaAt(u64 seq) {
    if (seq == BdaRecord::NoBdaSeq || seq < bda_base_seq ||
        seq - bda_base_seq >= bda_records.size()) {
        return nullptr;
    }
    return &bda_records[seq - bda_base_seq];
}

void PushBda(BdaRecord record) {
    if (bda_records.size() >= 8192) {
        for (size_t i = 0; i < 1024; ++i) {
            const BdaRecord& r = bda_records[i];
            const auto it = bda_alive.find(r.address);
            if (r.alive && it != bda_alive.end() && it->second == bda_base_seq + i) {
                bda_alive.erase(it); // (older alive ones at the address are older still: gone too)
            }
        }
        bda_records.erase(bda_records.begin(), bda_records.begin() + 1024);
        bda_base_seq += 1024;
    }
    const u64 seq = bda_base_seq + bda_records.size();
    auto [it, inserted] = bda_alive.try_emplace(record.address, seq);
    record.prev_alive = inserted ? BdaRecord::NoBdaSeq : it->second;
    it->second = seq;
    bda_records.push_back(record);
}

/// The newest alive record at the address, marked destroyed (nullptr: none).
BdaRecord* KillBda(u64 address) {
    const auto it = bda_alive.find(address);
    if (it == bda_alive.end()) {
        return nullptr;
    }
    BdaRecord* r = BdaAt(it->second);
    if (!r) {
        bda_alive.erase(it);
        return nullptr;
    }
    if (BdaAt(r->prev_alive)) {
        it->second = r->prev_alive;
    } else {
        bda_alive.erase(it);
    }
    r->alive = false;
    r->freed_ns = NowNs();
    return r;
}

void RecordBda(u64 address, u64 size) {
    std::scoped_lock lk{bda_mutex};
    PushBda({address, size, true, {}, 0});
}

void ForgetBda(u64 address) {
    std::scoped_lock lk{bda_mutex};
    KillBda(address);
}
} // namespace

/// bbport (BB_IMAGE_ADDRESSES=1): image memory ranges in the same record, named, so a GPU crash
/// at an image's address names it (and says whether it was already destroyed).
void RecordImageBda(u64 address, u64 size, const char* name) {
    std::scoped_lock lk{bda_mutex};
    BdaRecord record{address, size, true, {}, 0};
    std::snprintf(record.name, sizeof(record.name), "%s", name);
    PushBda(record);
}
namespace {
// bbport (device-loss build): the last 256 image frees, in free order, with the tick being
// recorded then (dumped at a stall or loss).
struct ImageFree {
    BdaRecord record;
    u64 tick;
};
std::array<ImageFree, 256> image_frees{};
u64 image_free_count = 0; ///< guarded by bda_mutex
} // namespace

void ForgetImageBda(u64 address) {
    std::scoped_lock lk{bda_mutex};
    if (const BdaRecord* r = KillBda(address)) {
        image_frees[image_free_count++ % image_frees.size()] = {
            *r, g_gpu_write_done_tick ? g_gpu_write_done_tick() - 1 : 0};
    }
}

void DumpImageFrees() {
    std::unique_lock lk{bda_mutex, std::try_to_lock}; // (never wait in a crash report)
    if (!lk.owns_lock()) {
        std::printf("GPU crash: image frees: (list busy)\n");
        return;
    }
    const s64 now = NowNs();
    const u64 n = std::min<u64>(image_free_count, 64); // (kept: 256; printed: 64)
    std::printf("GPU crash: last %llu image frees (of %llu):\n", static_cast<unsigned long long>(n),
                static_cast<unsigned long long>(image_free_count));
    for (u64 i = image_free_count - n; i < image_free_count; ++i) {
        const ImageFree& f = image_frees[i % image_frees.size()];
        std::printf("GPU crash:   0x%llx-0x%llx %s tick %llu -%.2f s\n",
                    static_cast<unsigned long long>(f.record.address),
                    static_cast<unsigned long long>(f.record.address + f.record.size),
                    f.record.name, static_cast<unsigned long long>(f.tick),
                    double(now - f.record.freed_ns) / 1e9);
    }
}

void NameBda(u64 address, std::string_view name) {
    std::scoped_lock lk{bda_mutex};
    for (auto it = bda_records.rbegin(); it != bda_records.rend(); ++it) {
        if (it->address == address) {
            const size_t n = std::min(name.size(), sizeof(it->name) - 1);
            std::memcpy(it->name, name.data(), n);
            it->name[n] = 0;
            return;
        }
    }
}

void DumpBuffersNear(u64 address) {
    std::scoped_lock lk{bda_mutex};
    std::printf("GPU crash: buffers near 0x%llx (of %zu recorded):\n",
                static_cast<unsigned long long>(address), bda_records.size());
    const s64 now = NowNs();
    // bbport (device-loss build): the 3 nearest records (live or freed), however far.
    const BdaRecord* nearest[3] = {};
    u64 nearest_distance[3] = {~u64{0}, ~u64{0}, ~u64{0}};
    for (const auto& r : bda_records) {
        const bool inside = address >= r.address && address < r.address + r.size;
        const u64 distance = address >= r.address + r.size ? address - (r.address + r.size)
                             : address < r.address     ? r.address - address
                                                       : 0;
        if (inside || distance < (64ull << 20)) {
            std::printf("GPU crash:   %s 0x%llx-0x%llx %s%s", inside ? "HIT " : "near",
                        static_cast<unsigned long long>(r.address),
                        static_cast<unsigned long long>(r.address + r.size),
                        r.alive ? "alive" : "DESTROYED", r.name[0] ? r.name : "");
            if (!r.alive && r.freed_ns) {
                std::printf(" (freed %.2f s before the loss)", double(now - r.freed_ns) / 1e9);
            }
            std::printf("\n");
        }
        for (int i = 0; i < 3; ++i) {
            if (distance < nearest_distance[i]) {
                for (int j = 2; j > i; --j) {
                    nearest_distance[j] = nearest_distance[j - 1];
                    nearest[j] = nearest[j - 1];
                }
                nearest_distance[i] = distance;
                nearest[i] = &r;
                break;
            }
        }
    }
    for (int i = 0; i < 3 && nearest[i]; ++i) {
        const BdaRecord& r = *nearest[i];
        std::printf("GPU crash:   nearest %d: 0x%llx-0x%llx distance 0x%llx %s %s", i + 1,
                    static_cast<unsigned long long>(r.address),
                    static_cast<unsigned long long>(r.address + r.size),
                    static_cast<unsigned long long>(nearest_distance[i]),
                    r.alive ? "alive" : "DESTROYED", r.name[0] ? r.name : "(buffer)");
        if (!r.alive && r.freed_ns) {
            std::printf(" (freed %.2f s before the loss)", double(now - r.freed_ns) / 1e9);
        }
        std::printf("\n");
    }
}

UniqueBuffer::UniqueBuffer(vk::Device device_, VmaAllocator allocator_)
    : device{device_}, allocator{allocator_} {}

UniqueBuffer::~UniqueBuffer() {
    Destroy();
}

void UniqueBuffer::Destroy() {
    if (bda_addr) {
        ForgetBda(bda_addr);
    }
    if (vram_bytes) {
        Vulkan::Vram::buffer_bytes.fetch_sub(vram_bytes, std::memory_order_relaxed);
        Vulkan::Vram::buffer_kind_bytes[vram_kind].fetch_sub(vram_bytes, std::memory_order_relaxed);
        Vulkan::Vram::buffer_kind_count[vram_kind].fetch_sub(1, std::memory_order_relaxed);
        vram_bytes = 0;
    }
    if (allocation) {
        vmaDestroyBuffer(allocator, buffer, allocation);
    } else if (buffer) {
        device.destroyBuffer(buffer);
    }
    buffer = VK_NULL_HANDLE;
    allocation = VK_NULL_HANDLE;
    bda_addr = 0;
}

void UniqueBuffer::Create(vk::BufferCreateInfo& buffer_ci, MemoryType mem_type,
                          VmaAllocationInfo* out_alloc_info) {
    const bool with_bda = bool(buffer_ci.usage & vk::BufferUsageFlagBits::eShaderDeviceAddress);
    if (mem_type != MemoryType::Sparse) {
        const VmaAllocationCreateFlags bda_flag =
            with_bda ? VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT : 0;
        const VmaAllocationCreateInfo alloc_ci = {
            .flags =
                VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT | bda_flag | MemoryUsageVmaFlags(mem_type),
            .usage = MemoryUsageVma(mem_type),
            .requiredFlags = 0,
            .preferredFlags = MemoryUsagePreferredVmaFlags(mem_type),
            .pool = VK_NULL_HANDLE,
            .pUserData = nullptr,
        };

        const VkBufferCreateInfo buffer_ci_unsafe = static_cast<VkBufferCreateInfo>(buffer_ci);
        VkBuffer unsafe_buffer{};
        const bool wants_device = alloc_ci.usage == VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if (!wants_device || Vulkan::Vram::Allows(buffer_ci.size)) {
            result = vmaCreateBuffer(allocator, &buffer_ci_unsafe, &alloc_ci, &unsafe_buffer,
                                     &allocation, out_alloc_info);
        }
        if (result != VK_SUCCESS && !Vulkan::Vram::Legacy()) {
            // bbport: the card is full (driver budget): the buffer goes to system memory.
            Vulkan::Vram::failed_allocs.fetch_add(1, std::memory_order_relaxed);
            VmaAllocationCreateInfo host_ci = alloc_ci;
            host_ci.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
            host_ci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
            allocation = nullptr;
            result = vmaCreateBuffer(allocator, &buffer_ci_unsafe, &host_ci, &unsafe_buffer,
                                     &allocation, out_alloc_info);
            if (result == VK_SUCCESS) {
                Vulkan::Vram::host_fallbacks.fetch_add(1, std::memory_order_relaxed);
            }
        }
        ASSERT_MSG(result == VK_SUCCESS, "Failed allocating buffer with error {}",
                   vk::to_string(vk::Result{result}));
        buffer = vk::Buffer{unsafe_buffer};
        VkMemoryPropertyFlags placed{};
        vmaGetAllocationMemoryProperties(allocator, allocation, &placed);
        if (placed & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
            vram_bytes = buffer_ci.size;
            vram_kind = static_cast<u8>(std::min<u32>(static_cast<u32>(mem_type), 4));
            Vulkan::Vram::buffer_bytes.fetch_add(vram_bytes, std::memory_order_relaxed);
            Vulkan::Vram::buffer_kind_bytes[vram_kind].fetch_add(vram_bytes, std::memory_order_relaxed);
            Vulkan::Vram::buffer_kind_count[vram_kind].fetch_add(1, std::memory_order_relaxed);
        }
    } else {
        buffer_ci.flags |=
            vk::BufferCreateFlagBits::eSparseBinding | vk::BufferCreateFlagBits::eSparseResidency;
        buffer = Vulkan::Check(device.createBuffer(buffer_ci));
    }

    if (with_bda) {
        const vk::BufferDeviceAddressInfo bda_info = {
            .buffer = buffer,
        };
        auto bda_result = device.getBufferAddress(bda_info);
        ASSERT_MSG(bda_result != 0, "Failed to get buffer device address");
        bda_addr = bda_result;
        RecordBda(bda_addr, buffer_ci.size);
    }
}

Buffer::Buffer(const Vulkan::Instance& instance, VAddr cpu_addr_, u64 size_bytes_,
               MemoryType mem_type_, std::string_view debug_name)
    : cpu_addr{cpu_addr_}, size_bytes{size_bytes_}, mem_type{mem_type_},
      buffer{instance.GetDevice(), instance.GetAllocator()} {

    vk::BufferCreateInfo buffer_ci = {
        .size = size_bytes,
        .usage = AllFlags,
        .sharingMode = vk::SharingMode::eExclusive,
    };
    // bbport: the arenas are read by the side queue's family too (BufferCache read-backs).
    const std::array families = {instance.GetGraphicsQueueFamilyIndex(),
                                 instance.GetSideQueueFamilyIndex()};
    if (mem_type == MemoryType::Sparse && families[0] != families[1]) {
        buffer_ci.sharingMode = vk::SharingMode::eConcurrent;
        buffer_ci.queueFamilyIndexCount = static_cast<u32>(families.size());
        buffer_ci.pQueueFamilyIndices = families.data();
    }
    VmaAllocationInfo alloc_info{};
    buffer.Create(buffer_ci, mem_type, &alloc_info);

    const auto device = instance.GetDevice();
    if (buffer.bda_addr) {
        NameBda(buffer.bda_addr, !debug_name.empty() ? debug_name : BufferTypeName(mem_type));
    }
    if (!debug_name.empty()) {
        Vulkan::SetObjectName(device, Handle(), debug_name);
    } else {
        Vulkan::SetObjectName(device, Handle(), "Buffer {:#x}:{:#x}", cpu_addr, size_bytes);
    }

    if (Vulkan::Vram::Log() && size_bytes >= (8u << 20)) {
        std::printf("VRAM: buffer '%s' %s %llu MiB (vram counted %llu MiB)\n",
                    debug_name.empty() ? "?" : std::string(debug_name).c_str(),
                    std::string(BufferTypeName(mem_type)).c_str(), (unsigned long long)(size_bytes >> 20),
                    (unsigned long long)(buffer.vram_bytes >> 20));
    }
    if (mem_type != MemoryType::Sparse) {
        VkMemoryPropertyFlags property_flags{};
        vmaGetAllocationMemoryProperties(instance.GetAllocator(), buffer.allocation,
                                         &property_flags);
        if (alloc_info.pMappedData) {
            mapped_data = std::span<u8>{std::bit_cast<u8*>(alloc_info.pMappedData), size_bytes};
        }
        is_coherent = property_flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    }
}

void Buffer::Flush(u64 offset, u64 size) {
    if (mapped_data.empty() || is_coherent) {
        return;
    }
    vmaFlushAllocation(buffer.allocator, buffer.allocation, offset, size);
}

void Buffer::Invalidate(u64 offset, u64 size) {
    if (mapped_data.empty() || is_coherent) {
        return;
    }
    vmaInvalidateAllocation(buffer.allocator, buffer.allocation, offset, size);
}

constexpr u64 WATCHES_INITIAL_RESERVE = 0x100;
constexpr u64 WATCHES_RESERVE_CHUNK = 0x100;

StreamBuffer::StreamBuffer(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler_,
                           MemoryType mem_type, u64 size_bytes)
    : Buffer{instance, 0, size_bytes, mem_type}, scheduler{scheduler_},
      non_coherent_atom_size{instance.NonCoherentAtomSize()} {
    ReserveWatches(current_watches, WATCHES_INITIAL_RESERVE);
    ReserveWatches(previous_watches, WATCHES_INITIAL_RESERVE);
    Vulkan::SetObjectName(instance.GetDevice(), Handle(), "StreamBuffer({}):{:#x}",
                          BufferTypeName(mem_type), size_bytes);
}

bool StreamBuffer::PrepareMap(u64 size, u64 alignment, bool allow_wait) {
    if (!mapped_data.empty() && !is_coherent) {
        size = Common::AlignUp(size, non_coherent_atom_size);
        alignment =
            alignment > 0 ? std::lcm(alignment, non_coherent_atom_size) : non_coherent_atom_size;
    }

    if (size > this->size_bytes) {
        return false;
    }

    if (alignment > 0) {
        offset = Common::AlignUp(offset, alignment);
    }

    if (offset + size > this->size_bytes) {
        // The buffer would overflow, save the amount of used watches and reset the state.
        ++laps;
        // fix/memfoot (BB_VRAM_LOG): how long a lap of the big rings lasts, to size them on small
        // cards (a lap far longer than the frames in flight means the ring could be smaller).
        if (Vulkan::Vram::Log() && size_bytes >= 32_MB) {
            const auto now = std::chrono::steady_clock::now();
            if (lap_log_laps == 0) {
                lap_log_start = now;
            }
            ++lap_log_laps;
            const double secs = std::chrono::duration<double>(now - lap_log_start).count();
            if (secs >= 30.0) {
                std::printf("Stream buffer: %s %llu MiB: %llu laps in %.0f s (%.2f s per lap); waits for "
                            "the GPU %llu (%.1f ms)\n",
                            std::string(BufferTypeName(mem_type)).c_str(),
                            static_cast<unsigned long long>(size_bytes >> 20),
                            static_cast<unsigned long long>(lap_log_laps), secs, secs / lap_log_laps,
                            static_cast<unsigned long long>(lap_waits), lap_wait_ms);
                lap_log_laps = 0;
                lap_waits = 0;
                lap_wait_ms = 0.0;
            }
        }
        invalidation_mark = current_watch_cursor;
        current_watch_cursor = 0;
        offset = 0;

        // Swap watches and reset waiting cursors.
        std::swap(previous_watches, current_watches);
        wait_cursor = 0;
        wait_bound = 0;
    }

    if (!WaitPendingOperations(offset + size, allow_wait)) {
        return false;
    }

    mapped_size = size;
    return true;
}

std::pair<u8*, u64> StreamBuffer::Map(u64 size, u64 alignment, bool allow_wait) {
    if (!PrepareMap(size, alignment, allow_wait)) {
        return {nullptr, 0};
    }
    u8* const data = mapped_data.empty() ? nullptr : mapped_data.data() + offset;
    return {data, offset};
}

void StreamBuffer::Commit() {
    if (mem_type == MemoryType::HostCached) {
        Invalidate(offset, mapped_size);
    } else {
        Flush(offset, mapped_size);
    }
    AdvanceAndWatch();
}

std::optional<u64> StreamBuffer::Reserve(u64 size, u64 alignment, bool allow_wait) {
    if (!PrepareMap(size, alignment, allow_wait)) {
        return std::nullopt;
    }
    const u64 reserved_offset = offset;
    AdvanceAndWatch();
    return reserved_offset;
}

void StreamBuffer::AdvanceAndWatch() {
    offset += mapped_size;
    const u64 tick = scheduler.CurrentTick();
    last_tick = tick;

    // Extend the last watch if it belongs to the same tick.
    if (current_watch_cursor != 0 && current_watches[current_watch_cursor - 1].tick == tick) {
        current_watches[current_watch_cursor - 1].upper_bound = offset;
        return;
    }

    if (current_watch_cursor + 1 >= current_watches.size()) {
        // Ensure that there are enough watches.
        ReserveWatches(current_watches, WATCHES_RESERVE_CHUNK);
    }

    auto& watch = current_watches[current_watch_cursor++];
    watch.upper_bound = offset;
    watch.tick = tick;
}

void StreamBuffer::ReserveWatches(std::vector<Watch>& watches, std::size_t grow_size) {
    watches.resize(watches.size() + grow_size);
}

bool StreamBuffer::WaitPendingOperations(u64 requested_upper_bound, bool allow_wait) {
    if (!invalidation_mark) {
        return true;
    }
    while (requested_upper_bound > wait_bound && wait_cursor < *invalidation_mark) {
        auto& watch = previous_watches[wait_cursor];
        if (!scheduler.IsFree(watch.tick) && !allow_wait) {
            return false;
        }
        if (!scheduler.IsFree(watch.tick)) { // fix/memfoot: a wrap that caught up with the GPU
            const auto wait_start = std::chrono::steady_clock::now();
            scheduler.Wait(watch.tick);
            ++lap_waits;
            lap_wait_ms += std::chrono::duration<double, std::milli>(
                               std::chrono::steady_clock::now() - wait_start).count();
        }
        scheduler.Wait(watch.tick);
        wait_bound = watch.upper_bound;
        ++wait_cursor;
    }
    return true;
}

} // namespace VideoCore
