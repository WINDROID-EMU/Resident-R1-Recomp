// Vulkan 1.3 resource management: VMA allocator (volk / VK_NO_PROTOTYPES),
// ring staging buffer, PICA200 Morton 8x8 swizzle & format conversions,
// GPU surface/texture caches with LRU & invalidation, synchronization2 barriers,
// GPU readback to guest memory, and rotated 3DS framebuffer display extraction.
#pragma once

#include <volk.h>

#ifndef VMA_STATIC_VULKAN_FUNCTIONS
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#endif
#ifndef VMA_DYNAMIC_VULKAN_FUNCTIONS
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#endif

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wtype-limits"
#endif
#include "vma/vk_mem_alloc.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "vk_context.h"

namespace vk_native {

// PICA200 color render target formats (registers 0x117).
enum class PicaColorFormat : uint32_t {
    RGBA8 = 0,
    RGB8 = 1,
    RGB5A1 = 2,
    RGB565 = 3,
    RGBA4 = 4,
};

// PICA200 depth/stencil render target formats (register 0x116).
enum class PicaDepthFormat : uint32_t {
    D16 = 0,
    D24 = 2,
    D24S8 = 3,
};

// PICA200 texture formats (0..13).
enum class PicaTextureFormat : uint32_t {
    RGBA8 = 0,
    RGB8 = 1,
    RGB5A1 = 2,
    RGB565 = 3,
    RGBA4 = 4,
    IA8 = 5,
    HILO8 = 6,
    I8 = 7,
    A8 = 8,
    IA4 = 9,
    I4 = 10,
    A4 = 11,
    ETC1 = 12,
    ETC1A4 = 13,
};

// Callback for translating a 3DS physical address to a host pointer.
using GuestPtrFn = uint8_t *(*)(uint32_t paddr, void *user_data);

// ---- Morton 8x8 swizzle & PICA200 format helpers ----

uint32_t morton8(uint32_t x, uint32_t y) noexcept;
uint32_t tiled_offset(uint32_t x, uint32_t y, uint32_t width, uint32_t bpp) noexcept;

uint32_t color_format_bytes(uint32_t fmt) noexcept;
uint32_t depth_format_bytes(uint32_t depth_fmt) noexcept;
uint32_t texture_level_bytes(uint32_t w, uint32_t h, uint32_t fmt) noexcept;

VkFormat pica_color_to_vk_format(uint32_t fmt) noexcept;
VkFormat pica_depth_to_vk_format(uint32_t depth_fmt, bool d24_s8_supported = true) noexcept;
VkFormat pica_texture_to_vk_format(uint32_t fmt, bool etc2_supported) noexcept;

// Decodes a PICA200 Morton-tiled texture (formats 0..13) into packed RGBA8 (R | G<<8 | B<<16 | A<<24).
void decode_pica_texture_to_rgba8(const uint8_t *src, uint32_t w, uint32_t h, uint32_t fmt, uint32_t *out_rgba);

// Decodes a PICA200 Morton-tiled color render target (formats 0..4) into packed RGBA8.
void decode_pica_color_to_rgba8(const uint8_t *src, uint32_t w, uint32_t h, uint32_t fmt, uint32_t *out_rgba);

// Encodes packed RGBA8 pixels into a PICA200 Morton-tiled color render target (formats 0..4).
void encode_rgba8_to_pica_color(const uint32_t *rgba, uint32_t w, uint32_t h, uint32_t fmt, uint8_t *dst);

// Converts a rotated 3DS guest framebuffer (column-major: `lines` columns of 240 pixels, bottom-to-top)
// into upright `lines x 240` packed RGBA8.
// `fb_fmt` follows GSP/display format: 0=RGBA8, 1=RGB8, 2=RGB565, 3=RGB5A1, 4=RGBA4.
void convert_fb_to_upright_rgba8(const uint8_t *src,
                                 uint32_t stride,
                                 uint32_t lines,
                                 uint32_t fb_fmt,
                                 uint32_t *out_rgba,
                                 uint32_t &out_w,
                                 uint32_t &out_h);

// ---- Persistent mapped ring buffer & staging uploader ----

class RingBuffer {
public:
    RingBuffer() = default;
    ~RingBuffer();

    RingBuffer(const RingBuffer &) = delete;
    RingBuffer &operator=(const RingBuffer &) = delete;

    bool init(VmaAllocator allocator, VkDevice device, VkDeviceSize capacity, VkBufferUsageFlags usage);
    void shutdown();

    void reset() noexcept { offset_ = 0; }

    // Allocates `size` bytes aligned to `alignment` from the ring.
    // Returns false if `size > capacity_` or insufficient contiguous space remains before wrap.
    bool allocate(VkDeviceSize size, VkDeviceSize alignment, VkDeviceSize &out_offset, void *&out_mapped);
    void flush(VkDeviceSize offset, VkDeviceSize size) const;

