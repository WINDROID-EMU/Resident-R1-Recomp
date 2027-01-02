#include "vk_backend.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "gpu/fsgen.h"
#include "gpu/hwshared.h"
#include "loader.h"
#include "rt.h"
#include "settings.h"
#include "vk_context.h"

// Provide a weak fallback so standalone GPU tools (gpu_replay, linux_vk_render_test)
// that do not link settings.cpp still link cleanly.
__attribute__((weak)) Settings g_settings{};
#include "vk_driver.h"
#include "vk_pipeline.h"
#include "vk_resources.h"

#ifdef __ANDROID__
#include <SDL3/SDL_system.h>
#endif

namespace vk_native {

namespace {

void backend_log(const char *level, const char *msg) {
    LOG("[vk_native][%s] %s\n", level ? level : "INFO", msg ? msg : "");
}

uint8_t *guest_ptr_adapter(uint32_t paddr, void * /*user*/) {
    return mem::paddr_ptr(paddr);
}

struct ActiveTargetRecord {
    uint32_t paddr = 0;
    uint32_t w = 0;
    uint32_t h = 0;
    uint32_t fmt = 0;
};

struct VkNativeState {
    bool initialized = false;
    bool init_failed = false;
    bool cmd_recording = false;
    bool frame_started = false;

    VulkanContext ctx;
    VulkanResources res;
    VulkanPipelineCache pipes;

    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence submit_fence = VK_NULL_HANDLE;

    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    bool use_push_descriptors = false;
    VkSampler default_sampler = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, VkSampler> sampler_cache;
    VkImage fallback_image = VK_NULL_HANDLE;
    VkImageView fallback_view = VK_NULL_HANDLE;
    VmaAllocation fallback_alloc = VK_NULL_HANDLE;
    VkBuffer dummy_buf = VK_NULL_HANDLE;
    VmaAllocation dummy_alloc = VK_NULL_HANDLE;

    gpu::ShaderList pipe_list;
    std::vector<ActiveTargetRecord> dirty_rts;
    std::vector<uint32_t> display_rgba;
    std::vector<uint32_t> fast_rgba;
    int scale_val = 1;
    bool scale_auto = false;
    int aniso = 1;
    int tex_filter = 0;
    std::mutex mtx;

    uint32_t effective_scale() const noexcept {
        return static_cast<uint32_t>(std::clamp(scale_val, 1, 4));
    }

    bool ensure_recording() {
        if (cmd_recording) return true;
        if (!frame_started) {
            res.begin_frame();
            if (!use_push_descriptors && desc_pool != VK_NULL_HANDLE) {
                vkResetDescriptorPool(ctx.device(), desc_pool, 0);
            }
            frame_started = true;
        }
        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) return false;
        cmd_recording = true;
        return true;
    }

    void submit_and_wait() {
        if (!cmd_recording) return;
        cmd_recording = false;
        frame_started = false;
        if (vkEndCommandBuffer(cmd) != VK_SUCCESS) return;

        VkCommandBufferSubmitInfo cbsi{};
        cbsi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
        cbsi.commandBuffer = cmd;
        VkSubmitInfo2 si2{};
        si2.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
        si2.commandBufferInfoCount = 1;
        si2.pCommandBufferInfos = &cbsi;
        vkResetFences(ctx.device(), 1, &submit_fence);
        if (vkQueueSubmit2(ctx.graphics_queue(), 1, &si2, submit_fence) == VK_SUCCESS) {
            vkWaitForFences(ctx.device(), 1, &submit_fence, VK_TRUE, UINT64_MAX);
        }
    }

    bool create_aux_objects() {
        VkCommandPoolCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = ctx.graphics_queue_family();
        if (vkCreateCommandPool(ctx.device(), &cpci, nullptr, &cmd_pool) != VK_SUCCESS) return false;

        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = cmd_pool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(ctx.device(), &cbai, &cmd) != VK_SUCCESS) return false;

        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (vkCreateFence(ctx.device(), &fci, nullptr, &submit_fence) != VK_SUCCESS) return false;

