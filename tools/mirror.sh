#!/usr/bin/env bash
# Download the original ダイナマイト野球 mobile game files into src/original/.
# These files are copyrighted by their author (Splax) and are kept out of git.
# Personal backup / offline use only. Do not redistribute.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/src/original"
BASE="https://dya.jp/d11"
FILES=(
  "m.html"
  "dya.js"
  "socket.js"
  "images/three.min.js"
  "images/GLTFLoader.js"
  "images/SkeletonUtils.js"
  "images/cs1_mb_261031.png"
  "images/cs2_241212.jpg"
  "images/skin1_251205.png"
  "images/skin2_240130.jpg"
  "images/parts_skin_231221.png"
  "images/close.png"
  "images/player120.glb"
  "images/parts17.glb"
  "images/parts17_dirt.glb"
  "images/parts17_doom.glb"
  "images/parts17_doom_rm.glb"
  "images/240904sound_dya.mp3"
  "images/da_bg.jpg"
  "images/wait_bg.png"
)

mkdir -p "$DEST/images"
for f in "${FILES[@]}"; do
  out="$DEST/$f"
  if [[ -s "$out" ]]; then
    echo "skip  $f"
    continue
  fi
  echo "fetch $f"
  mkdir -p "$(dirname "$out")"
  curl -fL --retry 3 --retry-delay 1 -o "$out" "$BASE/$f"
done

echo
echo "Downloaded to $DEST"
du -sh "$DEST"