    VkBuffer buffer() const noexcept { return buffer_; }
    VkDeviceSize capacity() const noexcept { return capacity_; }
    VkDeviceSize used() const noexcept { return offset_; }
    bool is_valid() const noexcept { return buffer_ != VK_NULL_HANDLE; }

private:
    VmaAllocator allocator_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VmaAllocation allocation_ = VK_NULL_HANDLE;
    uint8_t *mapped_ = nullptr;
    VkDeviceSize capacity_ = 0;
    VkDeviceSize offset_ = 0;
};

class StagingBuffer {
public:
    StagingBuffer() = default;
    ~StagingBuffer();

    StagingBuffer(const StagingBuffer &) = delete;
    StagingBuffer &operator=(const StagingBuffer &) = delete;

    bool init(VmaAllocator allocator, VkDevice device, VkDeviceSize ring_capacity = 16u * 1024u * 1024u);
    void shutdown();

    // Resets the ring offset and frees any oversized transient staging buffers from prior frames.
    void begin_frame();

    // Uploads `data` of `size` bytes with `alignment` into a host-visible transfer/vertex/uniform buffer.
    bool upload(const void *data,
                VkDeviceSize size,
                VkDeviceSize alignment,
                VkBuffer &out_buffer,
                VkDeviceSize &out_offset);

    VkBuffer ring_buffer() const noexcept { return ring_.buffer(); }

private:
    struct TransientAlloc {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
    };

    VmaAllocator allocator_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    RingBuffer ring_;
    std::vector<TransientAlloc> transient_;
};

// ---- GPU Surface & Texture Cache Entries ----

struct VkSurfaceEntry {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkFormat vk_format = VK_FORMAT_UNDEFINED;
    uint32_t guest_w = 0;
    uint32_t guest_h = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t scale = 1;
    uint32_t paddr = 0;
    uint32_t format = 0;
    bool is_depth = false;
    bool gpu_dirty = false;
    bool guest_dirty = false;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    uint64_t last_used_frame = 0;
};

struct VkDisplayEntry {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    uint32_t w = 0;
    uint32_t h = 0;
    uint32_t src_paddr = 0;
    uint32_t src_w = 0;
    uint32_t src_h = 0;
    uint32_t src_fmt = 0;
    uint32_t scale = 1;
    uint64_t version = 0;
    std::vector<uint32_t> cached_rgba;
    bool rgba_valid = false;
};

struct VkTextureEntry {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkFormat vk_format = VK_FORMAT_UNDEFINED;
    uint32_t paddr = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t format = 0;
    uint64_t hash = 0;
    size_t gpu_bytes = 0;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    uint64_t last_used_frame = 0;
    bool valid = true;
};

struct ResourceConfig {
    VkDeviceSize staging_ring_bytes = 16u * 1024u * 1024u;
    size_t max_texture_cache_bytes = 256u * 1024u * 1024u;
    GuestPtrFn guest_ptr_fn = nullptr;
    void *guest_ptr_user = nullptr;
    LogCallback log_cb = nullptr;
};

class VulkanResources {
public:
    VulkanResources() = default;
    ~VulkanResources();

    VulkanResources(const VulkanResources &) = delete;
    VulkanResources &operator=(const VulkanResources &) = delete;

    bool init(const VulkanContext *ctx, const ResourceConfig &config = {});
    void shutdown();

    void begin_frame();

    void set_guest_ptr_callback(GuestPtrFn fn, void *user_data) noexcept;

    bool is_valid() const noexcept { return allocator_ != VK_NULL_HANDLE; }
    VmaAllocator allocator() const noexcept { return allocator_; }
    StagingBuffer &staging() noexcept { return staging_; }

    // Records a Vulkan 1.3 synchronization2 image memory barrier.
    static void transition_image(VkCommandBuffer cmd,
                                 VkImage image,
                                 VkImageAspectFlags aspect,
                                 VkImageLayout old_layout,
                                 VkImageLayout new_layout,
                                 VkPipelineStageFlags2 src_stage,
                                 VkAccessFlags2 src_access,
                                 VkPipelineStageFlags2 dst_stage,
                                 VkAccessFlags2 dst_access);

    // Acquires (or creates/uploads) a color render target at `paddr` (`guest_w` x `guest_h`, PicaColorFormat `fmt`)
    // scaled by `scale` on the GPU.
    VkSurfaceEntry *acquire_render_target(VkCommandBuffer cmd,
                                          uint32_t paddr,
                                          uint32_t guest_w,
                                          uint32_t guest_h,
                                          uint32_t fmt,
                                          uint32_t scale = 1);

