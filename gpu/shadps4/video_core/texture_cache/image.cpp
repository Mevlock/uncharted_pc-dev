// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "bbport_toggles.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <ranges>
#include <unordered_map>
#include <vector>
#include <string>
#include "common/assert.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_vram.h"
#include "video_core/texture_cache/blit_helper.h"
#include "video_core/texture_cache/image.h"

#include <vk_mem_alloc.h>

extern "C" void runtime_output_flush(void); // probe.c: console output written before the process ends

namespace VideoCore {

using namespace Vulkan;

Common::IncrementalIdProvider<u64> Image::global_image_uid{};

static vk::ImageUsageFlags ImageUsageFlags(const Vulkan::Instance& instance,
                                           const ImageInfo& info) {
    vk::ImageUsageFlags usage = vk::ImageUsageFlagBits::eTransferSrc |
                                vk::ImageUsageFlagBits::eTransferDst |
                                vk::ImageUsageFlagBits::eSampled;
    if (!info.props.is_block) {
        if (info.props.is_depth) {
            usage |= vk::ImageUsageFlagBits::eDepthStencilAttachment;
        } else {
            usage |= vk::ImageUsageFlagBits::eColorAttachment;
            if (instance.IsAttachmentFeedbackLoopLayoutSupported()) {
                usage |= vk::ImageUsageFlagBits::eAttachmentFeedbackLoopEXT;
            }
            // Always create images with storage flag to avoid needing re-creation in case of e.g
            // compute clears This sacrifices a bit of performance but is less work. ExtendedUsage
            // flag is also used.
            usage |= vk::ImageUsageFlagBits::eStorage;
        }
    } else {
        // Similarly to above, we specify storage usage. This is typically not supported by
        // compressed formats, but may be used for uncompressed views. In order to satisfy this,
        // we will also specify the extended usage bit.
        usage |= vk::ImageUsageFlagBits::eStorage;
    }

    return usage;
}

static vk::ImageType ConvertImageType(AmdGpu::ImageType type) noexcept {
    switch (type) {
    case AmdGpu::ImageType::Color1D:
    case AmdGpu::ImageType::Color1DArray:
        return vk::ImageType::e1D;
    case AmdGpu::ImageType::Color2D:
    case AmdGpu::ImageType::Color2DMsaa:
    case AmdGpu::ImageType::Color2DArray:
        return vk::ImageType::e2D;
    case AmdGpu::ImageType::Color3D:
        return vk::ImageType::e3D;
    default:
        UNREACHABLE();
    }
}

static vk::FormatFeatureFlags2 FormatFeatureFlags(const vk::ImageUsageFlags usage_flags) {
    vk::FormatFeatureFlags2 feature_flags{};
    if (usage_flags & vk::ImageUsageFlagBits::eTransferSrc) {
        feature_flags |= vk::FormatFeatureFlagBits2::eTransferSrc;
    }
    if (usage_flags & vk::ImageUsageFlagBits::eTransferDst) {
        feature_flags |= vk::FormatFeatureFlagBits2::eTransferDst;
    }
    if (usage_flags & vk::ImageUsageFlagBits::eSampled) {
        feature_flags |= vk::FormatFeatureFlagBits2::eSampledImage;
    }
    if (usage_flags & vk::ImageUsageFlagBits::eColorAttachment) {
        feature_flags |= vk::FormatFeatureFlagBits2::eColorAttachment;
    }
    if (usage_flags & vk::ImageUsageFlagBits::eDepthStencilAttachment) {
        feature_flags |= vk::FormatFeatureFlagBits2::eDepthStencilAttachment;
    }
    // Note: StorageImage is intentionally ignored for now since it is always set, and can mess up
    // compatibility checks.
    return feature_flags;
}

UniqueImage::~UniqueImage() {
    Destroy();
}

void RecordImageBda(u64 address, u64 size, const char* name); // buffer.cpp
void ForgetImageBda(u64 address);                              // buffer.cpp

namespace {
// bbport diagnosis (BB_IMAGE_ADDRESSES=1): a GPU crash reports a GPU virtual address; buffers are in
// the crash record by their device address, images were not (Vulkan gives an image no address).
// A buffer aliasing the image's allocation gets the memory's address; it is recorded with the
// image's size and format and the buffer is destroyed again. The rare U3 start-up device lost
// faulted at an address no buffer ever had (2026-11-06): an image's, perhaps freed.
// Device-loss diagnostics build: on unless BB_IMAGE_ADDRESSES=0.
bool ImageAddressesOn() {
    static const bool on = [] {
        const char* env = std::getenv("BB_IMAGE_ADDRESSES");
        return !(env && env[0] == '0');
    }();
    return on;
}
std::mutex image_va_mutex;
std::unordered_map<VkImage, u64> image_va;

// Only images in VMA block memory are noted: VMA allocates every block with
// VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT (VmaBlockVector::CreateBlock, the allocator has
// BUFFER_DEVICE_ADDRESS), but a dedicated allocation made for an image never gets it
// (AllocateDedicatedMemory: canContainBufferWithDeviceAddress = false when dedicatedImage is set,
// with or without CAN_ALIAS). Binding the SHADER_DEVICE_ADDRESS buffer there is invalid
// (VUID-vkBindBufferMemory-bufferDeviceAddress-03339). Skipped: dedicated images (big render
// targets, VMA's own choice) and CAN_ALIAS images (the depth handoff, made and adopted).
void NoteImageAddress(vk::Device device, VmaAllocator allocator, VmaAllocation allocation, VkImage image,
                      u64 size, const vk::ImageCreateInfo& ci, bool can_alias) {
    if (!ImageAddressesOn() || !device || !allocation || !size || can_alias) {
        return;
    }
    VmaAllocationInfo2 info2{};
    vmaGetAllocationInfo2(allocator, allocation, &info2);
    if (info2.dedicatedMemory) {
        return;
    }
    VkBufferCreateInfo buffer_ci{};
    buffer_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_ci.size = size;
    buffer_ci.usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VkBuffer buffer{};
    if (vmaCreateAliasingBuffer(allocator, allocation, &buffer_ci, &buffer) != VK_SUCCESS) {
        return;
    }
    const u64 address = device.getBufferAddress(vk::BufferDeviceAddressInfo{.buffer = vk::Buffer{buffer}});
    device.destroyBuffer(vk::Buffer{buffer});
    if (!address) {
        return;
    }
    char name[40];
    std::snprintf(name, sizeof(name), "image %ux%ux%u %s", ci.extent.width, ci.extent.height,
                  ci.arrayLayers, vk::to_string(ci.format).c_str());
    RecordImageBda(address, size, name);
    std::scoped_lock lk{image_va_mutex};
    image_va[image] = address;
}

void ForgetImageAddress(VkImage image) {
    if (!ImageAddressesOn() || !image) {
        return;
    }
    u64 address = 0;
    {
        std::scoped_lock lk{image_va_mutex};
        const auto it = image_va.find(image);
        if (it == image_va.end()) {
            return;
        }
        address = it->second;
        image_va.erase(it);
    }
    ForgetImageBda(address);
}
} // namespace

namespace {
// bbport: Uncharted 2 binds a 960x540 depth buffer as a storage image and back as a depth target
// every frame, and TextureCache::ResolveDepthOverlap remakes it each way: two dedicated
// allocations made and two freed per frame on the draw recording thread (~5% of it in Borneo).
// The images it frees are kept here and taken by the next image it makes with the same create
// info; the copy it makes into the new image overwrites the old contents.
struct RecycledImage {
    vk::ImageCreateInfo image_ci;
    VmaAllocator allocator;
    VmaAllocation allocation;
    vk::Image image;
    vk::DeviceSize size_bytes;
};
constexpr std::size_t MaxRecycledImages = 6;
constexpr vk::DeviceSize MaxRecycledBytes = 64ull << 20;
std::mutex recycled_mutex;
std::vector<RecycledImage> recycled_images; ///< oldest first
vk::DeviceSize recycled_bytes = 0;
thread_local u32 reuse_scopes = 0;

bool RecyclingEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_IMAGE_RECYCLE");
        return !(env && env[0] == '0');
    }();
    return enabled && !BbToggle::Disabled2(BbToggle::RecycledImages);
}

