// Decoupled PICA200 immutable-per-draw state representation.
// Rule: This header MUST NOT include Vulkan, SDL, or Android headers so the
// GSP/GX boundary and PICA command decoder remain testable on PC and backend-agnostic.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>

namespace pica {

enum class CompareFunc : uint8_t {
    Never = 0,
    Always = 1,
    Equal = 2,
    NotEqual = 3,
    Less = 4,
    LessOrEqual = 5,
    Greater = 6,
    GreaterOrEqual = 7,
};

enum class StencilOp : uint8_t {
    Keep = 0,
    Zero = 1,
    Replace = 2,
    Increment = 3,
    Decrement = 4,
    Invert = 5,
    IncrementWrap = 6,
    DecrementWrap = 7,
};

enum class BlendEquation : uint8_t {
    Add = 0,
    Subtract = 1,
    ReverseSubtract = 2,
    Min = 3,
    Max = 4,
};

enum class BlendFactor : uint8_t {
    Zero = 0,
    One = 1,
    SourceColor = 2,
    OneMinusSourceColor = 3,
    DestColor = 4,
    OneMinusDestColor = 5,
    SourceAlpha = 6,
    OneMinusSourceAlpha = 7,
    DestAlpha = 8,
    OneMinusDestAlpha = 9,
    ConstantColor = 10,
    OneMinusConstantColor = 11,
    ConstantAlpha = 12,
    OneMinusConstantAlpha = 13,
    SourceAlphaSaturate = 14,
};

enum class LogicOp : uint8_t {
    Clear = 0,
    And = 1,
    AndReverse = 2,
    Copy = 3,
    Set = 4,
    CopyInverted = 5,
    NoOp = 6,
    Invert = 7,
    Nand = 8,
    Or = 9,
    Nor = 10,
    Xor = 11,
    Equiv = 12,
    AndInverted = 13,
    OrReverse = 14,
    OrInverted = 15,
};

enum class CullMode : uint8_t {
    None = 0,
    FrontCCW = 1,
    BackCCW = 2,
    FrontCW = 3,
    BackCW = 4,
};

enum class PrimitiveTopology : uint8_t {
    Triangles = 0,
    TriangleStrip = 1,
    TriangleFan = 2,
    GeometryPrimitive = 3,
};

enum class ScissorMode : uint8_t {
    Disable = 0,
    Exclude = 1,
    Include = 3,
};

enum class ColorFormat : uint8_t {
    RGBA8 = 0,
    RGB8 = 1,
    RGB5A1 = 2,
    RGB565 = 3,
    RGBA4 = 4,
};

enum class DepthFormat : uint8_t {
    D16 = 0,
    D24 = 2,
    D24S8 = 3,
};

enum class TextureFormat : uint8_t {
    RGBA8 = 0,
    RGB8 = 1,
    RGB5A1 = 2,
    RGB565 = 3,
    RGBA4 = 4,
    IA8 = 5,
    RG8 = 6,
    I8 = 7,
    A8 = 8,
    IA4 = 9,
    I4 = 10,
    A4 = 11,
    ETC1 = 12,
    ETC1A4 = 13,
};

enum class TextureFilter : uint8_t {
    Nearest = 0,
    Linear = 1,
};

enum class TextureWrap : uint8_t {
    ClampToEdge = 0,
    ClampToBorder = 1,
    Repeat = 2,
    MirroredRepeat = 3,
};

enum class FogMode : uint8_t {
    None = 0,
    Fog = 5,
    Gas = 7,
};

struct ViewportState {
    float x = 0.0f;
    float y = 0.0f;
    float width = 400.0f;
    float height = 240.0f;
    float depth_scale = 1.0f;
    float depth_offset = 0.0f;
    bool depth_map_w_buffering = false;
};

struct ScissorState {
    ScissorMode mode = ScissorMode::Disable;
    uint16_t x1 = 0;
    uint16_t y1 = 0;
    uint16_t x2 = 0;
    uint16_t y2 = 0;
};

struct RasterizerState {
    CullMode cull_mode = CullMode::None;
    bool clip_enable = false;
};

struct DepthStencilState {
    bool depth_test_enable = false;
    bool depth_write_enable = false;
    CompareFunc depth_func = CompareFunc::Always;

    bool stencil_test_enable = false;
    CompareFunc stencil_func = CompareFunc::Always;
    uint8_t stencil_ref = 0;
    uint8_t stencil_mask = 0xFF;
    uint8_t stencil_write_mask = 0xFF;
    StencilOp stencil_fail_op = StencilOp::Keep;
    StencilOp stencil_zfail_op = StencilOp::Keep;
    StencilOp stencil_zpass_op = StencilOp::Keep;
};

struct BlendState {
    bool alpha_blend_enable = false;
    BlendEquation rgb_eq = BlendEquation::Add;
    BlendEquation alpha_eq = BlendEquation::Add;
    BlendFactor src_rgb = BlendFactor::One;
    BlendFactor dst_rgb = BlendFactor::Zero;
    BlendFactor src_alpha = BlendFactor::One;
    BlendFactor dst_alpha = BlendFactor::Zero;

