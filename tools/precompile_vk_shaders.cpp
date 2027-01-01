// Offline Vulkan shader emitter & SPIR-V bundler for 3dsrecomp (RE Revelations).
// Modes:
//   --emit <dir> [pipelines.bin / vsprograms.bin ...]
//       Writes all fixed Vulkan GLSL shaders + any shaders from pipeline/vertex lists
//       into <dir>/<hex>.{vert,frag,comp} and <dir>/manifest.txt.
//   --pack <dir> <out.vkspv>
//       Reads <dir>/manifest.txt and <dir>/<hex>.spv and writes a VKSP v1 bundle.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include "gpu/fsgen.h"
#include "gpu/pica.h"
#include "gpu/vk_shaders.h"
#include "gpu/vk_texfilter.h"
#include "gpu/vsblob.h"

namespace gpu {
GpuState g;
bool g_stats = false;
u64 hash_bytes(const u8 *p, size_t n) {
    u64 h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}
}  // namespace gpu

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kVkspMagic = 0x50534B56;  // "VKSP"
constexpr uint32_t kVkspVersion = 1;

enum ShaderKind : uint8_t {
    KIND_VERT = 0,  // shaderc_vertex_shader
    KIND_FRAG = 1,  // shaderc_fragment_shader
    KIND_COMP = 2,  // shaderc_compute_shader
};

uint64_t spv_key(const std::string &src, uint8_t kind) {
    return gpu::fnv64(src) ^ ((uint64_t)kind << 56);
}

const char *kind_ext(uint8_t kind) {
    switch (kind) {
    case KIND_VERT: return "vert";
    case KIND_FRAG: return "frag";
    default: return "comp";
    }
}

struct Entry {
    uint64_t key;
    uint8_t kind;
    std::string name;
    std::string src;
};

void add_shader(std::unordered_map<uint64_t, Entry> &out, const std::string &src, uint8_t kind, const std::string &name) {
    if (src.empty()) return;
    const uint64_t k = spv_key(src, kind);
    out.try_emplace(k, Entry{k, kind, name, src});
}

void add_drawstate_variants(std::unordered_map<uint64_t, Entry> &out, const gpu::DrawState &ds, const char *tag) {
    for (bool logic_op : {false, true}) {
        for (uint32_t samples : {1u, 2u, 4u}) {
            const gpu::FsOptions fo{gpu::ShaderLang::GLSL, logic_op, samples};
            add_shader(out, gpu::gen_fs(ds, fo), KIND_FRAG, tag);
        }
    }
}

void add_common_pica_variants(std::unordered_map<uint64_t, Entry> &out) {
    // Depth-only pass (!need_shade)
    {
        gpu::DrawState ds{};
        ds.need_shade = false;
        ds.depth_bits = 24;
        add_drawstate_variants(out, ds, "fs_depthonly");
    }
    // Common PICA200 TEV / alpha / fog / blend combinations
    for (int tex_count : {0, 1, 2}) {
        for (bool alpha_test : {false, true}) {
            for (bool fog : {false, true}) {
                for (bool blend : {false, true}) {
                    gpu::DrawState ds{};
                    ds.need_shade = true;
                    ds.depth_bits = 24;
                    ds.color_write = true;
                    ds.color_mask = 0xF;
                    ds.alpha_test = alpha_test;
                    ds.alpha_func = 4;  // GREATER
                    ds.fog = fog;
                    ds.blend = blend;
                    ds.sf_rgb = blend ? 6 : 1;   // SRC_ALPHA : ONE
                    ds.df_rgb = blend ? 7 : 0;   // ONE_MINUS_SRC_ALPHA : ZERO
                    ds.sf_a = 1;
                    ds.df_a = 0;
                    ds.tev_count = (uint32_t)(tex_count == 0 ? 1 : tex_count);
                    for (uint32_t i = 0; i < ds.tev_count; i++) {
                        ds.tev_list[i] = i;
                        auto &t = ds.tev[i];
                        t.upd_rgb = true;
                        t.upd_a = true;
                        if (i == 0) {
                            t.csrc[0] = tex_count > 0 ? 3 : 0;  // TEX0 or PRIMARY_COLOR
                            t.csrc[1] = 0;                      // PRIMARY_COLOR
                            t.asrc[0] = tex_count > 0 ? 3 : 0;
                            t.asrc[1] = 0;
                            t.cop = tex_count > 0 ? 1 : 0;      // MODULATE or REPLACE
                            t.aop = tex_count > 0 ? 1 : 0;
                        } else {
                            t.csrc[0] = 15;                     // PREVIOUS
                            t.csrc[1] = 3 + i;                  // TEX1
                            t.asrc[0] = 15;
                            t.asrc[1] = 3 + i;
                            t.cop = 1;                          // MODULATE
                            t.aop = 1;
                        }
                    }
                    for (int i = 0; i < tex_count; i++) {
                        ds.need_tex[i] = true;
                        ds.tex[i].coord = i;
                    }
                    add_drawstate_variants(out, ds, "fs_common");
                }
            }
        }
    }
}