void DestroyRecycled(const RecycledImage& entry) {
    ForgetImageAddress(static_cast<VkImage>(entry.image));
    vmaDestroyImage(entry.allocator, entry.image, entry.allocation);
    Vulkan::Vram::image_bytes.fetch_sub(entry.size_bytes, std::memory_order_relaxed);
    Vulkan::Vram::image_count.fetch_sub(1, std::memory_order_relaxed);
}
} // namespace

UniqueImage::ReuseScope::ReuseScope() {
    ++reuse_scopes;
}

UniqueImage::ReuseScope::~ReuseScope() {
    --reuse_scopes;
}

void UniqueImage::Recycle() {
    // fix/upload-wait: a big depth image replaced by a copy of it (ResolveDepthOverlap) leaves its
    // memory as a spare for the next big depth image (the GPU is done with it here).
    if (image && allocation && aliasable && size_bytes > MaxRecycledBytes / 2) {
        const MemoryHandoff memory{allocator, allocation, size_bytes};
        ForgetImageAddress(static_cast<VkImage>(image));
        vmaDestroyImage(allocator, image, VK_NULL_HANDLE);
        Vulkan::Vram::image_count.fetch_sub(1, std::memory_order_relaxed);
        image = vk::Image{};
        allocation = {};
        size_bytes = 0;
        ParkSpare(memory, true);
        return;
    }
    // Nothing is kept while an allocation is over the VRAM budget (Vram::urgent).
    if (!image || !allocation || image_ci.pNext || size_bytes > MaxRecycledBytes / 2 || !RecyclingEnabled() ||
        Vulkan::Vram::urgent.load(std::memory_order_relaxed)) {
        Destroy();
        return;
    }
    boost::container::small_vector<RecycledImage, 2> evicted;
    {
        std::scoped_lock lk{recycled_mutex};
        // Still counted in Vram::image_bytes: the memory stays allocated.
        recycled_images.push_back({image_ci, allocator, allocation, image, size_bytes});
        recycled_bytes += size_bytes;
        while (recycled_images.size() > MaxRecycledImages || recycled_bytes > MaxRecycledBytes) {
            evicted.push_back(recycled_images.front());
            recycled_bytes -= recycled_images.front().size_bytes;
            recycled_images.erase(recycled_images.begin());
        }
    }
    for (const auto& entry : evicted) {
        DestroyRecycled(entry);
    }
    image = vk::Image{};
    allocation = {};
    size_bytes = 0;
}

u64 UniqueImage::RecycledBytes() {
    std::scoped_lock lk{recycled_mutex};
    return recycled_bytes;
}

