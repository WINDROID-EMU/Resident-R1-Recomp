// Linux local test for the new native Vulkan 1.3 renderer (GPU_BACKEND=vk_native).
// Drives a real PICA200 command list (MemoryFill + 3D vertex/TEV/depth-tested triangles +
// DisplayTransfer) through vk_native, dumps SPIR-V for spirv-val, writes vk_top.png,
// and optionally displays the result in an SDL3 window (--window).
#include <SDL3/SDL.h>
#include <sys/mman.h>

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "gpu/gpu.h"
#include "gpu/pica.h"
#include "gpu/png_util.h"
#include "loader.h"
#include "platform.h"
#include "rt.h"
#include "vk_native/vk_backend.h"
#include "vk_native/vk_pipeline.h"

namespace fs = std::filesystem;

u8 *g_mem = nullptr;
GameInfo g_game{};
std::string g_save_base = "/tmp";

void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

[[noreturn]] void rt_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::abort();
}

namespace mem {
void init() {
    if (g_mem) return;
    const size_t size = (1ull << 32) + 0x10000;
    void *p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) rt_fatal("linux_vk_render_test: cannot reserve guest address space (errno=%d)\n", errno);
    g_mem = (u8 *)p;
}

u32 paddr_to_vaddr(u32 pa) {
    if (pa >= FCRAM_PADDR && pa < FCRAM_PADDR + LINEAR_SIZE) return pa - FCRAM_PADDR + LINEAR_BASE;
    if (pa >= VRAM_PADDR && pa < VRAM_PADDR + VRAM_SIZE) return pa - VRAM_PADDR + VRAM_BASE;
    if (pa >= DSP_PADDR && pa < DSP_PADDR + DSP_SIZE) return pa - DSP_PADDR + DSP_BASE;
    return 0;
}

u8 *paddr_ptr(u32 pa) {
    const u32 va = paddr_to_vaddr(pa);
    return va ? g_mem + va : nullptr;
}

u32 vaddr_to_paddr(u32 va) {
    if (va >= LINEAR_BASE && va < LINEAR_BASE + LINEAR_SIZE) return va - LINEAR_BASE + FCRAM_PADDR;
    if (va >= VRAM_BASE && va < VRAM_BASE + VRAM_SIZE) return va - VRAM_BASE + VRAM_PADDR;
    if (va >= DSP_BASE && va < DSP_BASE + DSP_SIZE) return va - DSP_BASE + DSP_PADDR;
    return 0;
}
}  // namespace mem

namespace platform {
void set_thread_background() {}
}  // namespace platform

