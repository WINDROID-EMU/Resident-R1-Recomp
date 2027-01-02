#ifdef VK_NATIVE_VMA_IMPLEMENTATION
#define VMA_IMPLEMENTATION
#endif
#include "vk_resources.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

namespace vk_native {

namespace {

void default_log(const char *level, const char *msg) {
    std::fprintf(stderr, "[vk_resources][%s] %s\n", level ? level : "INFO", msg ? msg : "");
}

void emit_log(LogCallback cb, const char *level, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    (cb ? cb : default_log)(level, buf);
}

inline uint32_t pack_rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a) noexcept {
    return (r & 0xFFu) | ((g & 0xFFu) << 8) | ((b & 0xFFu) << 16) | ((a & 0xFFu) << 24);
}

inline uint32_t expand4(uint32_t v) noexcept { return (v << 4) | v; }
inline uint32_t expand5(uint32_t v) noexcept { return (v << 3) | (v >> 2); }
inline uint32_t expand6(uint32_t v) noexcept { return (v << 2) | (v >> 4); }

inline int32_t sign_extend3(uint32_t v) noexcept {
    const uint32_t masked = v & 7u;
    return (masked & 4u) ? static_cast<int32_t>(masked | ~7u) : static_cast<int32_t>(masked);
}

inline VkDeviceSize align_up(VkDeviceSize value, VkDeviceSize alignment) noexcept {
    if (alignment <= 1) return value;
    return (value + alignment - 1) & ~(alignment - 1);
}

inline uint64_t surface_key(uint32_t paddr, uint32_t w, uint32_t h, uint32_t fmt, bool is_depth) noexcept {
    return (static_cast<uint64_t>(paddr) << 32) ^
           (static_cast<uint64_t>(w & 0xFFFu) << 20) ^
           (static_cast<uint64_t>(h & 0xFFFu) << 8) ^
           (static_cast<uint64_t>(fmt & 0xFu) << 1) ^
           (is_depth ? 1ull : 0ull);
}

inline uint64_t texture_key(uint32_t paddr, uint32_t w, uint32_t h, uint32_t fmt) noexcept {
    return (static_cast<uint64_t>(paddr) << 32) ^
           (static_cast<uint64_t>(w & 0xFFFu) << 20) ^
           (static_cast<uint64_t>(h & 0xFFFu) << 8) ^
           static_cast<uint64_t>(fmt & 0xFu);
}

inline VkImageAspectFlags depth_aspect_for_vk_format(VkFormat fmt) noexcept {
    switch (fmt) {
        case VK_FORMAT_D24_UNORM_S8_UINT:
        case VK_FORMAT_D32_SFLOAT_S8_UINT:
            return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        default:
            return VK_IMAGE_ASPECT_DEPTH_BIT;
    }
}

uint32_t decode_color_pixel(uint32_t fmt, const uint8_t *p) noexcept {
    switch (fmt & 7u) {
        case 0:  // RGBA8 (guest memory order: A, B, G, R)
            return pack_rgba(p[3], p[2], p[1], p[0]);
        case 1:  // RGB8 (guest memory order: B, G, R)
            return pack_rgba(p[2], p[1], p[0], 255u);
        case 2: {  // RGB5A1
            const uint32_t v = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
            return pack_rgba(expand5(v >> 11), expand5((v >> 6) & 31u), expand5((v >> 1) & 31u), (v & 1u) * 255u);
        }
        case 3: {  // RGB565
            const uint32_t v = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
            return pack_rgba(expand5(v >> 11), expand6((v >> 5) & 63u), expand5(v & 31u), 255u);
        }
        case 4: {  // RGBA4
            const uint32_t v = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
            return pack_rgba(expand4(v >> 12), expand4((v >> 8) & 15u), expand4((v >> 4) & 15u), expand4(v & 15u));
        }
        default:
            return 0;
    }
}

void encode_color_pixel(uint32_t fmt, uint32_t c, uint8_t *p) noexcept {
    const uint32_t r = c & 255u;
    const uint32_t g = (c >> 8) & 255u;
    const uint32_t b = (c >> 16) & 255u;
    const uint32_t a = c >> 24;
    switch (fmt & 7u) {
        case 0:  // RGBA8
            p[0] = static_cast<uint8_t>(a);
            p[1] = static_cast<uint8_t>(b);
            p[2] = static_cast<uint8_t>(g);
            p[3] = static_cast<uint8_t>(r);
            break;
        case 1:  // RGB8
            p[0] = static_cast<uint8_t>(b);
            p[1] = static_cast<uint8_t>(g);
            p[2] = static_cast<uint8_t>(r);
            break;
        case 2: {  // RGB5A1
            const uint32_t v = ((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | (a >> 7);
            p[0] = static_cast<uint8_t>(v);
            p[1] = static_cast<uint8_t>(v >> 8);
            break;
        }
        case 3: {  // RGB565
            const uint32_t v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
            p[0] = static_cast<uint8_t>(v);
            p[1] = static_cast<uint8_t>(v >> 8);
            break;
        }
        case 4: {  // RGBA4
            const uint32_t v = ((r >> 4) << 12) | ((g >> 4) << 8) | ((b >> 4) << 4) | (a >> 4);
            p[0] = static_cast<uint8_t>(v);
            p[1] = static_cast<uint8_t>(v >> 8);
            break;
        }
        default:
            break;
    }
}

uint32_t decode_texel(const uint8_t *tile, uint32_t x, uint32_t y, uint32_t fmt) noexcept {
    const uint32_t m = morton8(x, y);
    switch (fmt & 15u) {
        case 0: {  // RGBA8
            const uint8_t *p = tile + m * 4;
            return pack_rgba(p[3], p[2], p[1], p[0]);
        }
        case 1: {  // RGB8
            const uint8_t *p = tile + m * 3;
            return pack_rgba(p[2], p[1], p[0], 255u);
        }
        case 2: {  // RGB5A1
            const uint32_t v = static_cast<uint32_t>(tile[m * 2]) | (static_cast<uint32_t>(tile[m * 2 + 1]) << 8);
            return pack_rgba(expand5(v >> 11), expand5((v >> 6) & 31u), expand5((v >> 1) & 31u), (v & 1u) * 255u);
        }
        case 3: {  // RGB565
            const uint32_t v = static_cast<uint32_t>(tile[m * 2]) | (static_cast<uint32_t>(tile[m * 2 + 1]) << 8);
            return pack_rgba(expand5(v >> 11), expand6((v >> 5) & 63u), expand5(v & 31u), 255u);
        }
        case 4: {  // RGBA4
            const uint32_t v = static_cast<uint32_t>(tile[m * 2]) | (static_cast<uint32_t>(tile[m * 2 + 1]) << 8);
            return pack_rgba(expand4(v >> 12), expand4((v >> 8) & 15u), expand4((v >> 4) & 15u), expand4(v & 15u));
        }
        case 5: {  // IA8
            const uint8_t *p = tile + m * 2;
            return pack_rgba(p[1], p[1], p[1], p[0]);
        }
        case 6: {  // HILO8 (RG8)
            const uint8_t *p = tile + m * 2;
            return pack_rgba(p[1], p[0], 0u, 255u);
        }
        case 7: {  // I8
            const uint32_t i = tile[m];
            return pack_rgba(i, i, i, 255u);
        }
        case 8:  // A8
            return pack_rgba(0u, 0u, 0u, tile[m]);
        case 9: {  // IA4
            const uint32_t i = expand4(tile[m] >> 4);
            const uint32_t a = expand4(tile[m] & 15u);
            return pack_rgba(i, i, i, a);
        }
        case 10: {  // I4
            const uint32_t b = tile[m / 2];
            const uint32_t i = expand4((m & 1u) ? (b >> 4) : (b & 15u));
            return pack_rgba(i, i, i, 255u);
        }
        case 11: {  // A4
            const uint32_t b = tile[m / 2];
            return pack_rgba(0u, 0u, 0u, expand4((m & 1u) ? (b >> 4) : (b & 15u)));
        }
        default:
            return 0;
    }
}

void decode_etc1_block4x4(uint64_t blk, uint64_t alpha_blk, bool has_alpha, uint32_t *row0, int stride) noexcept {
    static constexpr int kMod[8][2] = {
        {2, 8}, {5, 17}, {9, 29}, {13, 42}, {18, 60}, {24, 80}, {33, 106}, {47, 183}
    };
    const bool flip = ((blk >> 32) & 1ull) != 0;
    const bool diff = ((blk >> 33) & 1ull) != 0;
    int br[2]{}, bg[2]{}, bb[2]{};
    if (diff) {
        const int r0 = static_cast<int>((blk >> 59) & 31ull);
        const int g0 = static_cast<int>((blk >> 51) & 31ull);
        const int b0 = static_cast<int>((blk >> 43) & 31ull);
        const int r1 = (r0 + sign_extend3(static_cast<uint32_t>(blk >> 56))) & 31;
        const int g1 = (g0 + sign_extend3(static_cast<uint32_t>(blk >> 48))) & 31;
        const int b1 = (b0 + sign_extend3(static_cast<uint32_t>(blk >> 40))) & 31;
        br[0] = static_cast<int>(expand5(static_cast<uint32_t>(r0)));
        bg[0] = static_cast<int>(expand5(static_cast<uint32_t>(g0)));
        bb[0] = static_cast<int>(expand5(static_cast<uint32_t>(b0)));
        br[1] = static_cast<int>(expand5(static_cast<uint32_t>(r1)));
        bg[1] = static_cast<int>(expand5(static_cast<uint32_t>(g1)));
        bb[1] = static_cast<int>(expand5(static_cast<uint32_t>(b1)));
    } else {
        br[0] = static_cast<int>(expand4(static_cast<uint32_t>((blk >> 60) & 15ull)));
        bg[0] = static_cast<int>(expand4(static_cast<uint32_t>((blk >> 52) & 15ull)));
        bb[0] = static_cast<int>(expand4(static_cast<uint32_t>((blk >> 44) & 15ull)));
        br[1] = static_cast<int>(expand4(static_cast<uint32_t>((blk >> 56) & 15ull)));
        bg[1] = static_cast<int>(expand4(static_cast<uint32_t>((blk >> 48) & 15ull)));
        bb[1] = static_cast<int>(expand4(static_cast<uint32_t>((blk >> 40) & 15ull)));
    }
    const int *m0 = kMod[(blk >> 37) & 7ull];
    const int *m1 = kMod[(blk >> 34) & 7ull];
    const uint32_t lo = static_cast<uint32_t>(blk);
    auto clamp8 = [](int v) noexcept -> uint32_t {
        return static_cast<uint32_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
    };
    for (uint32_t y = 0; y < 4; ++y) {
        uint32_t *dst = row0 + static_cast<int>(y) * stride;
        for (uint32_t x = 0; x < 4; ++x) {
            const uint32_t texel = 4u * x + y;
            const int sub = flip ? (y >= 2 ? 1 : 0) : (x >= 2 ? 1 : 0);
            const int *mt = sub ? m1 : m0;
            int d = mt[(lo >> texel) & 1u];
            if ((lo >> (16u + texel)) & 1u) d = -d;
            const uint32_t a = has_alpha ? expand4(static_cast<uint32_t>((alpha_blk >> (4u * texel)) & 15ull)) : 255u;
            dst[x] = pack_rgba(clamp8(br[sub] + d), clamp8(bg[sub] + d), clamp8(bb[sub] + d), a);
        }
    }
}

void fill_vma_vulkan_functions(VmaVulkanFunctions &funcs) noexcept {
    funcs = {};
    funcs.vkGetInstanceProcAddr = ::vkGetInstanceProcAddr;
    funcs.vkGetDeviceProcAddr = ::vkGetDeviceProcAddr;
    funcs.vkGetPhysicalDeviceProperties = ::vkGetPhysicalDeviceProperties;
    funcs.vkGetPhysicalDeviceMemoryProperties = ::vkGetPhysicalDeviceMemoryProperties;
    funcs.vkAllocateMemory = ::vkAllocateMemory;
    funcs.vkFreeMemory = ::vkFreeMemory;
    funcs.vkMapMemory = ::vkMapMemory;
    funcs.vkUnmapMemory = ::vkUnmapMemory;
    funcs.vkFlushMappedMemoryRanges = ::vkFlushMappedMemoryRanges;
    funcs.vkInvalidateMappedMemoryRanges = ::vkInvalidateMappedMemoryRanges;
    funcs.vkBindBufferMemory = ::vkBindBufferMemory;
    funcs.vkBindImageMemory = ::vkBindImageMemory;
    funcs.vkGetBufferMemoryRequirements = ::vkGetBufferMemoryRequirements;
    funcs.vkGetImageMemoryRequirements = ::vkGetImageMemoryRequirements;
    funcs.vkCreateBuffer = ::vkCreateBuffer;
    funcs.vkDestroyBuffer = ::vkDestroyBuffer;
    funcs.vkCreateImage = ::vkCreateImage;
    funcs.vkDestroyImage = ::vkDestroyImage;
    funcs.vkCmdCopyBuffer = ::vkCmdCopyBuffer;
    funcs.vkGetBufferMemoryRequirements2KHR = ::vkGetBufferMemoryRequirements2;
    funcs.vkGetImageMemoryRequirements2KHR = ::vkGetImageMemoryRequirements2;
    funcs.vkBindBufferMemory2KHR = ::vkBindBufferMemory2;
    funcs.vkBindImageMemory2KHR = ::vkBindImageMemory2;
    funcs.vkGetPhysicalDeviceMemoryProperties2KHR = ::vkGetPhysicalDeviceMemoryProperties2;
    funcs.vkGetDeviceBufferMemoryRequirements = ::vkGetDeviceBufferMemoryRequirements;
    funcs.vkGetDeviceImageMemoryRequirements = ::vkGetDeviceImageMemoryRequirements;
}

}  // namespace

// ---- Morton 8x8 swizzle & PICA200 format helpers ----

uint32_t morton8(uint32_t x, uint32_t y) noexcept {
    static constexpr uint8_t kX[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
    static constexpr uint8_t kY[8] = {0x00, 0x02, 0x08, 0x0A, 0x20, 0x22, 0x28, 0x2A};
    return static_cast<uint32_t>(kX[x & 7u]) + static_cast<uint32_t>(kY[y & 7u]);
}

uint32_t tiled_offset(uint32_t x, uint32_t y, uint32_t width, uint32_t bpp) noexcept {
    return ((y & ~7u) * width + (x & ~7u) * 8u + morton8(x, y)) * bpp;
}

uint32_t color_format_bytes(uint32_t fmt) noexcept {
    switch (fmt & 7u) {
        case 0: return 4;
        case 1: return 3;
        case 2:
        case 3:
        case 4: return 2;
        default: return 4;
    }
}

uint32_t depth_format_bytes(uint32_t depth_fmt) noexcept {
    switch (depth_fmt & 3u) {
        case 0: return 2;
        case 2: return 3;
        case 3: return 4;
        default: return 4;
    }
}

uint32_t texture_level_bytes(uint32_t w, uint32_t h, uint32_t fmt) noexcept {
    static constexpr uint32_t kFmtBits[16] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8, 0, 0};
    return (w * h * kFmtBits[fmt & 15u]) / 8u;
}

VkFormat pica_color_to_vk_format(uint32_t /*fmt*/) noexcept {
    return VK_FORMAT_R8G8B8A8_UNORM;
}

VkFormat pica_depth_to_vk_format(uint32_t depth_fmt, bool d24_s8_supported) noexcept {
    if ((depth_fmt & 3u) == 0u) return VK_FORMAT_D16_UNORM;
    return d24_s8_supported ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
}

VkFormat pica_texture_to_vk_format(uint32_t fmt, bool etc2_supported) noexcept {
    if (etc2_supported) {
        if ((fmt & 15u) == 12u) return VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
        if ((fmt & 15u) == 13u) return VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
    }
    return VK_FORMAT_R8G8B8A8_UNORM;
}

void decode_pica_texture_to_rgba8(const uint8_t *src, uint32_t w, uint32_t h, uint32_t fmt, uint32_t *out_rgba) {
    if (!src || !out_rgba || w < 8 || h < 8) return;
    const uint32_t f = fmt & 15u;
    const uint32_t tile_bytes = texture_level_bytes(8, 8, f);
    const uint32_t tw = w / 8u;
    const uint32_t th = h / 8u;

    if (f == 12u || f == 13u) {
        const bool has_alpha = (f == 13u);
        const uint32_t step = has_alpha ? 16u : 8u;
        for (uint32_t ty = 0; ty < th; ++ty) {
            for (uint32_t tx = 0; tx < tw; ++tx) {
                const uint8_t *tile = src + (ty * tw + tx) * tile_bytes;
                for (uint32_t sub = 0; sub < 4; ++sub) {
                    const uint8_t *sp = tile + sub * step;
                    uint64_t alpha_blk = 0;
                    if (has_alpha) {
                        std::memcpy(&alpha_blk, sp, 8);
                        sp += 8;
                    }
                    uint64_t blk = 0;
                    std::memcpy(&blk, sp, 8);
                    const uint32_t sx = (sub & 1u) * 4u;
                    const uint32_t sy = (sub >> 1) * 4u;
                    uint32_t *row0 = out_rgba + (h - 1u - (ty * 8u + sy)) * w + tx * 8u + sx;
                    decode_etc1_block4x4(blk, alpha_blk, has_alpha, row0, -static_cast<int>(w));
                }
            }
        }
        return;
    }

    for (uint32_t ty = 0; ty < th; ++ty) {
        for (uint32_t tx = 0; tx < tw; ++tx) {
            const uint8_t *tile = src + (ty * tw + tx) * tile_bytes;
            for (uint32_t y = 0; y < 8; ++y) {
                uint32_t *row = out_rgba + (h - 1u - (ty * 8u + y)) * w + tx * 8u;
                for (uint32_t x = 0; x < 8; ++x) {
                    row[x] = decode_texel(tile, x, y, f);
                }
            }
        }
    }
}

void decode_pica_color_to_rgba8(const uint8_t *src, uint32_t w, uint32_t h, uint32_t fmt, uint32_t *out_rgba) {
    if (!src || !out_rgba || w == 0 || h == 0) return;
    const uint32_t bpp = color_format_bytes(fmt);
    for (uint32_t y = 0; y < h; ++y) {
        uint32_t *dst_row = out_rgba + static_cast<size_t>(y) * w;
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t off = tiled_offset(x, y, w, bpp);
            dst_row[x] = decode_color_pixel(fmt, src + off);
        }
    }
}

void encode_rgba8_to_pica_color(const uint32_t *rgba, uint32_t w, uint32_t h, uint32_t fmt, uint8_t *dst) {
    if (!rgba || !dst || w == 0 || h == 0) return;
    const uint32_t bpp = color_format_bytes(fmt);
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t *src_row = rgba + static_cast<size_t>(y) * w;
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t off = tiled_offset(x, y, w, bpp);
            encode_color_pixel(fmt, src_row[x], dst + off);
        }
    }
}

