#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build a signed APK without Gradle.
#   tools/build_apk.sh          -> release-style, non-debuggable APK
#   DYA_DEBUG=1 tools/build_apk.sh -> debuggable APK with WebView devtools enabled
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
for cmd in javac keytool zip find; do
  command -v "$cmd" >/dev/null || { echo "$cmd is required" >&2; exit 1; }
done

echo "== assets"
# The game and the manual are NOT bundled: the app downloads and patches them
# on first start (see SiteSync.java). Drop any leftovers from older builds.
rm -rf "$APP/assets/game" "$APP/assets/manual"

echo "== resources"
rm -rf "$OUT"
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
  "$OUT/res.zip" \
  --java "$OUT/gen" \
  --min-sdk-version 26 \
  --target-sdk-version 36 \
  --version-code "$VERSION_CODE" \
  --version-name "$VERSION_NAME" \
  ${LINK_DEBUG[@]+"${LINK_DEBUG[@]}"}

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
"$BUILD_TOOLS/zipalign" -f 4 "$OUT/app-unsigned.apk" "$OUT/app-aligned.apk"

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