        const std::array<VkDescriptorPoolSize, 5> pool_sizes = {{
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 20480},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 32768},
            {VK_DESCRIPTOR_TYPE_SAMPLER, 12288},
            {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 4096},
        }};
        VkDescriptorPoolCreateInfo dpci{};
        dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        dpci.maxSets = 4096;
        dpci.poolSizeCount = static_cast<uint32_t>(pool_sizes.size());
        dpci.pPoolSizes = pool_sizes.data();
        if (vkCreateDescriptorPool(ctx.device(), &dpci, nullptr, &desc_pool) != VK_SUCCESS) return false;

        VkSamplerCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sci.maxLod = VK_LOD_CLAMP_NONE;
        if (vkCreateSampler(ctx.device(), &sci, nullptr, &default_sampler) != VK_SUCCESS) return false;

        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent = {1, 1, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        VmaAllocationCreateInfo vaci{};
        vaci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        if (vmaCreateImage(res.allocator(), &ici, &vaci, &fallback_image, &fallback_alloc, nullptr) != VK_SUCCESS) {
            return false;
        }
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = fallback_image;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(ctx.device(), &ivci, nullptr, &fallback_view) != VK_SUCCESS) return false;

        VkBufferCreateInfo dbi{};
        dbi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        dbi.size = 64;
        dbi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        dbi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VmaAllocationCreateInfo daci{};
        daci.usage = VMA_MEMORY_USAGE_AUTO;
        daci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo dai{};
        if (vmaCreateBuffer(res.allocator(), &dbi, &daci, &dummy_buf, &dummy_alloc, &dai) != VK_SUCCESS) {
            return false;
        }
        if (dai.pMappedData) {
            std::memset(dai.pMappedData, 0, 64);
            vmaFlushAllocation(res.allocator(), dummy_alloc, 0, 64);
        }

        const uint32_t white = 0xFFFFFFFFu;
        VkBuffer stg_buf = VK_NULL_HANDLE;
        VkDeviceSize stg_off = 0;
        if (!res.staging().upload(&white, 4, 4, stg_buf, stg_off)) return false;

        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkResetCommandBuffer(cmd, 0);
        vkBeginCommandBuffer(cmd, &bi);
        VulkanResources::transition_image(cmd,
                                          fallback_image,
                                          VK_IMAGE_ASPECT_COLOR_BIT,
                                          VK_IMAGE_LAYOUT_UNDEFINED,
                                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                          VK_PIPELINE_STAGE_2_NONE,
                                          VK_ACCESS_2_NONE,
                                          VK_PIPELINE_STAGE_2_COPY_BIT,
                                          VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkBufferImageCopy copy{};
        copy.bufferOffset = stg_off;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {1, 1, 1};
        vkCmdCopyBufferToImage(cmd, stg_buf, fallback_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        VulkanResources::transition_image(cmd,
                                          fallback_image,
                                          VK_IMAGE_ASPECT_COLOR_BIT,
                                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                          VK_PIPELINE_STAGE_2_COPY_BIT,
                                          VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                          VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                          VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        vkEndCommandBuffer(cmd);

        VkCommandBufferSubmitInfo cbsi{};
        cbsi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
        cbsi.commandBuffer = cmd;
        VkSubmitInfo2 si2{};
        si2.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
        si2.commandBufferInfoCount = 1;
        si2.pCommandBufferInfos = &cbsi;
        vkResetFences(ctx.device(), 1, &submit_fence);
        if (vkQueueSubmit2(ctx.graphics_queue(), 1, &si2, submit_fence) != VK_SUCCESS) return false;
        vkWaitForFences(ctx.device(), 1, &submit_fence, VK_TRUE, UINT64_MAX);
        return true;
    }

    void destroy_aux_objects() {
        const VkDevice dev = ctx.device();
        if (dev == VK_NULL_HANDLE) return;
        vkDeviceWaitIdle(dev);
        cmd_recording = false;
        frame_started = false;
        if (dummy_buf != VK_NULL_HANDLE) {
            vmaDestroyBuffer(res.allocator(), dummy_buf, dummy_alloc);
            dummy_buf = VK_NULL_HANDLE;
            dummy_alloc = VK_NULL_HANDLE;
        }
        if (fallback_view != VK_NULL_HANDLE) {
            vkDestroyImageView(dev, fallback_view, nullptr);
            fallback_view = VK_NULL_HANDLE;
        }
        if (fallback_image != VK_NULL_HANDLE) {
            vmaDestroyImage(res.allocator(), fallback_image, fallback_alloc);
            fallback_image = VK_NULL_HANDLE;
            fallback_alloc = VK_NULL_HANDLE;
        }
        for (auto &kv : sampler_cache) {
            if (kv.second != VK_NULL_HANDLE) vkDestroySampler(dev, kv.second, nullptr);
        }
        sampler_cache.clear();
        if (default_sampler != VK_NULL_HANDLE) {
            vkDestroySampler(dev, default_sampler, nullptr);
            default_sampler = VK_NULL_HANDLE;
        }
        if (desc_pool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(dev, desc_pool, nullptr);
            desc_pool = VK_NULL_HANDLE;
        }
        if (submit_fence != VK_NULL_HANDLE) {
            vkDestroyFence(dev, submit_fence, nullptr);
            submit_fence = VK_NULL_HANDLE;
        }
        if (cmd_pool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(dev, cmd_pool, nullptr);
            cmd_pool = VK_NULL_HANDLE;
            cmd = VK_NULL_HANDLE;
        }
    }
};

VkNativeState g_vk;

void vk_native_atexit() {
    std::lock_guard<std::mutex> lk(g_vk.mtx);
    if (!g_vk.initialized) return;
    g_vk.pipes.save_pipeline_cache();
    g_vk.destroy_aux_objects();
    g_vk.pipes.shutdown();
    g_vk.res.shutdown();
    g_vk.ctx.shutdown();
    g_vk.initialized = false;
}

VkSamplerAddressMode to_vk_address_mode(uint32_t wrap) noexcept {
    switch (wrap & 7u) {
        case 0: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case 1: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        case 2: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case 3: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

VkSampler get_or_create_sampler(const gpu::TexUnitState &tu) {
    const int mip_bias = std::clamp(g_settings.gfx_mip_bias, -2, 2);
    const int aniso = g_vk.aniso;
    const uint64_t key = static_cast<uint64_t>(tu.mag_linear) |
                         (static_cast<uint64_t>(tu.min_linear) << 1) |
                         (static_cast<uint64_t>(tu.mip_linear) << 2) |
                         (static_cast<uint64_t>(tu.wrap_s) << 3) |
                         (static_cast<uint64_t>(tu.wrap_t) << 6) |
                         (static_cast<uint64_t>(aniso) << 10) |
                         (static_cast<uint64_t>(mip_bias + 2) << 16);
    auto it = g_vk.sampler_cache.find(key);
    if (it != g_vk.sampler_cache.end()) return it->second;

    VkSamplerCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = tu.mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.minFilter = tu.min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.mipmapMode = tu.mip_linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = to_vk_address_mode(tu.wrap_s);
    sci.addressModeV = to_vk_address_mode(tu.wrap_t);
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.mipLodBias = static_cast<float>(mip_bias);
    sci.minLod = 0.0f;
    sci.maxLod = 0.25f;
    if (aniso > 1 && tu.min_linear) {
        sci.anisotropyEnable = VK_TRUE;
        sci.maxAnisotropy = static_cast<float>(aniso);
    }
    VkSampler s = VK_NULL_HANDLE;
    if (vkCreateSampler(g_vk.ctx.device(), &sci, nullptr, &s) != VK_SUCCESS) {
        return g_vk.default_sampler;
    }
    g_vk.sampler_cache.emplace(key, s);
    return s;
}

void track_dirty_rt(uint32_t paddr, uint32_t w, uint32_t h, uint32_t fmt) {
    for (const auto &r : g_vk.dirty_rts) {
        if (r.paddr == paddr && r.w == w && r.h == h && r.fmt == fmt) return;
    }
    g_vk.dirty_rts.push_back({paddr, w, h, fmt});
}

bool vk_native_init() {
    std::lock_guard<std::mutex> lk(g_vk.mtx);
    if (g_vk.initialized) return true;
    if (g_vk.init_failed) return false;

    if (const char *sc = std::getenv("GPU_SCALE"); sc && *sc) {
        const int v = std::atoi(sc);
        if (v >= 1 && v <= 4) {
            g_vk.scale_val = v;
            g_vk.scale_auto = false;
        }
    } else if (g_settings.scale >= 1 && g_settings.scale <= 4) {
        g_vk.scale_val = g_settings.scale;
        g_vk.scale_auto = false;
    } else if (g_settings.scale == 0) {
        g_vk.scale_auto = true;
    }
    g_vk.tex_filter = g_settings.tex_filter;

    DriverConfig dcfg;
    dcfg.log_cb = backend_log;
    const DriverLoadResult lres = load_vulkan_driver(dcfg);
    if (!lres.ok) {
        g_vk.init_failed = true;
        return false;
    }

    ContextConfig ccfg;
    ccfg.require_swapchain = false;
    ccfg.log_cb = backend_log;
    if (!g_vk.ctx.init(ccfg)) {
        g_vk.init_failed = true;
        return false;
    }
    clear_boot_marker(lres.boot_marker_path);

    ResourceConfig rcfg;
    rcfg.staging_ring_bytes = 32u * 1024u * 1024u;
    rcfg.guest_ptr_fn = guest_ptr_adapter;
    rcfg.log_cb = backend_log;
    if (!g_vk.res.init(&g_vk.ctx, rcfg)) {
        g_vk.ctx.shutdown();
        g_vk.init_failed = true;
        return false;
    }

    PipelineConfig pcfg;
    if (!g_save_base.empty()) {
        char tid[20];
        std::snprintf(tid, sizeof(tid), "%016llx", static_cast<unsigned long long>(g_game.program_id));
        pcfg.pipeline_cache_path = g_save_base + "/shadercache/" + tid + "_native.vkpc";
    }
#ifdef __ANDROID__
    if (pcfg.pipeline_cache_path.empty()) {
        if (const char *in = SDL_GetAndroidInternalStoragePath(); in && *in) {
            pcfg.pipeline_cache_path = std::string(in) + "/vk_native_pipeline_cache.bin";
        }
    }
#endif
    g_vk.use_push_descriptors =
        g_vk.ctx.capabilities().optional_extensions.khr_push_descriptor && (vkCmdPushDescriptorSetKHR != nullptr);
    pcfg.use_push_descriptors = g_vk.use_push_descriptors;
    pcfg.log_cb = backend_log;
    if (!g_vk.pipes.init(&g_vk.ctx, pcfg)) {
        g_vk.res.shutdown();
        g_vk.ctx.shutdown();
        g_vk.init_failed = true;
        return false;
    }

    // Configure anisotropic filtering from GPU_ANISO / g_settings.aniso.
    {
        int want_aniso = g_settings.aniso;
        if (const char *ea = std::getenv("GPU_ANISO"); ea && *ea) {
            want_aniso = std::atoi(ea);
        }
        if (g_vk.ctx.capabilities().optional_features.sampler_anisotropy && want_aniso > 1) {
            VkPhysicalDeviceProperties pd_props{};
            vkGetPhysicalDeviceProperties(g_vk.ctx.physical_device(), &pd_props);
            const int max_a = static_cast<int>(pd_props.limits.maxSamplerAnisotropy);
            g_vk.aniso = std::clamp(want_aniso, 1, std::max(1, max_a));
        } else {
            g_vk.aniso = 1;
        }
    }

    // Load precompiled SPIR-V shaders (shaders.vkspv) and user cache, then pre-warm pipelines in background.
    {
        size_t bundled_spv = 0;
#ifdef __ANDROID__
        size_t asset_sz = 0;
        if (void *asset = SDL_LoadFile("shaders.vkspv", &asset_sz)) {
            bundled_spv = g_vk.pipes.load_vksp_bytes(asset, asset_sz);
            SDL_free(asset);
        }
#endif
        if (!g_game.dir.empty()) {
            bundled_spv += g_vk.pipes.load_vksp_file(g_game.dir + "/shaders.vkspv");
        }
        if (!g_save_base.empty()) {
            char tid[20];
            std::snprintf(tid, sizeof(tid), "%016llx", static_cast<unsigned long long>(g_game.program_id));
            g_vk.pipes.set_user_vksp_path(g_save_base + "/shadercache/" + tid + ".vkspv");
        }
        g_vk.pipe_list = gpu::load_shader_list("pipelines.bin", ".bin", gpu::kKeyMagic, gpu::kKeyVersion);
        if (!g_vk.pipe_list.items.empty()) {
            g_vk.pipes.prewarm_pipelines(g_vk.pipe_list.items,
                                         VK_FORMAT_R8G8B8A8_UNORM,
                                         VK_FORMAT_D24_UNORM_S8_UINT,
                                         VK_FORMAT_D24_UNORM_S8_UINT);
        }
        char msg[256];
        std::snprintf(msg,
                      sizeof(msg),
                      "vk_native: push_desc=%d aniso=%d scale=%d bundled_spv=%zu prewarm_pipes=%zu",
                      g_vk.use_push_descriptors ? 1 : 0,
                      g_vk.aniso,
                      g_vk.scale_val,
                      bundled_spv,
                      g_vk.pipe_list.items.size());
        backend_log("INFO", msg);
    }

    if (!g_vk.create_aux_objects()) {
        g_vk.destroy_aux_objects();
        g_vk.pipes.shutdown();
        g_vk.res.shutdown();
        g_vk.ctx.shutdown();
        g_vk.init_failed = true;
        return false;
    }

    std::atexit(vk_native_atexit);
    g_vk.initialized = true;
    backend_log("INFO", "vk_native HwBackend initialized (Vulkan 1.3 dynamicRendering + synchronization2)");
    return true;
}

void vk_native_flush(const gpu::RTConfig &rt, const gpu::MBatch &b) {
    if (!g_vk.initialized || b.empty() || b.cverts.empty() || b.idx.empty()) return;
    if (rt.color_fmt & 0x80u) return;
    std::lock_guard<std::mutex> lk(g_vk.mtx);

    const uint32_t scale = g_vk.effective_scale();
    const uint32_t scaled_w = rt.w * scale;
    const uint32_t scaled_h = rt.h * scale;

    // If any segment samples a previously rendered surface, flush pending GPU writes to guest RAM first.
    bool needs_surf_readback = false;
    for (size_t si = 0; si < b.segs.size() && !needs_surf_readback; ++si) {
        const gpu::DrawState &ds = *b.segs[si].ds;
        if (ds.skip || ds.shadow_mode || ds.gas || !ds.need_shade) continue;
        for (int tu = 0; tu < 3; ++tu) {
            if (ds.need_tex[tu] && ds.tex[tu].surf && !ds.tex[tu].null_tex) {
                needs_surf_readback = true;
                break;
            }
        }
    }
    if (needs_surf_readback && !g_vk.dirty_rts.empty()) {
        g_vk.submit_and_wait();
        for (const auto &r : g_vk.dirty_rts) {
            g_vk.res.readback_to_guest(r.paddr, r.w, r.h, r.fmt);
        }
        g_vk.dirty_rts.clear();
    }

    if (!g_vk.ensure_recording()) return;

    VkBuffer cv_buf = VK_NULL_HANDLE;
    VkDeviceSize cv_off = 0;
    const VkDeviceSize cv_bytes = b.cverts.size() * sizeof(gpu::OutVertex);
    if (!g_vk.res.staging().upload(b.cverts.data(), cv_bytes, 16, cv_buf, cv_off)) {
        return;
    }

    VkBuffer ix_buf = VK_NULL_HANDLE;
    VkDeviceSize ix_off = 0;
    const VkDeviceSize ix_bytes = b.idx.size() * sizeof(uint32_t);
    if (!g_vk.res.staging().upload(b.idx.data(), ix_bytes, 16, ix_buf, ix_off)) {
        return;
    }

    struct LutSlice {
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceSize off = 0;
        VkDeviceSize sz = 64;
    };
    std::unordered_map<const void *, LutSlice> lut_map;
    std::unordered_map<const void *, LutSlice> fog_map;

    bool uses_depth = false;
    for (const gpu::MSeg &seg : b.segs) {
        uses_depth |= seg.ds->depth_test || seg.ds->depth_write || seg.ds->stencil;
    }

    VkSurfaceEntry *color_rt =
        g_vk.res.acquire_render_target(g_vk.cmd, rt.color_addr, rt.w, rt.h, rt.color_fmt, scale);
    if (!color_rt) return;

    VkSurfaceEntry *depth_rt = nullptr;
    if (uses_depth && rt.depth_addr != 0) {
        depth_rt = g_vk.res.acquire_depth_target(g_vk.cmd, rt.depth_addr, rt.w, rt.h, rt.depth_fmt, scale);
    }

    struct SegTex {
        VkTextureEntry *t[3]{nullptr, nullptr, nullptr};
        VkTextureEntry *cube[5]{nullptr, nullptr, nullptr, nullptr, nullptr};
        VkSampler sm[3]{VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    };
    std::vector<SegTex> seg_texs(b.segs.size());
    for (size_t si = 0; si < b.segs.size(); ++si) {
        const gpu::DrawState &ds = *b.segs[si].ds;
        for (int tu = 0; tu < 3; ++tu) {
            seg_texs[si].sm[tu] = g_vk.default_sampler;
            const gpu::TexUnitState &t = ds.tex[tu];
            if (!ds.need_shade || !ds.need_tex[tu] || t.null_tex || t.w == 0 || t.h == 0) continue;
            uint32_t addr = 0;
            uint32_t fmt = 0;
            uint64_t thash = 0;
            if (t.surf) {
                addr = t.surf_addr;
                fmt = t.surf_fmt;
                thash = (static_cast<uint64_t>(addr) << 24) ^
                        (static_cast<uint64_t>(t.w) << 12) ^
                        static_cast<uint64_t>(t.h) ^
                        (static_cast<uint64_t>(fmt) << 40);
            } else if (t.face[0] != nullptr) {
                addr = t.face[0]->addr;
                fmt = t.face[0]->fmt;
                thash = t.face[0]->hash ? t.face[0]->hash
                                        : ((static_cast<uint64_t>(addr) << 24) ^
                                           (static_cast<uint64_t>(t.w) << 12) ^
                                           static_cast<uint64_t>(t.h) ^
                                           (static_cast<uint64_t>(fmt) << 40));
            } else {
                continue;
            }
            seg_texs[si].t[tu] = g_vk.res.acquire_texture(g_vk.cmd, addr, t.w, t.h, fmt, thash);
            seg_texs[si].sm[tu] = get_or_create_sampler(t);
            if (tu == 0 && (t.type == 1 || t.type == 4)) {
                for (int f = 1; f < 6; ++f) {
                    if (t.face[f] == nullptr) continue;
                    const uint64_t fhash = t.face[f]->hash
                                               ? t.face[f]->hash
                                               : ((static_cast<uint64_t>(t.face[f]->addr) << 24) ^
                                                  (static_cast<uint64_t>(t.w) << 12) ^
                                                  static_cast<uint64_t>(t.h) ^
                                                  (static_cast<uint64_t>(t.face[f]->fmt) << 40));
                    seg_texs[si].cube[f - 1] =
                        g_vk.res.acquire_texture(g_vk.cmd, t.face[f]->addr, t.w, t.h, t.face[f]->fmt, fhash);
                }
            }
        }
    }

    if (color_rt->layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        VulkanResources::transition_image(g_vk.cmd,
                                          color_rt->image,
                                          VK_IMAGE_ASPECT_COLOR_BIT,
                                          color_rt->layout,
                                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                          VK_ACCESS_2_MEMORY_WRITE_BIT,
                                          VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                          VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                                              VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        color_rt->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }

    if (depth_rt && depth_rt->layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) {
        VulkanResources::transition_image(g_vk.cmd,
                                          depth_rt->image,
                                          VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
                                          depth_rt->layout,
                                          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                          VK_ACCESS_2_MEMORY_WRITE_BIT,
                                          VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                              VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                                          VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                              VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        depth_rt->layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }

    VkRenderingAttachmentInfo color_att{};
    color_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color_att.imageView = color_rt->view;
    color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

    VkRenderingAttachmentInfo depth_att{};
    if (depth_rt) {
        depth_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        depth_att.imageView = depth_rt->view;
        depth_att.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depth_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depth_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }

    VkRenderingInfo rinfo{};
    rinfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rinfo.renderArea = {{0, 0}, {scaled_w, scaled_h}};
    rinfo.layerCount = 1;
    rinfo.colorAttachmentCount = 1;
    rinfo.pColorAttachments = &color_att;
    rinfo.pDepthAttachment = depth_rt ? &depth_att : nullptr;
    rinfo.pStencilAttachment = depth_rt ? &depth_att : nullptr;

    vkCmdBeginRendering(g_vk.cmd, &rinfo);

    const VkFormat depth_fmt = depth_rt ? depth_rt->vk_format : VK_FORMAT_UNDEFINED;
    const bool has_logic_op = g_vk.ctx.capabilities().optional_features.logic_op;
    const bool has_local_read = g_vk.ctx.capabilities().optional_extensions.khr_dynamic_rendering_local_read;
    const gpu::FsOptions fo{gpu::ShaderLang::GLSL, has_logic_op, 1};

    bool wrote_color = false;
    bool wrote_depth = false;

    for (size_t si = 0; si < b.segs.size(); ++si) {
        const gpu::MSeg &seg = b.segs[si];
        const gpu::DrawState &ds = *seg.ds;
        if (ds.skip || ds.shadow_mode || ds.gas) continue;

        const bool fetch = ds.need_shade && !gpu::fs_hw_blend(ds, fo);
        if (fetch && !has_local_read) continue;

        VkPipeline pipe = g_vk.pipes.get_or_create_pipeline(ds, color_rt->vk_format, depth_fmt, depth_fmt);
        if (pipe == VK_NULL_HANDLE) continue;

        vkCmdBindPipeline(g_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        VulkanPipelineCache::apply_dynamic_state(g_vk.cmd, ds, scaled_w, scaled_h, scale);

        VsPushConstants pc{};
        pc.rt[0] = static_cast<float>(rt.w);
        pc.rt[1] = static_cast<float>(rt.h);
        pc.rt[2] = ds.depth_scale;
        pc.rt[3] = ds.depth_offset;
        pc.vp[0] = ds.vp_hw;
        pc.vp[1] = ds.vp_hh;
        pc.vp[2] = ds.vp_x;
        pc.vp[3] = ds.vp_y;
        pc.clip[0] = ds.clip[0];
        pc.clip[1] = ds.clip[1];
        pc.clip[2] = ds.clip[2];
        pc.clip[3] = ds.clip[3];
        pc.flags[0] = ds.clip_enable ? 1u : 0u;
        pc.flags[1] = 0u;
        pc.flags[2] = ds.wbuffer ? 1u : 0u;
        pc.flags[3] = 0u;
        vkCmdPushConstants(g_vk.cmd,
                           g_vk.pipes.pipeline_layout(),
                           VK_SHADER_STAGE_VERTEX_BIT,
                           0,
                           sizeof(VsPushConstants),
                           &pc);

        gpu::Uni uni{};
        gpu::fill_uniforms(uni, ds, rt, scale);
        VkBuffer ubuf = VK_NULL_HANDLE;
        VkDeviceSize uoff = 0;
        if (!g_vk.res.staging().upload(&uni, sizeof(uni), 256, ubuf, uoff)) continue;

        VkBuffer lut_buf = g_vk.dummy_buf;
        VkDeviceSize lut_off = 0;
        VkDeviceSize lut_sz = 64;
        if (ds.lighting && ds.light.luts) {
            const void *lk = ds.light.luts.get();
            auto it = lut_map.find(lk);
            if (it == lut_map.end()) {
                lut_sz = sizeof(gpu::LightLuts);
                if (!g_vk.res.staging().upload(ds.light.luts->vd, lut_sz, 256, lut_buf, lut_off)) continue;
                lut_map.emplace(lk, LutSlice{lut_buf, lut_off, lut_sz});
            } else {
                lut_buf = it->second.buf;
                lut_off = it->second.off;
                lut_sz = it->second.sz;
            }
        }

        VkBuffer fog_buf = g_vk.dummy_buf;
        VkDeviceSize fog_off = 0;
        VkDeviceSize fog_sz = 64;
        if (ds.fog && ds.fog_lut) {
            const void *fk = ds.fog_lut.get();
            auto it = fog_map.find(fk);
            if (it == fog_map.end()) {
                fog_sz = sizeof(gpu::FogLut);
                if (!g_vk.res.staging().upload(ds.fog_lut->vd, fog_sz, 256, fog_buf, fog_off)) continue;
                fog_map.emplace(fk, LutSlice{fog_buf, fog_off, fog_sz});
            } else {
                fog_buf = it->second.buf;
                fog_off = it->second.off;
                fog_sz = it->second.sz;
            }
        }

        const VkDescriptorBufferInfo ubo_info{ubuf, uoff, sizeof(gpu::Uni)};
        const VkDescriptorBufferInfo lut_info{lut_buf, lut_off, lut_sz};
        const VkDescriptorBufferInfo fog_info{fog_buf, fog_off, fog_sz};
        const VkDescriptorBufferInfo gv_info{g_vk.dummy_buf, 0, 64};
        const VkDescriptorBufferInfo cv_info{cv_buf, cv_off, cv_bytes};
        const VkDescriptorBufferInfo ix_info{ix_buf, ix_off, ix_bytes};

        std::array<VkDescriptorImageInfo, 3> tex_infos{};
        std::array<VkDescriptorImageInfo, 3> smp_infos{};
        for (int tu = 0; tu < 3; ++tu) {
            VkImageView view = (seg_texs[si].t[tu] && seg_texs[si].t[tu]->view != VK_NULL_HANDLE)
                                   ? seg_texs[si].t[tu]->view
                                   : g_vk.fallback_view;
            tex_infos[tu] = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            smp_infos[tu] = {seg_texs[si].sm[tu], VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        }
        std::array<VkDescriptorImageInfo, 5> cube_infos{};
        for (int f = 0; f < 5; ++f) {
            VkImageView fview = (seg_texs[si].cube[f] && seg_texs[si].cube[f]->view != VK_NULL_HANDLE)
                                    ? seg_texs[si].cube[f]->view
                                    : tex_infos[0].imageView;
            cube_infos[f] = {VK_NULL_HANDLE, fview, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        }
        const VkDescriptorImageInfo dst_info{VK_NULL_HANDLE, color_rt->view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};

        std::array<VkWriteDescriptorSet, 18> writes{};
        uint32_t nw = 0;
        writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubo_info, nullptr};
        writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &lut_info, nullptr};
        writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &fog_info, nullptr};
        for (int tu = 0; tu < 3; ++tu) {
            writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, static_cast<uint32_t>(3 + tu), 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &tex_infos[tu], nullptr, nullptr};
            writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, static_cast<uint32_t>(6 + tu), 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &smp_infos[tu], nullptr, nullptr};
        }
        for (int f = 0; f < 5; ++f) {
            writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, static_cast<uint32_t>(9 + f), 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &cube_infos[f], nullptr, nullptr};
        }
        if (fetch) {
            writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 14, 0, 1, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, &dst_info, nullptr, nullptr};
        }
        writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 15, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &gv_info, nullptr};
        writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 16, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &cv_info, nullptr};
        writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 17, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &ix_info, nullptr};

        if (g_vk.use_push_descriptors) {
            vkCmdPushDescriptorSetKHR(g_vk.cmd,
                                      VK_PIPELINE_BIND_POINT_GRAPHICS,
                                      g_vk.pipes.pipeline_layout(),
                                      0,
                                      nw,
                                      writes.data());
        } else {
            VkDescriptorSetLayout dsl = g_vk.pipes.descriptor_set_layout();
            VkDescriptorSetAllocateInfo dsai{};
            dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            dsai.descriptorPool = g_vk.desc_pool;
            dsai.descriptorSetCount = 1;
            dsai.pSetLayouts = &dsl;
            VkDescriptorSet dset = VK_NULL_HANDLE;
            if (vkAllocateDescriptorSets(g_vk.ctx.device(), &dsai, &dset) != VK_SUCCESS) continue;
            for (uint32_t wi = 0; wi < nw; ++wi) writes[wi].dstSet = dset;
            vkUpdateDescriptorSets(g_vk.ctx.device(), nw, writes.data(), 0, nullptr);
            vkCmdBindDescriptorSets(g_vk.cmd,
                                    VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    g_vk.pipes.pipeline_layout(),
                                    0,
                                    1,
                                    &dset,
                                    0,
                                    nullptr);
        }

        if (fetch) {
            VkMemoryBarrier2 mb{};
            mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
            mb.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            mb.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
            mb.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
            mb.dstAccessMask = VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
            VkDependencyInfo di{};
            di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            di.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
            di.memoryBarrierCount = 1;
            di.pMemoryBarriers = &mb;
            vkCmdPipelineBarrier2(g_vk.cmd, &di);
        }

        vkCmdDraw(g_vk.cmd, seg.count, 1, seg.first, 0);
        if (ds.color_write) wrote_color = true;
        if (ds.depth_write || (ds.stencil && ds.st_mask_w)) wrote_depth = true;
    }

    vkCmdEndRendering(g_vk.cmd);

    if (wrote_color) {
        color_rt->gpu_dirty = true;
        track_dirty_rt(rt.color_addr, rt.w, rt.h, rt.color_fmt);
    }
    if (depth_rt && wrote_depth) depth_rt->gpu_dirty = true;
}

