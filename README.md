# dya-offline（ダイナマイト野球 オフラインパッチ）

ブラウザゲーム「ダイナマイト野球」（https://dya.jp/d11 ）を、Android でオフラインでも軽く遊べるようにした個人用アプリです。

![v1.1.0 とこれまでの比較：カーソルの遅れ、CPU、起動、メモリ（Xperia 5 III と Helio G99 のタブレット）](tools/lab/readme_chart.png)

カーソルは、指が実際にあった場所にだけ描きます（先読みはしません）。その代わり、打席で指を動かしている間は CPU を v1.0.1 より少し多く使います。測り方は `docs/native-runtime.md`、図の数字は `tools/lab/readme_chart.json`、描画は `tools/lab/readme_chart.py` です。

WebView との比較は v0.3.1 のときの測定だけです。Xperia 5 III の打席（無操作）で、CPU は WebView の 1,516 ms/秒に対して 504 ms/秒でした（`tools/lab/dya_measure_20261218.json`）。

## 概要

- 初回起動時に公式サイトからゲームを取得し、端末内でパッチを当てます。原作（Splax / dya.jp）のファイルと、取得済みのゲームデータは、リポジトリにも APK にも含みません。それらの再配布はしないでください（このリポジトリのコード自体のライセンスは末尾のとおりです）。非公式で、公式とは無関係です。
- 既定は自作のネイティブ実行（V8 16、WebGL/Canvas を GLES で実装）です。使えない端末では自動で WebView に切り替わります。画質は原作と同じです。
- CPU 対戦と操作説明はオフラインで動きます。オンライン対戦もアプリ内で遊べます。
- 通信は許可リスト方式です。許可するのは `db.dya.jp`・`sv2.splaxserver.net`・`play.splax.net`（オンライン用）だけで、広告・解析・外部サイトは遮断します。
- 公式サイトが更新されると、起動時に知らせます（約 4KB の確認通信）。

## ビルド

JDK、Android SDK（build-tools 36.0.0、android-36）、NDK、CMake/Ninja が必要です。

```sh
./tools/build_v8.sh    # V8 をソースからビルド（初回のみ。約 25GB・1 時間以上）
./tools/build_apk.sh   # build/DYAOffline.apk（DYA_DEBUG=1 でデバッグ版、DYA_ABIS=arm64-v8a で実機専用の約半分の大きさ）
adb install -r build/DYAOffline.apk
```

詳細は `docs/native-runtime.md`、パッチは `android/app/src/main/assets/setup/patches.json`（検査は `node tools/check_patches.js`、端末なしのテスト全部は `./tools/test.sh`）、サードパーティは `THIRD_PARTY.md` を見てください。

ライセンス：このリポジトリのコードは GPL-3.0-or-later（`LICENSE`）です。原作ファイルと取得済みゲームデータには GPL は適用されず、再配布もできません。原作の権利には影響しません。
