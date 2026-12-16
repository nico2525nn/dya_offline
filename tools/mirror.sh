#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Download the original game files into src/original/ for local checks only
# (tools/check_patches.js). The app itself downloads them on the device.
# These files are copyrighted by their author (Splax) and must stay out of git.
# Personal use only. Do not redistribute.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/src/original"
BASE="https://dya.jp/d11"
LIST="$ROOT/android/app/src/main/assets/setup/game-files.txt"

mkdir -p "$DEST/images"
while IFS= read -r f; do
  f="${f%$'\r'}"
  [ -n "$f" ] || continue
  out="$DEST/$f"
  if [[ -s "$out" ]]; then
    echo "skip  $f"
    continue
  fi
  echo "fetch $f"
  mkdir -p "$(dirname "$out")"
  curl -fL --retry 3 --retry-delay 1 -o "$out" "$BASE/$f"
done < "$LIST"

echo
echo "Downloaded to $DEST"
du -sh "$DEST"
