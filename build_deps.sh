#!/usr/bin/env bash
# Builds SDL3 (shared), FreeType and HarfBuzz (static) for Android arm64-v8a with the NDK, into
# android/build/deps/prefix. libSDL3.so is also copied to android/build/deps/jniLibs/arm64-v8a/ so Gradle packages
# it into the APK (AdrenoTools needs all .so files extracted into nativeLibraryDir: useLegacyPackaging = true).
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-/home/studio64/Android/Sdk}}"
NDK="${ANDROID_NDK_HOME:-$SDK/ndk/27.2.12479018}"
[ -f "$NDK/build/cmake/android.toolchain.cmake" ] || { echo "NDK not found (set ANDROID_NDK_HOME)" >&2; exit 1; }
TOOLCHAIN="$NDK/build/cmake/android.toolchain.cmake"
EXT="$HERE/external"
BUILD="$HERE/build/deps"
PREFIX="$BUILD/prefix"
API="${ANDROID_API:-28}"
ABI=arm64-v8a
JOBS="${JOBS:-$(nproc)}"

CMAKE_COMMON=(
  -G Ninja
  "-DCMAKE_TOOLCHAIN_FILE=$TOOLCHAIN"
  "-DANDROID_ABI=$ABI"
  "-DANDROID_PLATFORM=android-$API"
  -DCMAKE_BUILD_TYPE=Release
  "-DCMAKE_INSTALL_PREFIX=$PREFIX"
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON
)

mkdir -p "$BUILD" "$PREFIX" "$BUILD/jniLibs/$ABI"

# ---------------------------------------------------------------- SDL3 3.4.22 (shared, the app's window/input/audio/GLES)
if [ ! -f "$PREFIX/lib/libSDL3.so" ]; then
  echo "== SDL3"
  cmake -S "$EXT/SDL" -B "$BUILD/sdl3" "${CMAKE_COMMON[@]}" \
    -DSDL_SHARED=ON -DSDL_STATIC=OFF \
    -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_INSTALL_TESTS=OFF \
    -DSDL_ANDROID_JAR=OFF
  cmake --build "$BUILD/sdl3" -j "$JOBS"
  cmake --install "$BUILD/sdl3"
fi
cp -f "$PREFIX/lib/libSDL3.so" "$BUILD/jniLibs/$ABI/libSDL3.so"

# ---------------------------------------------------------------- FreeType 2.13.3 (static, glyph rasteriser)
if [ ! -f "$PREFIX/lib/libfreetype.a" ]; then
  echo "== FreeType"
  cmake -S "$EXT/freetype" -B "$BUILD/freetype" "${CMAKE_COMMON[@]}" \
    -DBUILD_SHARED_LIBS=OFF \
    -DFT_DISABLE_ZLIB=TRUE -DFT_DISABLE_BZIP2=TRUE -DFT_DISABLE_PNG=TRUE \
    -DFT_DISABLE_HARFBUZZ=TRUE -DFT_DISABLE_BROTLI=TRUE
  cmake --build "$BUILD/freetype" -j "$JOBS"
  cmake --install "$BUILD/freetype"
fi

# ---------------------------------------------------------------- HarfBuzz 10.1.0 (static, text shaping, with hb-ft)
if [ ! -f "$PREFIX/lib/libharfbuzz.a" ]; then
  echo "== HarfBuzz"
  PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig" \
  cmake -S "$EXT/harfbuzz" -B "$BUILD/harfbuzz" "${CMAKE_COMMON[@]}" \
    "-DCMAKE_PREFIX_PATH=$PREFIX" \
    -DBUILD_SHARED_LIBS=OFF \
    -DHB_HAVE_FREETYPE=ON \
    -DHB_BUILD_SUBSET=OFF -DHB_BUILD_UTILS=OFF \
    -DFREETYPE_INCLUDE_DIRS="$PREFIX/include/freetype2" \
    -DFREETYPE_LIBRARY="$PREFIX/lib/libfreetype.a"
  cmake --build "$BUILD/harfbuzz" -j "$JOBS"
  cmake --install "$BUILD/harfbuzz"
fi

echo "deps ready: $PREFIX"
ls -lh "$PREFIX/lib/libSDL3.so" "$PREFIX/lib/libfreetype.a" "$PREFIX/lib/libharfbuzz.a"
