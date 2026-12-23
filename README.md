# 変愚蛮怒 (Hengband 3.0.2.7-Beta) Android デバッグ APK

- バージョン: `3.0.2.7-beta-android.5` (`versionCode: 5`)
- 対応 ABI: `arm64-v8a` / `x86_64`
- 対象 OS: Android 8.0 (API 26) 以上 / 16KB ページサイズ対応
- ソースコードブランチ: [`android-port`](https://github.com/rosuminize/hengband/tree/android-port)

## 主な更新 (v5)
- `center_player` 有効時、街やダンジョンの壁際でも主人公 (`@`) を完全に画面中央固定（端クランプ撤廃＆ターゲット検索の境界安全化）
- `A+` でズーム拡大中もプレイヤー／ターゲットカーソルを画面中央に自動追従
- 既存セーブデータへも初回ロード時に 1 回限り自動で Android 推奨設定（`always_pickup`, `center_player`, `center_running`, `autosave_l`）を適用

## ダウンロード
- [hengband-android-debug.apk](https://github.com/rosuminize/hengband/raw/android-apk/hengband-android-debug.apk)
