# 変愚蛮怒 (Hengband) Android 移植版

変愚蛮怒 (Hengband 3.0.2.7-Beta) の C++23 ゲーム本体を Android NDK (Clang 21 / libc++_shared) でネイティブビルドし、Android アプリとして動作させるためのプロジェクトです。

## 構成

- `../src/main-android/main-android.cpp`, `main-android.h`
  - `z-term` フロントエンドおよび JNI ブリッジ (`org.hengband.android.NativeBridge`)
  - 8MB スタックサイズの専用スレッドでゲーム本体を実行し、メイン端末 + サブウィンドウ (最大4枚) の UTF-8 セル描画バッファをゼロアロケーションで Android UI へ引き渡します。
- `app/CMakeLists.txt`
  - 変愚蛮怒コア（日本語版 `JP=1`、`DISABLE_NET=1`）と `main-android` を `libhengband_android.so` としてビルドします。
- `app/src/main/java/org/hengband/android/`
  - `NativeBridge.kt`: JNI バインディング
  - `AssetExtractor.kt`: APK 内蔵の `lib/` データ群をアプリ内部ストレージへ自動展開（既存の `save/`・`user/` 等は保護）
  - `TerminalView.kt`: 半角1マス・全角2マス厳密整列のカスタム `Canvas` 端末レンダラ、ズーム、スワイプ8方向移動、IME 日本語入力・物理キーボード入力対応
  - `MainActivity.kt`: ツールバー、クイックコマンドバー、8方向パッド、走るトグル、セーブ/プレイヤー名切替ダイアログ

## ビルド方法

前提:
- JDK 17 以上 (推奨 JDK 21)
- Android SDK (API 35)
- Android NDK `30.0.16248370` (Clang 21 / C++23 対応)
- CMake `3.31.6`
- Gradle 8.8+

```bash
cd android
# arm64-v8a + x86_64 のユニバーサル デバッグ APK をビルド
gradle assembleDebug

# 特定の ABI のみビルドする場合 (高速)
gradle assembleDebug -PhengbandAbis=arm64-v8a
```

生成される APK:
`android/app/build/outputs/apk/debug/app-debug.apk`

## インストール

```bash
adb install -r android/app/build/outputs/apk/debug/app-debug.apk
```

## 基本操作

- **移動**: 左下 8 方向パッド、または端末画面上でのスワイプ
- **決定 / コマンドメニュー**: `↵ 決定/Menu` ボタン（変愚蛮怒の統一コマンドメニューから全コマンドにアクセスできます）
- **メッセージ送り / 待機**: 画面タップ または `Space`
- **走る**: `走る (.)` を押してから方向を入力
- **キャンセル**: `ESC` ボタン、または Android の戻るボタン
- **日本語入力 / 任意キー**: 上部 `KB` ボタンでソフトキーボードを開閉（物理キーボードにも対応）
- **セーブして終了**: クイックバーの `^X 保存` または `Menu` → `セーブして終了 (Ctrl+X)`