void convert_fb_to_upright_rgba8(const uint8_t *src,
                                 uint32_t stride,
                                 uint32_t lines,
                                 uint32_t fb_fmt,
                                 uint32_t *out_rgba,
                                 uint32_t &out_w,
                                 uint32_t &out_h) {
    constexpr uint32_t kFbHeight = 240u;
    out_w = lines;
    out_h = kFbHeight;
    if (!out_rgba || lines == 0) return;
    if (!src) {
        std::memset(out_rgba, 0, static_cast<size_t>(lines) * kFbHeight * sizeof(uint32_t));
        return;
    }

    const uint32_t fmt = fb_fmt & 7u;
    const uint32_t bpp = (fmt == 0u) ? 4u : (fmt == 1u ? 3u : 2u);
    const uint32_t col_stride = stride ? stride : (kFbHeight * bpp);

    for (uint32_t x = 0; x < lines; ++x) {
        const uint8_t *col = src + static_cast<size_t>(x) * col_stride;
        for (uint32_t y = 0; y < kFbHeight; ++y) {
            const uint8_t *p = col + static_cast<size_t>(kFbHeight - 1u - y) * bpp;
            uint32_t r = 0, g = 0, b = 0;
            switch (fmt) {
                case 0:  // RGBA8 (A, B, G, R)
                    r = p[3];
                    g = p[2];
                    b = p[1];
                    break;
                case 1:  // RGB8 (B, G, R)
                    r = p[2];
                    g = p[1];
                    b = p[0];
                    break;
                case 2: {  // RGB565
                    const uint32_t v = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
                    r = expand5((v >> 11) & 31u);
                    g = expand6((v >> 5) & 63u);
                    b = expand5(v & 31u);
                    break;
                }
                case 3: {  // RGB5A1
                    const uint32_t v = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
                    r = expand5((v >> 11) & 31u);
                    g = expand5((v >> 6) & 31u);
                    b = expand5((v >> 1) & 31u);
                    break;
                }
                default: {  // RGBA4
                    const uint32_t v = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
                    r = expand4((v >> 12) & 15u);
                    g = expand4((v >> 8) & 15u);
                    b = expand4((v >> 4) & 15u);
                    break;
                }
            }
            out_rgba[static_cast<size_t>(y) * lines + x] = pack_rgba(r, g, b, 255u);
        }
    }
}

