#include "vk_pipeline.h"

#include <shaderc/shaderc.h>

#include <algorithm>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>
#include <utility>

#define XXH_INLINE_ALL
#include "xxhash/xxhash.h"

namespace fs = std::filesystem;

namespace vk_native {

namespace {

void default_log(const char *level, const char *msg) {
    std::fprintf(stderr, "[vk_pipeline][%s] %s\n", level, msg);
}

void emit_log(LogCallback cb, const char *level, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    (cb ? cb : default_log)(level, buf);
}

shaderc_shader_kind to_shaderc_kind(ShaderStage stage) {
    switch (stage) {
        case ShaderStage::Vertex: return shaderc_vertex_shader;
        case ShaderStage::Fragment: return shaderc_fragment_shader;
        case ShaderStage::Compute: return shaderc_compute_shader;
    }
    return shaderc_vertex_shader;
}

const char *stage_tag(ShaderStage stage) {
    switch (stage) {
        case ShaderStage::Vertex: return "vert";
        case ShaderStage::Fragment: return "frag";
        case ShaderStage::Compute: return "comp";
    }
    return "spv";
}

uint64_t hash_spirv_key(const std::string &src, ShaderStage stage) {
    // Matches shaders.vkspv / vulkan.cpp spv_key(): fnv64(src) ^ ((uint64_t)shaderc_kind << 56).
    return gpu::fnv64(src) ^ (static_cast<uint64_t>(static_cast<uint32_t>(to_shaderc_kind(stage))) << 56);
}

uint64_t hash_pipeline_key(const std::string &fs_key_str,
                           VkFormat color_fmt,
                           VkFormat depth_fmt,
                           VkFormat stencil_fmt,
                           VkSampleCountFlagBits samples,
                           bool logic_op_enabled) {
    XXH64_state_t state;
    XXH64_reset(&state, 0x50495045u);
    XXH64_update(&state, fs_key_str.data(), fs_key_str.size());
    const uint32_t meta[5] = {
        static_cast<uint32_t>(color_fmt),
        static_cast<uint32_t>(depth_fmt),
        static_cast<uint32_t>(stencil_fmt),
        static_cast<uint32_t>(samples),
        logic_op_enabled ? 1u : 0u,
    };
    XXH64_update(&state, meta, sizeof(meta));
    return static_cast<uint64_t>(XXH64_digest(&state));
}

}  // namespace

VulkanPipelineCache::~VulkanPipelineCache() {
    shutdown();
}

bool VulkanPipelineCache::init(const VulkanContext *ctx, const PipelineConfig &config) {
    shutdown();
    if (!ctx || !ctx->is_valid()) {
        emit_log(config.log_cb, "ERROR", "init failed: invalid VulkanContext");
        return false;
    }
    ctx_ = ctx;
    config_ = config;
    shutting_down_.store(false, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lk(compiler_mtx_);
        compiler_ = shaderc_compiler_initialize();
    }

    if (!create_layouts()) {
        shutdown();
        return false;
    }
    if (!create_pipeline_cache()) {
        shutdown();
        return false;
    }

    const bool use_clip_dist = ctx_->capabilities().optional_features.shader_clip_distance;
    const std::string vs_src = generate_vertex_shader_glsl(use_clip_dist);
    const std::vector<uint32_t> vs_spv = compile_glsl(vs_src, ShaderStage::Vertex, "pica_vertex");
    if (vs_spv.empty()) {
        shutdown();
        return false;
    }
    vs_module_ = create_shader_module(vs_spv);
    if (vs_module_ == VK_NULL_HANDLE) {
        shutdown();
        return false;
    }

    return true;
}

void VulkanPipelineCache::shutdown() {
    shutting_down_.store(true, std::memory_order_release);
    if (ctx_ && ctx_->is_valid()) {
        const VkDevice dev = ctx_->device();
        {
            std::lock_guard<std::mutex> lk(pipe_mtx_);
            for (auto &kv : pipelines_) {
                if (kv.second != VK_NULL_HANDLE) {
                    vkDestroyPipeline(dev, kv.second, nullptr);
                }
            }
            pipelines_.clear();
        }
        if (vs_module_ != VK_NULL_HANDLE) {
            vkDestroyShaderModule(dev, vs_module_, nullptr);
            vs_module_ = VK_NULL_HANDLE;
        }
        if (pcache_ != VK_NULL_HANDLE) {
            vkDestroyPipelineCache(dev, pcache_, nullptr);
            pcache_ = VK_NULL_HANDLE;
        }
        if (layout_ != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(dev, layout_, nullptr);
            layout_ = VK_NULL_HANDLE;
        }
        if (dsl_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(dev, dsl_, nullptr);
            dsl_ = VK_NULL_HANDLE;
        }
    }
    {
        std::lock_guard<std::mutex> lk(spirv_mtx_);
        spirv_cache_.clear();
        if (spv_log_) {
            std::fclose(spv_log_);
            spv_log_ = nullptr;
        }
    }
    {
        std::lock_guard<std::mutex> lk(compiler_mtx_);
        if (compiler_) {
            shaderc_compiler_release(compiler_);
            compiler_ = nullptr;
        }
    }
    ctx_ = nullptr;
}

bool VulkanPipelineCache::create_layouts() {
    const VkDevice dev = ctx_->device();

    // Matches gpu::gen_fs() and kVkVertexGLSL descriptor bindings (set 0, bindings 0..17):
    //   0:      Uni UBO (fragment)
    //   1..2:   Lighting LUT & Fog LUT SSBOs (fragment)
    //   3..5:   Textures t0..t2 (SAMPLED_IMAGE, fragment)
    //   6..8:   Samplers s0..s2 (SAMPLER, fragment)
    //   9..13:  Cube faces f1..f5 (SAMPLED_IMAGE, fragment)
    //   14:     Programmable blend input attachment dst_in (INPUT_ATTACHMENT, fragment)
    //   15..17: Vertex SSBOs GV, CV, IX (STORAGE_BUFFER, vertex)
    VkDescriptorSetLayoutBinding bindings[18]{};
    for (uint32_t i = 0; i < 18; ++i) {
        VkDescriptorType type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        VkShaderStageFlags stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        if (i == 0) {
            type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        } else if (i == 1 || i == 2) {
            type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        } else if (i >= 6 && i <= 8) {
            type = VK_DESCRIPTOR_TYPE_SAMPLER;
        } else if (i == 14) {
            type = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        } else if (i >= 15) {
            type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            stage = VK_SHADER_STAGE_VERTEX_BIT;
        }
        bindings[i].binding = i;
        bindings[i].descriptorType = type;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = stage;
        bindings[i].pImmutableSamplers = nullptr;
    }

    VkDescriptorSetLayoutCreateInfo dsl_ci{};
    dsl_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    if (config_.use_push_descriptors && ctx_->capabilities().optional_extensions.khr_push_descriptor) {
        dsl_ci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    }
    dsl_ci.bindingCount = 18;
    dsl_ci.pBindings = bindings;

    if (vkCreateDescriptorSetLayout(dev, &dsl_ci, nullptr, &dsl_) != VK_SUCCESS) {
        emit_log(config_.log_cb, "ERROR", "vkCreateDescriptorSetLayout failed");
        return false;
    }

    VkPushConstantRange push_range{};
    push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    push_range.offset = 0;
    push_range.size = sizeof(VsPushConstants);

    VkPipelineLayoutCreateInfo pl_ci{};
    pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl_ci.setLayoutCount = 1;
    pl_ci.pSetLayouts = &dsl_;
    pl_ci.pushConstantRangeCount = 1;
    pl_ci.pPushConstantRanges = &push_range;

    if (vkCreatePipelineLayout(dev, &pl_ci, nullptr, &layout_) != VK_SUCCESS) {
        emit_log(config_.log_cb, "ERROR", "vkCreatePipelineLayout failed");
        return false;
    }
    return true;
}

bool VulkanPipelineCache::load_pipeline_cache_bytes(const std::string &path,
                                                    std::vector<uint8_t> &out) const {
    out.clear();
    if (path.empty()) return false;
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const std::streamsize sz = in.tellg();
    if (sz <= 0) return false;
    in.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz));
    if (!in.read(reinterpret_cast<char *>(out.data()), sz)) {
        out.clear();
        return false;
    }
    return true;
}

