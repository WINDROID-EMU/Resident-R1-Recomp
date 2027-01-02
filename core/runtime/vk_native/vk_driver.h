// Native Vulkan 1.3 driver loader (Turnip / AdrenoTools on Android, system/custom ICD on desktop)
// with boot-loop crash guard marker and VkPhysicalDeviceDriverProperties inspection.
#pragma once

#include <volk.h>

#include <cstdint>
#include <string>

namespace vk_native {

using LogCallback = void (*)(const char *level, const char *msg);

struct DriverConfig {
    // Optional explicit paths; when empty on Android, SDL3 storage paths are used.
    std::string internal_dir;
    std::string external_dir;
    std::string cache_dir;
    std::string hook_lib_dir;

    // Override custom driver filename/path (empty = "vulkan.adreno.so" or REV_VULKAN_DRIVER).
    std::string custom_driver_name;
    std::string custom_driver_path;

    // Override boot-loop crash marker path (empty = "<internal_dir>/vk_boot_marker").
    std::string boot_marker_path;

    bool allow_custom_driver = true;
    bool enable_turbo = true;
    LogCallback log_cb = nullptr;
};

struct DriverLoadResult {
    bool ok = false;
    bool used_custom_driver = false;
    bool fell_back_from_crash = false;
    std::string driver_path;
    std::string boot_marker_path;
    PFN_vkGetInstanceProcAddr get_instance_proc_addr = nullptr;
};

struct DriverPropertiesInfo {
    uint32_t driver_id = 0;
    std::string driver_name;
    std::string driver_info;
    uint32_t api_version = 0;
    uint32_t conformance_major = 0;
    uint32_t conformance_minor = 0;
    uint32_t conformance_subminor = 0;
    uint32_t conformance_patch = 0;
    bool is_turnip = false;
};

// Loads the Vulkan driver (Turnip via libadrenotools on Android if present and safe,
// otherwise system libvulkan.so), initializes volk, and manages the boot-loop crash guard.
DriverLoadResult load_vulkan_driver(const DriverConfig &config);

// Removes the boot-loop crash marker once Vulkan instance + device init has succeeded.
bool clear_boot_marker(const std::string &boot_marker_path, LogCallback log_cb = nullptr);

// Queries VkPhysicalDeviceDriverProperties (Vulkan 1.2+ core) and logs driverID,
// driverName, driverInfo, and apiVersion.
DriverPropertiesInfo query_and_log_driver_properties(VkPhysicalDevice phys,
                                                     uint32_t api_version,
                                                     LogCallback log_cb = nullptr);

// Formats a Vulkan packed version (VK_API_VERSION_*) as "major.minor.patch".
std::string format_vk_version(uint32_t version);

}  // namespace vk_native
