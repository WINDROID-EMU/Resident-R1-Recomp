#include "vk_context.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace fs = std::filesystem;

namespace vk_native {

namespace {

void default_log(const char *level, const char *msg) {
    std::fprintf(stderr, "[vk_context][%s] %s\n", level, msg);
}

void emit_log(LogCallback cb, const char *level, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    (cb ? cb : default_log)(level, buf);
}

std::string json_escape(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out += c; break;
        }
    }
    return out;
}

bool env_truthy(const char *name) {
    const char *v = std::getenv(name);
    return v && *v && std::strcmp(v, "0") != 0;
}

VKAPI_ATTR VkBool32 VKAPI_CALL debug_utils_callback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT /*type*/,
    const VkDebugUtilsMessengerCallbackDataEXT *data,
    void *user_data) {
    auto *err_count = static_cast<uint32_t *>(user_data);
    const char *level = "INFO";
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        level = "ERROR";
        if (err_count) ++(*err_count);
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        level = "WARN";
    }
    const char *id_name = (data && data->pMessageIdName) ? data->pMessageIdName : "VUID";
    const char *msg = (data && data->pMessage) ? data->pMessage : "";
    std::fprintf(stderr, "[vk_validation][%s] (%s) %s\n", level, id_name, msg);
    return VK_FALSE;
}

}  // namespace

VulkanContext::~VulkanContext() {
    shutdown();
}

bool VulkanContext::init(const ContextConfig &config) {
    shutdown();
    log_cb_ = config.log_cb;

    if (!create_instance(config)) {
        shutdown();
        return false;
    }
    if (!select_physical_device(config)) {
        shutdown();
        return false;
    }
    if (!create_logical_device(config)) {
        shutdown();
        return false;
    }
    return true;
}

void VulkanContext::shutdown() {
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }
    graphics_queue_ = VK_NULL_HANDLE;
    physical_device_ = VK_NULL_HANDLE;

    if (debug_messenger_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE &&
        vkDestroyDebugUtilsMessengerEXT != nullptr) {
        vkDestroyDebugUtilsMessengerEXT(instance_, debug_messenger_, nullptr);
        debug_messenger_ = VK_NULL_HANDLE;
    }
    if (instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
    }
    validation_active_ = false;
}