bool VulkanPipelineCache::create_pipeline_cache() {
    std::vector<uint8_t> initial_data;
    load_pipeline_cache_bytes(config_.pipeline_cache_path, initial_data);

    VkPipelineCacheCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    ci.initialDataSize = initial_data.size();
    ci.pInitialData = initial_data.empty() ? nullptr : initial_data.data();

    if (vkCreatePipelineCache(ctx_->device(), &ci, nullptr, &pcache_) != VK_SUCCESS) {
        ci.initialDataSize = 0;
        ci.pInitialData = nullptr;
        if (vkCreatePipelineCache(ctx_->device(), &ci, nullptr, &pcache_) != VK_SUCCESS) {
            emit_log(config_.log_cb, "ERROR", "vkCreatePipelineCache failed");
            return false;
        }
    }
    return true;
}

bool VulkanPipelineCache::save_pipeline_cache(const std::string &path) const {
    if (!ctx_ || !ctx_->is_valid() || pcache_ == VK_NULL_HANDLE) return false;
    const std::string target = path.empty() ? config_.pipeline_cache_path : path;
    if (target.empty()) return false;

    size_t size = 0;
    if (vkGetPipelineCacheData(ctx_->device(), pcache_, &size, nullptr) != VK_SUCCESS || size == 0) {
        return false;
    }
    std::vector<uint8_t> data(size);
    if (vkGetPipelineCacheData(ctx_->device(), pcache_, &size, data.data()) != VK_SUCCESS) {
        return false;
    }

    std::error_code ec;
    const fs::path target_path(target);
    if (target_path.has_parent_path()) {
        fs::create_directories(target_path.parent_path(), ec);
    }
    const std::string tmp = target + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(size));
        if (!out.good()) return false;
    }
    fs::rename(tmp, target_path, ec);
    return !ec;
}