namespace {

struct TestVert {
    float x, y, z, w;
    uint8_t r, g, b, a;
};

static uint32_t f24(float v) {
    uint32_t u;
    std::memcpy(&u, &v, 4);
    const uint32_t sign = (u >> 31) & 1u;
    int exp = static_cast<int>((u >> 23) & 0xffu) - 127 + 63;
    const uint32_t mant = (u >> 7) & 0xffffu;
    if (v == 0.0f) return sign << 23;
    if (exp <= 0) return sign << 23;
    if (exp > 127) exp = 127;
    return (sign << 23) | (static_cast<uint32_t>(exp) << 16) | mant;
}

static void push_cmd(std::vector<uint32_t> &cl, uint32_t id, uint32_t val, uint32_t mask = 0xf) {
    cl.push_back(val);
    cl.push_back((id & 0xffffu) | ((mask & 0xfu) << 16));
}

static void setup_and_draw_scene(std::vector<uint32_t> &out_rgba, int &out_w, int &out_h) {
    constexpr uint32_t kColorAddr = 0x18000000u;
    constexpr uint32_t kDepthAddr = 0x18100000u;
    constexpr uint32_t kDispAddr = 0x18200000u;
    constexpr uint32_t kVertAddr = 0x20100000u;
    constexpr uint32_t kW = 240;
    constexpr uint32_t kH = 400;

    // 1. MemoryFill: clear color RT to dark blue (0x102040FF) and depth to 0.
    gpu::memory_fill(kColorAddr, kColorAddr + kW * kH * 4, 0xFF402010u, (1u << 9) | 1u);
    gpu::memory_fill(kDepthAddr, kDepthAddr + kW * kH * 4, 0x00FFFFFFu, (1u << 9) | 1u);

    // 2. Write 6 vertices (2 overlapping triangles with different depths and vertex colors) into FCRAM.
    // Triangle 0 (closer, z = -0.3): bright orange/gold.
    // Triangle 1 (farther, z = -0.7): cyan/green, overlapping center to test depth buffer.
    TestVert *verts = reinterpret_cast<TestVert *>(mem::paddr_ptr(kVertAddr));
    verts[0] = {-0.7f, -0.7f, -0.3f, 1.0f, 255, 140, 20, 255};
    verts[1] = {0.7f, -0.4f, -0.3f, 1.0f, 255, 220, 40, 255};
    verts[2] = {0.0f, 0.7f, -0.3f, 1.0f, 240, 60, 20, 255};

    verts[3] = {-0.8f, 0.6f, -0.7f, 1.0f, 20, 220, 240, 255};
    verts[4] = {0.8f, 0.6f, -0.7f, 1.0f, 40, 255, 120, 255};
    verts[5] = {0.0f, -0.8f, -0.7f, 1.0f, 20, 120, 255, 255};

    // 3. Build PICA200 command list.
    std::vector<uint32_t> cl;
    // Viewport: 240x400
    push_cmd(cl, 0x0041, f24(kW * 0.5f));
    push_cmd(cl, 0x0042, f24(1.0f / (kW * 0.5f)));
    push_cmd(cl, 0x0043, f24(kH * 0.5f));
    push_cmd(cl, 0x0044, f24(1.0f / (kH * 0.5f)));
    push_cmd(cl, 0x0068, 0u);  // viewport XY = 0,0
    // Depth map scale/offset (Z-buffer mode: enable=1)
    push_cmd(cl, 0x004d, f24(-1.0f));
    push_cmd(cl, 0x004e, f24(0.0f));
    push_cmd(cl, 0x006d, 1u);  // DEPTHMAP_ENABLE = 1
    // Scissor: disabled
    push_cmd(cl, 0x0065, 0u);
    // Cull: none
    push_cmd(cl, 0x0040, 0u);
    // Color & Depth buffer setup (0x112..0x115 enable read/write, 0x11c=DEPTH_ADDR, 0x11d=COLOR_ADDR, 0x11e=FB_DIM)
    push_cmd(cl, 0x0112, 0xfu);
    push_cmd(cl, 0x0113, 0xfu);
    push_cmd(cl, 0x0114, 0xfu);
    push_cmd(cl, 0x0115, 0xfu);
    push_cmd(cl, 0x011c, kDepthAddr >> 3);
    push_cmd(cl, 0x011d, kColorAddr >> 3);
    push_cmd(cl, 0x011e, (kW & 0x7ffu) | (((kH - 1) & 0x3ffu) << 12) | (1u << 24));
    push_cmd(cl, 0x0116, 3u);  // D24S8
    push_cmd(cl, 0x0117, 0u);  // RGBA8
    // Depth test enabled (LESS = 4), depth write enabled, color write all (0xf)
    push_cmd(cl, 0x0107, 1u | (4u << 4) | (1u << 12) | (0xfu << 8));
    // LogicOp COPY (3), blend disabled
    push_cmd(cl, 0x0100, 0u);
    push_cmd(cl, 0x0101, 0x00000000u);
    push_cmd(cl, 0x0102, 3u);
    // Alpha test disabled
    push_cmd(cl, 0x0104, 0u);
    // TEV stage 0: replace with primary color (src=0, op=0)
    push_cmd(cl, 0x00c0, 0x00000000u);
    push_cmd(cl, 0x00c1, 0x00000000u);
    push_cmd(cl, 0x00c2, 0x00000000u);
    push_cmd(cl, 0x00c3, 0x00000000u);
    // TEV stages 1..5: passthrough previous (src=0xF)
    for (int s = 1; s < 6; ++s) {
        static constexpr uint32_t kTevReg[6] = {0xc0, 0xc8, 0xd0, 0xd8, 0xf0, 0xf8};
        push_cmd(cl, kTevReg[s], 0x000fff0fu);
        push_cmd(cl, kTevReg[s] + 1, 0x00000000u);
        push_cmd(cl, kTevReg[s] + 2, 0x00000000u);
        push_cmd(cl, kTevReg[s] + 3, 0x00000000u);
    }

    // Vertex shader program (VS = 0x2b0):
    // 0: mov o0, v0  (0x13: dst=0, src1=0, desc=0)
    // 1: mov o1, v1  (0x13: dst=1, src1=1, desc=0)
    // 2: end         (0x22)
    push_cmd(cl, 0x02cb, 0u);  // VS + SH_CODE_IDX = 0
    push_cmd(cl, 0x02cc, (0x13u << 26) | (0u << 21) | (0u << 12) | 0u);
    push_cmd(cl, 0x02cc, (0x13u << 26) | (1u << 21) | (1u << 12) | 0u);
    push_cmd(cl, 0x02cc, (0x22u << 26));
    // Swizzle table entry 0: identity xyzw
    push_cmd(cl, 0x02d5, 0u);  // VS + SH_SWZ_IDX = 0
    push_cmd(cl, 0x02d6, 0x0000036fu);  // VS + SH_SWZ_DATA

    // Output map: 2 outputs (o0=pos, o1=color)
    push_cmd(cl, 0x004f, 1u);  // 2 outputs - 1
    push_cmd(cl, 0x0050, 0x03020100u);  // o0 -> pos (0,1,2,3)
    push_cmd(cl, 0x0051, 0x13121110u);  // o1 -> color (0x10..0x13)
    push_cmd(cl, 0x0242, 1u);  // VS_NUM_ATTR = 2 - 1
    push_cmd(cl, 0x024a, 1u);  // VS_OUTMAP_TOTAL1 = 2 - 1
    push_cmd(cl, 0x0251, 1u);  // VS_OUTMAP_TOTAL2 = 2 - 1
    push_cmd(cl, 0x02b9, 1u);  // VS + SH_INPUT_CFG = 2 - 1
    push_cmd(cl, 0x02ba, 0u);  // VS + SH_ENTRY = 0
    push_cmd(cl, 0x02bb, 0x00000010u);  // VS + SH_PERM_LO: v0->0, v1->1
    push_cmd(cl, 0x02bd, 0x00000003u);  // VS + SH_OUTMASK = 3

    // Vertex attributes: base = kVertAddr >> 3, 2 attributes (vec4 float + vec4 ubyte)
    push_cmd(cl, 0x0200, kVertAddr >> 3);
    push_cmd(cl, 0x0201, 0x000000DFu);
    push_cmd(cl, 0x0202, 0x1u << 28);  // 2 attributes - 1 = 1 in bits [31:28]
    // Loader 0: offset=0, stride=20, count=2, comp0=0, comp1=1
    push_cmd(cl, 0x0203, kVertAddr - (kVertAddr & ~7u));
    push_cmd(cl, 0x0204, 0x00000010u);
    push_cmd(cl, 0x0205, (20u << 16) | (2u << 28));

    // Draw 6 vertices (2 triangles)
    push_cmd(cl, 0x0228, 6u);  // NUM_VERTICES
    push_cmd(cl, 0x022a, 0u);  // VERTEX_OFFSET
    push_cmd(cl, 0x025e, 0u);  // TOPOLOGY = triangles
    push_cmd(cl, 0x022e, 1u);  // DRAW (non-indexed)
    push_cmd(cl, 0x0231, 1u);  // POST_VERTEX_CACHE_FLUSH

    while (cl.size() & 1) cl.push_back(0);
    const uint32_t kClAddr = 0x20200000u;
    std::memcpy(mem::paddr_ptr(kClAddr), cl.data(), cl.size() * 4);

    gpu::process_command_list(kClAddr, static_cast<uint32_t>(cl.size() * 4));
    gpu::flush();

    // 4. DisplayTransfer from kColorAddr (tiled 240x400 RGBA8) to kDispAddr (linear 240x400 RGBA8)
    gpu::display_transfer(kColorAddr, kDispAddr, (kH << 16) | kW, (kH << 16) | kW, 0);

    // 5. Read upright 400x240 RGBA8 framebuffer
    const u32 *disp_ptr = nullptr;
    int dw = 0, dh = 0;
    if (gpu::get_display_image_for(kDispAddr, kW * 4, kH, &disp_ptr, &dw, &dh) && disp_ptr) {
        out_w = dw;
        out_h = dh;
        out_rgba.assign(disp_ptr, disp_ptr + static_cast<size_t>(dw) * dh);
    } else {
        out_w = kH;
        out_h = kW;
        out_rgba.resize(static_cast<size_t>(out_w) * out_h);
        gpu::fb_to_rgba(mem::paddr_ptr(kDispAddr), out_w, kW * 4, 0, out_rgba.data());
    }
}

}  // namespace

