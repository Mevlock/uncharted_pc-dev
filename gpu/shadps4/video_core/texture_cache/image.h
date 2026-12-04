// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/enum.h"
#include "common/incremental_id.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/image_view.h"

#include <deque>
#include <optional>
#include <boost/container/small_vector.hpp>
#include <boost/container/static_vector.hpp>

namespace Vulkan {
class Instance;
class Runtime;
} // namespace Vulkan

VK_DEFINE_HANDLE(VmaAllocation)
VK_DEFINE_HANDLE(VmaAllocator)

namespace VideoCore {

enum ImageFlagBits : u32 {
    Empty = 0,
    MaybeCpuDirty = 1 << 0, ///< The page this image is in was touched before the image address
    CpuDirty = 1 << 1,      ///< Contents have been modified from the CPU
    GpuDirty = 1 << 2, ///< Contents have been modified from the GPU (valid data in buffer cache)
    Dirty = MaybeCpuDirty | CpuDirty | GpuDirty,
    GpuModified = 1 << 3, ///< Contents have been modified from the GPU
    Registered = 1 << 6,  ///< True when the image is registered
    Picked = 1 << 7,      ///< Temporary flag to mark the image as picked
};
DECLARE_ENUM_FLAG_OPERATORS(ImageFlagBits)

struct UniqueImage {
    explicit UniqueImage() = default;
    explicit UniqueImage(vk::Device device, VmaAllocator allocator)
        : device{device}, allocator{allocator} {}
    ~UniqueImage();

    UniqueImage(const UniqueImage&) = delete;
    UniqueImage& operator=(const UniqueImage&) = delete;

    UniqueImage(UniqueImage&& other)
        : device{other.device}, allocator{std::exchange(other.allocator, VK_NULL_HANDLE)},
          allocation{std::exchange(other.allocation, VK_NULL_HANDLE)},
          image{std::exchange(other.image, VK_NULL_HANDLE)}, image_ci{std::move(other.image_ci)},
          size_bytes{std::exchange(other.size_bytes, 0)},
          aliasable{std::exchange(other.aliasable, false)},
          adopted{std::exchange(other.adopted, false)} {}
    UniqueImage& operator=(UniqueImage&& other) {
        if (this == &other) return *this;
        Destroy();
        device = other.device;
        image = std::exchange(other.image, VK_NULL_HANDLE);
        allocator = std::exchange(other.allocator, VK_NULL_HANDLE);
        allocation = std::exchange(other.allocation, VK_NULL_HANDLE);
        image_ci = std::move(other.image_ci);
        size_bytes = std::exchange(other.size_bytes, 0);
        aliasable = std::exchange(other.aliasable, false);
        adopted = std::exchange(other.adopted, false);
        return *this;
    }

    void Create(const vk::ImageCreateInfo& image_ci);

    void Destroy();

    /// bbport: keeps the Vulkan image and its memory for a later Create() with the same create
    /// info inside a ReuseScope (call once the GPU is done with it), else destroys it.
    void Recycle();

    /// bbport (BB_VRAM_STATS): bytes of the images kept for recycling.
    static u64 RecycledBytes();

    /// bbport: Create() calls on this thread may take a recycled image. Only for images whose
    /// contents are overwritten before use: a recycled one holds its old contents.
    struct ReuseScope {
        ReuseScope();
        ~ReuseScope();
    };

    /// fix/upload-wait: the device memory of an image that a new image at the same guest memory
    /// replaces (TextureCache::ResolveOverlap), handed to that image instead of freed: a shadow map
    /// whose size the game changes got a new 50-128 MiB allocation each time, and making it
    /// resident at a small card's budget stalled the GPU 50-100 ms (U2 museum at 4 GB).
    struct MemoryHandoff {
        VmaAllocator allocator{};
        VmaAllocation allocation{};
        vk::DeviceSize size{};
    };

    /// Takes the memory away from this image (only memory made to be aliased, see aliasable);
    /// the Vulkan image is destroyed later without it. The GPU may still use it through this image:
    /// the image that adopts it orders its first access after all earlier work.
    std::optional<MemoryHandoff> DetachMemory();

    /// Create() calls on this thread bind the new image to *handoff where it fits (the size, the
    /// alignment and the memory type its requirements allow) and then empty it.
    /// Keeps memory no image took (the GPU done with it) for a later big depth image; counted:
    /// already in Vram::image_bytes. DropSpares: those past their time, or all of them.
    static void ParkSpare(const MemoryHandoff& memory, bool counted);
    static void DropSpares(bool everything);
    static u64 SpareBytes();

