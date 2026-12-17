#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Fetch the prebuilt V8 (with JIT, without Intl) used by the native runtime into build/third_party/v8.
# V8 is BSD-3-Clause; the prebuilt comes from v8-android-buildscripts (BSD-2-Clause) via npm.
# Nothing here is committed: the build downloads it once and checks the checksum.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/build/third_party/v8"
VERSION="11.1000.4"   # package version; the engine inside is V8 10.0.139.9
URL="https://registry.npmjs.org/v8-android-jit-nointl/-/v8-android-jit-nointl-$VERSION.tgz"
SHA256="46870658adfe0f6eaa4819226af37a25663bd54599304dd7d7c91ed1089dae9e"

if [ -f "$DEST/.version" ] && [ "$(cat "$DEST/.version")" = "$VERSION" ]; then
  exit 0
fi

command -v curl >/dev/null || { echo "curl is required" >&2; exit 1; }
command -v unzip >/dev/null || { echo "unzip is required" >&2; exit 1; }

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
echo "== fetching V8 prebuilt $VERSION"
curl -fsSL "$URL" -o "$TMP/v8.tgz"
echo "$SHA256  $TMP/v8.tgz" | sha256sum -c - >/dev/null || { echo "checksum mismatch for $URL" >&2; exit 1; }
tar xzf "$TMP/v8.tgz" -C "$TMP"
AAR="$(find "$TMP/package/dist/org" -name '*.aar' | head -1)"
mkdir -p "$TMP/aar"
unzip -q "$AAR" -d "$TMP/aar"

rm -rf "$DEST"
mkdir -p "$DEST"
cp -r "$TMP/package/dist/include" "$DEST/include"
for abi in arm64-v8a x86_64; do
  mkdir -p "$DEST/lib/$abi"
  cp "$TMP/aar/jni/$abi/libv8android.so" "$DEST/lib/$abi/"
  mkdir -p "$DEST/snapshot/$abi"
  cp "$TMP/package/dist/snapshot_blob/$abi/snapshot_blob.bin" "$DEST/snapshot/$abi/"
done
echo "$VERSION" > "$DEST/.version"
echo "   V8 prebuilt in $DEST"