int cmd_emit(const fs::path &dir, int argc, char **argv) {
    fs::create_directories(dir);
    std::unordered_map<uint64_t, Entry> shaders;

    // 1. All 17 fixed Vulkan shaders
    add_shader(shaders, gpu::kVkVertexGLSL, KIND_VERT, "vs_main");
    add_shader(shaders, gpu::kVkFullGLSL, KIND_VERT, "full_vs");

    add_shader(shaders, gpu::kVkRestoreColorGLSL, KIND_FRAG, "restore_color");
    add_shader(shaders, gpu::kVkRestoreDepthGLSL, KIND_FRAG, "restore_depth");
    add_shader(shaders, gpu::kVkRestoreDepthOnlyGLSL, KIND_FRAG, "restore_depth_only");
    add_shader(shaders, gpu::kVkRestoreStencilBitGLSL, KIND_FRAG, "restore_stencil_bit");

    const char *ksrc[] = {gpu::kVkRotGLSL,      gpu::kVkEncGLSL,   gpu::kVkDecGLSL,  gpu::kVkDecDepthGLSL,
                          gpu::kVkEncDepthGLSL, gpu::kVkTconvGLSL, gpu::kVkXferGLSL, gpu::kVkSnapGLSL};
    const char *kname[] = {"k_rot", "k_enc", "k_dec", "k_dec_depth", "k_enc_depth", "k_tconv", "k_xfer", "k_snap"};
    for (int i = 0; i < 8; i++)
        add_shader(shaders, std::string(gpu::kVkKernelHead) + ksrc[i], KIND_COMP, kname[i]);

    const char *tfname[] = {"tf_sharp", "tf_smooth", "tf_levels"};
    for (int i = 0; i < gpu::kVkTfKernCount; i++)
        add_shader(shaders, gpu::vk_texfilter_glsl((gpu::VkTfKernel)i), KIND_COMP, tfname[i]);

    // 2. Common PICA200 base fragment shader combinations (MSAA 1x/2x/4x + logic_op variants)
    add_common_pica_variants(shaders);

    // 3. Optional pipeline / vertex program lists (including all MSAA & logic_op variants)
    for (int i = 0; i < argc; i++) {
        const std::vector<std::string> progs = gpu::read_blobs(argv[i], gpu::kVsMagic, gpu::kVsVersion);
        if (!progs.empty()) {
            for (const auto &b : progs) {
                gpu::VsBlob v;
                if (!gpu::parse_vs_blob(b, v)) continue;
                gpu::ShaderProgram *p = gpu::shader_decode(v.code.data(), v.code_size, v.swz.data());
                std::string src = v.spec ? gpu::shader_glsl_spec(p, v.entry, v.sp.b, v.sp.iu) : std::string();
                if (src.empty()) src = gpu::shader_glsl(p, v.entry);
                gpu::shader_free(p);
                if (!src.empty()) add_shader(shaders, std::string(gpu::kVkVsCommonGLSL) + src, KIND_COMP, "vs_kernel");
            }
            continue;
        }
        const std::vector<std::string> keys = gpu::read_keys(argv[i]);
        for (const auto &k : keys) {
            add_drawstate_variants(shaders, gpu::decode_key(k), "fs_pipe");
        }
    }

    FILE *mf = fopen((dir / "manifest.txt").c_str(), "w");
    if (!mf) {
        fprintf(stderr, "precompile_vk_shaders: cannot write manifest.txt\n");
        return 1;
    }
    size_t written = 0;
    for (const auto &[k, e] : shaders) {
        char hex[32];
        snprintf(hex, sizeof hex, "%016llx", (unsigned long long)k);
        const fs::path glsl_path = dir / (std::string(hex) + "." + kind_ext(e.kind));
        std::string old;
        if (FILE *f = fopen(glsl_path.c_str(), "rb")) {
            char buf[8192];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) old.append(buf, n);
            fclose(f);
        }
        if (old != e.src) {
            FILE *f = fopen(glsl_path.c_str(), "wb");
            if (!f) return 1;
            fwrite(e.src.data(), 1, e.src.size(), f);
            fclose(f);
            written++;
        }
        fprintf(mf, "%s %u %s %s\n", hex, (unsigned)e.kind, kind_ext(e.kind), e.name.c_str());
    }
    fclose(mf);
    printf("precompile_vk_shaders: %zu unique Vulkan shaders (%zu GLSL files updated)\n", shaders.size(), written);
    return 0;
}