size_t VulkanPipelineCache::load_vksp_bytes(const void *data, size_t size) {
    if (!data || size < 8) return 0;
    const auto *p = static_cast<const uint8_t *>(data);
    uint32_t magic = 0, ver = 0;
    std::memcpy(&magic, p, 4);
    std::memcpy(&ver, p + 4, 4);
    constexpr uint32_t kVkspMagic = 0x50534B56u;  // "VKSP"
    constexpr uint32_t kVkspVersion = 1u;
    if (magic != kVkspMagic || ver != kVkspVersion) return 0;

    size_t off = 8;
    size_t loaded = 0;
    std::lock_guard<std::mutex> lk(spirv_mtx_);
    while (off + 12 <= size) {
        uint64_t key = 0;
        uint32_t words = 0;
        std::memcpy(&key, p + off, 8);
        std::memcpy(&words, p + off + 8, 4);
        off += 12;
        const size_t bytes = static_cast<size_t>(words) * 4u;
        if (!words || off + bytes > size) break;
        std::vector<uint32_t> spv(words);
        std::memcpy(spv.data(), p + off, bytes);
        const auto stage = static_cast<ShaderStage>((key >> 56) == static_cast<uint64_t>(shaderc_vertex_shader)
                                                        ? ShaderStage::Vertex
                                                        : ShaderStage::Fragment);
        spirv_cache_.emplace(key, CachedSpirv{key, stage, "vksp", std::move(spv)});
        off += bytes;
        ++loaded;
    }
    return loaded;
}

size_t VulkanPipelineCache::load_vksp_file(const std::string &path) {
    if (path.empty()) return 0;
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return 0;
    const std::streamsize sz = in.tellg();
    if (sz <= 8) return 0;
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!in.read(reinterpret_cast<char *>(buf.data()), sz)) return 0;
    return load_vksp_bytes(buf.data(), buf.size());
}

void VulkanPipelineCache::set_user_vksp_path(const std::string &path) {
    if (path.empty()) return;
    std::error_code ec;
    const fs::path p(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);

    const size_t existing = load_vksp_file(path);
    std::lock_guard<std::mutex> lk(spirv_mtx_);
    if (spv_log_) {
        std::fclose(spv_log_);
        spv_log_ = nullptr;
    }
    if (existing == 0) {
        spv_log_ = std::fopen(path.c_str(), "wb");
        if (spv_log_) {
            const uint32_t hdr[2] = {0x50534B56u, 1u};
            std::fwrite(hdr, 4, 2, spv_log_);
            std::fflush(spv_log_);
        }
    } else {
        spv_log_ = std::fopen(path.c_str(), "ab");
    }
}

void VulkanPipelineCache::prewarm_pipelines(const std::vector<std::string> &keys,
                                            VkFormat color_format,
                                            VkFormat depth_format,
                                            VkFormat stencil_format) {
    if (keys.empty() || !is_valid()) return;
    const unsigned hw = std::thread::hardware_concurrency();
    const size_t num_workers = std::clamp<size_t>(hw ? hw / 2 : 2, 1, 4);
    auto shared_keys = std::make_shared<std::vector<std::string>>(keys);
    auto next_idx = std::make_shared<std::atomic<size_t>>(0);

    for (size_t w = 0; w < num_workers; ++w) {
        std::thread([this, shared_keys, next_idx, color_format, depth_format, stencil_format]() {
            for (;;) {
                if (shutting_down_.load(std::memory_order_acquire) || !is_valid()) break;
                const size_t idx = next_idx->fetch_add(1, std::memory_order_relaxed);
                if (idx >= shared_keys->size()) break;
                const gpu::DrawState ds = gpu::decode_key((*shared_keys)[idx]);
                get_or_create_pipeline(ds, color_format, depth_format, stencil_format);
            }
        }).detach();
    }
}

