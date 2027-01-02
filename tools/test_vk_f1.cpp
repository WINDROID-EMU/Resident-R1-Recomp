// Phase F1 unit & smoke test for pica_state, vk_driver, vk_context, and vk_swapchain.
// Compile on Linux:
//   g++ -std=c++20 -DVK_NO_PROTOTYPES -Icore/runtime -Iexternal/volk -Iexternal/vulkan-headers/include
//       tools/test_vk_f1.cpp core/runtime/vk_native/vk_driver.cpp
//       core/runtime/vk_native/vk_context.cpp core/runtime/vk_native/vk_swapchain.cpp
//       external/volk/volk.c -ldl -o /tmp/test_vk_f1

#include "pica_state/pica_state.h"

#include <volk.h>

#include "vk_native/vk_context.h"
#include "vk_native/vk_driver.h"
#include "vk_native/vk_swapchain.h"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond);          \
            ++g_failures;                                                                   \
        }                                                                                   \
    } while (0)

void test_pica_state_decoupling_and_key() {
    pica::DrawState a{};
    pica::DrawState b{};
    CHECK(a.pipeline_key_hash() == b.pipeline_key_hash());

    // Dynamic state (viewport, scissor, blend_color, stencil_ref) must NOT change pipeline key.
    b.viewport.width = 800.0f;
    b.viewport.height = 480.0f;
    b.scissor.mode = pica::ScissorMode::Include;
    b.scissor.x2 = 400;
    b.blend.blend_color_rgba8 = 0x11223344u;
    b.depth_stencil.stencil_ref = 0x7Fu;
    CHECK(a.pipeline_key_hash() == b.pipeline_key_hash());

    // Fixed-function / shader state MUST change pipeline key.
    b.vs_hash = 0xDEADBEEFCAFEBABEULL;
    CHECK(a.pipeline_key_hash() != b.pipeline_key_hash());

    pica::DrawState c = a;
    c.tev_stages[0].color_op = 1;
    CHECK(a.pipeline_key_hash() != c.pipeline_key_hash());

    std::printf("[PASS] test_pica_state_decoupling_and_key\n");
}

void test_surface_transform_math() {
    CHECK(vk_native::surface_transform_to_degrees(VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) == 0);
    CHECK(vk_native::surface_transform_to_degrees(VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR) == 90);
    CHECK(vk_native::surface_transform_to_degrees(VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR) == 180);
    CHECK(vk_native::surface_transform_to_degrees(VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR) == 270);
    std::printf("[PASS] test_surface_transform_math\n");
}

void test_boot_marker_crash_guard() {
    const fs::path tmp_dir = fs::temp_directory_path() / "rev_vk_f1_boot_test";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);
    const std::string marker = (tmp_dir / "vk_boot_marker").string();

    // 1. Simulate a prior crash by pre-creating vk_boot_marker.
    {
        std::ofstream f(marker);
        f << "crashed_in_prev_boot\n";
    }
    CHECK(fs::exists(marker));

    vk_native::DriverConfig cfg{};
    cfg.boot_marker_path = marker;
    cfg.allow_custom_driver = true;

    vk_native::DriverLoadResult res = vk_native::load_vulkan_driver(cfg);
    CHECK(res.fell_back_from_crash == true);
    CHECK(res.used_custom_driver == false);

    // 2. Clear marker and verify removal.
    CHECK(vk_native::clear_boot_marker(marker));
    CHECK(!fs::exists(marker));

    // 3. Fresh boot creates marker, then clears it.
    vk_native::DriverLoadResult res2 = vk_native::load_vulkan_driver(cfg);
    CHECK(res2.fell_back_from_crash == false);
    CHECK(fs::exists(marker));
    CHECK(vk_native::clear_boot_marker(marker));
    CHECK(!fs::exists(marker));

    fs::remove_all(tmp_dir, ec);
    std::printf("[PASS] test_boot_marker_crash_guard\n");
}

void test_headless_vulkan_13_context_and_swapchain() {
    const fs::path tmp_dir = fs::temp_directory_path() / "rev_vk_f1_ctx_test";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    vk_native::DriverConfig dcfg{};
    dcfg.boot_marker_path = (tmp_dir / "vk_boot_marker").string();
    vk_native::DriverLoadResult drv = vk_native::load_vulkan_driver(dcfg);
    if (!drv.ok) {
        std::printf("[SKIP] test_headless_vulkan_13_context_and_swapchain (no Vulkan loader in env)\n");
        fs::remove_all(tmp_dir, ec);
        return;
    }

    vk_native::ContextConfig ccfg{};
    ccfg.app_name = "test_vk_f1";
    ccfg.require_swapchain = false;
    ccfg.enable_validation = false;

    vk_native::VulkanContext ctx;
    if (!ctx.init(ccfg)) {
        std::printf("[SKIP] test_headless_vulkan_13_context_and_swapchain (no Vulkan 1.3 ICD in env)\n");
        vk_native::clear_boot_marker(drv.boot_marker_path);
        fs::remove_all(tmp_dir, ec);
        return;
    }

    vk_native::clear_boot_marker(drv.boot_marker_path);
    CHECK(ctx.is_valid());
    CHECK(ctx.capabilities().mandatory_13.dynamic_rendering);
    CHECK(ctx.capabilities().mandatory_13.synchronization2);
    CHECK(ctx.capabilities().mandatory_13.maintenance4);
    CHECK(ctx.capabilities().mandatory_13.timeline_semaphore);

    const std::string caps_path = (tmp_dir / "capabilities.json").string();
    CHECK(ctx.write_capabilities_json(caps_path));
    CHECK(fs::exists(caps_path));

    std::ifstream in(caps_path);
    std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(json.find("\"driverID\"") != std::string::npos);
    CHECK(json.find("\"dynamicRendering\": true") != std::string::npos);

    // Test swapchain sync objects (timeline semaphore + 3 frames in flight) headlessly.
    vk_native::VulkanSwapchain sc;
    CHECK(sc.init(&ctx, VK_NULL_HANDLE, 0, 0, 3));
    CHECK(sc.frames_in_flight() == 3);
    sc.wait_idle();
    sc.shutdown();

    CHECK(ctx.validation_error_count() == 0);
    ctx.shutdown();
    fs::remove_all(tmp_dir, ec);
    std::printf("[PASS] test_headless_vulkan_13_context_and_swapchain\n");
}

}  // namespace

int main() {
    test_pica_state_decoupling_and_key();
    test_surface_transform_math();
    test_boot_marker_crash_guard();
    test_headless_vulkan_13_context_and_swapchain();

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("ALL F1 CHECKS PASSED\n");
    return 0;
}
