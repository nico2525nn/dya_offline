#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Everything that can be tested without a device: patches (if src/original is there), the prelude
# (Node), and the Java parts that do not touch Android (plain JVM).
set -euo pipefail
cd "$(dirname "$0")/.."
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT

node tools/test/js/prelude_test.js

J=android/app/src/main/java/jp/dya/offline
javac --release 11 -encoding UTF-8 -Xlint:-options -d "$OUT" \
  $J/NetPolicy.java $J/StoredFiles.java $J/rt/HttpRequest.java $J/rt/WsFrames.java $J/rt/TouchQueue.java tools/test/java/*.java
for t in PolicyTest HttpRequestTest WsFramesTest TouchQueueTest; do java -Xmx512m -cp "$OUT" "jp.dya.offline.rt.$t"; done

if [ -f src/original/dya.js ]; then node tools/check_patches.js | tail -1
else echo "patches not checked: no src/original (tools/mirror.sh)"; fi