bool VulkanContext::create_instance(const ContextConfig &config) {
    uint32_t loader_api = volkGetInstanceVersion();
    if (loader_api < VK_API_VERSION_1_3) {
        emit_log(log_cb_, "ERROR", "Vulkan loader API version %s < 1.3.0",
                 format_vk_version(loader_api).c_str());
        return false;
    }

    uint32_t ext_count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, nullptr);
    std::vector<VkExtensionProperties> avail_exts(ext_count);
    if (ext_count > 0) {
        vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, avail_exts.data());
    }
    std::unordered_set<std::string> ext_set;
    for (const auto &e : avail_exts) ext_set.insert(e.extensionName);

    std::vector<const char *> enabled_exts = config.extra_instance_extensions;
    auto add_ext_if_avail = [&](const char *name) {
        if (ext_set.count(name)) {
            if (std::find_if(enabled_exts.begin(), enabled_exts.end(),
                             [name](const char *s) { return std::strcmp(s, name) == 0; }) == enabled_exts.end()) {
                enabled_exts.push_back(name);
            }
            return true;
        }
        return false;
    };

    const bool want_validation = config.enable_validation || env_truthy("REV_VK_VALIDATION");
    std::vector<const char *> enabled_layers;
    bool has_debug_utils = false;

    if (want_validation) {
        uint32_t layer_count = 0;
        vkEnumerateInstanceLayerProperties(&layer_count, nullptr);
        std::vector<VkLayerProperties> layers(layer_count);
        if (layer_count > 0) vkEnumerateInstanceLayerProperties(&layer_count, layers.data());

        bool found_validation = false;
        for (const auto &l : layers) {
            if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0) {
                found_validation = true;
                break;
            }
        }
        if (found_validation) {
            enabled_layers.push_back("VK_LAYER_KHRONOS_validation");
            has_debug_utils = add_ext_if_avail(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            validation_active_ = true;
            emit_log(log_cb_, "INFO", "Enabling VK_LAYER_KHRONOS_validation (sync_validation=%s)",
                     config.enable_sync_validation ? "on" : "off");
        } else {
            emit_log(log_cb_, "WARN", "REV_VK_VALIDATION requested but VK_LAYER_KHRONOS_validation not found");
        }
    }

    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = config.app_name.c_str();
    app_info.applicationVersion = config.app_version;
    app_info.pEngineName = "rev-vk-native";
    app_info.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app_info;
    ici.enabledLayerCount = static_cast<uint32_t>(enabled_layers.size());
    ici.ppEnabledLayerNames = enabled_layers.data();
    ici.enabledExtensionCount = static_cast<uint32_t>(enabled_exts.size());
    ici.ppEnabledExtensionNames = enabled_exts.data();

    VkValidationFeatureEnableEXT val_enables[] = {
        VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT,
    };
    VkValidationFeaturesEXT val_features{};
    if (validation_active_ && config.enable_sync_validation &&
        ext_set.count(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME)) {
        add_ext_if_avail(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
        ici.enabledExtensionCount = static_cast<uint32_t>(enabled_exts.size());
        ici.ppEnabledExtensionNames = enabled_exts.data();

        val_features.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
        val_features.enabledValidationFeatureCount = 1;
        val_features.pEnabledValidationFeatures = val_enables;
        ici.pNext = &val_features;
    }

    VkResult res = vkCreateInstance(&ici, nullptr, &instance_);
    if (res != VK_SUCCESS) {
        emit_log(log_cb_, "ERROR", "vkCreateInstance failed: %d", static_cast<int>(res));
        return false;
    }

    volkLoadInstance(instance_);

    if (validation_active_ && has_debug_utils && vkCreateDebugUtilsMessengerEXT != nullptr) {
        VkDebugUtilsMessengerCreateInfoEXT dmci{};
        dmci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        dmci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                               VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dmci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dmci.pfnUserCallback = debug_utils_callback;
        dmci.pUserData = &validation_errors_;
        vkCreateDebugUtilsMessengerEXT(instance_, &dmci, nullptr, &debug_messenger_);
    }

    return true;
}

bool VulkanContext::select_physical_device(const ContextConfig &config) {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance_, &count, nullptr);
    if (count == 0) {
        emit_log(log_cb_, "ERROR", "No Vulkan physical devices found");
        return false;
    }
    std::vector<VkPhysicalDevice> devs(count);
    vkEnumeratePhysicalDevices(instance_, &count, devs.data());

    VkPhysicalDevice best_dev = VK_NULL_HANDLE;
    uint32_t best_qfam = 0;
    int best_score = -1;

    for (VkPhysicalDevice pd : devs) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(pd, &props);
        if (props.apiVersion < VK_API_VERSION_1_3) continue;

        uint32_t qcount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> qprops(qcount);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcount, qprops.data());

        uint32_t gfx_fam = UINT32_MAX;
        for (uint32_t i = 0; i < qcount; ++i) {
            if (qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                gfx_fam = i;
                break;
            }
        }
        if (gfx_fam == UINT32_MAX) continue;

        int score = 10;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score += 100;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score += 50;

        // Prefer Turnip if present
        VkPhysicalDeviceDriverProperties dprops{};
        dprops.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &dprops;
        vkGetPhysicalDeviceProperties2(pd, &p2);
        if (dprops.driverID == VK_DRIVER_ID_MESA_TURNIP) score += 1000;

        if (score > best_score) {
            best_score = score;
            best_dev = pd;
            best_qfam = gfx_fam;
        }
    }

    if (best_dev == VK_NULL_HANDLE) {
        emit_log(log_cb_, "ERROR", "No Vulkan 1.3 physical device with graphics queue found");
        return false;
    }

    physical_device_ = best_dev;
    graphics_queue_family_ = best_qfam;

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physical_device_, &props);
    caps_.device_name = props.deviceName;
    caps_.vendor_id = props.vendorID;
    caps_.device_id = props.deviceID;
    caps_.driver = query_and_log_driver_properties(physical_device_, props.apiVersion, log_cb_);

    (void)config;
    return true;
}