int main(int argc, char **argv) {
    bool open_window = false;
    std::string out_dir = "/tmp/linux_vk_test";
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--window") == 0) open_window = true;
        else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_dir = argv[++i];
    }

    fs::create_directories(out_dir);
    mem::init();

    // Force vk_native backend!
    setenv("GPU_BACKEND", "vk_native", 1);
    gpu::init();
    if (!gpu::hw_active()) {
        std::fprintf(stderr, "FAIL: vk_native backend failed to initialize!\n");
        return 1;
    }

    std::vector<uint32_t> vk_rgba;
    int w = 0, h = 0;
    setup_and_draw_scene(vk_rgba, w, h);

    if (w != 400 || h != 240 || vk_rgba.empty()) {
        std::fprintf(stderr, "FAIL: unexpected output dimensions %dx%d\n", w, h);
        return 1;
    }

    const std::string out_png = out_dir + "/vk_top.png";
    if (!gpu::write_png_rgba(out_png.c_str(), vk_rgba.data(), w, h)) {
        std::fprintf(stderr, "FAIL: could not write %s\n", out_png.c_str());
        return 1;
    }

    // Verify the rendered image is non-empty and contains expected drawn pixels (not all clear color).
    const uint32_t clear_px = vk_rgba[0];
    int non_clear = 0;
    for (uint32_t px : vk_rgba) {
        if (px != clear_px) ++non_clear;
    }
    std::printf("[linux_vk_render_test] Rendered %dx%d via vk_native (%d drawn pixels) -> %s\n",
                w,
                h,
                non_clear,
                out_png.c_str());
    if (non_clear < 1000) {
        std::fprintf(stderr, "FAIL: too few drawn pixels (%d), triangle did not rasterize!\n", non_clear);
        return 1;
    }

    // Dump all generated SPIR-V shaders for spirv-val verification.
    if (auto *pc = vk_native::active_pipeline_cache()) {
        const std::string spv_dir = out_dir + "/spv";
        pc->dump_spirv_for_validation(spv_dir);
        std::printf("[linux_vk_render_test] Dumped %zu SPIR-V binaries to %s\n",
                    pc->spirv_cache_size(),
                    spv_dir.c_str());
    }

    if (open_window) {
        if (SDL_Init(SDL_INIT_VIDEO)) {
            SDL_Window *win = SDL_CreateWindow("vk_native Linux Test (400x240)", 800, 480, 0);
            SDL_Renderer *ren = win ? SDL_CreateRenderer(win, nullptr) : nullptr;
            SDL_Texture *tex = ren ? SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, w, h) : nullptr;
            if (tex) {
                SDL_UpdateTexture(tex, nullptr, vk_rgba.data(), w * 4);
                for (int frame = 0; frame < 90; ++frame) {
                    SDL_Event ev;
                    while (SDL_PollEvent(&ev)) {
                        if (ev.type == SDL_EVENT_QUIT) frame = 999;
                    }
                    SDL_RenderClear(ren);
                    SDL_RenderTexture(ren, tex, nullptr, nullptr);
                    SDL_RenderPresent(ren);
                    SDL_Delay(16);
                }
                SDL_DestroyTexture(tex);
            }
            if (ren) SDL_DestroyRenderer(ren);
            if (win) SDL_DestroyWindow(win);
            SDL_Quit();
        }
    }

    std::printf("LINUX_VK_RENDER_TEST: PASS\n");
    return 0;
}
