// Vulkan 1.3 dynamic rendering graphics pipeline cache, descriptor set layout,
// and shaderc GLSL 450 -> SPIR-V 1.3 compiler/cache for PICA200 draws.
#pragma once

#include <volk.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "gpu/fsgen.h"
#include "gpu/pica.h"
#include "vk_context.h"

struct shaderc_compiler;

namespace vk_native {

// Push constants consumed by the PICA200 vertex shader.
struct alignas(16) VsPushConstants {
    float rt[4];       // render target width, height, depth_scale, depth_offset
    float vp[4];       // viewport half_w, half_h, x, y
    float clip[4];     // user clip plane (a, b, c, d)
    uint32_t flags[4]; // x: clip_enable, y: flip_y, z: wbuffer, w: reserved
};
static_assert(sizeof(VsPushConstants) == 64);

using SpirvLookupFn = std::vector<uint32_t> (*)(const gpu::DrawState &ds);

struct PipelineConfig {
    VkFormat default_color_format = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormat default_depth_format = VK_FORMAT_D24_UNORM_S8_UINT;
    VkFormat default_stencil_format = VK_FORMAT_D24_UNORM_S8_UINT;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    bool use_push_descriptors = false;
    std::string pipeline_cache_path;
    LogCallback log_cb = nullptr;
    SpirvLookupFn spirv_lookup = nullptr;
};

enum class ShaderStage {
    Vertex = 0,
    Fragment = 1,
    Compute = 2,
};

struct CachedSpirv {
    uint64_t hash = 0;
    ShaderStage stage = ShaderStage::Vertex;
    std::string name;
    std::vector<uint32_t> words;
};

class VulkanPipelineCache {
public:
    VulkanPipelineCache() = default;
    ~VulkanPipelineCache();

    VulkanPipelineCache(const VulkanPipelineCache &) = delete;
    VulkanPipelineCache &operator=(const VulkanPipelineCache &) = delete;

    // Initializes VkDescriptorSetLayout, VkPipelineLayout, VkPipelineCache, and
    // compiles the shared PICA200 vertex shader to Vulkan 1.3 SPIR-V.
    bool init(const VulkanContext *ctx, const PipelineConfig &config = {});
    void shutdown();

    bool is_valid() const noexcept { return ctx_ != nullptr && layout_ != VK_NULL_HANDLE; }

    VkDescriptorSetLayout descriptor_set_layout() const noexcept { return dsl_; }
    VkPipelineLayout pipeline_layout() const noexcept { return layout_; }
    VkPipelineCache vk_pipeline_cache() const noexcept { return pcache_; }
    VkShaderModule vertex_shader_module() const noexcept { return vs_module_; }

    // Generates the Vulkan 1.3 GLSL 450 vertex shader matching gpu::OutVertex and gpu::gen_fs inputs.
    static std::string generate_vertex_shader_glsl(bool use_clip_distance);

    // Generates the Vulkan 1.3 GLSL 450 fragment shader via gpu::gen_fs().
    std::string generate_fragment_shader_glsl(const gpu::DrawState &ds) const;

    // Compiles GLSL 450 -> Vulkan 1.3 SPIR-V via shaderc::Compiler, cached in memory by XXH64.
    std::vector<uint32_t> compile_glsl(const std::string &src,
                                       ShaderStage stage,
                                       const char *name);

    // Creates a VkShaderModule from SPIR-V words (returns VK_NULL_HANDLE on failure).
    VkShaderModule create_shader_module(const std::vector<uint32_t> &spirv) const;

    // Returns (or creates and caches) a Vulkan 1.3 dynamic rendering VkPipeline for `ds`.
    VkPipeline get_or_create_pipeline(const gpu::DrawState &ds,
                                      VkFormat color_format = VK_FORMAT_UNDEFINED,
                                      VkFormat depth_format = VK_FORMAT_UNDEFINED,
                                      VkFormat stencil_format = VK_FORMAT_UNDEFINED);

    // Saves VkPipelineCache data to disk (if pipeline_cache_path was configured or passed).
    bool save_pipeline_cache(const std::string &path = "") const;

    // Loads precompiled Vulkan 1.3 SPIR-V bundles (shaders.vkspv format: "VKSP" v1).
    size_t load_vksp_bytes(const void *data, size_t size);
    size_t load_vksp_file(const std::string &path);
    void set_user_vksp_path(const std::string &path);

    // Pre-warms known pipeline keys (from pipelines.bin) in background worker threads.
    void prewarm_pipelines(const std::vector<std::string> &keys,
                           VkFormat color_format = VK_FORMAT_UNDEFINED,
                           VkFormat depth_format = VK_FORMAT_UNDEFINED,
                           VkFormat stencil_format = VK_FORMAT_UNDEFINED);

    // Validation helpers: inspect or dump all cached SPIR-V binaries for `spirv-val`.
    std::vector<CachedSpirv> get_cached_spirv() const;
    bool dump_spirv_for_validation(const std::string &dir) const;

    size_t spirv_cache_size() const;
    size_t pipeline_cache_size() const;

    // PICA200 -> Vulkan state translation helpers (also usable for dynamic state commands).
    static VkBlendFactor to_vk_blend_factor(uint8_t pica_factor);
    static VkBlendOp to_vk_blend_op(uint8_t pica_op);
    static VkLogicOp to_vk_logic_op(uint8_t pica_logic_op);
    static VkCompareOp to_vk_compare_op(uint8_t pica_func);
    static VkStencilOp to_vk_stencil_op(uint8_t pica_op);
    static VkCullModeFlags to_vk_cull_mode(uint32_t pica_cull);
    static VkFrontFace to_vk_front_face(uint32_t pica_cull);

    // Records Vulkan 1.3 extended dynamic state commands for `ds` on `cmd`.
    static void apply_dynamic_state(VkCommandBuffer cmd,
                                    const gpu::DrawState &ds,
                                    uint32_t render_width,
                                    uint32_t render_height,
                                    uint32_t scale = 1);

private:
    bool create_layouts();
    bool create_pipeline_cache();
    bool load_pipeline_cache_bytes(const std::string &path, std::vector<uint8_t> &out) const;

    const VulkanContext *ctx_ = nullptr;
    PipelineConfig config_{};

    VkDescriptorSetLayout dsl_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipelineCache pcache_ = VK_NULL_HANDLE;
    VkShaderModule vs_module_ = VK_NULL_HANDLE;

    mutable std::mutex compiler_mtx_;
    struct shaderc_compiler *compiler_ = nullptr;

    mutable std::mutex spirv_mtx_;
    std::unordered_map<uint64_t, CachedSpirv> spirv_cache_;
    std::FILE *spv_log_ = nullptr;

    mutable std::mutex pipe_mtx_;
    std::unordered_map<uint64_t, VkPipeline> pipelines_;
    std::atomic<bool> shutting_down_{false};
};

}  // namespace vk_native