// ---- RingBuffer ----

RingBuffer::~RingBuffer() {
    shutdown();
}

bool RingBuffer::init(VmaAllocator allocator, VkDevice device, VkDeviceSize capacity, VkBufferUsageFlags usage) {
    shutdown();
    if (!allocator || device == VK_NULL_HANDLE || capacity == 0) return false;

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = capacity;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;

    VmaAllocationInfo alloc_info{};
    if (vmaCreateBuffer(allocator, &bci, &aci, &buffer_, &allocation_, &alloc_info) != VK_SUCCESS) {
        return false;
    }

    allocator_ = allocator;
    device_ = device;
    mapped_ = static_cast<uint8_t *>(alloc_info.pMappedData);
    capacity_ = capacity;
    offset_ = 0;
    return mapped_ != nullptr;
}

void RingBuffer::shutdown() {
    if (allocator_ != VK_NULL_HANDLE && buffer_ != VK_NULL_HANDLE) {
        vmaDestroyBuffer(allocator_, buffer_, allocation_);
    }
    allocator_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    buffer_ = VK_NULL_HANDLE;
    allocation_ = VK_NULL_HANDLE;
    mapped_ = nullptr;
    capacity_ = 0;
    offset_ = 0;
}

bool RingBuffer::allocate(VkDeviceSize size, VkDeviceSize alignment, VkDeviceSize &out_offset, void *&out_mapped) {
    if (!is_valid() || size == 0 || size > capacity_) return false;
    const VkDeviceSize aligned = align_up(offset_, alignment);
    if (aligned + size > capacity_) {
        // Do not wrap while the current frame/command buffer may still reference earlier allocations;
        // StagingBuffer::upload will fall back to a transient buffer freed after submit.
        return false;
    }
    out_offset = aligned;
    out_mapped = mapped_ + aligned;
    offset_ = aligned + size;
    return true;
}

