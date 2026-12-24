#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Everything that can be tested without a device: patches and animations (if src/original is there), the prelude
# (Node), and the Java parts that do not touch Android (plain JVM).
set -euo pipefail
cd "$(dirname "$0")/.."
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT

node tools/test/js/prelude_test.js
if [ -f src/original/dya.js ]; then node tools/test/js/cursor_test.js src/original/dya.js; else node tools/test/js/cursor_test.js; fi
for t in c2d_list_test pixels_test; do
  g++ -std=c++17 -Wall -O1 -o "$OUT/$t" tools/test/cpp/$t.cc
  "$OUT/$t"
done

J=android/app/src/main/java/jp/dya/offline
javac --release 11 -encoding UTF-8 -Xlint:-options -d "$OUT" \
  $J/NetPolicy.java $J/StoredFiles.java $J/Downloads.java $J/rt/HttpRequest.java $J/rt/CookieJar.java $J/rt/WsFrames.java $J/rt/WsClient.java \
  $J/rt/TouchQueue.java tools/test/java/*.java tools/test/java/android/util/Log.java
java -cp "$OUT" jp.dya.offline.DownloadsTest
mkdir "$OUT/site"   # with stand-ins for Android's classes and for Downloads
javac --release 11 -encoding UTF-8 -Xlint:-options -d "$OUT/site" $J/SiteSync.java $J/PatchEngine.java $J/NetPolicy.java $J/StoredFiles.java \
  $(find tools/test/site -name '*.java')
java -cp "$OUT/site" jp.dya.offline.SiteSyncTest
for t in PolicyTest HttpRequestTest CookieJarTest WsFramesTest TouchQueueTest; do java -Xmx512m -cp "$OUT" "jp.dya.offline.rt.$t"; done
keytool -genkeypair -alias server -keyalg EC -dname CN=sv2.splaxserver.net -ext san=dns:sv2.splaxserver.net -validity 2 \
  -storetype PKCS12 -keystore "$OUT/test.p12" -storepass dyatest 2>/dev/null
java -cp "$OUT" jp.dya.offline.rt.WsClientTest "$OUT/test.p12"

if [ -f src/original/images/three.min.js ]; then
  node tools/test/js/mixer_test.js src/original/images/three.min.js
  node tools/test/js/rays_test.js src/original/images/three.min.js
else echo "animations and rays not checked: no src/original (tools/mirror.sh)"; fi
if [ -f src/original/dya.js ]; then node tools/check_patches.js | tail -1
else echo "patches not checked: no src/original (tools/mirror.sh)"; fi
