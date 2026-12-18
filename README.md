# dya-offline（ダイナマイト野球 オフライン版・個人用）

ブラウザゲーム「ダイナマイト野球」（https://dya.jp/d11/）を、Android でオフラインでも軽く遊べるようにした個人用アプリです。

![ネイティブ実行と WebView の比較（Xperia 1 III、打撃画面）](tools/lab/dya_native_vs_webview.png)

## 概要

- 初回起動時に公式サイトからゲームを取得し、端末内でパッチを当てます。原作（Splax / dya.jp）のファイルは、リポジトリにも APK にも含みません。再配布はしないでください。非公式で、公式とは無関係です。
- 既定は自作のネイティブ実行（V8 16、WebGL/Canvas を GLES で実装）です。使えない端末では自動で WebView に切り替わります。画質は原作と同じです。
- CPU 対戦と操作説明はオフラインで動きます。オンライン対戦もアプリ内で遊べます。
- 通信は許可リスト方式です。許可するのは `db.dya.jp`・`sv2.splaxserver.net`・`play.splax.net`（オンライン用）だけで、広告・解析・外部サイトは遮断します。
- 公式サイトが更新されると、起動時に知らせます（約 4KB の確認通信）。

## ビルド

JDK、Android SDK（build-tools 36.0.0、android-36）、NDK、CMake/Ninja が必要です。

```sh
./tools/build_v8.sh    # V8 をソースからビルド（初回のみ。約 25GB・1 時間以上）
./tools/build_apk.sh   # build/DYAOffline.apk（DYA_DEBUG=1 でデバッグ版）
adb install -r build/DYAOffline.apk
```

詳細は `docs/native-runtime.md`、パッチは `android/app/src/main/assets/setup/patches.json`（検査は `node tools/check_patches.js`）、サードパーティは `THIRD_PARTY.md` を見てください。

ライセンス：GPL-3.0-or-later（`LICENSE`）。原作の権利には影響しません。