void RingBuffer::flush(VkDeviceSize offset, VkDeviceSize size) const {
    if (allocator_ != VK_NULL_HANDLE && allocation_ != VK_NULL_HANDLE && size > 0) {
        vmaFlushAllocation(allocator_, allocation_, offset, size);
    }
}

// ---- StagingBuffer ----

StagingBuffer::~StagingBuffer() {
    shutdown();
}

bool StagingBuffer::init(VmaAllocator allocator, VkDevice device, VkDeviceSize ring_capacity) {
    shutdown();
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                     VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                     VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                     VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (!ring_.init(allocator, device, ring_capacity, usage)) {
        return false;
    }
    allocator_ = allocator;
    device_ = device;
    return true;
}

void StagingBuffer::shutdown() {
    for (const auto &t : transient_) {
        if (allocator_ != VK_NULL_HANDLE && t.buffer != VK_NULL_HANDLE) {
            vmaDestroyBuffer(allocator_, t.buffer, t.allocation);
        }
    }
    transient_.clear();
    ring_.shutdown();
    allocator_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
}

void StagingBuffer::begin_frame() {
    for (const auto &t : transient_) {
        if (allocator_ != VK_NULL_HANDLE && t.buffer != VK_NULL_HANDLE) {
            vmaDestroyBuffer(allocator_, t.buffer, t.allocation);
        }
    }
    transient_.clear();
    ring_.reset();
}

bool StagingBuffer::upload(const void *data,
                           VkDeviceSize size,
                           VkDeviceSize alignment,
                           VkBuffer &out_buffer,
                           VkDeviceSize &out_offset) {
    if (!data || size == 0 || allocator_ == VK_NULL_HANDLE) return false;

    void *mapped = nullptr;
    VkDeviceSize off = 0;
    if (ring_.allocate(size, alignment, off, mapped)) {
        std::memcpy(mapped, data, static_cast<size_t>(size));
        ring_.flush(off, size);
        out_buffer = ring_.buffer();
        out_offset = off;
        return true;
    }

    // Fallback for oversized uploads exceeding the ring buffer capacity.
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = size;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;

    TransientAlloc ta{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(allocator_, &bci, &aci, &ta.buffer, &ta.allocation, &info) != VK_SUCCESS) {
        return false;
    }
    std::memcpy(info.pMappedData, data, static_cast<size_t>(size));
    vmaFlushAllocation(allocator_, ta.allocation, 0, size);
    transient_.push_back(ta);
    out_buffer = ta.buffer;
    out_offset = 0;
    return true;
}

// ---- VulkanResources ----

VulkanResources::~VulkanResources() {
    shutdown();
}

bool VulkanResources::init(const VulkanContext *ctx, const ResourceConfig &config) {
    shutdown();
    if (!ctx || !ctx->is_valid()) return false;

    ctx_ = ctx;
    guest_ptr_fn_ = config.guest_ptr_fn;
    guest_ptr_user_ = config.guest_ptr_user;
    log_cb_ = config.log_cb;
    max_texture_cache_bytes_ = config.max_texture_cache_bytes;
    texture_cache_bytes_ = 0;
    frame_counter_ = 0;

    VmaVulkanFunctions vk_funcs{};
    fill_vma_vulkan_functions(vk_funcs);

    VmaAllocatorCreateInfo aci{};
    aci.flags = 0;
    aci.physicalDevice = ctx_->physical_device();
    aci.device = ctx_->device();
    aci.instance = ctx_->instance();
    aci.vulkanApiVersion = VK_API_VERSION_1_3;
    aci.pVulkanFunctions = &vk_funcs;

    if (vmaCreateAllocator(&aci, &allocator_) != VK_SUCCESS) {
        emit_log(log_cb_, "ERROR", "vmaCreateAllocator failed");
        shutdown();
        return false;
    }

    if (!staging_.init(allocator_, ctx_->device(), config.staging_ring_bytes)) {
        emit_log(log_cb_, "ERROR", "StagingBuffer::init failed");
        shutdown();
        return false;
    }

    VkCommandPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT | VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pci.queueFamilyIndex = ctx_->graphics_queue_family();
    if (vkCreateCommandPool(ctx_->device(), &pci, nullptr, &transfer_pool_) != VK_SUCCESS) {
        emit_log(log_cb_, "ERROR", "vkCreateCommandPool failed");
        shutdown();
        return false;
    }

    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(ctx_->device(), &fci, nullptr, &readback_fence_) != VK_SUCCESS) {
        emit_log(log_cb_, "ERROR", "vkCreateFence failed");
        shutdown();
        return false;
    }

    d24_s8_supported_ = check_d24_s8_support();
    return true;
}

void VulkanResources::shutdown() {
    if (ctx_ && ctx_->is_valid()) {
        const VkDevice dev = ctx_->device();
        for (auto &kv : surfaces_) destroy_surface(kv.second);
        for (auto &kv : textures_) destroy_texture(kv.second);
        for (auto &kv : display_images_) destroy_display_entry(kv.second);
        surfaces_.clear();
        textures_.clear();
        display_images_.clear();
        texture_cache_bytes_ = 0;

        staging_.shutdown();

        if (readback_buf_ != VK_NULL_HANDLE && allocator_ != VK_NULL_HANDLE) {
        vmaDestroyBuffer(allocator_, readback_buf_, readback_alloc_);
        readback_buf_ = VK_NULL_HANDLE;
        readback_alloc_ = VK_NULL_HANDLE;
        readback_mapped_ = nullptr;
        readback_buf_size_ = 0;
    }
    if (readback_cmd_ != VK_NULL_HANDLE && transfer_pool_ != VK_NULL_HANDLE) {
        vkFreeCommandBuffers(dev, transfer_pool_, 1, &readback_cmd_);
        readback_cmd_ = VK_NULL_HANDLE;
    }
    if (readback_fence_ != VK_NULL_HANDLE) {
            vkDestroyFence(dev, readback_fence_, nullptr);
            readback_fence_ = VK_NULL_HANDLE;
        }
        if (transfer_pool_ != VK_NULL_HANDLE) {
            vkDestroyCommandPool(dev, transfer_pool_, nullptr);
            transfer_pool_ = VK_NULL_HANDLE;
        }
    } else {
        surfaces_.clear();
        textures_.clear();
        display_images_.clear();
        staging_.shutdown();
    }

    if (allocator_ != VK_NULL_HANDLE) {
        vmaDestroyAllocator(allocator_);
        allocator_ = VK_NULL_HANDLE;
    }
    ctx_ = nullptr;
}