void vk_native_end_list() {
    std::lock_guard<std::mutex> lk(g_vk.mtx);
    if (!g_vk.initialized) return;
    g_vk.submit_and_wait();
}

void vk_native_writeback_all() {
    std::lock_guard<std::mutex> lk(g_vk.mtx);
    if (!g_vk.initialized) return;
    g_vk.submit_and_wait();
    for (const auto &r : g_vk.dirty_rts) {
        g_vk.res.readback_to_guest(r.paddr, r.w, r.h, r.fmt);
    }
    g_vk.dirty_rts.clear();
}

void vk_native_guest_read(u32 paddr, u32 size) {
    std::lock_guard<std::mutex> lk(g_vk.mtx);
    if (!g_vk.initialized) return;
    g_vk.submit_and_wait();
    const uint64_t end = static_cast<uint64_t>(paddr) + size;
    for (auto it = g_vk.dirty_rts.begin(); it != g_vk.dirty_rts.end();) {
        const uint32_t bpp = color_format_bytes(it->fmt);
        const uint64_t r_end = static_cast<uint64_t>(it->paddr) + static_cast<uint64_t>(it->w) * it->h * bpp;
        if (size == 0 || (it->paddr < end && paddr < r_end)) {
            g_vk.res.readback_to_guest(it->paddr, it->w, it->h, it->fmt);
            it = g_vk.dirty_rts.erase(it);
        } else {
            ++it;
        }
    }
}