int cmd_pack(const fs::path &dir, const fs::path &out_path) {
    FILE *mf = fopen((dir / "manifest.txt").c_str(), "r");
    if (!mf) {
        fprintf(stderr, "precompile_vk_shaders: cannot open manifest.txt\n");
        return 1;
    }
    fs::create_directories(out_path.parent_path());
    const fs::path tmp = out_path.string() + ".tmp";
    FILE *out = fopen(tmp.c_str(), "wb");
    if (!out) {
        fclose(mf);
        fprintf(stderr, "precompile_vk_shaders: cannot open %s\n", tmp.c_str());
        return 1;
    }
    const uint32_t hdr[2] = {kVkspMagic, kVkspVersion};
    fwrite(hdr, 4, 2, out);

    char hex[64], ext[16], name[128];
    unsigned kind = 0;
    size_t packed = 0;
    while (fscanf(mf, "%63s %u %15s %127s", hex, &kind, ext, name) == 4) {
        const uint64_t key = strtoull(hex, nullptr, 16);
        const fs::path spv_path = dir / (std::string(hex) + ".spv");
        FILE *sf = fopen(spv_path.c_str(), "rb");
        if (!sf) {
            fprintf(stderr, "precompile_vk_shaders: missing %s\n", spv_path.c_str());
            fclose(out);
            fclose(mf);
            return 1;
        }
        std::vector<uint8_t> bytes;
        uint8_t buf[16384];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, sf)) > 0) bytes.insert(bytes.end(), buf, buf + n);
        fclose(sf);
        if (bytes.empty() || (bytes.size() % 4) != 0) {
            fprintf(stderr, "precompile_vk_shaders: invalid SPIR-V %s (%zu bytes)\n", spv_path.c_str(), bytes.size());
            fclose(out);
            fclose(mf);
            return 1;
        }
        const uint32_t words = (uint32_t)(bytes.size() / 4);
        fwrite(&key, sizeof key, 1, out);
        fwrite(&words, sizeof words, 1, out);
        fwrite(bytes.data(), 4, words, out);
        packed++;
    }
    fclose(mf);
    fclose(out);
    fs::rename(tmp, out_path);
    printf("precompile_vk_shaders: packed %zu SPIR-V shaders into %s\n", packed, out_path.c_str());
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "--emit") == 0) return cmd_emit(argv[2], argc - 3, argv + 3);
    if (argc == 4 && strcmp(argv[1], "--pack") == 0) return cmd_pack(argv[2], argv[3]);
    fprintf(stderr, "usage:\n  %s --emit <dir> [pipelines.bin / vsprograms.bin ...]\n  %s --pack <dir> <out.vkspv>\n",
            argv[0], argv[0]);
    return 1;
}