void VulkanResources::begin_frame() {
    ++frame_counter_;
    staging_.begin_frame();
}

void VulkanResources::set_guest_ptr_callback(GuestPtrFn fn, void *user_data) noexcept {
    guest_ptr_fn_ = fn;
    guest_ptr_user_ = user_data;
}

uint8_t *VulkanResources::guest_ptr(uint32_t paddr) const noexcept {
    return guest_ptr_fn_ ? guest_ptr_fn_(paddr, guest_ptr_user_) : nullptr;
}

bool VulkanResources::check_d24_s8_support() const {
    if (!ctx_ || ctx_->physical_device() == VK_NULL_HANDLE) return false;
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(ctx_->physical_device(), VK_FORMAT_D24_UNORM_S8_UINT, &props);
    return (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
}

void VulkanResources::transition_image(VkCommandBuffer cmd,
                                       VkImage image,
                                       VkImageAspectFlags aspect,
                                       VkImageLayout old_layout,
                                       VkImageLayout new_layout,
                                       VkPipelineStageFlags2 src_stage,
                                       VkAccessFlags2 src_access,
                                       VkPipelineStageFlags2 dst_stage,
                                       VkAccessFlags2 dst_access) {
    if (cmd == VK_NULL_HANDLE || image == VK_NULL_HANDLE) return;

    VkImageMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask = src_stage;
    barrier.srcAccessMask = src_access;
    barrier.dstStageMask = dst_stage;
    barrier.dstAccessMask = dst_access;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = aspect;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;

    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cmd, &dep);
}

