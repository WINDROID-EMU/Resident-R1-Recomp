#!/usr/bin/env bash
# Builds the debug APK with Gradle + the Android SDK/NDK. Requires android/build_deps.sh to have run first (SDL3,
# FreeType, HarfBuzz in android/build/deps/prefix) and android/prebuilt/arm64-v8a/libgamecode.a (built on the phone
# with Termux, see android/README.md).
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"

[ -f build/deps/prefix/lib/libSDL3.so ] || { echo "run ./build_deps.sh first" >&2; exit 1; }
[ -f prebuilt/arm64-v8a/libgamecode.a ] || { echo "missing prebuilt/arm64-v8a/libgamecode.a" >&2; exit 1; }

if [ -x ./precompile_shaders.sh ]; then
  ./precompile_shaders.sh
fi

# The host's system gradle is 4.4.1; use the cached Gradle 8.12 distribution instead (or GRADLE=... to override).
GRADLE_BIN="${GRADLE:-}"
if [ -z "$GRADLE_BIN" ]; then
  GRADLE_BIN="$(ls -d "$HOME"/.gradle/wrapper/dists/gradle-8.12-bin/*/gradle-8.12/bin/gradle 2>/dev/null | head -1 || true)"
fi
if [ -z "$GRADLE_BIN" ]; then
  GRADLE_BIN="$(command -v gradle || true)"
fi
[ -x "$GRADLE_BIN" ] || { echo "Gradle 8.12 not found (set GRADLE=/path/to/gradle)" >&2; exit 1; }
echo "using $GRADLE_BIN"

"$GRADLE_BIN" --no-daemon --console=plain assembleDebug "$@"
ls -lh app/build/outputs/apk/debug/app-debug.apk
