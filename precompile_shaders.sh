#!/usr/bin/env bash
# Automatically emits, compiles (to Vulkan 1.3 SPIR-V), validates, and packs all
# Vulkan shaders into app/src/main/assets/shaders.vkspv.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"

# Locate glslc and spirv-val (prefer Android NDK shader-tools, fallback to PATH)
NDK_DIR="${ANDROID_NDK_HOME:-}"
if [ -z "$NDK_DIR" ] && [ -f local.properties ]; then
  SDK_DIR="$(sed -n 's/^sdk\.dir=//p' local.properties | head -1)"
  [ -n "$SDK_DIR" ] && NDK_DIR="$(ls -d "$SDK_DIR"/ndk/* 2>/dev/null | sort -V | tail -1 || true)"
fi
SHADER_TOOLS=""
if [ -n "$NDK_DIR" ] && [ -d "$NDK_DIR/shader-tools/linux-x86_64" ]; then
  SHADER_TOOLS="$NDK_DIR/shader-tools/linux-x86_64"
fi

GLSLC="${GLSLC:-${SHADER_TOOLS:+$SHADER_TOOLS/glslc}}"
[ -x "${GLSLC:-}" ] || GLSLC="$(command -v glslc || true)"
[ -x "${GLSLC:-}" ] || { echo "error: glslc not found (install Android NDK or shaderc)" >&2; exit 1; }

SPIRV_VAL="${SPIRV_VAL:-${SHADER_TOOLS:+$SHADER_TOOLS/spirv-val}}"
[ -x "${SPIRV_VAL:-}" ] || SPIRV_VAL="$(command -v spirv-val || true)"

HOST_BIN="build/host/precompile_vk_shaders"
CXX="${CXX:-$(command -v clang++ || command -v g++)}"
mkdir -p build/host build/shader_cache

# Rebuild host emitter/packer if needed
NEED_BUILD=0
if [ ! -x "$HOST_BIN" ]; then
  NEED_BUILD=1
else
  for src in tools/precompile_vk_shaders.cpp core/runtime/gpu/fsgen.cpp core/runtime/gpu/shader.cpp \
             core/runtime/gpu/vsblob.cpp core/runtime/gpu/vk_texfilter.cpp core/runtime/gpu/vk_shaders.h; do
    if [ "$src" -nt "$HOST_BIN" ]; then NEED_BUILD=1; break; fi
  done
fi

if [ "$NEED_BUILD" -eq 1 ]; then
  echo "== building host shader precompiler ($CXX)"
  "$CXX" -std=c++20 -O2 -Icore/runtime -Icore/third_party \
    tools/precompile_vk_shaders.cpp \
    core/runtime/gpu/fsgen.cpp \
    core/runtime/gpu/shader.cpp \
    core/runtime/gpu/vsblob.cpp \
    core/runtime/gpu/vk_texfilter.cpp \
    -o "$HOST_BIN"
fi

# Optionally pull newly discovered shader lists from a connected Android device (/sdcard/REV1/shadercache)
if command -v adb >/dev/null 2>&1 && adb get-state >/dev/null 2>&1; then
  mkdir -p shadercache
  for rf in $(adb shell 'ls /sdcard/REV1/shadercache/*.bin 2>/dev/null' | tr -d '\r'); do
    adb pull "$rf" shadercache/ >/dev/null 2>&1 || true
  done
fi

# Collect any shader lists (pipelines.bin / vsprograms.bin / shadercache/*.bin)
LISTS=("$@")
for d in data shadercache; do
  if [ -d "$d" ]; then
    for f in "$d"/pipelines.bin "$d"/vsprograms.bin "$d"/*.bin "$d"/*.vs.bin; do
      [ -s "$f" ] && LISTS+=("$f")
    done
  fi
done

echo "== emitting Vulkan GLSL shaders"
"$HOST_BIN" --emit build/shader_cache "${LISTS[@]}"

echo "== compiling GLSL -> Vulkan 1.3 SPIR-V (parallel)"
JOBS="$(nproc 2>/dev/null || echo 4)"
export GLSLC SPIRV_VAL

compile_one() {
  local hex="$1" kind="$2" ext="$3" name="$4"
  local glsl="build/shader_cache/${hex}.${ext}"
  local spv="build/shader_cache/${hex}.spv"
  if [ -s "$spv" ] && [ "$spv" -nt "$glsl" ]; then
    return 0
  fi
  local stage="compute"
  [ "$ext" = "vert" ] && stage="vertex"
  [ "$ext" = "frag" ] && stage="fragment"
  "$GLSLC" --target-env=vulkan1.3 -O -fshader-stage="$stage" "$glsl" -o "$spv"
  if [ -x "${SPIRV_VAL:-}" ]; then
    "$SPIRV_VAL" --target-env vulkan1.3 "$spv"
  fi
}
export -f compile_one

awk '{print $1, $2, $3, $4}' build/shader_cache/manifest.txt | \
  xargs -P "$JOBS" -n 4 bash -c 'compile_one "$1" "$2" "$3" "$4"' _

echo "== packing SPIR-V bundle -> app/src/main/assets/shaders.vkspv"
"$HOST_BIN" --pack build/shader_cache app/src/main/assets/shaders.vkspv
ls -lh app/src/main/assets/shaders.vkspv