bool VulkanResources::create_image_and_view(uint32_t w,
                                            uint32_t h,
                                            VkFormat format,
                                            VkImageUsageFlags usage,
                                            VkImageAspectFlags aspect,
                                            VkImage &out_image,
                                            VkImageView &out_view,
                                            VmaAllocation &out_alloc) {
    if (!allocator_ || !ctx_ || w == 0 || h == 0) return false;

    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {w, h, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

    if (vmaCreateImage(allocator_, &ici, &aci, &out_image, &out_alloc, nullptr) != VK_SUCCESS) {
        return false;
    }

    VkImageViewCreateInfo vci{};
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = out_image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    vci.subresourceRange.aspectMask = aspect;
    vci.subresourceRange.baseMipLevel = 0;
    vci.subresourceRange.levelCount = 1;
    vci.subresourceRange.baseArrayLayer = 0;
    vci.subresourceRange.layerCount = 1;

    if (vkCreateImageView(ctx_->device(), &vci, nullptr, &out_view) != VK_SUCCESS) {
        vmaDestroyImage(allocator_, out_image, out_alloc);
        out_image = VK_NULL_HANDLE;
        out_alloc = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

void VulkanResources::destroy_surface(VkSurfaceEntry &entry) {
    if (ctx_ && ctx_->is_valid() && entry.view != VK_NULL_HANDLE) {
        vkDestroyImageView(ctx_->device(), entry.view, nullptr);
    }
    if (allocator_ != VK_NULL_HANDLE && entry.image != VK_NULL_HANDLE) {
        vmaDestroyImage(allocator_, entry.image, entry.allocation);
    }
    entry.image = VK_NULL_HANDLE;
    entry.view = VK_NULL_HANDLE;
    entry.allocation = VK_NULL_HANDLE;
}

void VulkanResources::destroy_texture(VkTextureEntry &entry) {
    if (ctx_ && ctx_->is_valid() && entry.view != VK_NULL_HANDLE) {
        vkDestroyImageView(ctx_->device(), entry.view, nullptr);
    }
    if (allocator_ != VK_NULL_HANDLE && entry.image != VK_NULL_HANDLE) {
        vmaDestroyImage(allocator_, entry.image, entry.allocation);
    }
    entry.image = VK_NULL_HANDLE;
    entry.view = VK_NULL_HANDLE;
    entry.allocation = VK_NULL_HANDLE;
}

void VulkanResources::destroy_display_entry(VkDisplayEntry &entry) {
    if (allocator_ != VK_NULL_HANDLE && entry.image != VK_NULL_HANDLE) {
        vmaDestroyImage(allocator_, entry.image, entry.alloc);
    }
    entry.image = VK_NULL_HANDLE;
    entry.alloc = VK_NULL_HANDLE;
    entry.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    entry.cached_rgba.clear();
    entry.rgba_valid = false;
}

void VulkanResources::evict_textures_if_needed() {
    while (texture_cache_bytes_ > max_texture_cache_bytes_ && !textures_.empty()) {
        auto victim = textures_.end();
        uint64_t oldest_frame = std::numeric_limits<uint64_t>::max();
        for (auto it = textures_.begin(); it != textures_.end(); ++it) {
            if (it->second.last_used_frame < oldest_frame) {
                oldest_frame = it->second.last_used_frame;
                victim = it;
            }
        }
        if (victim == textures_.end()) break;
        texture_cache_bytes_ -= std::min(texture_cache_bytes_, victim->second.gpu_bytes);
        destroy_texture(victim->second);
        textures_.erase(victim);
    }
}

VkSurfaceEntry *VulkanResources::acquire_render_target(VkCommandBuffer cmd,
                                                       uint32_t paddr,
                                                       uint32_t guest_w,
                                                       uint32_t guest_h,
                                                       uint32_t fmt,
                                                       uint32_t scale) {
    if (!is_valid() || guest_w == 0 || guest_h == 0) return nullptr;
    if (scale == 0) scale = 1;
    const uint32_t gpu_w = guest_w * scale;
    const uint32_t gpu_h = guest_h * scale;
    const uint64_t key = surface_key(paddr, guest_w, guest_h, fmt, false);
    auto it = surfaces_.find(key);
    if (it != surfaces_.end() && (it->second.width != gpu_w || it->second.height != gpu_h)) {
        destroy_surface(it->second);
        surfaces_.erase(it);
        it = surfaces_.end();
    }
    if (it == surfaces_.end()) {
        VkSurfaceEntry entry{};
        entry.vk_format = pica_color_to_vk_format(fmt);
        entry.guest_w = guest_w;
        entry.guest_h = guest_h;
        entry.width = gpu_w;
        entry.height = gpu_h;
        entry.scale = scale;
        entry.paddr = paddr;
        entry.format = fmt;
        entry.is_depth = false;
        entry.guest_dirty = true;
        entry.layout = VK_IMAGE_LAYOUT_UNDEFINED;

        const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                        VK_IMAGE_USAGE_SAMPLED_BIT |
                                        VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!create_image_and_view(gpu_w, gpu_h, entry.vk_format, usage, VK_IMAGE_ASPECT_COLOR_BIT,
                                   entry.image, entry.view, entry.allocation)) {
            return nullptr;
        }
        it = surfaces_.emplace(key, entry).first;
    }

    VkSurfaceEntry &entry = it->second;
    entry.last_used_frame = frame_counter_;

    if (entry.guest_dirty && cmd != VK_NULL_HANDLE) {
        if (const uint8_t *src = guest_ptr(paddr)) {
            std::vector<uint32_t> guest_rgba(static_cast<size_t>(guest_w) * guest_h);
            decode_pica_color_to_rgba8(src, guest_w, guest_h, fmt, guest_rgba.data());

            std::vector<uint32_t> scaled_rgba;
            const uint32_t *upload_ptr = guest_rgba.data();
            if (scale > 1) {
                scaled_rgba.resize(static_cast<size_t>(gpu_w) * gpu_h);
                for (uint32_t y = 0; y < gpu_h; ++y) {
                    const uint32_t sy = y / scale;
                    for (uint32_t x = 0; x < gpu_w; ++x) {
                        scaled_rgba[static_cast<size_t>(y) * gpu_w + x] =
                            guest_rgba[static_cast<size_t>(sy) * guest_w + (x / scale)];
                    }
                }
                upload_ptr = scaled_rgba.data();
            }

            VkBuffer src_buf = VK_NULL_HANDLE;
            VkDeviceSize src_off = 0;
            const VkDeviceSize byte_size = static_cast<VkDeviceSize>(gpu_w) * gpu_h * sizeof(uint32_t);
            if (staging_.upload(upload_ptr, byte_size, 16, src_buf, src_off)) {
                transition_image(cmd, entry.image, VK_IMAGE_ASPECT_COLOR_BIT,
                                 entry.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                 VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                                 VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

                VkBufferImageCopy region{};
                region.bufferOffset = src_off;
                region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                region.imageSubresource.layerCount = 1;
                region.imageExtent = {gpu_w, gpu_h, 1};
                vkCmdCopyBufferToImage(cmd, src_buf, entry.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

                transition_image(cmd, entry.image, VK_IMAGE_ASPECT_COLOR_BIT,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                 VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                entry.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            }
        } else if (entry.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            transition_image(cmd, entry.image, VK_IMAGE_ASPECT_COLOR_BIT,
                             VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                             VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            entry.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }
        entry.guest_dirty = false;
    } else if (cmd != VK_NULL_HANDLE && entry.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        transition_image(cmd, entry.image, VK_IMAGE_ASPECT_COLOR_BIT,
                         entry.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        entry.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }

    return &entry;
}

VkSurfaceEntry *VulkanResources::acquire_depth_target(VkCommandBuffer cmd,
                                                      uint32_t paddr,
                                                      uint32_t guest_w,
                                                      uint32_t guest_h,
                                                      uint32_t depth_fmt,
                                                      uint32_t scale) {
    if (!is_valid() || guest_w == 0 || guest_h == 0) return nullptr;
    if (scale == 0) scale = 1;
    const uint32_t gpu_w = guest_w * scale;
    const uint32_t gpu_h = guest_h * scale;
    const uint64_t key = surface_key(paddr, guest_w, guest_h, depth_fmt, true);
    auto it = surfaces_.find(key);
    if (it != surfaces_.end() && (it->second.width != gpu_w || it->second.height != gpu_h)) {
        destroy_surface(it->second);
        surfaces_.erase(it);
        it = surfaces_.end();
    }
    if (it == surfaces_.end()) {
        VkSurfaceEntry entry{};
        entry.vk_format = pica_depth_to_vk_format(depth_fmt, d24_s8_supported_);
        entry.guest_w = guest_w;
        entry.guest_h = guest_h;
        entry.width = gpu_w;
        entry.height = gpu_h;
        entry.scale = scale;
        entry.paddr = paddr;
        entry.format = depth_fmt;
        entry.is_depth = true;
        entry.guest_dirty = false;
        entry.layout = VK_IMAGE_LAYOUT_UNDEFINED;

        const VkImageUsageFlags usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        const VkImageAspectFlags aspect = depth_aspect_for_vk_format(entry.vk_format);
        if (!create_image_and_view(gpu_w, gpu_h, entry.vk_format, usage, aspect,
                                   entry.image, entry.view, entry.allocation)) {
            return nullptr;
        }
        it = surfaces_.emplace(key, entry).first;
    }

    VkSurfaceEntry &entry = it->second;
    entry.last_used_frame = frame_counter_;

    if (cmd != VK_NULL_HANDLE && (entry.layout == VK_IMAGE_LAYOUT_UNDEFINED || entry.guest_dirty)) {
        const VkImageAspectFlags aspect = depth_aspect_for_vk_format(entry.vk_format);
        transition_image(cmd, entry.image, aspect,
                         entry.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                         VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkClearDepthStencilValue dsv{1.0f, 0};
        VkImageSubresourceRange range{aspect, 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(cmd, entry.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dsv, 1, &range);
        transition_image(cmd, entry.image, aspect,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                         VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                         VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        entry.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        entry.guest_dirty = false;
    } else if (cmd != VK_NULL_HANDLE && entry.layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) {
        const VkImageAspectFlags aspect = depth_aspect_for_vk_format(entry.vk_format);
        transition_image(cmd, entry.image, aspect,
                         entry.layout, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                         VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                         VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                         VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        entry.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }
    return &entry;
}

VkTextureEntry *VulkanResources::acquire_texture(VkCommandBuffer cmd,
                                                 uint32_t paddr,
                                                 uint32_t w,
                                                 uint32_t h,
                                                 uint32_t fmt,
                                                 uint64_t hash) {
    if (!is_valid() || w < 8 || h < 8 || fmt > 13) return nullptr;

    const uint64_t key = texture_key(paddr, w, h, fmt);
    auto it = textures_.find(key);
    if (it != textures_.end() && it->second.valid && it->second.hash == hash) {
        it->second.last_used_frame = frame_counter_;
        if (cmd != VK_NULL_HANDLE && it->second.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
            transition_image(cmd, it->second.image, VK_IMAGE_ASPECT_COLOR_BIT,
                             it->second.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            it->second.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
        return &it->second;
    }

    if (it != textures_.end()) {
        texture_cache_bytes_ -= std::min(texture_cache_bytes_, it->second.gpu_bytes);
        destroy_texture(it->second);
        textures_.erase(it);
    }

    const uint8_t *src = guest_ptr(paddr);
    if (!src) return nullptr;

    VkTextureEntry entry{};
    entry.vk_format = VK_FORMAT_R8G8B8A8_UNORM;
    entry.paddr = paddr;
    entry.width = w;
    entry.height = h;
    entry.format = fmt;
    entry.hash = hash;
    entry.gpu_bytes = static_cast<size_t>(w) * h * sizeof(uint32_t);
    entry.last_used_frame = frame_counter_;
    entry.valid = true;

    const VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!create_image_and_view(w, h, entry.vk_format, usage, VK_IMAGE_ASPECT_COLOR_BIT,
                               entry.image, entry.view, entry.allocation)) {
        return nullptr;
    }

    std::vector<uint32_t> rgba(static_cast<size_t>(w) * h);
    decode_pica_texture_to_rgba8(src, w, h, fmt, rgba.data());

    VkBuffer src_buf = VK_NULL_HANDLE;
    VkDeviceSize src_off = 0;
    if (!staging_.upload(rgba.data(), rgba.size() * sizeof(uint32_t), 16, src_buf, src_off)) {
        destroy_texture(entry);
        return nullptr;
    }

    if (cmd != VK_NULL_HANDLE) {
        transition_image(cmd, entry.image, VK_IMAGE_ASPECT_COLOR_BIT,
                         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                         VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

        VkBufferImageCopy region{};
        region.bufferOffset = src_off;
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1;
        region.imageExtent = {w, h, 1};
        vkCmdCopyBufferToImage(cmd, src_buf, entry.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        transition_image(cmd, entry.image, VK_IMAGE_ASPECT_COLOR_BIT,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        entry.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }

    texture_cache_bytes_ += entry.gpu_bytes;
    auto inserted = textures_.emplace(key, entry).first;
    evict_textures_if_needed();
    auto check = textures_.find(key);
    return check != textures_.end() ? &check->second : &inserted->second;
}

void VulkanResources::invalidate_range(uint32_t paddr, uint32_t size) {
    if (size == 0) return;
    const uint64_t end = static_cast<uint64_t>(paddr) + size;

    for (auto &kv : surfaces_) {
        VkSurfaceEntry &s = kv.second;
        const uint32_t bpp = s.is_depth ? depth_format_bytes(s.format) : color_format_bytes(s.format);
        const uint32_t gw = s.guest_w ? s.guest_w : s.width;
        const uint32_t gh = s.guest_h ? s.guest_h : s.height;
        const uint64_t s_end = static_cast<uint64_t>(s.paddr) + static_cast<uint64_t>(gw) * gh * bpp;
        if (s.paddr < end && paddr < s_end) {
            s.guest_dirty = true;
            s.gpu_dirty = false;
        }
    }

    for (auto &kv : textures_) {
        VkTextureEntry &t = kv.second;
        const uint64_t t_end = static_cast<uint64_t>(t.paddr) + texture_level_bytes(t.width, t.height, t.format);
        if (t.paddr < end && paddr < t_end) {
            t.valid = false;
        }
    }

    for (auto it = display_images_.begin(); it != display_images_.end();) {
        const VkDisplayEntry &d = it->second;
        const uint64_t d_end = static_cast<uint64_t>(it->first) + static_cast<uint64_t>(d.src_w) * d.src_h * 4u;
        if (it->first < end && paddr < d_end) {
            destroy_display_entry(it->second);
            it = display_images_.erase(it);
        } else {
            ++it;
        }
    }
}

bool VulkanResources::readback_rgba(VkImage image,
                                    uint32_t w,
                                    uint32_t h,
                                    VkImageLayout current_layout,
                                    std::vector<uint32_t> &out_rgba) {
    if (!is_valid() || image == VK_NULL_HANDLE || w == 0 || h == 0) return false;

    const VkDeviceSize byte_size = static_cast<VkDeviceSize>(w) * h * sizeof(uint32_t);
    if (byte_size > readback_buf_size_) {
        if (readback_buf_ != VK_NULL_HANDLE) {
            vmaDestroyBuffer(allocator_, readback_buf_, readback_alloc_);
            readback_buf_ = VK_NULL_HANDLE;
            readback_alloc_ = VK_NULL_HANDLE;
            readback_mapped_ = nullptr;
            readback_buf_size_ = 0;
        }
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = byte_size;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo aci{};
        aci.usage = VMA_MEMORY_USAGE_AUTO;
        aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;

        VmaAllocationInfo alloc_info{};
        if (vmaCreateBuffer(allocator_, &bci, &aci, &readback_buf_, &readback_alloc_, &alloc_info) != VK_SUCCESS) {
            return false;
        }
        readback_mapped_ = alloc_info.pMappedData;
        readback_buf_size_ = byte_size;
    }

    if (readback_cmd_ == VK_NULL_HANDLE) {
        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = transfer_pool_;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(ctx_->device(), &cbai, &readback_cmd_) != VK_SUCCESS) {
            return false;
        }
    }

    VkCommandBuffer cmd = readback_cmd_;
    vkResetCommandBuffer(cmd, 0);
    bool ok = false;
    {
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

        if (vkBeginCommandBuffer(cmd, &bi) == VK_SUCCESS) {
            transition_image(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT,
                             current_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                             VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                             VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);

            VkBufferImageCopy region{};
            region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.imageSubresource.layerCount = 1;
            region.imageExtent = {w, h, 1};
            vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_buf_, 1, &region);

            if (current_layout != VK_IMAGE_LAYOUT_UNDEFINED &&
                current_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
                transition_image(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT,
                                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, current_layout,
                                 VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                                 VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                 VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
            }

            if (vkEndCommandBuffer(cmd) == VK_SUCCESS) {
                vkResetFences(ctx_->device(), 1, &readback_fence_);

                VkCommandBufferSubmitInfo cbsi{};
                cbsi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
                cbsi.commandBuffer = cmd;

                VkSubmitInfo2 si{};
                si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
                si.commandBufferInfoCount = 1;
                si.pCommandBufferInfos = &cbsi;

                if (vkQueueSubmit2(ctx_->graphics_queue(), 1, &si, readback_fence_) == VK_SUCCESS &&
                    vkWaitForFences(ctx_->device(), 1, &readback_fence_, VK_TRUE, UINT64_MAX) == VK_SUCCESS) {
                    vmaInvalidateAllocation(allocator_, readback_alloc_, 0, byte_size);
                    out_rgba.resize(static_cast<size_t>(w) * h);
                    std::memcpy(out_rgba.data(), readback_mapped_, static_cast<size_t>(byte_size));
                    ok = true;
                }
            }
        }
    }
    return ok;
}

bool VulkanResources::readback_to_guest(uint32_t paddr, uint32_t w, uint32_t h, uint32_t fmt) {
    uint8_t *dst = guest_ptr(paddr);
    if (!dst) return false;

    const uint64_t key = surface_key(paddr, w, h, fmt, false);
    auto it = surfaces_.find(key);
    if (it == surfaces_.end() || it->second.image == VK_NULL_HANDLE || !it->second.gpu_dirty) return false;

    std::vector<uint32_t> rgba;
    if (!readback_rgba(it->second.image, it->second.width, it->second.height, it->second.layout, rgba)) return false;

    if (it->second.width != w || it->second.height != h) {
        const uint32_t sx_step = std::max(1u, it->second.width / w);
        const uint32_t sy_step = std::max(1u, it->second.height / h);
        std::vector<uint32_t> downsampled(static_cast<size_t>(w) * h);
        for (uint32_t y = 0; y < h; ++y) {
            const uint32_t sy = std::min(y * sy_step, it->second.height - 1u);
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t sx = std::min(x * sx_step, it->second.width - 1u);
                downsampled[static_cast<size_t>(y) * w + x] =
                    rgba[static_cast<size_t>(sy) * it->second.width + sx];
            }
        }
        encode_rgba8_to_pica_color(downsampled.data(), w, h, fmt, dst);
    } else {
        encode_rgba8_to_pica_color(rgba.data(), w, h, fmt, dst);
    }
    it->second.gpu_dirty = false;
    return true;
}

bool VulkanResources::has_surface_for(uint32_t paddr, uint32_t w, uint32_t h) const noexcept {
    for (const auto &kv : surfaces_) {
        const VkSurfaceEntry &s = kv.second;
        if (!s.is_depth && !s.guest_dirty && s.image != VK_NULL_HANDLE &&
            s.paddr == paddr && s.guest_w == w && s.guest_h == h) {
            return true;
        }
    }
    return false;
}

bool VulkanResources::gpu_display_transfer(VkCommandBuffer cmd,
                                           uint32_t in_paddr,
                                           uint32_t out_paddr,
                                           uint32_t in_w,
                                           uint32_t in_h,
                                           uint32_t out_w,
                                           uint32_t out_h,
                                           bool flip_y) {
    if (!is_valid()) return false;

    VkSurfaceEntry *src = nullptr;
    for (auto &kv : surfaces_) {
        VkSurfaceEntry &s = kv.second;
        if (s.is_depth || s.guest_dirty || s.image == VK_NULL_HANDLE || s.paddr != in_paddr) continue;
        if (in_w > 0 && in_h > 0 && s.guest_w == in_w && s.guest_h == in_h) {
            src = &s;
            break;
        }
    }
    if (!src) return false;

    const uint32_t scale = src->scale ? src->scale : 1u;
    const uint32_t dst_w = (out_w > 0 ? out_w : src->guest_w) * scale;
    const uint32_t dst_h = (out_h > 0 ? out_h : src->guest_h) * scale;
    if (dst_w == 0 || dst_h == 0) return false;

    VkDisplayEntry &entry = display_images_[out_paddr];
    if (entry.image == VK_NULL_HANDLE || entry.w != dst_w || entry.h != dst_h) {
        const uint64_t prev_version = entry.version;
        destroy_display_entry(entry);

        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent = {dst_w, dst_h, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        VmaAllocationCreateInfo aci{};
        aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        if (vmaCreateImage(allocator_, &ici, &aci, &entry.image, &entry.alloc, nullptr) != VK_SUCCESS) {
            entry.image = VK_NULL_HANDLE;
            entry.alloc = VK_NULL_HANDLE;
            return false;
        }
        entry.w = dst_w;
        entry.h = dst_h;
        entry.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        entry.version = prev_version;
    }

    if (cmd != VK_NULL_HANDLE) {
        const VkImageLayout src_old_layout = src->layout;
        transition_image(cmd, src->image, VK_IMAGE_ASPECT_COLOR_BIT,
                         src_old_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                         VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);

        transition_image(cmd, entry.image, VK_IMAGE_ASPECT_COLOR_BIT,
                         entry.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                         VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

        VkImageBlit region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.srcOffsets[0] = {0, 0, 0};
        region.srcOffsets[1] = {static_cast<int32_t>(src->width), static_cast<int32_t>(src->height), 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        if (!flip_y) {
            region.dstOffsets[0] = {0, static_cast<int32_t>(dst_h), 0};
            region.dstOffsets[1] = {static_cast<int32_t>(dst_w), 0, 1};
        } else {
            region.dstOffsets[0] = {0, 0, 0};
            region.dstOffsets[1] = {static_cast<int32_t>(dst_w), static_cast<int32_t>(dst_h), 1};
        }
        vkCmdBlitImage(cmd,
                       src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       entry.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1, &region, VK_FILTER_LINEAR);

        transition_image(cmd, entry.image, VK_IMAGE_ASPECT_COLOR_BIT,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        entry.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

        const VkImageLayout src_restore = (src_old_layout != VK_IMAGE_LAYOUT_UNDEFINED)
                                              ? src_old_layout
                                              : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        transition_image(cmd, src->image, VK_IMAGE_ASPECT_COLOR_BIT,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, src_restore,
                         VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                         VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
        src->layout = src_restore;
    }

    entry.src_paddr = in_paddr;
    entry.src_w = src->guest_w;
    entry.src_h = src->guest_h;
    entry.src_fmt = src->format;
    entry.scale = scale;
    ++entry.version;
    entry.rgba_valid = false;
    return true;
}

bool VulkanResources::has_display_surface(uint32_t fb_paddr, uint32_t lines) const noexcept {
    auto it = display_images_.find(fb_paddr);
    if (it == display_images_.end() || it->second.image == VK_NULL_HANDLE) return false;
    if (lines > 0 && it->second.h != lines * it->second.scale && it->second.src_h != lines) {
        return false;
    }
    return true;
}

bool VulkanResources::get_display_rgba_fast(uint32_t fb_paddr,
                                            uint32_t lines,
                                            std::vector<uint32_t> &out_rgba,
                                            int &out_w,
                                            int &out_h,
                                            uint64_t &out_version) {
    auto it = display_images_.find(fb_paddr);
    if (it == display_images_.end() || it->second.image == VK_NULL_HANDLE) return false;

    VkDisplayEntry &entry = it->second;
    if (lines > 0 && entry.h != lines * entry.scale && entry.src_h != lines) {
        return false;
    }

    if (!entry.rgba_valid) {
        std::vector<uint32_t> raw;
        if (!readback_rgba(entry.image, entry.w, entry.h, entry.layout, raw)) {
            return false;
        }
        const uint32_t rw = entry.w;
        const uint32_t rh = entry.h;
        entry.cached_rgba.resize(static_cast<size_t>(rw) * rh);
        for (uint32_t x = 0; x < rh; ++x) {
            for (uint32_t y = 0; y < rw; ++y) {
                entry.cached_rgba[static_cast<size_t>(y) * rh + x] =
                    raw[static_cast<size_t>(x) * rw + (rw - 1u - y)];
            }
        }
        entry.rgba_valid = true;
    }

    out_w = static_cast<int>(entry.h);
    out_h = static_cast<int>(entry.w);
    out_rgba = entry.cached_rgba;
    out_version = entry.version;
    return true;
}

bool VulkanResources::display_image_from_fb(uint32_t fb_paddr,
                                            uint32_t stride,
                                            uint32_t lines,
                                            uint32_t fb_fmt,
                                            std::vector<uint32_t> &out_rgba,
                                            int &out_w,
                                            int &out_h) {
    if (lines == 0) return false;

    // Check GPU surface cache first for a matching 240 x lines surface.
    for (auto &kv : surfaces_) {
        VkSurfaceEntry &s = kv.second;
        if (s.is_depth || s.paddr != fb_paddr) continue;
        if (s.guest_w == 240u && s.guest_h == lines && s.image != VK_NULL_HANDLE && !s.guest_dirty) {
            std::vector<uint32_t> raw;
            if (readback_rgba(s.image, s.width, s.height, s.layout, raw)) {
                const uint32_t rw = s.width;
                const uint32_t rh = s.height;
                out_w = static_cast<int>(rh);
                out_h = static_cast<int>(rw);
                out_rgba.resize(static_cast<size_t>(rw) * rh);
                for (uint32_t x = 0; x < rh; ++x) {
                    for (uint32_t y = 0; y < rw; ++y) {
                        out_rgba[static_cast<size_t>(y) * rh + x] =
                            raw[static_cast<size_t>(x) * rw + (rw - 1u - y)];
                    }
                }
                return true;
            }
        }
    }

    // Fall back to guest memory.
    const uint8_t *src = guest_ptr(fb_paddr);
    if (!src) return false;

    uint32_t uw = 0, uh = 0;
    out_rgba.resize(static_cast<size_t>(lines) * 240u);
    convert_fb_to_upright_rgba8(src, stride, lines, fb_fmt, out_rgba.data(), uw, uh);
    out_w = static_cast<int>(uw);
    out_h = static_cast<int>(uh);
    return true;
}

}  // namespace vk_native
