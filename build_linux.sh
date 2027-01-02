#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"

mkdir -p build_linux

COMMON_FLAGS=(
  -std=c++20 -O2 -Wall -Wno-unused-function -Wno-unused-variable
  -DVK_NO_PROTOTYPES
  -DVK_NATIVE_VMA_IMPLEMENTATION
  -Icore/runtime
  -Icore/third_party
  -Iexternal/volk
  -Iexternal/vulkan-headers/include
)

GPU_SRCS=(
  core/runtime/gpu/gpu.cpp
  core/runtime/gpu/fragment.cpp
  core/runtime/gpu/fsgen.cpp
  core/runtime/gpu/hw.cpp
  core/runtime/gpu/hwshared.cpp
  core/runtime/gpu/raster.cpp
  core/runtime/gpu/shader.cpp
  core/runtime/gpu/texture.cpp
  core/runtime/gpu/transfer.cpp
  core/runtime/gpu/vertex.cpp
  core/runtime/gpu/vk_native_bridge.cpp
  core/runtime/gpu/vsblob.cpp
)

VK_NATIVE_SRCS=(
  core/runtime/vk_native/vk_driver.cpp
  core/runtime/vk_native/vk_context.cpp
  core/runtime/vk_native/vk_swapchain.cpp
  core/runtime/vk_native/vk_resources.cpp
  core/runtime/vk_native/vk_pipeline.cpp
  core/runtime/vk_native/vk_backend.cpp
  external/volk/volk.c
)

echo "== Building build_linux/gpu_replay (with vk_native)"
clang++ "${COMMON_FLAGS[@]}" \
  tools/gpu_replay.cpp \
  "${GPU_SRCS[@]}" "${VK_NATIVE_SRCS[@]}" \
  -lshaderc -ldl -lpthread \
  -o build_linux/gpu_replay

echo "== Building build_linux/linux_vk_render_test (with vk_native + SDL3)"
clang++ "${COMMON_FLAGS[@]}" \
  tools/linux_vk_render_test.cpp \
  "${GPU_SRCS[@]}" "${VK_NATIVE_SRCS[@]}" \
  -lshaderc -lSDL3 -ldl -lpthread \
  -o build_linux/linux_vk_render_test

echo "== Done: build_linux/gpu_replay, build_linux/linux_vk_render_test"
