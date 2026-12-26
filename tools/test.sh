#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Everything that can be tested without a device, all at once: the prelude and three.js' replacements (Node), C++ parts
# without GL or V8, and the Java parts that do not touch Android (plain JVM). What needs the game's own files is left out
# without src/original (tools/mirror.sh). tools/test.sh NAME...: only those.
set -uo pipefail
cd "$(dirname "$0")/.."
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
J=android/app/src/main/java/jp/dya/offline
JAVAC="javac --release 11 -encoding UTF-8 -Xlint:-options"
THREE=src/original/images/three.min.js

prelude() { node tools/test/js/prelude_test.js; }
cursor() { if [ -f src/original/dya.js ]; then node tools/test/js/cursor_test.js src/original/dya.js; else node tools/test/js/cursor_test.js; fi; }
cpp() {
  local t
  for t in tools/test/cpp/*_test.cc; do
    g++ -std=c++17 -Wall -O1 -o "$OUT/$(basename "$t" .cc)" "$t" && "$OUT/$(basename "$t" .cc)" || return 1
  done
}
java_parts() {
  mkdir "$OUT/java"
  $JAVAC -d "$OUT/java" $J/{NetPolicy,StoredFiles,Downloads}.java $J/rt/{HttpRequest,CookieJar,WsFrames,WsClient,TouchQueue}.java \
    tools/test/java/*.java tools/test/java/android/util/Log.java || return 1
  java -cp "$OUT/java" jp.dya.offline.DownloadsTest || return 1
  local t
  for t in PolicyTest HttpRequestTest CookieJarTest WsFramesTest TouchQueueTest; do java -Xmx512m -cp "$OUT/java" "jp.dya.offline.rt.$t" || return 1; done
  keytool -genkeypair -alias server -keyalg EC -dname CN=sv2.splaxserver.net -ext san=dns:sv2.splaxserver.net -validity 2 \
    -storetype PKCS12 -keystore "$OUT/test.p12" -storepass dyatest 2>/dev/null
  java -cp "$OUT/java" jp.dya.offline.rt.WsClientTest "$OUT/test.p12"
}
site() {   # with stand-ins for Android's classes and for Downloads
  mkdir "$OUT/site"
  $JAVAC -d "$OUT/site" $J/Site{Sync,Copy,Repatch,Spec}.java $J/{DiskFiles,PatchEngine,NetPolicy,StoredFiles}.java \
    $(find tools/test/site -name '*.java') && java -cp "$OUT/site" jp.dya.offline.SiteSyncTest
}
patch_version() { node tools/check_patch_version.js; }
patches() { if [ -f src/original/dya.js ]; then node tools/check_patches.js | tail -1; else echo "patches not checked: no src/original"; fi; }
three_js() { if [ -f $THREE ]; then node "tools/test/js/$1_test.js" $THREE; else echo "$1 not checked: no src/original"; fi; }
mixer() { three_js mixer; }
rays() { three_js rays; }
three() { three_js three; }

ALL="prelude cursor cpp java_parts site patch_version patches mixer rays three"
declare -A pid
for t in ${*:-$ALL}; do
  "$t" > "$OUT/$t.log" 2>&1 &
  pid[$t]=$!
done
failed=
for t in ${*:-$ALL}; do
  wait "${pid[$t]}" || { failed+=" $t"; echo "FAILED: $t"; }
  cat "$OUT/$t.log"
done
[ -z "$failed" ] || { echo "failed:$failed"; exit 1; }