void vk_native_guest_written(u32 paddr, u32 size, bool /*definite*/) {
    std::lock_guard<std::mutex> lk(g_vk.mtx);
    if (!g_vk.initialized) return;
    g_vk.submit_and_wait();
    const uint64_t end = static_cast<uint64_t>(paddr) + size;
    for (auto it = g_vk.dirty_rts.begin(); it != g_vk.dirty_rts.end();) {
        const uint32_t bpp = color_format_bytes(it->fmt);
        const uint64_t r_end = static_cast<uint64_t>(it->paddr) + static_cast<uint64_t>(it->w) * it->h * bpp;
        if (it->paddr < end && paddr < r_end) {
            it = g_vk.dirty_rts.erase(it);
        } else {
            ++it;
        }
    }
    g_vk.res.invalidate_range(paddr, size);
}

void vk_native_guest_prewrite(u32 paddr, u32 size) {
    vk_native_guest_written(paddr, size, true);
}

bool vk_native_gpu_transfer(u32 in_paddr, u32 out_paddr, u32 in_dims, u32 out_dims, u32 flags) {
    if ((flags & 8u) != 0 || ((flags >> 24) & 3u) != 0 || ((flags >> 2) & 1u) != 0) return false;
    const u32 in_fmt = (flags >> 8) & 7u;
    const u32 out_fmt = (flags >> 12) & 7u;
    if (in_fmt > 4 || out_fmt > 4) return false;
    const u32 in_w = in_dims & 0xffffu, in_h = in_dims >> 16;
    const u32 out_w = out_dims & 0xffffu, out_h = out_dims >> 16;

    std::lock_guard<std::mutex> lk(g_vk.mtx);
    if (!g_vk.initialized) return false;
    if (!g_vk.res.has_surface_for(in_paddr, in_w, in_h)) return false;
    if (!g_vk.ensure_recording()) return false;
    if (!g_vk.res.gpu_display_transfer(g_vk.cmd, in_paddr, out_paddr, in_w, in_h, out_w, out_h, (flags & 1u) != 0)) {
        return false;
    }
    g_vk.submit_and_wait();
    return true;
}

