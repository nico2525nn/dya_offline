# Third-party components

The APK is built from the code in this repository (GPL-3.0-or-later) and, for the native
runtime (`android/app/src/main/cpp`; the default engine, with the WebView as the fallback), the
binary components below. None of them is committed (license texts aside); `tools/build_v8.sh`
builds V8 and `tools/build_apk.sh` links or copies the rest at build time. All licenses are compatible with GPL-3.0.

| Component | Version | License | Where it comes from | In the APK |
| --- | --- | --- | --- | --- |
| V8 JavaScript engine (JIT on; no Intl, no Temporal, no WebAssembly) | 16.0.141.28 (branch-heads/16.0, as in Chrome 160) | BSD-3-Clause (V8 project; V8's `LICENSE` lists the parts under other permissive terms: fdlibm, the strongtalk assembler, ...) | built from source by `tools/build_v8.sh` (pinned commit and gn args; the produced libraries' SHA-256 in `tools/v8.sha256`) into `~/.cache/dya-v8`, outside the repository | linked into `lib/<abi>/libdyart.so` (snapshot built in) |
| Code V8 16 links in: Abseil, BoringSSL (with fiat-crypto), cpu_features, dragonbox, fast_float, fp16, Highway, inspector_protocol, LLVM libc, simdutf, zlib | the revisions V8 16.0.141.28's DEPS pin | Apache-2.0; Apache-2.0 / BSD-3-Clause (Highway); Apache-2.0 WITH LLVM-exception (dragonbox, LLVM libc); MIT (fp16, simdutf, fast_float); BSD-2/3-Clause (cpu_features, inspector_protocol); Zlib | V8's checkout (`gclient sync`) | inside `libdyart.so` |
| LLVM libc++ (from the Android NDK) | NDK 30.0.16248370 with the V8 built from source (NDK 27.1.12297006 with the prebuilt) | Apache-2.0 WITH LLVM-exception | Android NDK | part of `lib/<abi>/libdyart.so` (with the prebuilt V8: `lib/<abi>/libc++_shared.so`) |
| V8 prebuilt (fallback when no source build exists, `DYA_V8=prebuilt`) | 10.0.139.9 | BSD-3-Clause | npm package `v8-android-jit-nointl@11.1000.4`, fetched and checksum-checked by `tools/fetch_v8.sh` | `lib/<abi>/libv8android.so`, `assets/v8/<abi>/snapshot_blob.bin` (only in such builds) |
| v8-android-buildscripts (the build of that prebuilt) | 11.1000.4 | BSD-2-Clause | https://github.com/Kudo/v8-android-buildscripts | (build scripts only) |

The license texts of these components are shipped in the APK under `assets/licenses/`
(`android/app/src/main/assets/licenses/` in this repository; `README.txt` there says which file
belongs to which component): V8 16's `LICENSE`, `LICENSE.v8`, `LICENSE.fdlibm` and
`LICENSE.strongtalk`, the licenses of the libraries V8 16 links in (from V8's checkout), the libc++/libc++abi sections of the NDK's `NOTICE.toolchain`, and
for the prebuilt fallback V8 10.0.139.9's license files and the v8-android-buildscripts license.

The runtime itself (C++ under `android/app/src/main/cpp`, Java under
`android/app/src/main/java/jp/dya/offline/rt`, `android/app/src/main/assets/runtime/prelude.js`)
is part of this repository and GPL-3.0-or-later. The WebGL constant names and values in the
prelude come from the WebGL 1.0 specification.

The game files are not third-party components of this app: they are never in the repository or
the APK. The app downloads them from dya.jp on the device (see README.md).