    // Acquires (or creates) a depth/stencil render target at `paddr` (`guest_w` x `guest_h`, PicaDepthFormat `depth_fmt`)
    // scaled by `scale` on the GPU.
    VkSurfaceEntry *acquire_depth_target(VkCommandBuffer cmd,
                                         uint32_t paddr,
                                         uint32_t guest_w,
                                         uint32_t guest_h,
                                         uint32_t depth_fmt,
                                         uint32_t scale = 1);

    // Returns true if `surfaces_` holds a non-guest_dirty color surface at `paddr` with `guest_w == w && guest_h == h`.
    bool has_surface_for(uint32_t paddr, uint32_t w, uint32_t h) const noexcept;

    // GPU-side display transfer: blits an active GPU color surface at `in_paddr` into `display_images_[out_paddr]`.
    bool gpu_display_transfer(VkCommandBuffer cmd,
                              uint32_t in_paddr,
                              uint32_t out_paddr,
                              uint32_t in_w,
                              uint32_t in_h,
                              uint32_t out_w,
                              uint32_t out_h,
                              bool flip_y);

    // Returns true if `display_images_` has an entry for `fb_paddr` (optionally matching `lines`).
    bool has_display_surface(uint32_t fb_paddr, uint32_t lines) const noexcept;

    // Returns cached (or lazily read-back & rotated) upright RGBA8 pixels for a GPU display transfer target.
    bool get_display_rgba_fast(uint32_t fb_paddr,
                               uint32_t lines,
                               std::vector<uint32_t> &out_rgba,
                               int &out_w,
                               int &out_h,
                               uint64_t &out_version);

    // Acquires (or creates/uploads) a texture at `paddr` (`w` x `h`, PicaTextureFormat `fmt`) keyed by `hash`.
    VkTextureEntry *acquire_texture(VkCommandBuffer cmd,
                                    uint32_t paddr,
                                    uint32_t w,
                                    uint32_t h,
                                    uint32_t fmt,
                                    uint64_t hash);

    // Marks any cached textures or surfaces overlapping [paddr, paddr + size) as dirty/invalid.
    void invalidate_range(uint32_t paddr, uint32_t size);

    // Reads back a GPU image (assumed RGBA8-compatible) into `out_rgba` using synchronization2 + fence.
    bool readback_rgba(VkImage image,
                       uint32_t w,
                       uint32_t h,
                       VkImageLayout current_layout,
                       std::vector<uint32_t> &out_rgba);

    // Reads back a dirty GPU color render target at `paddr` and Morton-encodes it into guest memory.
    bool readback_to_guest(uint32_t paddr, uint32_t w, uint32_t h, uint32_t fmt);

    // Converts a rotated 3DS framebuffer (240x400 or 240x320) to upright RGBA8 (`400x240` or `320x240`),
    // checking the GPU surface cache first before falling back to guest memory.
    bool display_image_from_fb(uint32_t fb_paddr,
                               uint32_t stride,
                               uint32_t lines,
                               uint32_t fb_fmt,
                               std::vector<uint32_t> &out_rgba,
                               int &out_w,
                               int &out_h);

private:
    uint8_t *guest_ptr(uint32_t paddr) const noexcept;
    bool create_image_and_view(uint32_t w,
                               uint32_t h,
                               VkFormat format,
                               VkImageUsageFlags usage,
                               VkImageAspectFlags aspect,
                               VkImage &out_image,
                               VkImageView &out_view,
                               VmaAllocation &out_alloc);
    void destroy_surface(VkSurfaceEntry &entry);
    void destroy_texture(VkTextureEntry &entry);
    void destroy_display_entry(VkDisplayEntry &entry);
    void evict_textures_if_needed();
    bool check_d24_s8_support() const;

    const VulkanContext *ctx_ = nullptr;
    VmaAllocator allocator_ = VK_NULL_HANDLE;
    StagingBuffer staging_;

    VkCommandPool transfer_pool_ = VK_NULL_HANDLE;
    VkCommandBuffer readback_cmd_ = VK_NULL_HANDLE;
    VkFence readback_fence_ = VK_NULL_HANDLE;
    VkBuffer readback_buf_ = VK_NULL_HANDLE;
    VmaAllocation readback_alloc_ = VK_NULL_HANDLE;
    void *readback_mapped_ = nullptr;
    VkDeviceSize readback_buf_size_ = 0;

    GuestPtrFn guest_ptr_fn_ = nullptr;
    void *guest_ptr_user_ = nullptr;
    LogCallback log_cb_ = nullptr;

    size_t max_texture_cache_bytes_ = 256u * 1024u * 1024u;
    size_t texture_cache_bytes_ = 0;
    uint64_t frame_counter_ = 0;
    bool d24_s8_supported_ = true;

    std::unordered_map<uint64_t, VkSurfaceEntry> surfaces_;
    std::unordered_map<uint64_t, VkTextureEntry> textures_;
    std::unordered_map<uint32_t, VkDisplayEntry> display_images_;
};

}  // namespace vk_native