bool vk_native_surface_for(u32 addr, u32 w, u32 h, u32 /*fmt*/) {
    std::lock_guard<std::mutex> lk(g_vk.mtx);
    if (!g_vk.initialized) return false;
    return g_vk.res.has_surface_for(addr, w, h);
}

bool vk_native_get_display_image_for(u32 fb_paddr, u32 stride, u32 lines, const u32 **rgba, int *w, int *h) {
    std::lock_guard<std::mutex> lk(g_vk.mtx);
    if (!g_vk.initialized) return false;
    g_vk.submit_and_wait();

    uint64_t ver = 0;
    int ow = 0, oh = 0;
    if (g_vk.res.get_display_rgba_fast(fb_paddr, lines, g_vk.display_rgba, ow, oh, ver)) {
        *rgba = g_vk.display_rgba.data();
        *w = ow;
        *h = oh;
        return true;
    }

    for (const auto &r : g_vk.dirty_rts) {
        g_vk.res.readback_to_guest(r.paddr, r.w, r.h, r.fmt);
    }
    g_vk.dirty_rts.clear();

    const uint32_t fmt = (stride >= 240u * 4u) ? 0u : (stride >= 240u * 3u ? 1u : (stride >= 240u * 2u ? 2u : 1u));
    if (!g_vk.res.display_image_from_fb(fb_paddr, stride, lines, fmt, g_vk.display_rgba, ow, oh)) {
        return false;
    }
    *rgba = g_vk.display_rgba.data();
    *w = ow;
    *h = oh;
    return true;
}

