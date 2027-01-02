# Core 3DS recompilation runtime (HLE kernel, services, Vulkan/GLES GPU, audio, cheats, overlays).
# Built as an OBJECT library so all translation units (including SDL_main and weak symbols)
# link directly into the Android app's libmain.so.

set(CORE_RUNTIME "${CMAKE_CURRENT_LIST_DIR}/runtime")
set(CORE_THIRD_PARTY "${CMAKE_CURRENT_LIST_DIR}/third_party")

file(GLOB CORE_SRC CONFIGURE_DEPENDS
  "${CORE_RUNTIME}/*.cpp"
  "${CORE_RUNTIME}/services/*.cpp"
  "${CORE_RUNTIME}/gpu/*.cpp"
  "${CORE_RUNTIME}/vk_native/*.cpp"
  "${CORE_RUNTIME}/audio/*.cpp")

# Apple-only sources and desktop-only backends (libcurl, fontconfig, FFmpeg) are excluded on Android.
# Replaced by cloud_none.cpp, text_android.cpp, platform_posix.cpp, audio/aac_none.cpp, gpu/vk_android.cpp.
list(FILTER CORE_SRC EXCLUDE REGEX
  "/(cloud_curl|text_freetype|aac_audiotoolbox|aac_ffmpeg)\\.cpp$")

add_library(rev_core OBJECT ${CORE_SRC})

target_compile_definitions(rev_core PUBLIC "RECOMP_GAME=\"rev\"")

target_compile_options(rev_core PRIVATE
  -O2 -g -fPIC
  -Wall -Wno-unused-function -Wno-unused-variable
  -ffp-contract=off -fno-strict-aliasing)

target_include_directories(rev_core
  PUBLIC
    "${CORE_RUNTIME}"
    "${CORE_THIRD_PARTY}"
  PRIVATE
    "${REV_EXTERNAL}/volk"
    "${REV_EXTERNAL}/vulkan-headers/include"
    "${REV_EXTERNAL}/libadrenotools/include"
    "${REV_EXTERNAL}/shaderc-prebuilt/include"
    "${DEPS_PREFIX}/include/freetype2"
    "${DEPS_PREFIX}/include/harfbuzz")

target_link_libraries(rev_core PRIVATE SDL3::SDL3)