void UniqueImage::Destroy() {
    if (image) {
        ForgetImageAddress(static_cast<VkImage>(image));
        vmaDestroyImage(allocator, image, allocation);
        image = vk::Image{};
        allocation = {};
        Vulkan::Vram::image_bytes.fetch_sub(size_bytes, std::memory_order_relaxed);
        Vulkan::Vram::image_count.fetch_sub(1, std::memory_order_relaxed);
        size_bytes = 0;
    }
}

// bbport (BB_IMAGE_POOL=1, experiment): images from VMA pools of 256 MiB blocks, not memory of their own where the driver
// prefers that: such a vkAllocateMemory took 10-30 ms in the kernel on the drawing thread (a hitch where a new image
// appeared). A pool with a set block size never allocates dedicated memory; an image it cannot hold (larger than a
// block, or one the driver requires dedicated memory for) falls back to the default path.
static VmaPool ImagePool(VmaAllocator allocator, const VkImageCreateInfo& image_ci) {
    static const bool on = [] {
        const char* env = std::getenv("BB_IMAGE_POOL");
        return env && env[0] == '1';
    }();
    if (!on) {
        return VK_NULL_HANDLE;
    }
    VmaAllocationCreateInfo probe{};
    probe.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    u32 type = 0;
    if (vmaFindMemoryTypeIndexForImageInfo(allocator, &image_ci, &probe, &type) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    static std::mutex mutex;
    static std::vector<std::tuple<VmaAllocator, u32, VmaPool>> pools;
    std::scoped_lock lk{mutex};
    for (const auto& [a, t, pool] : pools) {
        if (a == allocator && t == type) {
            return pool;
        }
    }
    VmaPoolCreateInfo pool_ci{};
    pool_ci.memoryTypeIndex = type;
    pool_ci.blockSize = u64{256} << 20;
    VmaPool pool = VK_NULL_HANDLE;
    if (vmaCreatePool(allocator, &pool_ci, &pool) != VK_SUCCESS) {
        pool = VK_NULL_HANDLE;
    }
    pools.emplace_back(allocator, type, pool);
    std::printf("Image pool: memory type %u, 256 MiB blocks%s\n", type, pool ? "" : " (failed, default allocation)");
    return pool;
}

namespace {
thread_local std::optional<UniqueImage::MemoryHandoff>* adopt_handoff = nullptr;

/// fix/upload-wait: depth images of 16 MiB or more get memory another image can be bound to later
/// (VMA's CAN_ALIAS: a dedicated allocation without the dedicated-image info, which would tie the
/// memory to this one image). BB_DEPTH_MEMORY_HANDOFF=0: off (memory of their own, as before).
/// fix/4gall-review: small cards only (Vram::SmallCard): it saves memory near a small card's
/// budget, while bigger cards keep the dedicated allocations the driver prefers for depth
/// targets, exactly as before.
bool HandoffEnabled() {
    static const bool on = [] {
        const char* env = std::getenv("BB_DEPTH_MEMORY_HANDOFF");
        return !(env && env[0] == '0');
    }();
    return on && Vulkan::Vram::SmallCard();
}
constexpr vk::DeviceSize MinHandoffBytes = 16ull << 20;
} // namespace

UniqueImage::AdoptScope::AdoptScope(std::optional<MemoryHandoff>* handoff)
    : previous{adopt_handoff} {
    adopt_handoff = handoff;
}

UniqueImage::AdoptScope::~AdoptScope() {
    adopt_handoff = previous;
}

std::optional<UniqueImage::MemoryHandoff> UniqueImage::DetachMemory() {
    if (!image || !allocation || !aliasable) {
        return std::nullopt;
    }
    MemoryHandoff handoff{allocator, allocation, size_bytes};
    allocation = VK_NULL_HANDLE;
    Vulkan::Vram::image_bytes.fetch_sub(size_bytes, std::memory_order_relaxed);
    size_bytes = 0;
    return handoff;
}

namespace {
/// fix/upload-wait: memory of replaced depth images that no new image took at once (the GPU is done
/// with it), kept a short while for the next big depth image: U2 grows a shadow array a few layers
/// at a time (ResolveDepthOverlap copies into a new image) and the next size switch then found no
/// memory to take. At most two, 256 MiB in all, 15 s each; none kept while an allocation is over
/// the budget, and all go when the collector is under pressure (UniqueImage::DropSpares).
struct SpareMemory {
    UniqueImage::MemoryHandoff memory;
    std::chrono::steady_clock::time_point parked;
};
constexpr std::size_t MaxSpares = 2;
constexpr vk::DeviceSize MaxSpareBytes = 256ull << 20;
constexpr auto SpareLifetime = std::chrono::seconds(15);
std::mutex spare_mutex;
std::vector<SpareMemory> spares; ///< oldest first; counted in Vram::image_bytes

void FreeSpare(const SpareMemory& spare) {
    vmaFreeMemory(spare.memory.allocator, spare.memory.allocation);
    Vulkan::Vram::image_bytes.fetch_sub(spare.memory.size, std::memory_order_relaxed);
}

/// Removes the spares past their time (all with everything); the caller frees them unlocked.
void TakeExpiredSpares(std::vector<SpareMemory>& out, bool everything) {
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(spares, [&](const SpareMemory& spare) {
        if (everything || now - spare.parked > SpareLifetime) {
            out.push_back(spare);
            return true;
        }
        return false;
    });
}

/// Whether an image with these requirements may be bound to this memory.
bool Fits(VmaAllocator allocator, VmaAllocation allocation, const vk::MemoryRequirements& req) {
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(allocator, allocation, &info);
    return req.size <= info.size && (req.memoryTypeBits & (1u << info.memoryType)) &&
           (!req.alignment || info.offset % req.alignment == 0);
}
} // namespace

void UniqueImage::ParkSpare(const MemoryHandoff& memory, bool counted) {
    if (!counted) {
        Vulkan::Vram::image_bytes.fetch_add(memory.size, std::memory_order_relaxed);
    }
    std::vector<SpareMemory> dropped;
    {
        std::scoped_lock lk{spare_mutex};
        if (!HandoffEnabled() || Vulkan::Vram::urgent.load(std::memory_order_relaxed) ||
            memory.size > MaxSpareBytes) {
            dropped.push_back({memory, {}});
        } else {
            spares.push_back({memory, std::chrono::steady_clock::now()});
            vk::DeviceSize bytes = 0;
            for (const auto& spare : spares) {
                bytes += spare.memory.size;
            }
            while (spares.size() > MaxSpares || bytes > MaxSpareBytes) {
                bytes -= spares.front().memory.size;
                dropped.push_back(spares.front());
                spares.erase(spares.begin());
            }
        }
    }
    for (const auto& spare : dropped) {
        FreeSpare(spare);
    }
}

void UniqueImage::DropSpares(bool everything) {
    std::vector<SpareMemory> dropped;
    {
        std::scoped_lock lk{spare_mutex};
        TakeExpiredSpares(dropped, everything);
    }
    for (const auto& spare : dropped) {
        FreeSpare(spare);
    }
}

u64 UniqueImage::SpareBytes() {
    std::scoped_lock lk{spare_mutex};
    u64 bytes = 0;
    for (const auto& spare : spares) {
        bytes += spare.memory.size;
    }
    return bytes;
}

bool UniqueImage::TryAdopt(const vk::ImageCreateInfo& image_ci) {
    // The memory of the image this one replaces (AdoptScope), else a spare, for the images that
    // would get memory made to be aliased themselves (big depth images).
    if (!device || image_ci.pNext || !HandoffEnabled() ||
        !(image_ci.usage & vk::ImageUsageFlagBits::eDepthStencilAttachment)) {
        return false;
    }
    const vk::DeviceImageMemoryRequirements query{.pCreateInfo = &image_ci};
    const auto chain = device.getImageMemoryRequirements<vk::MemoryRequirements2,
                                                         vk::MemoryDedicatedRequirements>(query);
    const auto& req = chain.get<vk::MemoryRequirements2>().memoryRequirements;
    if (chain.get<vk::MemoryDedicatedRequirements>().requiresDedicatedAllocation ||
        req.size < MinHandoffBytes) {
        return false;
    }
    std::optional<MemoryHandoff> memory;
    bool counted = false; // a spare is still counted in Vram::image_bytes, a handoff is not
    if (adopt_handoff && *adopt_handoff && (*adopt_handoff)->allocator == allocator &&
        Fits(allocator, (*adopt_handoff)->allocation, req)) {
        memory = **adopt_handoff;
        adopt_handoff->reset();
    } else {
        std::vector<SpareMemory> expired;
        {
            std::scoped_lock lk{spare_mutex};
            TakeExpiredSpares(expired, false);
            // The smallest that fits.
            auto best = spares.end();
            for (auto it = spares.begin(); it != spares.end(); ++it) {
                if (it->memory.allocator == allocator &&
                    Fits(allocator, it->memory.allocation, req) &&
                    (best == spares.end() || it->memory.size < best->memory.size)) {
                    best = it;
                }
            }
            if (best != spares.end()) {
                memory = best->memory;
                counted = true;
                spares.erase(best);
            }
        }
        for (const auto& spare : expired) {
            FreeSpare(spare);
        }
    }
    if (!memory) {
        return false;
    }
    VkImage unsafe_image{};
    const VkImageCreateInfo image_ci_unsafe = static_cast<VkImageCreateInfo>(image_ci);
    if (vmaCreateAliasingImage(allocator, memory->allocation, &image_ci_unsafe, &unsafe_image) !=
        VK_SUCCESS) {
        // Not taken: back where it came from.
        if (counted) {
            ParkSpare(*memory, true);
        } else {
            *adopt_handoff = memory;
        }
        return false;
    }
    image = vk::Image{unsafe_image};
    allocation = memory->allocation;
    size_bytes = memory->size;
    aliasable = true;
    adopted = true;
    NoteImageAddress(device, allocator, allocation, unsafe_image, size_bytes, image_ci, true);
    if (!counted) {
        Vulkan::Vram::image_bytes.fetch_add(size_bytes, std::memory_order_relaxed);
    }
    Vulkan::Vram::image_count.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void UniqueImage::Create(const vk::ImageCreateInfo& image_ci) {
    this->image_ci = image_ci;
    ASSERT(!image);
    if (TryAdopt(image_ci)) {
        return;
    }
    if (reuse_scopes && !image_ci.pNext && RecyclingEnabled()) {
        std::scoped_lock lk{recycled_mutex};
        for (auto it = recycled_images.rbegin(); it != recycled_images.rend(); ++it) {
            if (it->allocator == allocator && it->image_ci == image_ci) {
                image = it->image;
                allocation = it->allocation;
                size_bytes = it->size_bytes;
                recycled_bytes -= it->size_bytes;
                recycled_images.erase(std::next(it).base());
                return;
            }
        }
    }
    // fix/upload-wait: big depth images can hand their memory to the image replacing them.
    aliasable = false;
    if (HandoffEnabled() && device && !image_ci.pNext &&
        (image_ci.usage & vk::ImageUsageFlagBits::eDepthStencilAttachment)) {
        const vk::DeviceImageMemoryRequirements query{.pCreateInfo = &image_ci};
        aliasable = device.getImageMemoryRequirements(query).memoryRequirements.size >= MinHandoffBytes;
    }
    const VmaAllocationCreateInfo alloc_ci = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT |
                 (aliasable ? VMA_ALLOCATION_CREATE_CAN_ALIAS_BIT : 0u),
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        .requiredFlags = 0,
        .preferredFlags = 0,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
    };

    const VkImageCreateInfo image_ci_unsafe = static_cast<VkImageCreateInfo>(image_ci);
    VkImage unsafe_image{};
    VmaAllocationInfo alloc_info{};
    VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    u64 estimate = 0;
    if (Vulkan::Vram::TestLimit() && device) {
        const vk::DeviceImageMemoryRequirements req{.pCreateInfo = &image_ci};
        estimate = device.getImageMemoryRequirements(req).memoryRequirements.size;
    }
    if (Vulkan::Vram::Allows(estimate)) {
        if (const VmaPool pool = ImagePool(allocator, image_ci_unsafe)) {
            VmaAllocationCreateInfo pooled = alloc_ci;
            pooled.pool = pool;
            result = vmaCreateImage(allocator, &image_ci_unsafe, &pooled, &unsafe_image, &allocation,
                                    &alloc_info);
        }
        if (result != VK_SUCCESS) {
            result = vmaCreateImage(allocator, &image_ci_unsafe, &alloc_ci, &unsafe_image, &allocation,
                                    &alloc_info);
        }
    }
    if (result != VK_SUCCESS && !Vulkan::Vram::Legacy()) {
        // bbport: over the driver's budget. Evicting from here is not safe in general (the caller
        // may hold the texture cache and be walking it): ask the collector to be aggressive at the
        // next submission and let the driver place the image outside the budget (it pages other
        // memory out; on a card that really has no room this still fails).
        Vulkan::Vram::failed_allocs.fetch_add(1, std::memory_order_relaxed);
        Vulkan::Vram::urgent.store(true, std::memory_order_relaxed);
        if (!Vulkan::Vram::Strict() || Vulkan::Vram::Allows(estimate)) {
            VmaAllocationCreateInfo relaxed = alloc_ci;
            relaxed.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
            result = vmaCreateImage(allocator, &image_ci_unsafe, &relaxed, &unsafe_image,
                                    &allocation, &alloc_info);
            if (result == VK_SUCCESS) {
                Vulkan::Vram::recovered_allocs.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    if (result != VK_SUCCESS && !Vulkan::Vram::Legacy()) {
        // fix/review-vram: the card has no room even over the budget (issue #42: an assertion and
        // the game stopped). Where the texture cache can (Vram::reclaimer: inside FindImage) it
        // evicts images this request does not use and waits for the GPU, so their memory is gone,
        // and the allocation is tried again, asking for more each round. Then system memory (slow,
        // but the image works until the collector makes room). Only then the port gives up.
        u64 need = estimate;
        if (!need && device) {
            const vk::DeviceImageMemoryRequirements req{.pCreateInfo = &image_ci};
            need = device.getImageMemoryRequirements(req).memoryRequirements.size;
        }
        u64 freed_total = 0;
        for (u32 round = 0; result != VK_SUCCESS && round < 3 && Vulkan::Vram::reclaimer; ++round) {
            const u64 freed = Vulkan::Vram::reclaimer->Reclaim(std::max<u64>(need, 64ull << 20) << round);
            if (freed == 0) {
                break;
            }
            freed_total += freed;
            result = vmaCreateImage(allocator, &image_ci_unsafe, &alloc_ci, &unsafe_image, &allocation,
                                    &alloc_info);
            if (result != VK_SUCCESS && (!Vulkan::Vram::Strict() || Vulkan::Vram::Allows(estimate))) {
                VmaAllocationCreateInfo relaxed = alloc_ci;
                relaxed.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
                result = vmaCreateImage(allocator, &image_ci_unsafe, &relaxed, &unsafe_image,
                                        &allocation, &alloc_info);
            }
            if (result == VK_SUCCESS) {
                Vulkan::Vram::recovered_allocs.fetch_add(1, std::memory_order_relaxed);
            }
        }
        const char* outcome = "made in video memory after that";
        if (result != VK_SUCCESS) {
            outcome = "made in system memory (slow until evicted)";
            VmaAllocationCreateInfo host = alloc_ci;
            host.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
            host.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
            result = vmaCreateImage(allocator, &image_ci_unsafe, &host, &unsafe_image, &allocation,
                                    &alloc_info);
            if (result == VK_SUCCESS) {
                Vulkan::Vram::host_fallbacks.fetch_add(1, std::memory_order_relaxed);
            }
        }
        static std::atomic<u32> reported{0};
        if (reported.fetch_add(1, std::memory_order_relaxed) < 8 || result != VK_SUCCESS) {
            std::printf("Textures: an image of %llu MiB (%ux%ux%u, %u layers, %u levels, %s) found no "
                        "video memory even over the budget; %llu MiB evicted at once for it; %s\n",
                        static_cast<unsigned long long>(need >> 20), image_ci.extent.width,
                        image_ci.extent.height, image_ci.extent.depth, image_ci.arrayLayers,
                        image_ci.mipLevels, vk::to_string(image_ci.format).c_str(),
                        static_cast<unsigned long long>(freed_total >> 20),
                        result == VK_SUCCESS ? outcome : "no memory for it anywhere");
        }
        if (result != VK_SUCCESS) {
            // A clean stop that says what ran out, not an assertion.
            std::printf("STOP: out of video and system memory for an image (%s) after evicting what "
                        "could go; lower the render size or texture settings\n",
                        vk::to_string(vk::Result{result}).c_str());
            std::fflush(stdout);
            runtime_output_flush();
            std::_Exit(23);
        }
    }
    ASSERT_MSG(result == VK_SUCCESS, "Failed allocating image with error {}",
               vk::to_string(vk::Result{result}));
    image = vk::Image{unsafe_image};
    size_bytes = alloc_info.size;
    NoteImageAddress(device, allocator, allocation, unsafe_image, alloc_info.size, image_ci,
                     aliasable);
    Vulkan::Vram::image_bytes.fetch_add(size_bytes, std::memory_order_relaxed);
    Vulkan::Vram::image_count.fetch_add(1, std::memory_order_relaxed);
}

Image::Image(const Vulkan::Instance& instance, Vulkan::Runtime& runtime_,
             Common::SlotVector<ImageView>& slot_image_views_, const ImageInfo& info_)
    : guest_begin{info_.guest_address}, guest_end{info_.guest_address + info_.guest_size},
      info{info_}, runtime{&runtime_}, slot_image_views{&slot_image_views_} {
    BbStats::Timer timer{BbStats::t_image_create};
    if (info.pixel_format == vk::Format::eUndefined) {
        return;
    }
    // feature/low-vram: the always-kept create counters (Vram::creates, the "VRAM:" line).
    const Vulkan::Vram::EventTimer create_timer{Vulkan::Vram::creates, Vulkan::Vram::create_ns,
                                                Vulkan::Vram::create_max_ns};

    image_uid = global_image_uid.Next();
    mip_hashes.resize(info.resources.levels);
    vk::ImageCreateFlags flags{vk::ImageCreateFlagBits::eMutableFormat |
                               vk::ImageCreateFlagBits::eExtendedUsage};
    if (info.props.is_volume) {
        flags |= vk::ImageCreateFlagBits::e2DArrayCompatible;
        if (instance.Is2dViewOf3dSupported()) {
            flags |= vk::ImageCreateFlagBits::e2DViewCompatibleEXT;
        }
    }
    if (info.props.is_block && instance.IsBlockTexelViewSupported()) {
        flags |= vk::ImageCreateFlagBits::eBlockTexelViewCompatible;
    }

    usage_flags = ImageUsageFlags(instance, info);
    format_features = FormatFeatureFlags(usage_flags);
    if (info.props.is_depth) {
        aspect_mask = vk::ImageAspectFlagBits::eDepth;
        if (info.props.has_stencil) {
            aspect_mask |= vk::ImageAspectFlagBits::eStencil;
        }
    }

    constexpr auto tiling = vk::ImageTiling::eOptimal;
    const auto supported_format = instance.GetSupportedFormat(info.pixel_format, format_features);
    vk::PhysicalDeviceImageFormatInfo2 format_info{
        .format = supported_format,
        .type = ConvertImageType(info.type),
        .tiling = tiling,
        .usage = usage_flags,
        .flags = flags,
    };
    auto image_format_properties =
        instance.GetPhysicalDevice().getImageFormatProperties2(format_info);
    // bbport: storage usage is speculative (see ImageUsageFlags). Drivers that refuse it for a
    // format (AMD's Windows driver for BC6H) get the image without it: creating the unsupported
    // combination anyway loses the device a few frames later.
    if (image_format_properties.result == vk::Result::eErrorFormatNotSupported &&
        (usage_flags & vk::ImageUsageFlagBits::eStorage)) {
        format_info.usage = usage_flags & ~vk::ImageUsageFlagBits::eStorage;
        image_format_properties = instance.GetPhysicalDevice().getImageFormatProperties2(format_info);
        if (image_format_properties.result == vk::Result::eSuccess) {
            usage_flags = format_info.usage;
            format_features = FormatFeatureFlags(usage_flags);
        } else {
            format_info.usage = usage_flags;
        }
    }
    if (image_format_properties.result == vk::Result::eErrorFormatNotSupported) {
        LOG_ERROR(Render_Vulkan, "image format {} type {} is not supported (flags {}, usage {})",
                  vk::to_string(supported_format), vk::to_string(format_info.type),
                  vk::to_string(format_info.flags), vk::to_string(format_info.usage));
    }
    // fix/review-vram (issue #42): an image past what the GPU can make for this format (a garbage
    // descriptor or register: thousands of layers) is invalid to create; drivers answer with
    // VK_ERROR_OUT_OF_DEVICE_MEMORY or worse. Texture descriptors are checked before they get here
    // (Rasterizer::ImageInPlausibleMemory); this is the last line for the other paths.
    if (image_format_properties.result == vk::Result::eSuccess) {
        const auto& limits = image_format_properties.value.imageFormatProperties;
        if (info.size.width > limits.maxExtent.width || info.size.height > limits.maxExtent.height ||
            info.size.depth > limits.maxExtent.depth ||
            u32(info.resources.layers) > limits.maxArrayLayers) {
            std::printf("STOP: the game asked for an image the GPU cannot make: %ux%ux%u, %u layers, "
                        "%s at %#llx (the GPU's limit for it: %ux%ux%u, %u layers)\n",
                        info.size.width, info.size.height, info.size.depth, u32(info.resources.layers),
                        vk::to_string(supported_format).c_str(),
                        static_cast<unsigned long long>(info.guest_address), limits.maxExtent.width,
                        limits.maxExtent.height, limits.maxExtent.depth, limits.maxArrayLayers);
            std::fflush(stdout);
            runtime_output_flush();
            std::_Exit(23);
        }
    }
    supported_samples = image_format_properties.result == vk::Result::eSuccess
                            ? image_format_properties.value.imageFormatProperties.sampleCounts
                            : vk::SampleCountFlagBits::e1;

    const vk::ImageCreateInfo image_ci = {
        .flags = flags,
        .imageType = ConvertImageType(info.type),
        .format = supported_format,
        .extent{
            .width = info.size.width,
            .height = info.size.height,
            .depth = info.size.depth,
        },
        .mipLevels = static_cast<u32>(info.resources.levels),
        .arrayLayers = static_cast<u32>(info.resources.layers),
        .samples = LiverpoolToVK::NumSamples(info.num_samples, supported_samples),
        .tiling = tiling,
        .usage = usage_flags,
        .initialLayout = vk::ImageLayout::eUndefined,
    };

    backing = &backing_images.emplace_back();
    backing->num_samples = info.num_samples;
    backing->image = UniqueImage{instance.GetDevice(), instance.GetAllocator()};
    backing->image.Create(image_ci);
    // bbport diagnosis: BB_IMAGE_LOG=1 names every image with its Vulkan handle (matched against
    // the GPU crash address report).
    static const bool image_log = [] {
        const char* env = std::getenv("BB_IMAGE_LOG");
        return env && env[0] == '1';
    }();
    if (image_log) {
        std::printf("Image 0x%llx: %ux%ux%u %s guest 0x%llx+0x%llx mips %u layers %u samples %u "
                    "tile %s usage %s host 0x%llx bytes\n",
                    static_cast<unsigned long long>(
                        reinterpret_cast<uintptr_t>(static_cast<VkImage>(GetImage()))),
                    info.size.width, info.size.height, info.size.depth,
                    vk::to_string(supported_format).c_str(),
                    static_cast<unsigned long long>(info.guest_address),
                    static_cast<unsigned long long>(info.guest_size), info.resources.levels,
                    info.resources.layers, info.num_samples,
                    std::string(AmdGpu::NameOf(info.tile_mode)).c_str(),
                    vk::to_string(usage_flags).c_str(),
                    static_cast<unsigned long long>(backing->image.size_bytes));
    }

    Vulkan::SetObjectName(instance.GetDevice(), GetImage(),
                          "Image {}x{}x{} {} {} {:#x}:{:#x} L:{} M:{} S:{}", info.size.width,
                          info.size.height, info.size.depth, AmdGpu::NameOf(info.tile_mode),
                          vk::to_string(info.pixel_format), info.guest_address, info.guest_size,
                          info.resources.layers, info.resources.levels, info.num_samples);
}

Image::~Image() = default;

ImageView& Image::FindView(const ImageViewInfo& view_info, bool ensure_guest_samples) {
    if (ensure_guest_samples && backing->num_samples > 1 != info.num_samples > 1) {
        runtime->SetBackingSamples(this, info.num_samples);
    }
    const auto& view_infos = backing->image_view_infos;
    if (backing->last_view < view_infos.size() && view_infos[backing->last_view] == view_info) {
        return (*slot_image_views)[backing->image_view_ids[backing->last_view]];
    }
    const auto it = std::ranges::find(view_infos, view_info);
    BbStats::view_searches.fetch_add(1, std::memory_order_relaxed);
    BbStats::view_entries_searched.fetch_add(
        it != view_infos.end() ? std::distance(view_infos.begin(), it) + 1 : view_infos.size(),
        std::memory_order_relaxed);
    if (it != view_infos.end()) {
        backing->last_view = static_cast<u32>(std::distance(view_infos.begin(), it));
        const auto view_id = backing->image_view_ids[backing->last_view];
        return (*slot_image_views)[view_id];
    }
    // fix/mip-evict: a low backing holds the image's levels base_level.. as its levels 0..: the
    // view asks for the same levels, the dropped ones read from the highest kept level (the
    // requested view info stays the key).
    ImageViewInfo mapped = view_info;
    if (const u32 drop = backing->base_level; drop != 0) {
        auto& range = mapped.range;
        const u32 end = std::max(range.base.level + range.extent.levels, drop + 1) - drop;
        range.base.level = range.base.level > drop ? range.base.level - drop : 0;
        range.base.level = std::min(range.base.level, end - 1);
        range.extent.levels = end - range.base.level;
        mapped.min_lod = mapped.min_lod > drop * 256 ? mapped.min_lod - drop * 256 : 0;
    }
    const auto view_id = slot_image_views->insert(runtime->GetInstance(), mapped, *this);
    backing->image_view_infos.emplace_back(view_info);
    backing->image_view_ids.emplace_back(view_id);
    BbStats::views_created.fetch_add(1, std::memory_order_relaxed);
    if (const u32 n = static_cast<u32>(backing->image_view_infos.size());
        n > BbStats::view_list_max.load(std::memory_order_relaxed)) {
        BbStats::view_list_max.store(n, std::memory_order_relaxed);
        BbStats::view_list_max_address.store(info.guest_address, std::memory_order_relaxed);
    }
    return (*slot_image_views)[view_id];
}

void Image::GetBarriers(Barriers& barriers, vk::ImageLayout dst_layout, vk::AccessFlags2 dst_mask,
                        vk::PipelineStageFlags2 dst_stage,
                        std::optional<SubresourceRange> subres_range) {
    // fix/mip-evict: a low backing's levels are not the image's: it is always moved as a whole
    // (only sampled reads use it).
    if (backing->base_level != 0) {
        subres_range.reset();
    }
    auto& last_state = backing->state;
    auto& subresource_states = backing->subresource_states;

    const bool needs_partial_transition =
        subres_range &&
        (subres_range->base != SubresourceBase{} || subres_range->extent != info.resources);
    const bool partially_transited = !subresource_states.empty();

    if (needs_partial_transition || partially_transited) {
        if (!partially_transited) {
            subresource_states.resize(info.resources.levels * info.resources.layers);
            std::fill(subresource_states.begin(), subresource_states.end(), last_state);
        }

        // In case of partial transition, we need to change the specified subresources only.
        // Otherwise all subresources need to be set to the same state so we can use a full
        // resource transition for the next time.
        // A garbage T# can also ask for layers past the image: mip * layers + layer then landed on
        // the next mip's state and the barrier named a layer the image does not have. The range
        // stops at the image's own levels and layers (BilalReloaded's port 0.8.3, via El Dorado
        // 778cc70c).
        const u32 level_end =
            needs_partial_transition
                ? std::min<u32>(info.resources.levels,
                                subres_range->base.level + subres_range->extent.levels)
                : info.resources.levels;
        const u32 layer_end =
            needs_partial_transition
                ? std::min<u32>(info.resources.layers,
                                subres_range->base.layer + subres_range->extent.layers)
                : info.resources.layers;
        const auto mips =
            needs_partial_transition
                ? std::ranges::views::iota(std::min<u32>(subres_range->base.level, level_end),
                                           level_end)
                : std::views::iota(0u, info.resources.levels);
        const auto layers =
            needs_partial_transition
                ? std::ranges::views::iota(std::min<u32>(subres_range->base.layer, layer_end),
                                           layer_end)
                : std::views::iota(0u, info.resources.layers);

        for (u32 mip : mips) {
            for (u32 layer : layers) {
                // NOTE: these loops may produce a lot of small barriers.
                // If this becomes a problem, we can optimize it by merging adjacent barriers.
                const auto subres_idx = mip * info.resources.layers + layer;
                // bbport: a garbage T# (stale resource table) can ask for mips the image does
                // not have; its view is clamped (ImageView), the barrier skips them.
                if (subres_idx >= subresource_states.size()) {
                    continue;
                }
                auto& state = subresource_states[subres_idx];

                constexpr auto write_flags = vk::AccessFlagBits2::eTransferWrite |
                                             vk::AccessFlagBits2::eShaderWrite |
                                             vk::AccessFlagBits2::eMemoryWrite;
                const bool is_write = static_cast<bool>(state.access_mask & write_flags);
                if (state.layout != dst_layout || state.access_mask != dst_mask || is_write) {
                    barriers.emplace_back(vk::ImageMemoryBarrier2{
                        .srcStageMask = state.pl_stage,
                        .srcAccessMask = state.access_mask,
                        .dstStageMask = dst_stage,
                        .dstAccessMask = dst_mask,
                        .oldLayout = state.layout,
                        .newLayout = dst_layout,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .image = GetImage(),
                        .subresourceRange{
                            .aspectMask = aspect_mask,
                            .baseMipLevel = mip,
                            .levelCount = 1,
                            .baseArrayLayer = layer,
                            .layerCount = 1,
                        },
                    });
                    state.layout = dst_layout;
                    state.access_mask = dst_mask;
                    state.pl_stage = dst_stage;
                }
            }
        }

        if (!needs_partial_transition) {
            subresource_states.clear();
        }
    } else { // Full resource transition
        constexpr auto write_flags = vk::AccessFlagBits2::eTransferWrite |
                                     vk::AccessFlagBits2::eShaderWrite |
                                     vk::AccessFlagBits2::eMemoryWrite;
        const bool is_write = static_cast<bool>(last_state.access_mask & write_flags);
        if (last_state.layout == dst_layout && last_state.access_mask == dst_mask && !is_write) {
            return;
        }

        barriers.emplace_back(vk::ImageMemoryBarrier2{
            .srcStageMask = last_state.pl_stage,
            .srcAccessMask = last_state.access_mask,
            .dstStageMask = dst_stage,
            .dstAccessMask = dst_mask,
            .oldLayout = last_state.layout,
            .newLayout = dst_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = GetImage(),
            .subresourceRange{
                .aspectMask = aspect_mask,
                .baseMipLevel = 0,
                .levelCount = VK_REMAINING_MIP_LEVELS,
                .baseArrayLayer = 0,
                .layerCount = VK_REMAINING_ARRAY_LAYERS,
            },
        });
    }

    last_state.layout = dst_layout;
    last_state.access_mask = dst_mask;
    last_state.pl_stage = dst_stage;
}

} // namespace VideoCore
