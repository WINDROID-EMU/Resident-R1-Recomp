// Vulkan 1.3 instance, physical device, logical device, validation layers,
// mandatory 1.3 features, optional feature/extension runtime queries, and capabilities.json.
#pragma once

#include <volk.h>

#include <cstdint>
#include <string>
#include <vector>

#include "vk_driver.h"

namespace vk_native {

struct ContextConfig {
    std::string app_name = "revelation-1-recomp";
    uint32_t app_version = VK_MAKE_VERSION(0, 1, 0);
    bool enable_validation = false;       // Also enabled if env REV_VK_VALIDATION=1
    bool enable_sync_validation = true;   // Enabled when validation is active
    bool require_swapchain = true;        // Set false for headless compute/smoke tests
    std::vector<const char *> extra_instance_extensions;
    LogCallback log_cb = nullptr;
};

struct MandatoryFeatures13 {
    bool dynamic_rendering = false;
    bool synchronization2 = false;
    bool extended_dynamic_state = false;
    bool extended_dynamic_state2 = false;
    bool maintenance4 = false;
    bool timeline_semaphore = false;
};

struct OptionalFeatures {
    bool texture_compression_etc2 = false;
    bool logic_op = false;
    bool shader_clip_distance = false;
    bool fragment_stores_and_atomics = false;
    bool sampler_anisotropy = false;
};

struct OptionalExtensions {
    bool khr_swapchain = false;
    bool khr_push_descriptor = false;
    bool ext_extended_dynamic_state = false;
    bool ext_extended_dynamic_state2 = false;
    bool ext_extended_dynamic_state3 = false;
    bool ext_vertex_input_dynamic_state = false;
    bool ext_custom_border_color = false;
    bool ext_graphics_pipeline_library = false;
    bool khr_dynamic_rendering_local_read = false;
    bool ext_rasterization_order_attachment_access = false;
    bool ext_attachment_feedback_loop_layout = false;
    bool ext_index_type_uint8 = false;
};

struct DeviceCapabilities {
    std::string device_name;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    DriverPropertiesInfo driver;
    MandatoryFeatures13 mandatory_13;
    OptionalFeatures optional_features;
    OptionalExtensions optional_extensions;
    uint32_t validation_error_count = 0;
};

class VulkanContext {
public:
    VulkanContext() = default;
    ~VulkanContext();

    VulkanContext(const VulkanContext &) = delete;
    VulkanContext &operator=(const VulkanContext &) = delete;

    // Creates VkInstance (1.3), selects VkPhysicalDevice, and creates VkDevice
    // with mandatory Vulkan 1.3 features and queried optional features/extensions.
    // Assumes volk has already been initialized via load_vulkan_driver().
    bool init(const ContextConfig &config);
    void shutdown();

    bool is_valid() const noexcept { return device_ != VK_NULL_HANDLE; }
    VkInstance instance() const noexcept { return instance_; }
    VkPhysicalDevice physical_device() const noexcept { return physical_device_; }
    VkDevice device() const noexcept { return device_; }
    VkQueue graphics_queue() const noexcept { return graphics_queue_; }
    uint32_t graphics_queue_family() const noexcept { return graphics_queue_family_; }

    const DeviceCapabilities &capabilities() const noexcept { return caps_; }
    bool validation_enabled() const noexcept { return validation_active_; }
    uint32_t validation_error_count() const noexcept { return validation_errors_; }

    // Formats capabilities.json string and writes it atomically to `path`.
    std::string format_capabilities_json() const;
    bool write_capabilities_json(const std::string &path) const;

private:
    bool create_instance(const ContextConfig &config);
    bool select_physical_device(const ContextConfig &config);
    bool create_logical_device(const ContextConfig &config);

    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT debug_messenger_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue graphics_queue_ = VK_NULL_HANDLE;
    uint32_t graphics_queue_family_ = 0;

    bool validation_active_ = false;
    uint32_t validation_errors_ = 0;
    LogCallback log_cb_ = nullptr;
    DeviceCapabilities caps_{};
};

}  // namespace vk_native
