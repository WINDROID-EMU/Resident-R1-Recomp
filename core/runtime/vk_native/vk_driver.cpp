#include "vk_driver.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>

#if defined(__linux__) || defined(__ANDROID__)
#include <dlfcn.h>
#include <unistd.h>
#endif

#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <SDL3/SDL_system.h>
#include <adrenotools/driver.h>
#include <jni.h>
#endif

namespace fs = std::filesystem;

namespace vk_native {

namespace {

void default_log(const char *level, const char *msg) {
    std::fprintf(stderr, "[vk_native][%s] %s\n", level, msg);
}

void emit_log(LogCallback cb, const char *level, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    (cb ? cb : default_log)(level, buf);
}

bool file_exists(const std::string &path) {
    if (path.empty()) return false;
    std::error_code ec;
    return fs::exists(path, ec);
}

bool regular_file(const std::string &path) {
    if (path.empty()) return false;
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool write_boot_marker(const std::string &path, LogCallback cb) {
    if (path.empty()) return false;
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        emit_log(cb, "WARN", "Failed to create boot marker at %s", path.c_str());
        return false;
    }
    out << "vk_init_in_progress\n";
    out.flush();
    return static_cast<bool>(out);
}

#ifdef __ANDROID__
std::string android_native_lib_dir() {
    JNIEnv *env = static_cast<JNIEnv *>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) return "";
    jclass act_cls = env->GetObjectClass(activity);
    if (!act_cls) return "";
    std::string out;
    jmethodID get_info = env->GetMethodID(act_cls, "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
    jobject info = get_info ? env->CallObjectMethod(activity, get_info) : nullptr;
    if (info) {
        jclass info_cls = env->GetObjectClass(info);
        jfieldID fid = info_cls ? env->GetFieldID(info_cls, "nativeLibraryDir", "Ljava/lang/String;") : nullptr;
        jstring s = fid ? static_cast<jstring>(env->GetObjectField(info, fid)) : nullptr;
        if (s) {
            const char *cs = env->GetStringUTFChars(s, nullptr);
            if (cs) {
                out = cs;
                env->ReleaseStringUTFChars(s, cs);
            }
            env->DeleteLocalRef(s);
        }
        if (info_cls) env->DeleteLocalRef(info_cls);
        env->DeleteLocalRef(info);
    }
    env->DeleteLocalRef(act_cls);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return "";
    }
    return out;
}

bool copy_if_changed(const std::string &src, const std::string &dst, LogCallback cb) {
    struct stat ss {}, ds {};
    if (stat(src.c_str(), &ss) != 0 || !S_ISREG(ss.st_mode)) return false;
    if (stat(dst.c_str(), &ds) == 0 && ds.st_size == ss.st_size && ds.st_mtime >= ss.st_mtime) return true;
    std::error_code ec;
    fs::create_directories(fs::path(dst).parent_path(), ec);
    std::ifstream in(src, std::ios::binary);
    if (!in) return false;
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << in.rdbuf();
    out.close();
    if (!out) {
        emit_log(cb, "WARN", "Failed to copy custom driver %s -> %s", src.c_str(), dst.c_str());
        return false;
    }
    chmod(dst.c_str(), 0700);
    emit_log(cb, "INFO", "Copied custom driver %s -> %s", src.c_str(), dst.c_str());
    return true;
}
#endif  // __ANDROID__

PFN_vkGetInstanceProcAddr open_system_vulkan(LogCallback cb, std::string &out_path) {
#if defined(__linux__) || defined(__ANDROID__)
    for (const char *lib : {"libvulkan.so", "libvulkan.so.1"}) {
        void *h = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
        if (!h) continue;
        auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(h, "vkGetInstanceProcAddr"));
        if (gipa) {
            out_path = lib;
            emit_log(cb, "INFO", "Loaded system Vulkan loader: %s", lib);
            return gipa;
        }
        dlclose(h);
    }
#endif
    return nullptr;
}

}  // namespace

std::string format_vk_version(uint32_t version) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u",
                  VK_API_VERSION_MAJOR(version),
                  VK_API_VERSION_MINOR(version),
                  VK_API_VERSION_PATCH(version));
    return buf;
}