    struct AdoptScope {
        explicit AdoptScope(std::optional<MemoryHandoff>* handoff);
        ~AdoptScope();
        std::optional<MemoryHandoff>* previous;
    };

    operator vk::Image() const {
        return image;
    }

    operator bool() const {
        return image;
    }

public:
    vk::Device device{};
    VmaAllocator allocator{};
    VmaAllocation allocation{};
    vk::Image image{};
    vk::ImageCreateInfo image_ci{};
    vk::DeviceSize size_bytes{};
    bool aliasable = false; ///< fix/upload-wait: memory made with VMA's CAN_ALIAS (no dedicated info)
    bool adopted = false;   ///< fix/upload-wait: bound to a replaced image's memory (AdoptScope)

private:
    bool TryAdopt(const vk::ImageCreateInfo& image_ci);
};

struct Image {
    explicit Image(const Vulkan::Instance& instance, Vulkan::Runtime& runtime,
                   Common::SlotVector<ImageView>& slot_image_views, const ImageInfo& info);
    ~Image();

    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;

    Image(Image&&) = default;
    Image& operator=(Image&&) = default;

    bool Overlaps(VAddr overlap_cpu_addr, size_t overlap_size) const noexcept {
        const VAddr overlap_end = overlap_cpu_addr + overlap_size;
        const auto image_addr = info.guest_address;
        const auto image_end = info.guest_address + info.guest_size;
        return image_addr < overlap_end && overlap_cpu_addr < image_end;
    }

    vk::Image GetImage() const {
        return backing->image.image;
    }

    vk::DeviceSize GetHostImageSize() const {
        return backing->image.size_bytes;
    }

    /// fix/mip-evict: the current backing leaves out the top mip levels (TextureCache::ShrinkImage).
    bool IsLow() const {
        return backing && backing->base_level != 0;
    }

    bool IsTracked() {
        return track_addr != 0 && track_addr_end != 0;
    }

    bool SafeToDownload() const {
        return True(flags & ImageFlagBits::GpuModified) && False(flags & (ImageFlagBits::Dirty));
    }

    void AssociateDepth(ImageId depth_image_id, u64 depth_image_uid) {
        depth_id = depth_image_id;
        depth_uid = depth_image_uid;
    }

    void DisassociateDepth() {
        depth_id = {};
        depth_uid = {};
    }

    ImageView& FindView(const ImageViewInfo& view_info, bool ensure_guest_samples = true);

    using Barriers = boost::container::small_vector<vk::ImageMemoryBarrier2, 32>;
    void GetBarriers(Barriers& out_barriers, vk::ImageLayout dst_layout, vk::AccessFlags2 dst_mask,
                     vk::PipelineStageFlags2 dst_stage,
                     std::optional<SubresourceRange> subres_range = {});

public:
    struct BackingImage;
    // bbport: fields every binding of the image reads, together ahead of the large ImageInfo
    // (they were spread over several cache lines: one miss each per texture per draw).
    ImageFlagBits flags = ImageFlagBits::Dirty;
    struct {
        u32 is_bound : 1;
        u32 is_target : 1;
        u32 needs_rebind : 1;
        u32 force_general : 1;
    } binding{};
    struct {
        u32 texture : 1;
        u32 storage : 1;
        u32 render_target : 1;
        u32 depth_target : 1;
        u32 vo_surface : 1;
    } usage{};
    bool scene_proxy = false; ///< bbport: SceneTargets holds a reduced-size proxy of it
    /// bbport: remade by format (TextureCache::ResolveDepthOverlap): its Vulkan image is recycled
    /// when it is deleted.
    bool recycle_on_delete = false;
    /// bbport: antikmewzik's key and Xbox prompts (bbport_keyicons): 1 the icon atlas, 2 a HUD button texture (hash in
    /// bb_key_hash), the kind of prompt drawn moved or zoomed (BbKeyIcons::PromptKind), 0 for every other image.
    u8 bb_key = 0;
    u8 bb_prompt = 0;
    u64 bb_key_hash = 0;
    /// bbport: when (steady clock ns) this key texture began showing the game's own picture while its keys or Xbox
    /// buttons are painted (0: it shows what it should). The rasterizer leaves such prompts out for that short while.
    s64 bb_key_pending_ns = 0;
    VAddr track_addr = 0;
    VAddr track_addr_end = 0;
    VAddr guest_begin = 0; ///< info.guest_address
    VAddr guest_end = 0;   ///< info.guest_address + info.guest_size
    BackingImage* backing{};
    /// bbport: gc tick of the last LRU touch; skips the LRU list (a cache miss) when current.
    mutable u64 lru_touched_tick = ~0ULL;
    mutable u64 touched_clock_us = 0; ///< fix/upload-wait: the collector's clock at the last touch
    u64 tick_accessed_last{};
    ImageId depth_id{};
    u64 depth_uid{};
    u64 image_uid{};