std::string VulkanPipelineCache::generate_vertex_shader_glsl(bool use_clip_distance) {
    std::string src = R"(#version 450

layout(std430, set = 0, binding = 15) readonly buffer GV { float gv[]; };
layout(std430, set = 0, binding = 16) readonly buffer CV { float cv[]; };
layout(std430, set = 0, binding = 17) readonly buffer IX { uint idx[]; };

layout(push_constant) uniform VsDraw {
    vec4 rt;     // w, h, depth_scale, depth_offset
    vec4 vp;     // vp_hw, vp_hh, vp_x, vp_y
    vec4 clip;   // user clip plane
    uvec4 flags; // x: clip_enable, y: flip_y, z: wbuffer, w: reserved
} D;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec4 v_tc01;
layout(location = 2) out vec4 v_tc2w;
layout(location = 3) out vec4 v_quat;
layout(location = 4) out vec4 v_view;
layout(location = 5) out vec2 v_zw;
)";

    if (use_clip_distance) {
        src += "out gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[4]; };\n";
    } else {
        src += "out gl_PerVertex { vec4 gl_Position; };\n";
    }

    src += R"(
float round_away(float x) {
    const float a = abs(x);
    float r = floor(a);
    r += (a - r >= 0.5) ? 1.0 : 0.0;
    return x < 0.0 ? -r : r;
}

float V(uint i, uint k) {
    return (i & 0x80000000u) != 0u ? cv[(i & 0x7fffffffu) * 24u + k] : gv[i * 24u + k];
}

void main() {
    const uint vid = uint(gl_VertexIndex);
    const uint i = idx[vid];
    const float x = V(i, 0u);
    const float y = V(i, 1u);
    const float z = V(i, 2u);
    const float w = V(i, 3u);

    vec4 pos;
    if (D.rt.x > 0.0 && D.rt.y > 0.0) {
        if (w > 0.0) {
            const float iw = 1.0 / w;
            float px = (x * iw + 1.0) * D.vp.x + D.vp.z;
            float py = (y * iw + 1.0) * D.vp.y + D.vp.w;
            if (abs(px) < 8192.0 && abs(py) < 8192.0) {
                px = round_away(px * 16.0) / 16.0;
                py = round_away(py * 16.0) / 16.0;
            }
            pos.x = (px / D.rt.x * 2.0 - 1.0) * w;
            pos.y = (py / D.rt.y * 2.0 - 1.0) * w;
        } else {
            pos.x = ((x + w) * D.vp.x + D.vp.z * w) / D.rt.x * 2.0 - w;
            pos.y = ((y + w) * D.vp.y + D.vp.w * w) / D.rt.y * 2.0 - w;
        }
    } else {
        pos.x = x;
        pos.y = y;
    }

    if (D.flags.y != 0u) {
        pos.y = -pos.y;
    }

    // PICA200 z in [-w, 0] -> Vulkan [0, w] via depth_scale / depth_offset (default 1.0 / 1.0).
    pos.z = z * D.rt.z + D.rt.w * w;
    pos.w = w;
    gl_Position = pos;
)";

    if (use_clip_distance) {
        src += R"(
    const float eps = 0.00000001;
    gl_ClipDistance[0] = eps - z;
    gl_ClipDistance[1] = z + w + eps;
    gl_ClipDistance[2] = w - 0.00001 + eps;
    gl_ClipDistance[3] = (D.flags.x != 0u)
        ? (x * D.clip.x + y * D.clip.y + z * D.clip.z + w * D.clip.w + eps)
        : 1.0;
)";
    }

    src += R"(
    vec4 q = vec4(V(i, 4u), V(i, 5u), V(i, 6u), V(i, 7u));
    const uint first = vid - vid % 3u;
    if (vid != first) {
        const uint i0 = idx[first];
        const vec4 q0 = vec4(V(i0, 4u), V(i0, 5u), V(i0, 6u), V(i0, 7u));
        if (dot(q, q0) < 0.0) q = -q;
    }
    v_quat  = q;
    v_color = vec4(V(i, 8u), V(i, 9u), V(i, 10u), V(i, 11u));
    v_tc01  = vec4(V(i, 12u), V(i, 13u), V(i, 14u), V(i, 15u));
    v_tc2w  = vec4(V(i, 22u), V(i, 23u), V(i, 16u), 0.0);
    v_view  = vec4(V(i, 18u), V(i, 19u), V(i, 20u), 0.0);
    v_zw    = vec2(z, w);
}
)";
    return src;
}