bool VulkanContext::create_logical_device(const ContextConfig &config) {
    uint32_t ext_count = 0;
    vkEnumerateDeviceExtensionProperties(physical_device_, nullptr, &ext_count, nullptr);
    std::vector<VkExtensionProperties> avail_exts(ext_count);
    if (ext_count > 0) {
        vkEnumerateDeviceExtensionProperties(physical_device_, nullptr, &ext_count, avail_exts.data());
    }
    std::unordered_set<std::string> ext_set;
    for (const auto &e : avail_exts) ext_set.insert(e.extensionName);

    auto &ox = caps_.optional_extensions;
    ox.khr_swapchain = ext_set.count(VK_KHR_SWAPCHAIN_EXTENSION_NAME) > 0;
    ox.khr_push_descriptor = ext_set.count(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME) > 0;
    ox.ext_extended_dynamic_state = ext_set.count(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME) > 0;
    ox.ext_extended_dynamic_state2 = ext_set.count(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME) > 0;
    ox.ext_extended_dynamic_state3 = ext_set.count(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME) > 0;
    ox.ext_vertex_input_dynamic_state = ext_set.count(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME) > 0;
    ox.ext_custom_border_color = ext_set.count(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME) > 0;
    ox.ext_graphics_pipeline_library = ext_set.count(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) > 0;
    ox.khr_dynamic_rendering_local_read = ext_set.count(VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME) > 0;
    ox.ext_rasterization_order_attachment_access =
        ext_set.count(VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME) > 0;
    ox.ext_attachment_feedback_loop_layout =
        ext_set.count(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME) > 0;
    ox.ext_index_type_uint8 = ext_set.count(VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME) > 0;

    if (config.require_swapchain && !ox.khr_swapchain) {
        emit_log(log_cb_, "ERROR", "VK_KHR_swapchain is required but not supported");
        return false;
    }

    // Query features
    VkPhysicalDeviceVulkan13Features feat13{};
    feat13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;

    VkPhysicalDeviceVulkan12Features feat12{};
    feat12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    feat12.pNext = &feat13;

    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eds1{};
    eds1.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT;

    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT eds2{};
    eds2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT;

    void *tail = &feat13;
    auto chain_query = [&tail](auto &s) {
        s.pNext = nullptr;
        static_cast<VkBaseOutStructure *>(tail)->pNext = reinterpret_cast<VkBaseOutStructure *>(&s);
        tail = &s;
    };
    if (ox.ext_extended_dynamic_state) chain_query(eds1);
    if (ox.ext_extended_dynamic_state2) chain_query(eds2);

    VkPhysicalDeviceFeatures2 feat2{};
    feat2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    feat2.pNext = &feat12;
    vkGetPhysicalDeviceFeatures2(physical_device_, &feat2);

    // Check mandatory Vulkan 1.3 core features.
    // Note: dynamicRendering, synchronization2, maintenance4 are in VkPhysicalDeviceVulkan13Features;
    // extendedDynamicState and extendedDynamicState2 commands are promoted to Vulkan 1.3 core.
    auto &m13 = caps_.mandatory_13;
    m13.dynamic_rendering = (feat13.dynamicRendering == VK_TRUE);
    m13.synchronization2 = (feat13.synchronization2 == VK_TRUE);
    m13.maintenance4 = (feat13.maintenance4 == VK_TRUE);
    m13.timeline_semaphore = (feat12.timelineSemaphore == VK_TRUE);
    m13.extended_dynamic_state = ox.ext_extended_dynamic_state ? (eds1.extendedDynamicState == VK_TRUE) : true;
    m13.extended_dynamic_state2 = ox.ext_extended_dynamic_state2 ? (eds2.extendedDynamicState2 == VK_TRUE) : true;

    if (!m13.dynamic_rendering || !m13.synchronization2 || !m13.maintenance4 || !m13.timeline_semaphore) {
        emit_log(log_cb_, "ERROR",
                 "Missing mandatory Vulkan 1.3 features: dynamicRendering=%d sync2=%d maintenance4=%d timelineSemaphore=%d",
                 m13.dynamic_rendering, m13.synchronization2, m13.maintenance4, m13.timeline_semaphore);
        return false;
    }

    // Record optional core features
    auto &of = caps_.optional_features;
    of.texture_compression_etc2 = (feat2.features.textureCompressionETC2 == VK_TRUE);
    of.logic_op = (feat2.features.logicOp == VK_TRUE);
    of.shader_clip_distance = (feat2.features.shaderClipDistance == VK_TRUE);
    of.fragment_stores_and_atomics = (feat2.features.fragmentStoresAndAtomics == VK_TRUE);
    of.sampler_anisotropy = (feat2.features.samplerAnisotropy == VK_TRUE);

    // Build enabled extensions list
    std::vector<const char *> enabled_exts;
    auto push_ext = [&](bool flag, const char *name) {
        if (flag) enabled_exts.push_back(name);
    };
    push_ext(ox.khr_swapchain, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    push_ext(ox.khr_push_descriptor, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
    push_ext(ox.ext_extended_dynamic_state, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
    push_ext(ox.ext_extended_dynamic_state2, VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
    push_ext(ox.ext_extended_dynamic_state3, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
    push_ext(ox.ext_vertex_input_dynamic_state, VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
    push_ext(ox.ext_custom_border_color, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    push_ext(ox.ext_graphics_pipeline_library, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
    push_ext(ox.khr_dynamic_rendering_local_read, VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME);
    push_ext(ox.ext_rasterization_order_attachment_access,
             VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME);
    push_ext(ox.ext_attachment_feedback_loop_layout, VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME);
    push_ext(ox.ext_index_type_uint8, VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME);

    // Enable only the features we actually use
    VkPhysicalDeviceFeatures enabled_core{};
    enabled_core.textureCompressionETC2 = of.texture_compression_etc2 ? VK_TRUE : VK_FALSE;
    enabled_core.logicOp = of.logic_op ? VK_TRUE : VK_FALSE;
    enabled_core.shaderClipDistance = of.shader_clip_distance ? VK_TRUE : VK_FALSE;
    enabled_core.fragmentStoresAndAtomics = of.fragment_stores_and_atomics ? VK_TRUE : VK_FALSE;
    enabled_core.samplerAnisotropy = of.sampler_anisotropy ? VK_TRUE : VK_FALSE;

    VkPhysicalDeviceVulkan12Features en12{};
    en12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    en12.timelineSemaphore = VK_TRUE;

    VkPhysicalDeviceVulkan13Features en13{};
    en13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    en13.dynamicRendering = VK_TRUE;
    en13.synchronization2 = VK_TRUE;
    en13.maintenance4 = VK_TRUE;
    en12.pNext = &en13;

    void *en_tail = &en13;
    auto chain_enable = [&en_tail](auto &s) {
        s.pNext = nullptr;
        static_cast<VkBaseOutStructure *>(en_tail)->pNext = reinterpret_cast<VkBaseOutStructure *>(&s);
        en_tail = &s;
    };
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT en_eds1{};
    en_eds1.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT;
    en_eds1.extendedDynamicState = VK_TRUE;
    if (ox.ext_extended_dynamic_state && m13.extended_dynamic_state) chain_enable(en_eds1);

    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT en_eds2{};
    en_eds2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT;
    en_eds2.extendedDynamicState2 = VK_TRUE;
    if (ox.ext_extended_dynamic_state2 && m13.extended_dynamic_state2) chain_enable(en_eds2);

    float queue_prio = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = graphics_queue_family_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &queue_prio;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &en12;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(enabled_exts.size());
    dci.ppEnabledExtensionNames = enabled_exts.data();
    dci.pEnabledFeatures = &enabled_core;

    VkResult res = vkCreateDevice(physical_device_, &dci, nullptr, &device_);
    if (res != VK_SUCCESS) {
        emit_log(log_cb_, "ERROR", "vkCreateDevice failed: %d", static_cast<int>(res));
        return false;
    }

    volkLoadDevice(device_);
    vkGetDeviceQueue(device_, graphics_queue_family_, 0, &graphics_queue_);

    emit_log(log_cb_, "INFO", "Vulkan 1.3 logical device created (%zu extensions enabled)", enabled_exts.size());
    return true;
}

std::string VulkanContext::format_capabilities_json() const {
    auto b = [](bool v) { return v ? "true" : "false"; };
    std::ostringstream os;
    os << "{\n";
    os << "  \"deviceName\": \"" << json_escape(caps_.device_name) << "\",\n";
    os << "  \"vendorID\": " << caps_.vendor_id << ",\n";
    os << "  \"deviceID\": " << caps_.device_id << ",\n";
    os << "  \"driverID\": " << caps_.driver.driver_id << ",\n";
    os << "  \"driverName\": \"" << json_escape(caps_.driver.driver_name) << "\",\n";
    os << "  \"driverInfo\": \"" << json_escape(caps_.driver.driver_info) << "\",\n";
    os << "  \"apiVersion\": \"" << format_vk_version(caps_.driver.api_version) << "\",\n";
    os << "  \"isTurnip\": " << b(caps_.driver.is_turnip) << ",\n";
    os << "  \"mandatory13\": {\n";
    os << "    \"dynamicRendering\": " << b(caps_.mandatory_13.dynamic_rendering) << ",\n";
    os << "    \"synchronization2\": " << b(caps_.mandatory_13.synchronization2) << ",\n";
    os << "    \"extendedDynamicState\": " << b(caps_.mandatory_13.extended_dynamic_state) << ",\n";
    os << "    \"extendedDynamicState2\": " << b(caps_.mandatory_13.extended_dynamic_state2) << ",\n";
    os << "    \"maintenance4\": " << b(caps_.mandatory_13.maintenance4) << ",\n";
    os << "    \"timelineSemaphore\": " << b(caps_.mandatory_13.timeline_semaphore) << "\n";
    os << "  },\n";
    os << "  \"optionalFeatures\": {\n";
    os << "    \"textureCompressionETC2\": " << b(caps_.optional_features.texture_compression_etc2) << ",\n";
    os << "    \"logicOp\": " << b(caps_.optional_features.logic_op) << ",\n";
    os << "    \"shaderClipDistance\": " << b(caps_.optional_features.shader_clip_distance) << ",\n";
    os << "    \"fragmentStoresAndAtomics\": " << b(caps_.optional_features.fragment_stores_and_atomics) << ",\n";
    os << "    \"samplerAnisotropy\": " << b(caps_.optional_features.sampler_anisotropy) << "\n";
    os << "  },\n";
    os << "  \"optionalExtensions\": {\n";
    os << "    \"VK_KHR_swapchain\": " << b(caps_.optional_extensions.khr_swapchain) << ",\n";
    os << "    \"VK_KHR_push_descriptor\": " << b(caps_.optional_extensions.khr_push_descriptor) << ",\n";
    os << "    \"VK_EXT_extended_dynamic_state3\": " << b(caps_.optional_extensions.ext_extended_dynamic_state3) << ",\n";
    os << "    \"VK_EXT_vertex_input_dynamic_state\": " << b(caps_.optional_extensions.ext_vertex_input_dynamic_state) << ",\n";
    os << "    \"VK_EXT_custom_border_color\": " << b(caps_.optional_extensions.ext_custom_border_color) << ",\n";
    os << "    \"VK_EXT_graphics_pipeline_library\": " << b(caps_.optional_extensions.ext_graphics_pipeline_library) << ",\n";
    os << "    \"VK_KHR_dynamic_rendering_local_read\": " << b(caps_.optional_extensions.khr_dynamic_rendering_local_read) << ",\n";
    os << "    \"VK_EXT_rasterization_order_attachment_access\": "
       << b(caps_.optional_extensions.ext_rasterization_order_attachment_access) << ",\n";
    os << "    \"VK_EXT_attachment_feedback_loop_layout\": "
       << b(caps_.optional_extensions.ext_attachment_feedback_loop_layout) << ",\n";
    os << "    \"VK_EXT_index_type_uint8\": " << b(caps_.optional_extensions.ext_index_type_uint8) << "\n";
    os << "  }\n";
    os << "}\n";
    return os.str();
}

bool VulkanContext::write_capabilities_json(const std::string &path) const {
    if (path.empty()) return false;
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
        emit_log(log_cb_, "WARN", "Failed to open %s for capabilities.json", tmp.c_str());
        return false;
    }
    const std::string json = format_capabilities_json();
    out.write(json.data(), static_cast<std::streamsize>(json.size()));
    out.close();
    if (!out) return false;
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    emit_log(log_cb_, "INFO", "Wrote %s", path.c_str());
    return true;
}

}  // namespace vk_native
