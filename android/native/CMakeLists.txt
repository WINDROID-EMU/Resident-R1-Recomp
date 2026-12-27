cmake_minimum_required(VERSION 3.22)
# Native part of the Android app: the 3dsrecomp runtime (runtime/) + the statically recompiled game (libgamecode.a,
# built on the device with Termux, see android/README.md), Vulkan through volk with the AdrenoTools driver loader,
# shaderc for the runtime's GLSL shaders, FreeType + HarfBuzz for the overlays' text, SDL3 for the window, input,
# audio and OpenGL ES presentation.
project(rev_recomp C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

if(NOT ANDROID)
  message(FATAL_ERROR "This project builds for Android (built by Gradle, see android/build_apk.sh and android/README.md)")
endif()

set(REV_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." CACHE PATH "workspace root")
set(DEPS_PREFIX "${CMAKE_CURRENT_LIST_DIR}/../build/deps/prefix" CACHE PATH "prefix with SDL3, FreeType and HarfBuzz")
set(REV_EXTERNAL "${CMAKE_CURRENT_LIST_DIR}/../external")
set(REV_RUNTIME "${REV_ROOT}/3dsrecomp/runtime")
set(REV_THIRD_PARTY "${REV_ROOT}/3dsrecomp/third_party")
set(REV_PREBUILT "${CMAKE_CURRENT_LIST_DIR}/../prebuilt/arm64-v8a")

# Newer Vulkan headers than NDK r27's (the Vulkan backend uses VK_KHR_dynamic_rendering_local_read); put them first.
include_directories(BEFORE "${REV_EXTERNAL}/vulkan-headers/include")

# ---------------------------------------------------------------- SDL3 (shared, built by build_deps.sh)
# (the NDK toolchain keeps find_package inside its sysroot; point SDL3_DIR at the deps prefix explicitly)
if(NOT EXISTS "${SDL3_DIR}/SDL3Config.cmake")
  set(SDL3_DIR "${DEPS_PREFIX}/lib/cmake/SDL3" CACHE PATH "SDL3 CMake package directory" FORCE)
endif()
find_package(SDL3 REQUIRED CONFIG NO_DEFAULT_PATH)

# ---------------------------------------------------------------- AdrenoTools (+ its namespace-bypass loader and hooks)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
add_subdirectory("${REV_EXTERNAL}/libadrenotools" "${CMAKE_BINARY_DIR}/libadrenotools" EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------- volk (Vulkan function pointers)
add_library(volk STATIC "${REV_EXTERNAL}/volk/volk.c")
target_include_directories(volk PUBLIC "${REV_EXTERNAL}/volk" "${REV_EXTERNAL}/vulkan-headers/include")
target_compile_definitions(volk PUBLIC VK_NO_PROTOTYPES)

# ---------------------------------------------------------------- runtime + gamecode -> libmain.so
file(GLOB RT_SRC
  "${REV_RUNTIME}/*.cpp"
  "${REV_RUNTIME}/services/*.cpp"
  "${REV_RUNTIME}/gpu/*.cpp"
  "${REV_RUNTIME}/audio/*.cpp")
# Apple-only sources and the Linux desktop's libcurl/fontconfig/FFmpeg backends are not built on Android.
# cloud_none.cpp, text_android.cpp, platform_posix.cpp, audio/aac_none.cpp and gpu/vk_android.cpp take their place.
# (Anchor the names: vk_texfilter.cpp ends in "texfilter.cpp" and must stay.)
list(FILTER RT_SRC EXCLUDE REGEX
  "/(cloud_curl|text_freetype|aac_audiotoolbox|aac_ffmpeg)\\.cpp$")

add_library(main SHARED ${RT_SRC})
target_compile_definitions(main PRIVATE "RECOMP_GAME=\"rev\"")
target_compile_options(main PRIVATE
  -O2 -g -fPIC
  -Wall -Wno-unused-function -Wno-unused-variable
  -ffp-contract=off -fno-strict-aliasing)
target_include_directories(main PRIVATE
  "${REV_RUNTIME}"
  "${REV_THIRD_PARTY}"
  "${REV_EXTERNAL}/volk"
  "${REV_EXTERNAL}/vulkan-headers/include"
  "${REV_EXTERNAL}/libadrenotools/include"
  "${REV_EXTERNAL}/shaderc-prebuilt/include"
  "${DEPS_PREFIX}/include/freetype2"
  "${DEPS_PREFIX}/include/harfbuzz")

# The game code compiled on the phone (Termux): libgamecode.a holds the 142 code_*.c translation units and table.c.
add_library(gamecode STATIC IMPORTED)
set_target_properties(gamecode PROPERTIES IMPORTED_LOCATION "${REV_PREBUILT}/libgamecode.a")

# static libs built by build_native.sh into DEPS_PREFIX
add_library(freetype STATIC IMPORTED)
set_target_properties(freetype PROPERTIES IMPORTED_LOCATION "${DEPS_PREFIX}/lib/libfreetype.a")
add_library(harfbuzz STATIC IMPORTED)
set_target_properties(harfbuzz PROPERTIES IMPORTED_LOCATION "${DEPS_PREFIX}/lib/libharfbuzz.a")
add_library(shaderc STATIC IMPORTED)
set_target_properties(shaderc PROPERTIES IMPORTED_LOCATION "${REV_EXTERNAL}/shaderc-prebuilt/lib/arm64-v8a/libshaderc.a")

target_link_libraries(main PRIVATE
  gamecode
  adrenotools
  volk
  SDL3::SDL3
  shaderc
  harfbuzz
  freetype
  android
  log
  dl
  m)

# libmain.so and the AdrenoTools hooks (libhook_impl.so, libmain_hook.so, ...) are shared targets: the Android
# build system packages all of them into lib/arm64-v8a/, extracted to nativeLibraryDir (useLegacyPackaging = true).
