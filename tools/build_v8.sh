#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds the V8 used by the native runtime from source (nothing of V8 is committed).
#
#   tools/build_v8.sh [sync|gen|build|dist|clean|all]   (default: all)
#   tools/build_v8.sh record | profile DIR              (after a new V8 version, see tools/v8-profile/README.md)
#
# Checkout and build output live outside the repo, in $DYA_V8_HOME (default ~/.cache/dya-v8):
#   depot_tools/   Chromium's tools (gclient, gn, ninja)
#   v8/            V8 at $V8_REV with its DEPS for Android (shallow)
#   v8/out/<abi>/  GN build directories
#   dist/          what the app build uses: include/ and <abi>/libv8_monolith.a + SHA256SUMS
#
# The result is a monolithic static library per ABI (arm64-v8a, x86_64): release, JIT on
# (Ignition, Sparkplug, Maglev, TurboFan) and pointer compression as in Chrome (no sandbox: it
# requires Chromium's own hardened libc++), snapshot built in, no ICU (the game uses no Intl), no Temporal, no
# WebAssembly. It is built against the
# NDK's libc++ (std::__ndk1) so it links with the app's other C++ code and libc++_shared.so.
# A full sync + both ABIs needs about 25 GB of disk and an hour or more.
set -euo pipefail

V8_VERSION="16.0.141.28"                                   # branch-heads/16.0 (Chrome 160 stable)
V8_REV="450c1cf7be672b7f0dbdaf8a373cf5c7f2946244"
HOME_DIR="${DYA_V8_HOME:-$HOME/.cache/dya-v8}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ABIS=(${DYA_V8_ABIS:-arm64-v8a x86_64})
MIN_FREE_GB="${DYA_V8_MIN_FREE_GB:-15}"

export PATH="$HOME_DIR/depot_tools:$PATH"
export DEPOT_TOOLS_UPDATE=0
export DEPOT_TOOLS_METRICS=0

free_gb() { df -BG --output=avail "$HOME_DIR" | tail -1 | tr -dc 0-9; }
check_disk() {
  local f; f=$(free_gb)
  if [ "$f" -lt "$MIN_FREE_GB" ]; then echo "!! only ${f} GB free (minimum $MIN_FREE_GB): stopping" >&2; exit 3; fi
  echo "   (${f} GB free)"
}

cpu_of() { case "$1" in arm64-v8a) echo arm64 ;; x86_64) echo x64 ;; *) echo "unknown ABI $1" >&2; exit 2 ;; esac; }

do_sync() {
  echo "== sync V8 $V8_VERSION ($V8_REV)"
  mkdir -p "$HOME_DIR"; cd "$HOME_DIR"
  [ ! -d v8 ] || git -C v8 checkout -q -- src
  [ -d depot_tools ] || git clone -q --depth 1 https://chromium.googlesource.com/chromium/tools/depot_tools.git
  check_disk
  cat > .gclient <<EOF
solutions = [{
  "name": "v8",
  "url": "https://chromium.googlesource.com/v8/v8.git@$V8_REV",
  "deps_file": "DEPS",
  "managed": False,
  "custom_deps": {},
  "custom_vars": {"checkout_instrumented_libraries": False, "download_remoteexec_cfg": False},
}]
target_os = ["android"]
target_os_only = True
EOF
  gclient sync --no-history --shallow --nohooks -r "v8@$V8_REV" -j 8
  check_disk
  gclient runhooks
  # host tools (mksnapshot, torque, Rust proc macros) build against Chromium's Linux sysroot
  (cd v8 && python3 build/linux/sysroot_scripts/install-sysroot.py --arch=amd64)
  check_disk
}

# What the game runs of V8 (tools/v8-profile): V8 for phones is laid out and optimized for that. x86_64 is for
# emulators only and stays as it is.
PROFILE="$ROOT/tools/v8-profile"
RECORD_DIR="$HOME_DIR/record"

gn_args() {
  local cpu=$1
  if [ "${2:-}" = record ]; then
    printf 'chrome_pgo_phase = 1\nv8_enable_builtins_profiling = true\n'
  elif [ "$cpu" = arm64 ] && [ -f "$PROFILE/arm64.profdata" ]; then
    printf 'chrome_pgo_phase = 2\npgo_data_path = "%s"\nv8_builtins_profiling_log_file = "%s"\n' \
      "$PROFILE/arm64.profdata" "$PROFILE/arm64.builtins"
  fi
  cat <<EOF
target_os = "android"
target_cpu = "$cpu"
is_debug = false
is_component_build = false
symbol_level = 0
treat_warnings_as_errors = false
use_custom_libcxx = false
v8_monolithic = true
v8_use_external_startup_data = false
v8_enable_i18n_support = false
v8_enable_webassembly = false
v8_enable_temporal_support = false   # Temporal needs Rust crates outside the monolith; the game does not use it
v8_enable_partition_alloc = false    # an embedder with the system malloc (V8 would free malloc memory through PartitionAlloc)
v8_enable_pointer_compression = true
v8_enable_sandbox = false   # needs Chromium's hardened libc++; the NDK libc++ is used here
v8_enable_sparkplug = true
v8_enable_maglev = true
v8_enable_turbofan = true
v8_enable_lite_mode = false
v8_enable_backtrace = false
v8_enable_disassembler = false
v8_enable_object_print = false
v8_enable_verify_heap = false
v8_enable_test_features = false
android_ndk_api_level = 26
default_min_sdk_version = 26
EOF
}

