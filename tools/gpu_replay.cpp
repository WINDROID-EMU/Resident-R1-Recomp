// Standalone F0 GX Capture Replayer (no game code required).
// Replays dump_<frame>/ (fcram.bin, vram.bin, gpustate.bin, ops.txt) through the PICA/GPU interface
// and writes out_top.png and out_bottom.png.
#include <sys/mman.h>
#include <sys/stat.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "gpu/gpu.h"
#include "gpu/png_util.h"
#include "loader.h"
#include "platform.h"
#include "rt.h"

namespace fs = std::filesystem;

// ---------------------------------------------------------------- minimal runtime stubs for gpu/*.cpp
u8 *g_mem = nullptr;
GameInfo g_game{};
std::string g_save_base = "/tmp";
static bool g_quiet = false;

void rt_log(const char *fmt, ...) {
    if (g_quiet) return;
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
    if (p == MAP_FAILED) rt_fatal("gpu_replay: cannot reserve 4 GiB guest address space\n");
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

// ---------------------------------------------------------------- replay helpers
static bool load_bin(const std::string &path, u32 va, u32 max_size) {
    FILE *fp = fopen(path.c_str(), "rb");
    if (!fp) {
        fprintf(stderr, "gpu_replay: cannot open %s\n", path.c_str());
        return false;
    }
    memset(gptr(va), 0, max_size);
    size_t n = fread(gptr(va), 1, max_size, fp);
    fclose(fp);
    if (!g_quiet) fprintf(stderr, "[replay] loaded %zu bytes from %s -> VA %08x\n", n, path.c_str(), va);
    return true;
}

static bool write_bin_zeros(const std::string &path, size_t size) {
    FILE *fp = fopen(path.c_str(), "wb");
    if (!fp) return false;
    if (size > 0) {
        std::vector<u8> zeros(std::min<size_t>(size, 65536), 0);
        size_t rem = size;
        while (rem > 0) {
            size_t chunk = std::min(rem, zeros.size());
            if (fwrite(zeros.data(), 1, chunk, fp) != chunk) {
                fclose(fp);
                return false;
            }
            rem -= chunk;
        }
    }
    fclose(fp);
    return true;
}

struct PresentRecord {
    int width = 0;
    int height = 0;
    std::string out_path;
    std::vector<u32> rgba;
};

static bool replay_dump(const std::string &dump_dir, const std::string &out_dir,
                        std::vector<PresentRecord> *presents_out = nullptr) {
    mem::init();

    if (!load_bin(dump_dir + "/fcram.bin", mem::LINEAR_BASE, mem::LINEAR_SIZE)) return false;
    if (!load_bin(dump_dir + "/vram.bin", mem::VRAM_BASE, mem::VRAM_SIZE)) return false;

    gpu::init();
    gpu::invalidate_memory(mem::FCRAM_PADDR, mem::LINEAR_SIZE);
    gpu::invalidate_memory(mem::VRAM_PADDR, mem::VRAM_SIZE);

    const std::string state_path = dump_dir + "/gpustate.bin";
    if (fs::exists(state_path)) {
        if (!gpu::load_state(state_path.c_str())) {
            fprintf(stderr, "gpu_replay: failed to load %s\n", state_path.c_str());
            return false;
        }
    } else {
        fprintf(stderr, "gpu_replay: warning: %s not found, using default GPU state\n", state_path.c_str());
    }

    std::ifstream ops(dump_dir + "/ops.txt");
    if (!ops) {
        fprintf(stderr, "gpu_replay: cannot open %s/ops.txt\n", dump_dir.c_str());
        return false;
    }

    fs::create_directories(out_dir);

    std::string line;
    int op_count = 0;
    int present_idx = 0;
    while (std::getline(ops, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        std::string op;
        ss >> op;
        if (op == "cmdlist") {
            u32 paddr = 0, size = 0;
            ss >> std::hex >> paddr >> size;
            gpu::process_command_list(paddr, size);
            op_count++;
        } else if (op == "fill") {
            u32 start = 0, end = 0, val = 0, ctrl = 0;
            ss >> std::hex >> start >> end >> val >> ctrl;
            gpu::memory_fill(start, end, val, ctrl);
            op_count++;
        } else if (op == "transfer") {
            u32 in_pa = 0, out_pa = 0, in_dims = 0, out_dims = 0, flags = 0;
            ss >> std::hex >> in_pa >> out_pa >> in_dims >> out_dims >> flags;
            gpu::display_transfer(in_pa, out_pa, in_dims, out_dims, flags);
            op_count++;
        } else if (op == "copy") {
            u32 in_pa = 0, out_pa = 0, size = 0, in_gap = 0, out_gap = 0, flags = 0;
            ss >> std::hex >> in_pa >> out_pa >> size >> in_gap >> out_gap >> flags;
            gpu::texture_copy(in_pa, out_pa, size, in_gap, out_gap, flags);
            op_count++;
        } else if (op == "present") {
            u32 fb_paddr = 0, stride = 0, fmt = 0;
            int h = 240, w = 400;
            ss >> std::hex >> fb_paddr >> std::dec >> h >> w >> std::hex >> stride >> fmt;

            gpu::flush();

            const bool is_bottom = (w == 320) || (w != 400 && present_idx == 1);
            const std::string out_path = out_dir + (is_bottom ? "/out_bottom.png" : "/out_top.png");

            PresentRecord rec;
            rec.out_path = out_path;
            const u32 *img = nullptr;
            int iw = 0, ih = 0;
            if (fb_paddr && gpu::get_display_image_for(fb_paddr, stride, (u32)w, &img, &iw, &ih) && img) {
                rec.width = iw;
                rec.height = ih;
                rec.rgba.assign(img, img + (size_t)iw * ih);
            } else {
                rec.width = w;
                rec.height = h;
                rec.rgba.resize((size_t)w * h);
                const u8 *src = fb_paddr ? mem::paddr_ptr(fb_paddr) : nullptr;
                gpu::fb_to_rgba(src, w, stride, fmt, rec.rgba.data());
            }

            if (!gpu::write_png_rgba(out_path.c_str(), rec.rgba.data(), rec.width, rec.height)) {
                fprintf(stderr, "gpu_replay: failed to write %s\n", out_path.c_str());
                return false;
            }
            if (!g_quiet)
                fprintf(stderr, "[replay] wrote %s (%dx%d)\n", out_path.c_str(), rec.width, rec.height);
            if (presents_out) presents_out->push_back(std::move(rec));
            present_idx++;
            op_count++;
        } else {
            fprintf(stderr, "gpu_replay: unknown op '%s'\n", op.c_str());
        }
    }

    if (!g_quiet) fprintf(stderr, "[replay] replayed %d ops from %s\n", op_count, dump_dir.c_str());
    return true;
}

// ---------------------------------------------------------------- synthetic F0 self-test
static int run_self_test(bool keep) {
    const std::string test_dir = "dump_test";
    fs::remove_all(test_dir);
    fs::create_directories(test_dir);

    mem::init();
    gpu::init();

    // Write minimal valid fcram.bin (1 MiB), vram.bin (6 MiB), and gpustate.bin
    if (!write_bin_zeros(test_dir + "/fcram.bin", 1024 * 1024) ||
        !write_bin_zeros(test_dir + "/vram.bin", mem::VRAM_SIZE) ||
        !gpu::save_state((test_dir + "/gpustate.bin").c_str())) {
        fprintf(stderr, "SELF-TEST FAIL: could not create synthetic dump files\n");
        return 1;
    }

    // Top screen: 400x240 RGBA8 (R=0x11, G=0x22, B=0x33, A=0xFF) -> MemoryFill word 0x112233FF
    // Bottom screen: 320x240 RGBA8 (R=0x44, G=0x88, B=0xCC, A=0xFF) -> MemoryFill word 0x4488CCFF
    const u32 top_fill = 0x112233FFu;
    const u32 bot_fill = 0x4488CCFFu;
    const u32 top_expected = 0xFF332211u;  // packed r | g<<8 | b<<16 | a<<24
    const u32 bot_expected = 0xFFCC8844u;

    // Write reference PNGs
    {
        std::vector<u32> ref_top(400 * 240, top_expected);
        std::vector<u32> ref_bot(320 * 240, bot_expected);
        if (!gpu::write_png_rgba((test_dir + "/reference_top.png").c_str(), ref_top.data(), 400, 240) ||
            !gpu::write_png_rgba((test_dir + "/reference_bottom.png").c_str(), ref_bot.data(), 320, 240)) {
            fprintf(stderr, "SELF-TEST FAIL: could not write reference PNGs\n");
            return 1;
        }
    }

    // Write synthetic ops.txt: MemoryFill -> DisplayTransfer (linear-to-linear) -> present
    {
        FILE *ops = fopen((test_dir + "/ops.txt").c_str(), "w");
        if (!ops) return 1;
        // Top: 0x18000000..0x1805DC00 (400*240*4 = 0x5DC00) -> 0x18100000, in/out_dims = (400<<16)|240 = 0x019000F0, flags=0x22
        fprintf(ops, "fill 18000000 1805dc00 %x 201\n", top_fill);
        fprintf(ops, "transfer 18000000 18100000 019000f0 019000f0 22\n");
        // Bottom: 0x18200000..0x1824B000 (320*240*4 = 0x4B000) -> 0x18300000, in/out_dims = (320<<16)|240 = 0x014000F0, flags=0x22
        fprintf(ops, "fill 18200000 1824b000 %x 201\n", bot_fill);
        fprintf(ops, "transfer 18200000 18300000 014000f0 014000f0 22\n");
        // Present both (stride = 240 * 4 = 0x3c0, format = 0 RGBA8)
        fprintf(ops, "present 18100000 240 400 3c0 0\n");
        fprintf(ops, "present 18300000 240 320 3c0 0\n");
        fclose(ops);
    }

    std::vector<PresentRecord> presents;
    if (!replay_dump(test_dir, test_dir, &presents)) {
        fprintf(stderr, "SELF-TEST FAIL: replay_dump returned false\n");
        return 1;
    }

    if (presents.size() != 2) {
        fprintf(stderr, "SELF-TEST FAIL: expected 2 presents, got %zu\n", presents.size());
        return 1;
    }

    auto verify = [](const PresentRecord &rec, int exp_w, int exp_h, u32 exp_px, const char *label) -> bool {
        if (rec.width != exp_w || rec.height != exp_h || rec.rgba.size() != (size_t)exp_w * exp_h) {
            fprintf(stderr, "SELF-TEST FAIL (%s): size %dx%d != %dx%d\n", label, rec.width, rec.height, exp_w, exp_h);
            return false;
        }
        for (size_t i = 0; i < rec.rgba.size(); i++) {
            if (rec.rgba[i] != exp_px) {
                fprintf(stderr, "SELF-TEST FAIL (%s): pixel %zu = %08x != %08x\n", label, i, rec.rgba[i], exp_px);
                return false;
            }
        }
        FILE *fp = fopen(rec.out_path.c_str(), "rb");
        if (!fp) {
            fprintf(stderr, "SELF-TEST FAIL (%s): missing output file %s\n", label, rec.out_path.c_str());
            return false;
        }
        u8 sig[8] = {};
        size_t n = fread(sig, 1, 8, fp);
        fclose(fp);
        static const u8 png_sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
        if (n != 8 || memcmp(sig, png_sig, 8) != 0) {
            fprintf(stderr, "SELF-TEST FAIL (%s): invalid PNG signature in %s\n", label, rec.out_path.c_str());
            return false;
        }
        return true;
    };

    const bool ok_top = verify(presents[0], 400, 240, top_expected, "top");
    const bool ok_bot = verify(presents[1], 320, 240, bot_expected, "bottom");

    if (!keep) fs::remove_all(test_dir);

    if (!ok_top || !ok_bot) return 1;
    printf("gpu_replay --self-test: PASS (top 400x240=%08x, bottom 320x240=%08x)\n", top_expected, bot_expected);
    return 0;
}

int main(int argc, char **argv) {
    bool self_test = false;
    bool keep = false;
    std::string dump_dir;
    std::string out_dir;

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--self-test") {
            self_test = true;
        } else if (arg == "--keep") {
            keep = true;
        } else if (arg == "--sw") {
            setenv("GPU_BACKEND", "sw", 1);
        } else if (arg == "--quiet") {
            g_quiet = true;
        } else if (arg == "--out" && i + 1 < argc) {
            out_dir = argv[++i];
        } else if (arg == "-h" || arg == "--help") {
            printf("Usage: %s <dump_dir> [--out <out_dir>] [--sw] [--quiet]\n"
                   "       %s --self-test [--keep] [--sw] [--quiet]\n",
                   argv[0], argv[0]);
            return 0;
        } else if (arg[0] != '-' && dump_dir.empty()) {
            dump_dir = arg;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", arg.c_str());
            return 1;
        }
    }

    if (self_test) return run_self_test(keep);
    if (dump_dir.empty()) {
        fprintf(stderr, "Error: missing <dump_dir> (or pass --self-test)\n");
        return 1;
    }
    if (out_dir.empty()) out_dir = dump_dir;
    return replay_dump(dump_dir, out_dir) ? 0 : 1;
}
