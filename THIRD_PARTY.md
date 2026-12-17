# Third-party components

The APK is built from the code in this repository (GPL-3.0-or-later) and, for the experimental
native runtime (`android/app/src/main/cpp`, selected in the settings; off by default), the
binary components below. None of them is committed; `tools/build_apk.sh` fetches or copies them
at build time. All licenses are compatible with GPL-3.0.

| Component | Version | License | Where it comes from | In the APK |
| --- | --- | --- | --- | --- |
| V8 JavaScript engine (with JIT, without Intl) | 10.0.139.9 | BSD-3-Clause (V8 project; see V8's `LICENSE` for the small parts under other permissive terms: fdlibm, the strongtalk assembler, the Valgrind header) | npm package `v8-android-jit-nointl@11.1000.4`, fetched and checksum-checked by `tools/fetch_v8.sh` | `lib/<abi>/libv8android.so`, `assets/v8/<abi>/snapshot_blob.bin` |
| v8-android-buildscripts (the build of the V8 package above) | 11.1000.4 | BSD-2-Clause | https://github.com/Kudo/v8-android-buildscripts | (build scripts only) |
| LLVM libc++ (`libc++_shared.so` from the Android NDK) | NDK 27.1.12297006 | Apache-2.0 WITH LLVM-exception | Android NDK | `lib/<abi>/libc++_shared.so` |

The license texts of these components are shipped in the APK under `assets/licenses/`
(`android/app/src/main/assets/licenses/` in this repository; `README.txt` there says which file
belongs to which component): V8's `LICENSE`, `LICENSE.v8`, `LICENSE.fdlibm` and
`LICENSE.strongtalk` from the 10.0.139.9 tag, the v8-android-buildscripts license, and the
libc++/libc++abi sections of the NDK's `NOTICE.toolchain`.

The runtime itself (C++ under `android/app/src/main/cpp`, Java under
`android/app/src/main/java/jp/dya/offline/rt`, `android/app/src/main/assets/runtime/prelude.js`)
is part of this repository and GPL-3.0-or-later. The WebGL constant names and values in the
prelude come from the WebGL 1.0 specification.

The game files are not third-party components of this app: they are never in the repository or
the APK. The app downloads them from dya.jp on the device (see README.md).
