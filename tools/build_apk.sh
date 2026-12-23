#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build a signed APK without Gradle.
#   tools/build_apk.sh          -> release-style, non-debuggable APK
#   DYA_DEBUG=1 tools/build_apk.sh -> debuggable APK with WebView devtools enabled
#   DYA_ABIS=arm64-v8a   -> for phones and tablets only, half the size (default: also x86_64, for emulators)
#   DYA_VERSION_CODE / DYA_VERSION_NAME set the version (see AGENTS.md for releases)
# The APK contains no files from the original site; the app fetches them itself.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"
BUILD_TOOLS="$SDK/build-tools/36.0.0"
PLATFORM="$SDK/platforms/android-36/android.jar"
APP="android/app/src/main"
OUT="build/apk"
DIST="build/DYAOffline.apk"
DEBUG="${DYA_DEBUG:-0}"

VERSION_CODE="${DYA_VERSION_CODE:-1}"   # raise on every release: updaters compare this
VERSION_NAME="${DYA_VERSION_NAME:-0.1.0}"

for tool in "$BUILD_TOOLS/aapt2" "$BUILD_TOOLS/d8" "$BUILD_TOOLS/zipalign" "$BUILD_TOOLS/apksigner"; do
  [ -x "$tool" ] || { echo "not found: $tool (install build-tools 36.0.0)" >&2; exit 1; }
done
[ -f "$PLATFORM" ] || { echo "android.jar not found: $PLATFORM (install platforms;android-36)" >&2; exit 1; }
for cmd in javac keytool zip find curl unzip tar sha256sum; do
  command -v "$cmd" >/dev/null || { echo "$cmd is required" >&2; exit 1; }
done

echo "== assets"
# The game and the manual are NOT bundled: the app downloads and patches them
# on first start (see SiteSync.java). Drop any leftovers from older builds.
rm -rf "$APP/assets/game" "$APP/assets/manual"
# the native runtime's browser environment: js/*.js share one function scope, in name order
rm -rf "$OUT"
mkdir -p "$OUT/assets/runtime"
tools/prelude.sh > "$OUT/assets/runtime/prelude.js"

echo "== resources"
mkdir -p "$OUT/res" "$OUT/gen" "$OUT/classes" "$OUT/dex"
"$BUILD_TOOLS/aapt2" compile --dir "$APP/res" -o "$OUT/res.zip"

LINK_DEBUG=()
if [ "$DEBUG" = "1" ]; then
  LINK_DEBUG=(--debug-mode)
  echo "   (debuggable build)"
fi

"$BUILD_TOOLS/aapt2" link \
  -o "$OUT/app-unsigned.apk" \
  -I "$PLATFORM" \
  --manifest "$APP/AndroidManifest.xml" \
  -A "$APP/assets" \
  -A "$OUT/assets" \
  "$OUT/res.zip" \
  --java "$OUT/gen" \
  --min-sdk-version 26 \
  --target-sdk-version 36 \
  --version-code "$VERSION_CODE" \
  --version-name "$VERSION_NAME" \
  ${LINK_DEBUG[@]+"${LINK_DEBUG[@]}"}

echo "== native runtime"
# libdyart (C++: V8 host, WebGL/Canvas2D over GLES, audio) for arm64-v8a and x86_64, with the
# prebuilt V8 and the NDK's libc++. The native runtime is the default engine; the WebView stays
# as the fallback (settings, or when the runtime cannot start). Needs the NDK, CMake and Ninja.
NDK="${ANDROID_NDK_ROOT:-$SDK/ndk/27.1.12297006}"
[ -f "$NDK/build/cmake/android.toolchain.cmake" ] || {
  echo "Android NDK not found at $NDK (install ndk;27.1.12297006 or set ANDROID_NDK_ROOT)" >&2; exit 1; }
NDK_HOST="$(ls -d "$NDK"/toolchains/llvm/prebuilt/*/ 2>/dev/null | head -1)"
[ -n "$NDK_HOST" ] || { echo "no LLVM toolchain in $NDK" >&2; exit 1; }
NDK_HOST="${NDK_HOST%/}"
STRIP="$NDK_HOST/bin/llvm-strip"
CMAKE="${CMAKE:-$(ls -d "$SDK"/cmake/*/bin/cmake 2>/dev/null | sort -V | tail -1)}"
[ -x "$CMAKE" ] || CMAKE="$(command -v cmake || true)"
[ -x "$CMAKE" ] || { echo "CMake not found (install cmake from the SDK manager or set CMAKE)" >&2; exit 1; }
NINJA="${NINJA:-$(dirname "$CMAKE")/ninja}"
[ -x "$NINJA" ] || NINJA="$(command -v ninja || true)"
[ -x "$NINJA" ] || { echo "Ninja not found (it comes with the SDK's cmake; or set NINJA)" >&2; exit 1; }
# V8: the one built from source by tools/build_v8.sh when its dist exists (DYA_V8=source requires
# it), else the older prebuilt from tools/fetch_v8.sh (DYA_V8=prebuilt forces that one).
V8_DIST="${DYA_V8_HOME:-$HOME/.cache/dya-v8}/dist"
V8_MODE="${DYA_V8:-auto}"
if [ "$V8_MODE" = auto ]; then [ -f "$V8_DIST/SHA256SUMS" ] && V8_MODE=source || V8_MODE=prebuilt; fi
if [ "$V8_MODE" = source ]; then
  [ -f "$V8_DIST/SHA256SUMS" ] || { echo "no V8 build in $V8_DIST: run tools/build_v8.sh" >&2; exit 1; }
  (cd "$V8_DIST" && sha256sum -c --quiet SHA256SUMS) || { echo "V8 dist does not match its SHA256SUMS" >&2; exit 1; }
  if ! diff -q <(sort "$V8_DIST/SHA256SUMS") <(grep -v '^#' "$ROOT/tools/v8.sha256" | sort) >/dev/null 2>&1; then
    echo "   note: V8 libraries differ from tools/v8.sha256 (a rebuild with another toolchain?)"
  fi
  V8_DIR="$V8_DIST"
  echo "   V8 $(cut -d' ' -f1 "$V8_DIST/VERSION") (built from source)"
  # V8 was compiled against the libc++ of Chromium's NDK: use an NDK with the same libc++ (or
  # newer), so the libc++ linked in has everything V8 needs.
  if [ -z "${ANDROID_NDK_ROOT:-}" ]; then
    NDK="$(ls -d "$SDK"/ndk/* 2>/dev/null | sort -V | tail -1)"
    NDK_HOST="$(ls -d "$NDK"/toolchains/llvm/prebuilt/*/ 2>/dev/null | head -1)"; NDK_HOST="${NDK_HOST%/}"
    STRIP="$NDK_HOST/bin/llvm-strip"
  fi
  need=$(grep -m1 'define _LIBCPP_VERSION' "$V8_DIST/LIBCPP_VERSION" 2>/dev/null | tr -dc 0-9)
  have=$(grep -m1 'define _LIBCPP_VERSION' "$NDK_HOST/sysroot/usr/include/c++/v1/__config" | tr -dc 0-9)
  if [ -n "$need" ] && [ "$have" -lt "$need" ]; then echo "NDK $NDK has libc++ $have; V8 needs $need or newer" >&2; exit 1; fi
  echo "   NDK $(basename "$NDK") (libc++ $have)"
