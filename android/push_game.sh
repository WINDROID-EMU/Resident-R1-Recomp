#!/usr/bin/env bash
# Pushes the extracted game data (3dsrecomp/data/rev) to the app's external files dir on the device:
#   /sdcard/Android/data/org.recomp3ds.rev/files/game/
# (about 3.2 GB, mostly romfs.bin; the app reads it from there, see runtime/main.cpp).
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
PKG=org.recomp3ds.rev
DATA="${REV_DATA:-$HERE/../3dsrecomp/data/rev}"
DEST="/sdcard/Android/data/$PKG/files/game"
SERIAL="${ANDROID_SERIAL:-${1:-}}"
ADB=(adb)
if [ -n "$SERIAL" ]; then ADB+=(-s "$SERIAL"); fi

[ -f "$DATA/exheader.bin" ] && [ -f "$DATA/code.bin" ] && [ -f "$DATA/romfs.bin" ] || {
  echo "game data not found in $DATA (extract Rev.3ds first)" >&2; exit 1; }
[ -d "$DATA/exefs" ] || { echo "missing $DATA/exefs" >&2; exit 1; }

# The external files dir belongs to the app; it exists after the first install / launch. mkdir is allowed for shell.
"${ADB[@]}" shell "mkdir -p '$DEST/exefs'"
echo "== pushing small files"
"${ADB[@]}" push "$DATA/exheader.bin" "$DATA/code.bin" "$DATA/info.json" "$DEST/"
"${ADB[@]}" push "$DATA/exefs/." "$DEST/exefs/"
# Optional per-game shader/pipeline/profile data generated next to the game (if any)
TID="$(sed -n 's/.*"program_id"[^0-9a-fA-F]*\([0-9a-fA-F]\{16\}\).*/\1/p' "$DATA/info.json" 2>/dev/null | head -1 || true)"
if [ -n "$TID" ] && [ -d "$HERE/../3dsrecomp/games/$TID" ]; then
  for f in pipelines.bin vsprograms.bin profile.txt functions.txt; do
    if [ -s "$HERE/../3dsrecomp/games/$TID/$f" ]; then
      "${ADB[@]}" push "$HERE/../3dsrecomp/games/$TID/$f" "$DEST/"
    fi
  done
fi
echo "== pushing romfs.bin (3.2 GB, this takes a while)"
"${ADB[@]}" push "$DATA/romfs.bin" "$DEST/romfs.bin"
"${ADB[@]}" shell "ls -lh '$DEST' '$DEST/exefs'"
echo "done: $DEST"