std::string VulkanPipelineCache::generate_fragment_shader_glsl(const gpu::DrawState &ds) const {
    const bool has_logic_op = ctx_ ? ctx_->capabilities().optional_features.logic_op : false;
    const uint32_t samples = static_cast<uint32_t>(config_.samples);
    const gpu::FsOptions opt{gpu::ShaderLang::GLSL, has_logic_op, samples};
    return gpu::gen_fs(ds, opt);
}

std::vector<uint32_t> VulkanPipelineCache::compile_glsl(const std::string &src,
                                                        ShaderStage stage,
                                                        const char *name) {
    const uint64_t key = hash_spirv_key(src, stage);
    {
        std::lock_guard<std::mutex> lk(spirv_mtx_);
        auto it = spirv_cache_.find(key);
        if (it != spirv_cache_.end()) {
            return it->second.words;
        }
    }

    shaderc_compile_options_t options = shaderc_compile_options_initialize();
    if (!options) {
        return {};
    }
    shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);

    const char *label = (name && *name) ? name : "shader";
    shaderc_compilation_result_t result = nullptr;
    {
        std::lock_guard<std::mutex> lk(compiler_mtx_);
        if (!compiler_) {
            compiler_ = shaderc_compiler_initialize();
        }
        if (!compiler_) {
            shaderc_compile_options_release(options);
            emit_log(config_.log_cb, "ERROR", "shaderc_compiler_initialize failed for %s", label);
            return {};
        }
        result = shaderc_compile_into_spv(
            compiler_, src.data(), src.size(), to_shaderc_kind(stage), label, "main", options);
    }

    std::vector<uint32_t> words;
    if (!result || shaderc_result_get_compilation_status(result) != shaderc_compilation_status_success) {
        const char *err = result ? shaderc_result_get_error_message(result) : "null result";
        emit_log(config_.log_cb, "ERROR", "shaderc failed for %s: %s", label, err ? err : "");
    } else {
        const size_t byte_len = shaderc_result_get_length(result);
        words.resize(byte_len / sizeof(uint32_t));
        if (!words.empty()) {
            std::memcpy(words.data(), shaderc_result_get_bytes(result), words.size() * sizeof(uint32_t));
        }
    }

    if (result) shaderc_result_release(result);
    shaderc_compile_options_release(options);

    if (words.empty()) return {};
    {
        std::lock_guard<std::mutex> lk(spirv_mtx_);
        auto [it, inserted] = spirv_cache_.emplace(key, CachedSpirv{key, stage, label, words});
        if (inserted && spv_log_) {
            const uint32_t word_count = static_cast<uint32_t>(words.size());
            std::fwrite(&key, sizeof(key), 1, spv_log_);
            std::fwrite(&word_count, sizeof(word_count), 1, spv_log_);
            std::fwrite(words.data(), sizeof(uint32_t), word_count, spv_log_);
            std::fflush(spv_log_);
        }
    }
    return words;
}

VkShaderModule VulkanPipelineCache::create_shader_module(const std::vector<uint32_t> &spirv) const {
    if (!ctx_ || !ctx_->is_valid() || spirv.empty()) return VK_NULL_HANDLE;

    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = spirv.size() * sizeof(uint32_t);
    ci.pCode = spirv.data();

    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(ctx_->device(), &ci, nullptr, &mod) != VK_SUCCESS) {
        emit_log(config_.log_cb, "ERROR", "vkCreateShaderModule failed");
        return VK_NULL_HANDLE;
    }
    return mod;
}

