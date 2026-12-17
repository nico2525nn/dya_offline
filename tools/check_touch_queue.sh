#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Dev check: the order of touch events handed from the UI to the JS thread (plain JVM, no device).
set -euo pipefail
cd "$(dirname "$0")/.."
out="$(mktemp -d)"; trap 'rm -rf "$out"' EXIT
javac -d "$out" android/app/src/main/java/jp/dya/offline/rt/TouchQueue.java tools/test/TouchQueueTest.java
java -cp "$out" jp.dya.offline.rt.TouchQueueTest
