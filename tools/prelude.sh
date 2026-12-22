#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Prints the native runtime's prelude: android/app/src/main/js/*.js in name order. The first file
# opens the function they all share, the last one closes it.
set -euo pipefail
cd "$(dirname "$0")/../android/app/src/main/js"
for f in [0-9][0-9]-*.js; do
  echo "// ======== js/$f"
  cat "$f"
done
