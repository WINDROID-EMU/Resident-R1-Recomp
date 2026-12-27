#!/usr/bin/env bash
# Installs a custom Vulkan driver (Mesa Turnip's vulkan.adreno.so; a vulkan.ad07xx.so build works too, it is
# renamed to vulkan.adreno.so because that is the name runtime/gpu/vk_android.cpp opens) for the AdrenoTools
# loader:
#   android/push_driver.sh /path/to/vulkan.adreno.so
# It is pushed to the app's external files dir drivers/; on the next launch runtime/gpu/vk_android.cpp copies it to
# the app's internal files dir drivers/ (AdrenoTools cannot dlopen drivers from shared storage) and opens it with
# ADRENOTOOLS_DRIVER_CUSTOM. Without a custom driver the system libvulkan.so is used through AdrenoTools.
# For a debuggable build (the debug APK), it can also be installed directly in the internal dir with run-as.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
PKG=org.recomp3ds.rev
[ $# -ge 1 ] || { echo "usage: $0 /path/to/vulkan.adreno.so" >&2; exit 1; }
DRIVER="$1"
[ -f "$DRIVER" ] || { echo "driver not found: $DRIVER" >&2; exit 1; }
SERIAL="${ANDROID_SERIAL:-${2:-}}"
ADB=(adb)
if [ -n "$SERIAL" ]; then ADB+=(-s "$SERIAL"); fi

EXT_DEST="/sdcard/Android/data/$PKG/files/drivers"
echo "== pushing $DRIVER to $EXT_DEST/vulkan.adreno.so"
"${ADB[@]}" shell "mkdir -p '$EXT_DEST'"
"${ADB[@]}" push "$DRIVER" "$EXT_DEST/vulkan.adreno.so"

# Also place it in the internal files dir directly (works for the debug APK: run-as is allowed).
if "${ADB[@]}" shell "run-as $PKG true" >/dev/null 2>&1; then
  echo "== copying to the internal files dir (run-as)"
  "${ADB[@]}" push "$DRIVER" /data/local/tmp/vulkan.adreno.so >/dev/null
  "${ADB[@]}" shell "run-as $PKG sh -c 'mkdir -p files/drivers && cp /data/local/tmp/vulkan.adreno.so files/drivers/vulkan.adreno.so && chmod 700 files/drivers/vulkan.adreno.so'"
  "${ADB[@]}" shell "rm -f /data/local/tmp/vulkan.adreno.so"
fi
echo "done: restart the app (force-stop first) to load the custom driver"