VkPipeline VulkanPipelineCache::get_or_create_pipeline(const gpu::DrawState &ds,
                                                       VkFormat color_format,
                                                       VkFormat depth_format,
                                                       VkFormat stencil_format) {
    if (!is_valid() || vs_module_ == VK_NULL_HANDLE) return VK_NULL_HANDLE;

    const VkFormat cfmt = (color_format != VK_FORMAT_UNDEFINED)
        ? color_format : config_.default_color_format;
    const VkFormat dfmt = (depth_format != VK_FORMAT_UNDEFINED)
        ? depth_format : config_.default_depth_format;
    const VkFormat sfmt = (stencil_format != VK_FORMAT_UNDEFINED)
        ? stencil_format : config_.default_stencil_format;
    const bool has_logic_op = ctx_->capabilities().optional_features.logic_op;

    const std::string key_str = gpu::fs_key(ds);
    const uint64_t pkey = hash_pipeline_key(key_str, cfmt, dfmt, sfmt, config_.samples, has_logic_op);

    {
        std::lock_guard<std::mutex> lk(pipe_mtx_);
        auto it = pipelines_.find(pkey);
        if (it != pipelines_.end()) {
            return it->second;
        }
    }

    std::vector<uint32_t> fs_spv;
    if (config_.spirv_lookup) {
        fs_spv = config_.spirv_lookup(ds);
    }
    if (fs_spv.empty()) {
        const std::string fs_src = generate_fragment_shader_glsl(ds);
        fs_spv = compile_glsl(fs_src, ShaderStage::Fragment, "pica_fragment");
    }
    if (fs_spv.empty()) return VK_NULL_HANDLE;

    VkShaderModule fs_mod = create_shader_module(fs_spv);
    if (fs_mod == VK_NULL_HANDLE) return VK_NULL_HANDLE;

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs_module_;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs_mod;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.depthClampEnable = VK_TRUE;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = config_.samples;

    VkPipelineDepthStencilStateCreateInfo dss{};
    dss.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

    VkPipelineColorBlendAttachmentState ca{};
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments = &ca;

    const gpu::FsOptions fo{gpu::ShaderLang::GLSL, has_logic_op, static_cast<uint32_t>(config_.samples)};
    if (ds.color_write && ds.need_shade) {
        if (!gpu::fs_hw_blend(ds, fo)) {
            ca.colorWriteMask = 0xF;
        } else {
            if (ds.color_mask & 0x000000FFu) ca.colorWriteMask |= VK_COLOR_COMPONENT_R_BIT;
            if (ds.color_mask & 0x0000FF00u) ca.colorWriteMask |= VK_COLOR_COMPONENT_G_BIT;
            if (ds.color_mask & 0x00FF0000u) ca.colorWriteMask |= VK_COLOR_COMPONENT_B_BIT;
            if (ds.color_mask & 0xFF000000u) ca.colorWriteMask |= VK_COLOR_COMPONENT_A_BIT;
        }
    }

    if (ds.need_shade && ds.blend && gpu::hw_blend(ds)) {
        ca.blendEnable = VK_TRUE;
        ca.colorBlendOp = to_vk_blend_op(ds.eq_rgb);
        ca.alphaBlendOp = to_vk_blend_op(ds.eq_a);
        ca.srcColorBlendFactor = to_vk_blend_factor(ds.sf_rgb);
        ca.dstColorBlendFactor = to_vk_blend_factor(ds.df_rgb);
        ca.srcAlphaBlendFactor = to_vk_blend_factor(ds.sf_a);
        ca.dstAlphaBlendFactor = to_vk_blend_factor(ds.df_a);
    } else if (ds.need_shade && !ds.blend && ds.logic_op != 3 && has_logic_op) {
        cb.logicOpEnable = VK_TRUE;
        cb.logicOp = to_vk_logic_op(ds.logic_op);
    }

    const VkDynamicState dyn[] = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_CULL_MODE,
        VK_DYNAMIC_STATE_FRONT_FACE,
        VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
        VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
        VK_DYNAMIC_STATE_STENCIL_OP,
        VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        VK_DYNAMIC_STATE_BLEND_CONSTANTS,
    };

    VkPipelineDynamicStateCreateInfo dy{};
    dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dy.dynamicStateCount = static_cast<uint32_t>(sizeof(dyn) / sizeof(dyn[0]));
    dy.pDynamicStates = dyn;

    VkPipelineRenderingCreateInfo ri{};
    ri.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &cfmt;
    ri.depthAttachmentFormat = dfmt;
    ri.stencilAttachmentFormat = sfmt;

    VkGraphicsPipelineCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pi.pNext = &ri;
    pi.stageCount = 2;
    pi.pStages = stages;
    pi.pVertexInputState = &vi;
    pi.pInputAssemblyState = &ia;
    pi.pViewportState = &vp;
    pi.pRasterizationState = &rs;
    pi.pMultisampleState = &ms;
    pi.pDepthStencilState = &dss;
    pi.pColorBlendState = &cb;
    pi.pDynamicState = &dy;
    pi.layout = layout_;

    VkPipeline pipe = VK_NULL_HANDLE;
    const VkResult res = vkCreateGraphicsPipelines(ctx_->device(), pcache_, 1, &pi, nullptr, &pipe);
    vkDestroyShaderModule(ctx_->device(), fs_mod, nullptr);

    if (res != VK_SUCCESS) {
        emit_log(config_.log_cb, "ERROR", "vkCreateGraphicsPipelines failed (%d)", static_cast<int>(res));
        return VK_NULL_HANDLE;
    }

    std::lock_guard<std::mutex> lk(pipe_mtx_);
    auto [it, inserted] = pipelines_.emplace(pkey, pipe);
    if (!inserted) {
        vkDestroyPipeline(ctx_->device(), pipe, nullptr);
        return it->second;
    }
    return pipe;
}

