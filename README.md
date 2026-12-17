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
| オンライン対戦 | ネット接続時のみ（公式サーバー）。ロビー接続まで確認済み。ルーム共有は Android の共有画面、メールはメールアプリで行う |
| 外部サイトへのリンク（ゲーム一覧、宣伝バナー、YouTube など） | 開かない。「アプリ内では開けません」と表示する |
| 戻るキー | 操作説明では 1 ページずつ戻る。それ以外は終了確認を表示（Android 13 以降は予測型の戻る操作に対応） |
| データ更新 | 終了確認の「設定」→「データ更新」で再取得（オンライン時のみ） |
| 実行エンジン | 既定はネイティブ実行（WebView を使わずに同じゲームファイルを動かす、`docs/native-runtime.md`）。終了確認の「設定」→「実行エンジン切替」で WebView に切り替えられる。ネイティブ実行を起動できない端末（GLES 3 が無いなど）では自動で WebView を使う |

## 通信の制限

通信は既定で遮断します（許可リスト方式）。どちらの実行エンジンでも同じ規則です（ネイティブ実行では Java 側の `Host.http`・`WsClient` が同じ許可リストを確認します）。

- `dya.jp`: 端末内に保存したファイルだけを返します。サイトへは出ません（テレメトリの送信も遮断）。
- `db.dya.jp`、`sv2.splaxserver.net`: オンライン対戦とアカウントにだけ許可します。
- それ以外（広告、解析、外部サイト）: すべて遮断します。
- 外部ブラウザは起動しません。遮断した通信は logcat（タグ `DYAOffline`）に、ホスト名だけ記録されます。
- 配信する HTML には Content-Security-Policy を付けます。許可するのは dya.jp の資源と、上の 2 つのオンラインホストだけです。
- WebView の Safe Browsing と利用統計は manifest で無効にしています（Google への送信を止めるため）。

## 軽量化・パッチ内容

パッチは `android/app/src/main/assets/setup/patches.json` にまとめています。各操作は必ず1回だけ一致する必要があり、一致しなければ取得をエラーとして止めます。

- Twitter 共有のリンクを、ブラウザではなくアプリ内の共有処理に通す
- 広告・アクセス解析の読み込みを停止、横の広告 iframe を無効化
- オフライン時のオンラインタブ・ログインの誤操作をガード（案内を表示）
- オフライン時は IP チェック通信を送らない

描画解像度は元のゲームの自動調整に任せています。上限は設けていません。

APK は約 13MB です（大半はネイティブ実行の V8 と描画ライブラリで、arm64-v8a と x86_64 の 2 種類を含みます）。初回取得で端末に約 14MB（ゲーム約 10.4MB、操作説明約 3.7MB）を保存します。

ネイティブ実行は、JIT 付きの V8 をアプリのプロセス内で動かします。WebView のようなプロセス分離と自動更新はありません。詳しくは `docs/native-runtime.md` の「Security model and its limits」を参照してください。

## 必要なもの（ビルド）

- JDK（`javac`、`keytool`）
- Android SDK（build-tools 36.0.0、platforms android-36）
- Android NDK 27.1.12297006（`ANDROID_NDK_ROOT` で別の場所も指定可）
- CMake と Ninja（SDK マネージャーの cmake に同梱）
- `zip`、`curl`、`unzip`、`tar`、`sha256sum`
- 初回ビルド時のネットワーク接続（V8 のビルド済みパッケージを npm から取得し、SHA-256 を確認します。`build/` に保存され、コミットはしません）
- `adb`（インストール用）

## ビルドと導入

```sh
./tools/build_apk.sh              # build/DYAOffline.apk（通常版）
DYA_DEBUG=1 ./tools/build_apk.sh  # デバッグ版（WebView の DevTools とネイティブ実行のデバッグ用ソケット有効）
DYA_VERSION_CODE=2 ./tools/build_apk.sh  # 版番号を上げる場合（任意）
adb install -r build/DYAOffline.apk
```

初回起動時は、インターネット接続があれば自動で取得・パッチ適用を行います（取得画面に進捗を表示）。失敗した場合は「再試行」を押してください。

## 開発用ツール（任意）

- `tools/mirror.sh`、`tools/mirror_manual.js`: 原作ファイルを `src/original/` に取得します（このフォルダは `.gitignore` 済み）。取得する一覧は `setup/game-files.txt` と `setup/manual-files.txt` と同じです。
- `node tools/check_patches.js`: `patches.json` の各操作が原作に対して1回だけ一致するかを検査します。サイト側の更新でパッチが外れた場合に使ってください。

## 構成

- `android/app/src/main/java/jp/dya/offline/MainActivity.java`: WebView、取得画面、ローカルファイルの配信、通信の遮断、共有、戻るキー
- `android/app/src/main/java/jp/dya/offline/SiteSync.java`: 取得・保存・パッチ適用（一時フォルダに組み立て、旧データを残したまま差し替え、起動時に復旧）
- `android/app/src/main/java/jp/dya/offline/PatchEngine.java`: `patches.json` の適用
- `android/app/src/main/assets/setup/`: `patches.json`、取得するファイル一覧（ファイル名のみ）
- `android/app/src/main/cpp/`: ネイティブ実行（V8 の組み込み、WebGL と Canvas 2D の GLES 実装、音声）
- `android/app/src/main/java/jp/dya/offline/rt/`: ネイティブ実行の Java 側（画面、通信、文字の描画、ダイアログ）
- `android/app/src/main/assets/runtime/prelude.js`: ネイティブ実行のブラウザ環境（DOM/BOM の模倣）
- `android/app/src/main/assets/licenses/`: 同梱するサードパーティのライセンス本文（`THIRD_PARTY.md`）

## 既知の制限

- 公式サイトの更新でパッチの対象箇所が変わると、取得はエラーになります（原作の動作を壊さないため、未適用では起動しません）。取得が途中で止まっても、既存のデータは壊れません（新旧を入れ替えるとき、古いデータを残してから差し替え、起動時に途中状態から復旧します）。
- 取得の処理はプロセス内で 1 つずつしか動きません。取得中に画面を閉じても、取得は中断されます。
- 大きい画面（タブレットなど）では、Android 16 以降の仕様で縦向きを固定できず、横向きでも表示されます。
- オンライン対戦の実際の対戦（相手プレイヤーとの試合）は、1 人では確認できていません。
- バットカーソルは元のゲームどおり、指の移動量の 0.5 倍で動きます（1:1 にすると細かい操作がしにくかったため、変更しません）。
- ネイティブ実行の CPU 使用量と描画間隔は Xperia 1 III で計測しました（打撃画面、WebView より CPU 時間が約 66% 少なく、描画間隔の中央値は同じ）。