    ImageInfo info;
    Vulkan::Runtime* runtime;
    Common::SlotVector<ImageView>* slot_image_views;
    vk::ImageAspectFlags aspect_mask = vk::ImageAspectFlagBits::eColor;
    vk::SampleCountFlags supported_samples = vk::SampleCountFlagBits::e1;

    vk::ImageUsageFlags usage_flags;
    vk::FormatFeatureFlags2 format_features;
    struct State {
        vk::PipelineStageFlags2 pl_stage = vk::PipelineStageFlagBits2::eAllCommands;
        vk::AccessFlags2 access_mask = vk::AccessFlagBits2::eNone;
        vk::ImageLayout layout = vk::ImageLayout::eUndefined;
    };
    struct BackingImage {
        UniqueImage image;
        State state;
        std::vector<State> subresource_states;
        boost::container::small_vector<ImageViewInfo, 4> image_view_infos;
        boost::container::small_vector<ImageViewId, 4> image_view_ids;
        u32 last_view = 0; ///< bbport: index of the view FindView returned last
        u32 num_samples;
        /// fix/mip-evict: mip levels of the image this backing leaves out (0: all of them). A low
        /// backing holds levels base_level.. of the image as its levels 0..; views are mapped.
        u32 base_level = 0;
    };
    std::deque<BackingImage> backing_images;
    boost::container::static_vector<u64, 16> mip_hashes{};
    u32 guest_uploads = 0; ///< fix/upload-wait diagnosis: RefreshImage uploads from guest memory
    /// fix/similar-uploads diagnosis (BB_UPLOAD_TOP): what made the image dirty last (0 made,
    /// 1 CPU write fault, 2 maybe (page touched), 3 GPU write as memory) and, for 3, the exe offset
    /// of InvalidateMemoryFromGPU's caller.
    u8 dirty_site = 0;
    u32 dirty_caller = 0;
    /// fix/similar-uploads: made again after the collector evicted it (TextureCache::NoteRecreated
    /// found its key; the Big upload line).
    bool came_back = false;
    bool evicted = false; ///< fix/cut-thrash: freed by EvictImage (TextureCache::DeleteImage)
    /// fix/mip-evict: backings retired by shrinks and restores (kept as empty entries, so a memo
    /// holding a backing pointer never matches a newer backing); the collector's clock at the last
    /// shrink and the bytes the full backing had then.
    u16 retired_backings = 0;
    u64 shrunk_us = 0;
    bool comeback_counted = false; ///< bound again within 10 s of the last shrink: counted once
    /// fix/mip-evict diagnosis (BB_TEX_TRACE): the trace's last touch of this image (ms) and the
    /// properties it wrote last.
    mutable u32 traced_touch_ms = 0;
    mutable u8 traced_bits = 0xff;
    u64 full_bytes = 0;
    u64 lru_id{};
    u64 hash{};
    /// bbport: pages of a GPU-written image the CPU faulted on since its last refresh, with
    /// hashes of their contents from before the write (TextureCache::InvalidateMemory).
    /// RefreshImage compares these pages instead of hashing every mip level; whole_check_needed
    /// when a write came another way or too many pages were written.
    boost::container::small_vector<std::pair<VAddr, u64>, 4> cpu_write_pages;
    bool whole_check_needed = false;
    /// feature/low-vram (BB_VRAM_PRIORITY): the memory priority given to this image's dedicated
    /// allocations (0.5: the driver's default, never changed), TextureCache::UpdateMemoryPriorities.
    float vram_priority = 0.5f;
    /// bbport: noted pages whose write watch this image dropped on its own (the rest of the image
    /// stays watched, so writes to other pages fault and are noted too). TextureCache::
    /// RestoreWatchHoles adds the watches back before the tracked range changes.
    boost::container::small_vector<VAddr, 8> watch_holes;

private:
    static Common::IncrementalIdProvider<u64> global_image_uid;
};

} // namespace VideoCore
