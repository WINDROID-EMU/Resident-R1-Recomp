// Bridge wiring the decoupled vk_native F1 modules (Turnip/AdrenoTools driver loader,
// Vulkan 1.3 context & capabilities, and swapchain) into rev_core.
#include "pica_state/pica_state.h"
#include "rt.h"
#include "vk_native/vk_backend.h"
#include "vk_native/vk_context.h"
#include "vk_native/vk_driver.h"
#include "vk_native/vk_pipeline.h"
#include "vk_native/vk_resources.h"
#include "vk_native/vk_swapchain.h"

#ifdef __ANDROID__
#include <SDL3/SDL_system.h>
#endif

namespace gpu {

const HwBackend *vk_native_backend() {
    return vk_native::vk_native_backend();
}

static void vk_native_log(const char *level, const char *msg) {
    LOG("[vk_native][%s] %s\n", level ? level : "INFO", msg ? msg : "");
}

// Probes and logs the active Vulkan 1.3 driver (Turnip vs system) and writes capabilities.json.
bool vk_native_probe(const char *caps_json_path, const char *boot_marker_path) {
    std::string caps_path = caps_json_path ? caps_json_path : "";
    std::string marker_path = boot_marker_path ? boot_marker_path : "";
#ifdef __ANDROID__
    if (const char *in = SDL_GetAndroidInternalStoragePath(); in && *in) {
        if (caps_path.empty()) caps_path = std::string(in) + "/capabilities.json";
        if (marker_path.empty()) marker_path = std::string(in) + "/vk_boot_marker";
    }
#endif

    vk_native::DriverConfig dcfg;
    dcfg.boot_marker_path = marker_path;
    dcfg.log_cb = vk_native_log;
    const vk_native::DriverLoadResult load_res = vk_native::load_vulkan_driver(dcfg);
    if (!load_res.ok) return false;

    vk_native::ContextConfig ccfg;
    ccfg.require_swapchain = false;
    ccfg.log_cb = vk_native_log;
    vk_native::VulkanContext ctx;
    if (!ctx.init(ccfg)) return false;

    vk_native::clear_boot_marker(load_res.boot_marker_path);
    if (!caps_path.empty()) {
        ctx.write_capabilities_json(caps_path);
    }
    ctx.shutdown();
    return true;
}

}  // namespace gpu