std::vector<CachedSpirv> VulkanPipelineCache::get_cached_spirv() const {
    std::lock_guard<std::mutex> lk(spirv_mtx_);
    std::vector<CachedSpirv> out;
    out.reserve(spirv_cache_.size());
    for (const auto &kv : spirv_cache_) {
        out.push_back(kv.second);
    }
    return out;
}

bool VulkanPipelineCache::dump_spirv_for_validation(const std::string &dir) const {
    if (dir.empty()) return false;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return false;

    const auto items = get_cached_spirv();
    for (const auto &item : items) {
        char fname[128];
        std::snprintf(fname,
                      sizeof(fname),
                      "%s_%016llx.%s.spv",
                      item.name.c_str(),
                      static_cast<unsigned long long>(item.hash),
                      stage_tag(item.stage));
        const fs::path p = fs::path(dir) / fname;
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char *>(item.words.data()),
                  static_cast<std::streamsize>(item.words.size() * sizeof(uint32_t)));
        if (!out.good()) return false;
    }
    return true;
}

size_t VulkanPipelineCache::spirv_cache_size() const {
    std::lock_guard<std::mutex> lk(spirv_mtx_);
    return spirv_cache_.size();
}

size_t VulkanPipelineCache::pipeline_cache_size() const {
    std::lock_guard<std::mutex> lk(pipe_mtx_);
    return pipelines_.size();
}

VkBlendFactor VulkanPipelineCache::to_vk_blend_factor(uint8_t f) {
    static constexpr VkBlendFactor kFac[15] = {
        VK_BLEND_FACTOR_ZERO,
        VK_BLEND_FACTOR_ONE,
        VK_BLEND_FACTOR_SRC_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        VK_BLEND_FACTOR_DST_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
        VK_BLEND_FACTOR_SRC_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        VK_BLEND_FACTOR_DST_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
        VK_BLEND_FACTOR_CONSTANT_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
        VK_BLEND_FACTOR_CONSTANT_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
        VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
    };
    return kFac[f < 15 ? f : 2];
}

VkBlendOp VulkanPipelineCache::to_vk_blend_op(uint8_t op) {
    static constexpr VkBlendOp kOps[5] = {
        VK_BLEND_OP_ADD,
        VK_BLEND_OP_SUBTRACT,
        VK_BLEND_OP_REVERSE_SUBTRACT,
        VK_BLEND_OP_MIN,
        VK_BLEND_OP_MAX,
    };
    return kOps[op < 5 ? op : 0];
}

VkLogicOp VulkanPipelineCache::to_vk_logic_op(uint8_t op) {
    static constexpr VkLogicOp kLop[16] = {
        VK_LOGIC_OP_CLEAR,
        VK_LOGIC_OP_AND,
        VK_LOGIC_OP_AND_REVERSE,
        VK_LOGIC_OP_COPY,
        VK_LOGIC_OP_SET,
        VK_LOGIC_OP_COPY_INVERTED,
        VK_LOGIC_OP_NO_OP,
        VK_LOGIC_OP_INVERT,
        VK_LOGIC_OP_NAND,
        VK_LOGIC_OP_OR,
        VK_LOGIC_OP_NOR,
        VK_LOGIC_OP_XOR,
        VK_LOGIC_OP_EQUIVALENT,
        VK_LOGIC_OP_AND_INVERTED,
        VK_LOGIC_OP_OR_REVERSE,
        VK_LOGIC_OP_OR_INVERTED,
    };
    return kLop[op & 15u];
}

VkCompareOp VulkanPipelineCache::to_vk_compare_op(uint8_t func) {
    static constexpr VkCompareOp kCmp[8] = {
        VK_COMPARE_OP_NEVER,
        VK_COMPARE_OP_ALWAYS,
        VK_COMPARE_OP_EQUAL,
        VK_COMPARE_OP_NOT_EQUAL,
        VK_COMPARE_OP_LESS,
        VK_COMPARE_OP_LESS_OR_EQUAL,
        VK_COMPARE_OP_GREATER,
        VK_COMPARE_OP_GREATER_OR_EQUAL,
    };
    return kCmp[func & 7u];
}