u64 vk_native_use_display_image(u32 fb_paddr,
                                u32 /*stride*/,
                                u32 lines,
                                u64 have,
                                const std::function<void(const gpu::ScreenImage &)> &fn) {
    std::lock_guard<std::mutex> lk(g_vk.mtx);
    if (!g_vk.initialized) return 0;
    if (!g_vk.res.has_display_surface(fb_paddr, lines)) return 0;

    int w = 0, h = 0;
    uint64_t ver = 0;
    if (!g_vk.res.get_display_rgba_fast(fb_paddr, lines, g_vk.fast_rgba, w, h, ver)) {
        return 0;
    }
    if (ver != have && !g_vk.fast_rgba.empty()) {
        gpu::ScreenImage si{};
        si.px = g_vk.fast_rgba.data();
        si.w = w;
        si.h = h;
        si.pitch = w;
        fn(si);
    }
    return ver;
}

bool vk_native_get_display_image(int /*screen*/, const u32 ** /*rgba*/, int * /*w*/, int * /*h*/) {
    return false;
}

const gpu::HwBackend kVkNativeBackend = {
    .name = "vk_native",
    .init = vk_native_init,
    .flush = vk_native_flush,
    .vs_kernel = [](const gpu::ShaderProgram *, u32, const gpu::ShaderSetup &) -> const void * { return nullptr; },
    .guest_read = vk_native_guest_read,
    .guest_written = vk_native_guest_written,
    .guest_prewrite = vk_native_guest_prewrite,
    .writeback_all = vk_native_writeback_all,
    .poll = []() {},
    .texture_copy = [](u32, u32, u32, u32, u32, u32, u32) { return false; },
    .gpu_transfer = vk_native_gpu_transfer,
    .surface_for = vk_native_surface_for,
    .end_list = vk_native_end_list,
    .defer_transfer = [](u32, u32, u32, u32, u32, u32) { return false; },
    .display_transfer = [](u32, u32, u32, u32, u32) {},
    .gpu_made = [](u32, u32) { return false; },
    .note_gpu_output = [](u32, u32) {},
    .get_display_image_for = vk_native_get_display_image_for,
    .use_display_image = vk_native_use_display_image,
    .get_display_image = vk_native_get_display_image,
    .set_scale = [](int s) {
        g_vk.scale_auto = (s == 0);
        g_vk.scale_val = (s == 0) ? 2 : std::clamp(s, 1, 4);
    },
    .scale = []() { return g_vk.scale_val; },
    .scale_is_auto = []() { return g_vk.scale_auto; },
    .busy = []() { return 0.0f; },
    .set_texture_filter = [](int m) { g_vk.tex_filter = m; },
    .texture_filter_count = []() { return 1; },
    .texture_filter_name = [](int) { return "Off"; },
    .set_clear_after_top_transfer = [](bool) {},
    .set_key_black_bottom = [](bool) {},
    .emit_shaders = nullptr,
    .present_device = nullptr,
    .present_image_create = nullptr,
    .present_image_destroy = nullptr,
    .present_hold = nullptr,
    .present_images_done = nullptr,
};

}  // namespace

const gpu::HwBackend *vk_native_backend() {
    return &kVkNativeBackend;
}

VulkanPipelineCache *active_pipeline_cache() {
    return g_vk.initialized ? &g_vk.pipes : nullptr;
}

}  // namespace vk_native
