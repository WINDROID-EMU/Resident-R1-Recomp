// Android Vulkan driver loading through AdrenoTools (libadrenotools): a custom driver (Mesa Turnip's
// vulkan.adreno.so) dropped in the app's external files dir drivers/ is copied to the internal files dir
// drivers/ (AdrenoTools refuses to dlopen drivers from shared storage) and loaded with ADRENOTOOLS_DRIVER_CUSTOM;
// without one, the system libvulkan.so is loaded through AdrenoTools' namespace hook, falling back to a plain
// dlopen("libvulkan.so").
#include "gpu/vk_android.h"

#include <adrenotools/driver.h>
#include <dlfcn.h>
#include <jni.h>
#include <sys/stat.h>
#include <unistd.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_system.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "rt.h"

namespace fs = std::filesystem;

namespace {

std::string native_lib_dir() {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject activity = (jobject)SDL_GetAndroidActivity();
    if (!env || !activity) return "";
    jclass act_cls = env->GetObjectClass(activity);
    if (!act_cls) return "";
    std::string out;
    jmethodID get_info = env->GetMethodID(act_cls, "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
    jobject info = get_info ? env->CallObjectMethod(activity, get_info) : nullptr;
    if (info) {
        jclass info_cls = env->GetObjectClass(info);
        jfieldID fid = info_cls ? env->GetFieldID(info_cls, "nativeLibraryDir", "Ljava/lang/String;") : nullptr;
        jstring s = fid ? (jstring)env->GetObjectField(info, fid) : nullptr;
        if (s) {
            const char *cs = env->GetStringUTFChars(s, nullptr);
            if (cs) out = cs;
            if (cs) env->ReleaseStringUTFChars(s, cs);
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

bool regular_file(const std::string &p) {
    struct stat st {};
    return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool copy_if_changed(const std::string &src, const std::string &dst) {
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
        LOG("gpu vulkan: failed to copy driver %s -> %s\n", src.c_str(), dst.c_str());
        return false;
    }
    chmod(dst.c_str(), 0700);
    LOG("gpu vulkan: copied custom driver %s -> %s\n", src.c_str(), dst.c_str());
    return true;
}

}  // namespace

void *vk_android_get_instance_proc_addr() {
    static bool tried = false;
    static void *gipa = nullptr;
    if (tried) return gipa;
    tried = true;

    const char *in_sdl = SDL_GetAndroidInternalStoragePath();
    const char *ex_sdl = SDL_GetAndroidExternalStoragePath();
    const char *ca_sdl = SDL_GetAndroidCachePath();
    const std::string internal = in_sdl ? in_sdl : "";
    const std::string external = ex_sdl ? ex_sdl : "";
    const std::string cache = ca_sdl ? ca_sdl : "";

    std::string driver_name = "vulkan.adreno.so";
    if (const char *n = getenv("REV_VULKAN_DRIVER_NAME"); n && *n) driver_name = n;

    // (libadrenotools does stat(customDriverDir + customDriverName) and expects the driver directory to end
    // with a slash: it is both the namespace's search path and the prefix it joins the driver name to)
    const std::string drivers_dir = internal + "/drivers/";
    const std::string driver_internal = drivers_dir + driver_name;
    bool have_driver = false;
    if (!drivers_dir.empty() && internal[0] == '/') {
        // An explicit driver path (any readable place, e.g. adb push to the external files dir) is the source;
        // otherwise the conventional <external files>/drivers/vulkan.adreno.so is picked up.
        std::string src;
        if (const char *p = getenv("REV_VULKAN_DRIVER"); p && *p) src = p;
        else if (!external.empty()) src = external + "/drivers/" + driver_name;
        if (!src.empty() && src != driver_internal) copy_if_changed(src, driver_internal);
        have_driver = regular_file(driver_internal);
    }

    const std::string hook_dir = native_lib_dir();
    const std::string cache_tmp = cache.empty() ? "/data/local/tmp" : cache;
    if (!hook_dir.empty()) {
        const int flags = have_driver ? ADRENOTOOLS_DRIVER_CUSTOM : 0;
        void *handle = adrenotools_open_libvulkan(RTLD_NOW | RTLD_LOCAL, flags, cache_tmp.c_str(), hook_dir.c_str(),
                                                  have_driver ? drivers_dir.c_str() : nullptr,
                                                  have_driver ? driver_name.c_str() : nullptr, nullptr, nullptr);
        if (handle) {
            gipa = dlsym(handle, "vkGetInstanceProcAddr");
            LOG("gpu vulkan: loaded %s through AdrenoTools (hooks %s)\n",
                have_driver ? ("custom driver " + driver_internal).c_str() : "system libvulkan.so", hook_dir.c_str());
            const char *t = getenv("REV_TURBO");
            if (have_driver && (!t || *t != '0')) adrenotools_set_turbo(true);
            else if (t && *t && *t != '0') adrenotools_set_turbo(true);
        } else {
            LOG("gpu vulkan: AdrenoTools could not open a Vulkan driver (hooks %s); trying libvulkan.so\n",
                hook_dir.c_str());
        }
    } else {
        LOG("gpu vulkan: no native library dir from the activity; trying libvulkan.so\n");
    }
    if (!gipa) {
        for (const char *lib : {"libvulkan.so", "libvulkan.so.1"}) {
            void *h = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
            if (!h) continue;
            gipa = dlsym(h, "vkGetInstanceProcAddr");
            if (gipa) {
                LOG("gpu vulkan: loaded %s directly\n", lib);
                break;
            }
            dlclose(h);
        }
    }
    if (!gipa) LOG("gpu vulkan: no Vulkan library or driver found\n");
    return gipa;
}