    bool logic_op_enable = false;
    LogicOp logic_op = LogicOp::Copy;
    uint32_t blend_color_rgba8 = 0;
    uint8_t color_write_mask = 0xF;  // bit 0: R, 1: G, 2: B, 3: A
};

struct AlphaTestState {
    bool enable = false;
    CompareFunc func = CompareFunc::Always;
    uint8_t ref = 0;
};

struct FramebufferTargetState {
    uint32_t color_paddr = 0;
    uint32_t depth_paddr = 0;
    uint16_t width = 240;
    uint16_t height = 400;
    ColorFormat color_format = ColorFormat::RGBA8;
    DepthFormat depth_format = DepthFormat::D24S8;
    bool color_read = true;
    bool color_write = true;
    bool depth_read = true;
    bool depth_write = true;
};

struct TevStageState {
    std::array<uint8_t, 3> color_src{};
    std::array<uint8_t, 3> alpha_src{};
    std::array<uint8_t, 3> color_mod{};
    std::array<uint8_t, 3> alpha_mod{};
    uint8_t color_op = 0;
    uint8_t alpha_op = 0;
    uint8_t color_scale = 1;
    uint8_t alpha_scale = 1;
    uint32_t const_rgba8 = 0;
    bool write_color_buf = false;
    bool write_alpha_buf = false;
};

struct FogState {
    FogMode mode = FogMode::None;
    uint32_t color_rgba8 = 0;
};

struct TextureUnitState {
    bool enable = false;
    uint32_t paddr = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    TextureFormat format = TextureFormat::RGBA8;
    TextureFilter min_filter = TextureFilter::Nearest;
    TextureFilter mag_filter = TextureFilter::Nearest;
    TextureFilter mip_filter = TextureFilter::Nearest;
    TextureWrap wrap_s = TextureWrap::Repeat;
    TextureWrap wrap_t = TextureWrap::Repeat;
    uint32_t border_rgba8 = 0;
    float lod_bias = 0.0f;
    uint8_t min_lod = 0;
    uint8_t max_lod = 0;
    bool is_cubemap = false;
};

// Immutable snapshot of PICA200 state for a single draw call.
struct DrawState {
    PrimitiveTopology topology = PrimitiveTopology::Triangles;
    ViewportState viewport{};
    ScissorState scissor{};
    RasterizerState rasterizer{};
    DepthStencilState depth_stencil{};
    BlendState blend{};
    AlphaTestState alpha_test{};
    FramebufferTargetState framebuffer{};
    std::array<TevStageState, 6> tev_stages{};
    uint32_t tev_buffer_color_rgba8 = 0;
    FogState fog{};
    std::array<TextureUnitState, 3> textures{};
    uint64_t vs_hash = 0;
    uint64_t gs_hash = 0;

    // Computes a 64-bit FNV-1a hash over pipeline-key state only (shaders,
    // blend/logicop, color mask, alpha test, TEV, fog, target formats).
    // Dynamic Vulkan state (viewport, scissor, cull, depth/stencil ops, blend
    // constants, stencil ref) is intentionally excluded to minimize pipeline
    // permutations on Adreno/Turnip.
    uint64_t pipeline_key_hash() const noexcept {
        uint64_t h = 14695981039346656037ULL;
        auto mix = [&h](const void *data, size_t len) noexcept {
            const auto *bytes = static_cast<const uint8_t *>(data);
            for (size_t i = 0; i < len; ++i) {
                h ^= bytes[i];
                h *= 1099511628211ULL;
            }
        };
        auto mix_val = [&mix](const auto &v) noexcept { mix(&v, sizeof(v)); };

        mix_val(vs_hash);
        mix_val(gs_hash);
        mix_val(framebuffer.color_format);
        mix_val(framebuffer.depth_format);
        mix_val(blend.alpha_blend_enable);
        mix_val(blend.rgb_eq);
        mix_val(blend.alpha_eq);
        mix_val(blend.src_rgb);
        mix_val(blend.dst_rgb);
        mix_val(blend.src_alpha);
        mix_val(blend.dst_alpha);
        mix_val(blend.logic_op_enable);
        mix_val(blend.logic_op);
        mix_val(blend.color_write_mask);
        mix_val(alpha_test.enable);
        mix_val(alpha_test.func);
        mix_val(fog.mode);
        for (const auto &stage : tev_stages) {
            mix_val(stage.color_src);
            mix_val(stage.alpha_src);
            mix_val(stage.color_mod);
            mix_val(stage.alpha_mod);
            mix_val(stage.color_op);
            mix_val(stage.alpha_op);
            mix_val(stage.color_scale);
            mix_val(stage.alpha_scale);
            mix_val(stage.write_color_buf);
            mix_val(stage.write_alpha_buf);
        }
        for (const auto &tex : textures) {
            mix_val(tex.enable);
            mix_val(tex.is_cubemap);
        }
        return h;
    }
};

}  // namespace pica