VkStencilOp VulkanPipelineCache::to_vk_stencil_op(uint8_t op) {
    static constexpr VkStencilOp kSop[8] = {
        VK_STENCIL_OP_KEEP,
        VK_STENCIL_OP_ZERO,
        VK_STENCIL_OP_REPLACE,
        VK_STENCIL_OP_INCREMENT_AND_CLAMP,
        VK_STENCIL_OP_DECREMENT_AND_CLAMP,
        VK_STENCIL_OP_INVERT,
        VK_STENCIL_OP_INCREMENT_AND_WRAP,
        VK_STENCIL_OP_DECREMENT_AND_WRAP,
    };
    return kSop[op & 7u];
}

VkCullModeFlags VulkanPipelineCache::to_vk_cull_mode(uint32_t cull) {
    // PICA200 culling (window coordinates, y up, with Y-flipped Vulkan viewport):
    // 1 = front, 2 = back, 0/3 = disabled.
    if (cull == 1) return VK_CULL_MODE_FRONT_BIT;
    if (cull == 2) return VK_CULL_MODE_BACK_BIT;
    return VK_CULL_MODE_NONE;
}

VkFrontFace VulkanPipelineCache::to_vk_front_face(uint32_t /*cull*/) {
    return VK_FRONT_FACE_COUNTER_CLOCKWISE;
}

void VulkanPipelineCache::apply_dynamic_state(VkCommandBuffer cmd,
                                              const gpu::DrawState &ds,
                                              uint32_t render_width,
                                              uint32_t render_height,
                                              uint32_t scale) {
    // PICA200 has y up, so flip the Vulkan viewport height.
    VkViewport vp{};
    vp.x = 0.0f;
    vp.y = static_cast<float>(render_height);
    vp.width = static_cast<float>(render_width);
    vp.height = -static_cast<float>(render_height);
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &vp);

    VkRect2D sc{};
    if (ds.scissor_mode == 3) {
        const int32_t s = static_cast<int32_t>(std::max<uint32_t>(1u, scale));
        const int32_t rw = static_cast<int32_t>(render_width);
        const int32_t rh = static_cast<int32_t>(render_height);
        const int32_t x1 = std::clamp<int32_t>(static_cast<int32_t>(ds.sc_x1) * s, 0, rw);
        const int32_t x2 = std::clamp<int32_t>(static_cast<int32_t>(ds.sc_x2) * s, 0, rw);
        const int32_t y1 = std::clamp<int32_t>(static_cast<int32_t>(ds.sc_y1) * s, 0, rh);
        const int32_t y2 = std::clamp<int32_t>(static_cast<int32_t>(ds.sc_y2) * s, 0, rh);
        // Convert PICA y-up [y1, y2] to Vulkan y-down [rh - y2, rh - y1].
        sc.offset = {x1, std::max<int32_t>(0, rh - y2)};
        sc.extent = {
            static_cast<uint32_t>(std::max<int32_t>(0, x2 - x1)),
            static_cast<uint32_t>(std::max<int32_t>(0, y2 - y1)),
        };
    } else {
        sc.offset = {0, 0};
        sc.extent = {render_width, render_height};
    }
    vkCmdSetScissor(cmd, 0, 1, &sc);

    vkCmdSetCullMode(cmd, to_vk_cull_mode(ds.cull));
    vkCmdSetFrontFace(cmd, to_vk_front_face(ds.cull));

    // Keep depthTestEnable = VK_TRUE so depthWriteEnable still works when ds.depth_test == false.
    vkCmdSetDepthTestEnable(cmd, VK_TRUE);
    vkCmdSetDepthWriteEnable(cmd, ds.depth_write ? VK_TRUE : VK_FALSE);
    vkCmdSetDepthCompareOp(cmd, ds.depth_test ? to_vk_compare_op(ds.depth_func) : VK_COMPARE_OP_ALWAYS);

    vkCmdSetStencilTestEnable(cmd, ds.stencil ? VK_TRUE : VK_FALSE);
    vkCmdSetStencilOp(cmd,
                      VK_STENCIL_FACE_FRONT_AND_BACK,
                      to_vk_stencil_op(ds.st_fail),
                      to_vk_stencil_op(ds.st_zpass),
                      to_vk_stencil_op(ds.st_zfail),
                      to_vk_compare_op(ds.st_func));
    vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, ds.st_mask_in);
    vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, ds.st_mask_w);
    vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, ds.st_ref);

    const float bc[4] = {
        static_cast<float>(ds.blend_color & 0xFFu) / 255.0f,
        static_cast<float>((ds.blend_color >> 8) & 0xFFu) / 255.0f,
        static_cast<float>((ds.blend_color >> 16) & 0xFFu) / 255.0f,
        static_cast<float>((ds.blend_color >> 24) & 0xFFu) / 255.0f,
    };
    vkCmdSetBlendConstants(cmd, bc);
}

}  // namespace vk_native