else
  tools/fetch_v8.sh
  V8_DIR="$ROOT/build/third_party/v8"
  echo "   V8 prebuilt $(cat "$V8_DIR/.version")"
fi
# libc++: inside libdyart, unless V8 is a library of its own (both must then use the same one)
STL=c++_static; [ "$V8_MODE" = source ] || STL=c++_shared
mkdir -p "$OUT/native/lib"
for ABI in ${DYA_ABIS:-arm64-v8a x86_64}; do
  case "$ABI" in arm64-v8a) TRIPLE=aarch64-linux-android ;; x86_64) TRIPLE=x86_64-linux-android ;; esac
  BDIR="build/native/$V8_MODE/$ABI"   # per V8 mode: the two use different NDKs and settings
  "$CMAKE" -Wno-deprecated -S "$APP/cpp" -B "$BDIR" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DCMAKE_MAKE_PROGRAM="$NINJA" \
    -DANDROID_ABI="$ABI" -DANDROID_PLATFORM=android-26 -DANDROID_STL=$STL \
    -DCMAKE_BUILD_TYPE=Release -DV8_DIR="$V8_DIR" -DV8_MONOLITH=$([ "$V8_MODE" = source ] && echo ON || echo OFF) >/dev/null
  # ninja prints the compiler's errors on stdout
  "$CMAKE" --build "$BDIR" > "$BDIR/build.log" || { cat "$BDIR/build.log" >&2; exit 1; }
  mkdir -p "$OUT/native/lib/$ABI"
  rm -f "$OUT/native/lib/$ABI/"*.so
  cp "$BDIR/libdyart.so" "$OUT/native/lib/$ABI/"
  "$STRIP" --strip-unneeded "$OUT/native/lib/$ABI/libdyart.so"
  if [ "$V8_MODE" = prebuilt ]; then
    mkdir -p "$OUT/native/assets/v8/$ABI"
    cp "$NDK_HOST/sysroot/usr/lib/$TRIPLE/libc++_shared.so" "$OUT/native/lib/$ABI/"
    "$STRIP" --strip-unneeded "$OUT/native/lib/$ABI/libc++_shared.so"
    cp "$V8_DIR/lib/$ABI/libv8android.so" "$OUT/native/lib/$ABI/"
    cp "$V8_DIR/snapshot/$ABI/snapshot_blob.bin" "$OUT/native/assets/v8/$ABI/"
  fi
done

echo "== java"
find "$APP/java" "$OUT/gen" -name '*.java' > "$OUT/sources.txt"
javac --release 11 -encoding UTF-8 -classpath "$PLATFORM" \
  -d "$OUT/classes" @"$OUT/sources.txt"

echo "== dex"
find "$OUT/classes" -name '*.class' > "$OUT/classes.txt"
"$BUILD_TOOLS/d8" --release --min-api 26 --lib "$PLATFORM" \
  --output "$OUT/dex" @"$OUT/classes.txt"

echo "== package + align"
zip -q -j "$OUT/app-unsigned.apk" "$OUT/dex/classes.dex"
(cd "$OUT/native" && zip -q -9 -r ../app-unsigned.apk *)
"$BUILD_TOOLS/zipalign" -P 16 -f 4 "$OUT/app-unsigned.apk" "$OUT/app-aligned.apk"

echo "== sign"
KS="$HOME/.android/debug.keystore"
if [ ! -f "$KS" ]; then
  keytool -genkeypair -keystore "$KS" -storepass android -keypass android \
    -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=Android Debug,O=Android,C=US"
fi
mkdir -p build
"$BUILD_TOOLS/apksigner" sign \
  --ks "$KS" --ks-pass pass:android --key-pass pass:android \
  --ks-key-alias androiddebugkey \
  --out "$DIST" "$OUT/app-aligned.apk"

"$BUILD_TOOLS/apksigner" verify --print-certs "$DIST" | head -4
ls -lh "$DIST"