# Changes to V8 itself (tools/v8-patches/*.patch, each says why).
do_patch() {
  local p
  for p in "$ROOT"/tools/v8-patches/*.patch; do
    git -C "$HOME_DIR/v8" apply --reverse --check "$p" 2>/dev/null || git -C "$HOME_DIR/v8" apply "$p"
  done
}

do_gen() {
  do_patch
  cd "$HOME_DIR/v8"
  for abi in "${ABIS[@]}"; do
    local cpu; cpu=$(cpu_of "$abi")
    echo "== gn gen out/$abi"
    mkdir -p "out/$abi"
    gn_args "$cpu" > "out/$abi/args.gn"
    buildtools/linux64/gn gen "out/$abi"
  done
}

do_build() {
  cd "$HOME_DIR/v8"
  for abi in "${ABIS[@]}"; do
    echo "== ninja out/$abi v8_monolith"
    check_disk
    third_party/ninja/ninja -C "out/$abi" v8_monolith
    check_disk
  done
}

do_dist() {
  local dist="$HOME_DIR/dist"
  echo "== dist -> $dist"
  rm -rf "$dist"; mkdir -p "$dist"
  cp -r "$HOME_DIR/v8/include" "$dist/include"
  echo "$V8_VERSION $V8_REV" > "$dist/VERSION"
  grep -m1 'define _LIBCPP_VERSION' "$HOME_DIR/v8/third_party/android_toolchain/ndk/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include/c++/v1/__config" > "$dist/LIBCPP_VERSION"
  for abi in "${ABIS[@]}"; do
    mkdir -p "$dist/$abi"
    cp "$HOME_DIR/v8/out/$abi/obj/libv8_monolith.a" "$dist/$abi/"
    cp "$HOME_DIR/v8/out/$abi/args.gn" "$dist/$abi/"
    # the configuration defines the embedder must use too (pointer compression, ...): V8's list of
    # external defines (BUILD.gn) that this build actually sets
    awk '/^external_v8_defines = \[/{f=1;next} f&&/^\]/{exit} f' "$HOME_DIR/v8/BUILD.gn" | grep -o '"V8_[A-Z0-9_]*"' | tr -d '"' > "$dist/$abi/external.tmp"
    grep -m1 '^defines' "$HOME_DIR/v8/out/$abi/obj/v8_base_without_compiler.ninja" | tr ' ' '\n' | sed -n 's/^-D\(V8_[A-Z0-9_]*\)$/\1/p' | sort -u \
      | grep -xF -f "$dist/$abi/external.tmp" > "$dist/$abi/defines.txt"
    rm "$dist/$abi/external.tmp"
  done
  (cd "$dist" && sha256sum */libv8_monolith.a > SHA256SUMS)
  cat "$dist/SHA256SUMS"
}

# A V8 that writes down what runs, for phones: an app built with it ($RECORD_DIR as DYA_V8_HOME) leaves the
# recording in its cache directory when the page ends.
do_record() {
  local out=out/record-arm64-v8a d="$RECORD_DIR/dist/arm64-v8a"
  do_patch
  cd "$HOME_DIR/v8"
  check_disk
  mkdir -p "$out"
  gn_args arm64 record > "$out/args.gn"
  buildtools/linux64/gn gen "$out"
  nice third_party/ninja/ninja -C "$out" v8_monolith
  rm -rf "$RECORD_DIR/dist"; mkdir -p "$d"
  cp -r include "$RECORD_DIR/dist/"
  cp "$HOME_DIR/dist/VERSION" "$HOME_DIR/dist/LIBCPP_VERSION" "$RECORD_DIR/dist/"
  cp "$out/obj/libv8_monolith.a" "$HOME_DIR/dist/arm64-v8a/defines.txt" "$d/"
  cp third_party/llvm-build/Release+Asserts/lib/clang/*/lib/linux/libclang_rt.profile-aarch64-android.a "$d/libclang_rt.profile.a"
  (cd "$RECORD_DIR/dist" && sha256sum */libv8_monolith.a > SHA256SUMS)
}

# profile DIR: what the build uses from recordings (DIR/*.profraw, DIR/*.builtins)
do_profile() {
  local dir; dir=$(realpath "$1")
  [ -x "$HOME_DIR/pgo-tools/bin/llvm-profdata" ] ||
    python3 "$HOME_DIR/v8/tools/clang/scripts/update.py" --package=coverage_tools --output-dir="$HOME_DIR/pgo-tools"
  mkdir -p "$PROFILE"
  "$HOME_DIR/pgo-tools/bin/llvm-profdata" merge --sparse -o "$PROFILE/arm64.profdata" "$dir"/*.profraw
  local log all="$dir/all.hints"; log=$(ls -S "$dir"/*.builtins | head -1)
  python3 "$HOME_DIR/v8/tools/builtins-pgo/get_hints.py" "$log" "$all"
  awk -F, -f "$PROFILE/whole.awk" "$all" "$all" > "$PROFILE/arm64.builtins"
}

# Keeps dist/ and the checkout; removes the object files of the build directories.
do_clean() {
  cd "$HOME_DIR/v8"
  for abi in "${ABIS[@]}"; do [ -d "out/$abi" ] && find "out/$abi" -name '*.o' -delete; done
  check_disk
}

case "${1:-all}" in
  sync) do_sync ;;
  gen) do_gen ;;
  build) do_build ;;
  dist) do_dist ;;
  clean) do_clean ;;
  record) do_record ;;
  profile) do_profile "${2:?profile DIR}" ;;
  all) do_sync; do_gen; do_build; do_dist ;;
  *) echo "usage: $0 [sync|gen|build|dist|clean|all|record|profile DIR]" >&2; exit 2 ;;
esac