bool clear_boot_marker(const std::string &boot_marker_path, LogCallback log_cb) {
    if (boot_marker_path.empty()) return true;
    std::error_code ec;
    if (!fs::exists(boot_marker_path, ec)) return true;
    const bool removed = fs::remove(boot_marker_path, ec);
    if (!removed) {
        emit_log(log_cb, "WARN", "Failed to remove boot marker %s: %s",
                 boot_marker_path.c_str(), ec.message().c_str());
        return false;
    }
    emit_log(log_cb, "INFO", "Cleared boot marker %s", boot_marker_path.c_str());
    return true;
}

DriverLoadResult load_vulkan_driver(const DriverConfig &config) {
    DriverLoadResult result;

    std::string internal = config.internal_dir;
    std::string external = config.external_dir;
    std::string cache = config.cache_dir;

#ifdef __ANDROID__
    if (internal.empty()) {
        if (const char *p = SDL_GetAndroidInternalStoragePath()) internal = p;
    }
    if (external.empty()) {
        if (const char *p = SDL_GetAndroidExternalStoragePath()) external = p;
    }
    if (cache.empty()) {
        if (const char *p = SDL_GetAndroidCachePath()) cache = p;
    }
#endif

    std::string marker_path = config.boot_marker_path;
    if (marker_path.empty() && !internal.empty()) {
        marker_path = internal + "/vk_boot_marker";
    }
    result.boot_marker_path = marker_path;

    // Boot-loop crash guard: if marker exists from a previous incomplete init,
    // force fallback to system libvulkan.so.
    bool allow_custom = config.allow_custom_driver;
    if (!marker_path.empty() && file_exists(marker_path)) {
        emit_log(config.log_cb, "WARN",
                 "Previous Vulkan init crashed (found %s). Falling back to system libvulkan.so.",
                 marker_path.c_str());
        allow_custom = false;
        result.fell_back_from_crash = true;
    } else if (!marker_path.empty()) {
        write_boot_marker(marker_path, config.log_cb);
    }

#ifdef __ANDROID__
    std::string driver_name = config.custom_driver_name.empty() ? "vulkan.adreno.so" : config.custom_driver_name;
    if (const char *env_name = std::getenv("REV_VULKAN_DRIVER_NAME"); env_name && *env_name) {
        driver_name = env_name;
    }

    const std::string drivers_dir = internal.empty() ? "" : (internal + "/drivers/");
    const std::string driver_internal = drivers_dir + driver_name;
    bool have_custom = false;

    if (allow_custom && !drivers_dir.empty() && internal[0] == '/') {
        std::string src = config.custom_driver_path;
        if (src.empty()) {
            if (const char *env_path = std::getenv("REV_VULKAN_DRIVER"); env_path && *env_path) {
                src = env_path;
            } else if (!external.empty()) {
                src = external + "/drivers/" + driver_name;
            }
        }
        if (!src.empty() && src != driver_internal) {
            copy_if_changed(src, driver_internal, config.log_cb);
        }
        have_custom = regular_file(driver_internal);
    }

    const std::string hook_dir = config.hook_lib_dir.empty() ? android_native_lib_dir() : config.hook_lib_dir;
    const std::string cache_tmp = cache.empty() ? "/data/local/tmp" : cache;

    if (!hook_dir.empty()) {
        const int flags = have_custom ? ADRENOTOOLS_DRIVER_CUSTOM : 0;
        void *handle = adrenotools_open_libvulkan(
            RTLD_NOW | RTLD_LOCAL, flags, cache_tmp.c_str(), hook_dir.c_str(),
            have_custom ? drivers_dir.c_str() : nullptr,
            have_custom ? driver_name.c_str() : nullptr, nullptr, nullptr);
        if (handle) {
            result.get_instance_proc_addr =
                reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(handle, "vkGetInstanceProcAddr"));
            if (result.get_instance_proc_addr) {
                result.used_custom_driver = have_custom;
                result.driver_path = have_custom ? driver_internal : "system:adrenotools";
                emit_log(config.log_cb, "INFO", "Loaded %s via AdrenoTools (hooks: %s)",
                         have_custom ? driver_internal.c_str() : "system libvulkan.so", hook_dir.c_str());

                const char *turbo_env = std::getenv("REV_TURBO");
                const bool turbo = (have_custom && config.enable_turbo && (!turbo_env || *turbo_env != '0')) ||
                                   (turbo_env && *turbo_env && *turbo_env != '0');
                if (turbo) adrenotools_set_turbo(true);
            }
        } else {
            emit_log(config.log_cb, "WARN",
                     "AdrenoTools failed to open Vulkan driver (hooks: %s); trying system libvulkan.so",
                     hook_dir.c_str());
        }
    } else {
        emit_log(config.log_cb, "WARN", "No nativeLibraryDir available for AdrenoTools; trying system libvulkan.so");
    }
