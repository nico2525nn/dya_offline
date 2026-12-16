# dya-offline（ダイナマイト野球 オフライン版・個人用）

Android 版ブラウザゲーム「ダイナマイト野球」（https://dya.jp/d11/）を、個人利用のためにオフラインでも遊べるようにした Android アプリです。

## 注意

- 原作（Splax / dya.jp）のゲームファイル・操作説明は、このリポジトリにもAPKにも含みません。アプリが初回起動時に公式サイトから取得し、端末内でパッチを当てます。
- 取得したファイルは個人利用のみを想定しています。再配布・公開はしないでください。
- 非公式のツールで、公式とは無関係です。
- ライセンス: このリポジトリのコード（`android/`、`tools/`、パッチ定義）は GPL-3.0-or-later です（`LICENSE`）。原作の権利には影響しません。

## 機能

| 機能 | 動作 |
| --- | --- |
| CPU対戦（練習／ふつう／つよい／強すぎ） | オフラインで動作（原作の CPU 対戦ロジックをそのまま使用） |
| 操作説明 | 取得時に端末へ保存。オフラインで閲覧可 |
| オンライン対戦 | ネット接続時のみ（公式サーバー）。ロビー接続までは確認済み |
| 外部リンク（ゲーム一覧、SNS、YouTube など） | オンライン時は外部ブラウザで開く。オフライン時は「オフラインのため開けません」と表示 |
| 戻るキー | 操作説明からはゲームに戻る。それ以外は終了確認を表示 |
| データ更新 | 終了確認の「データ更新」で再取得（オンライン時のみ） |

## 軽量化・パッチ内容

パッチは `android/app/src/main/assets/setup/patches.json` にまとめています。各操作は必ず1回だけ一致する必要があり、一致しなければ取得をエラーとして止めます。

- 描画解像度の上限を 1.5 に制限（高 DPI 端末で描画画素数を減らし FPS を上げる）
- バットカーソルの追従を 1:1 に変更（従来は指の移動量の 1/2 しか動かなかった）
- 広告・アクセス解析の読み込みを停止、横の広告 iframe を無効化
- オフライン時のオンラインタブ・ログインの誤操作をガード（案内を表示）
- オフライン時は IP チェック通信を送らない

APK 本体は約 46KB です。初回取得で端末に約 14MB（ゲーム約 10.4MB、操作説明約 3.7MB）を保存します。

## 必要なもの（ビルド）

- JDK（`javac`、`keytool`）
- Android SDK（build-tools 36.0.0、platforms android-36）
- `zip`、`adb`（インストール用）

## ビルドと導入

```sh
./tools/build_apk.sh              # build/DYAOffline.apk（通常版）
DYA_DEBUG=1 ./tools/build_apk.sh  # デバッグ版（WebView の DevTools 有効）
adb install -r build/DYAOffline.apk
```

初回起動時は、インターネット接続があれば自動で取得・パッチ適用を行います（取得画面に進捗を表示）。失敗した場合は「再試行」を押してください。

## 開発用ツール（任意）

- `tools/mirror.sh`、`tools/mirror_manual.js`: 原作ファイルを `src/original/` に取得します（このフォルダは `.gitignore` 済み）。
- `node tools/check_patches.js`: `patches.json` の各操作が原作に対して1回だけ一致するかを検査します。サイト側の更新でパッチが外れた場合に使ってください。

## 構成

- `android/app/src/main/java/jp/dya/offline/MainActivity.java`: WebView、取得画面、ローカルファイルの配信、戻るキー
- `android/app/src/main/java/jp/dya/offline/SiteSync.java`: 取得・保存・パッチ適用（一時フォルダに書き、全件成功時のみ差し替え）
- `android/app/src/main/java/jp/dya/offline/PatchEngine.java`: `patches.json` の適用
- `android/app/src/main/assets/setup/`: `patches.json`、取得するファイル一覧（ファイル名のみ）

## 既知の制限

- 公式サイトの更新でパッチの対象箇所が変わると、取得はエラーになります（原作の動作を壊さないため、未適用では起動しません）。
- オンライン対戦の実際の対戦（相手プレイヤーとの試合）は、1 人では確認できていません。
- FPS・タッチ追従の効果は、エミュレータ（ソフトウェア描画）での計測のみです。実機での計測は未実施です。