#else
    // Desktop / non-Android: allow explicit REV_VULKAN_DRIVER override for testing,
    // otherwise use volkInitialize() / system libvulkan.so.
    if (allow_custom) {
        std::string custom_so = config.custom_driver_path;
        if (custom_so.empty()) {
            if (const char *env_path = std::getenv("REV_VULKAN_DRIVER"); env_path && *env_path) {
                custom_so = env_path;
            }
        }
        if (!custom_so.empty() && regular_file(custom_so)) {
            void *h = dlopen(custom_so.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (h) {
                result.get_instance_proc_addr =
                    reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(h, "vkGetInstanceProcAddr"));
                if (result.get_instance_proc_addr) {
                    result.used_custom_driver = true;
                    result.driver_path = custom_so;
                    emit_log(config.log_cb, "INFO", "Loaded custom Vulkan ICD: %s", custom_so.c_str());
                } else {
                    dlclose(h);
                }
            }
        }
    }
#endif

    if (!result.get_instance_proc_addr) {
        result.get_instance_proc_addr = open_system_vulkan(config.log_cb, result.driver_path);
    }

    if (result.get_instance_proc_addr) {
        volkInitializeCustom(result.get_instance_proc_addr);
        result.ok = true;
    } else if (volkInitialize() == VK_SUCCESS) {
        result.ok = true;
        result.driver_path = "volk:default";
        emit_log(config.log_cb, "INFO", "Loaded Vulkan via volkInitialize()");
    } else {
        emit_log(config.log_cb, "ERROR", "No Vulkan loader or driver found");
        result.ok = false;
    }

    return result;
}

DriverPropertiesInfo query_and_log_driver_properties(VkPhysicalDevice phys,
                                                     uint32_t api_version,
                                                     LogCallback log_cb) {
    DriverPropertiesInfo info{};
    info.api_version = api_version;

    VkPhysicalDeviceDriverProperties driver_props{};
    driver_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;

    VkPhysicalDeviceProperties2 props2{};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props2.pNext = &driver_props;

    vkGetPhysicalDeviceProperties2(phys, &props2);

    info.driver_id = static_cast<uint32_t>(driver_props.driverID);
    info.driver_name = driver_props.driverName;
    info.driver_info = driver_props.driverInfo;
    info.api_version = props2.properties.apiVersion;
    info.conformance_major = driver_props.conformanceVersion.major;
    info.conformance_minor = driver_props.conformanceVersion.minor;
    info.conformance_subminor = driver_props.conformanceVersion.subminor;
    info.conformance_patch = driver_props.conformanceVersion.patch;
    info.is_turnip = (driver_props.driverID == VK_DRIVER_ID_MESA_TURNIP);

    emit_log(log_cb, "INFO",
             "PhysicalDevice: %s | driverID=%u (%s) | driverName='%s' | driverInfo='%s' | apiVersion=%s",
             props2.properties.deviceName,
             info.driver_id,
             info.is_turnip ? "VK_DRIVER_ID_MESA_TURNIP" : "non-Turnip",
             info.driver_name.c_str(),
             info.driver_info.c_str(),
             format_vk_version(info.api_version).c_str());

    return info;
}

}  // namespace vk_native
