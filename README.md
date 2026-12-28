# Hengband Android Debug APK (v23)

- Version: `3.0.2.7-beta-android.23` (`versionCode = 23`)
- Source commit (`android-port`): `20255d9`
- ABIs: `arm64-v8a`, `x86_64`

## Changes in v23
- Replaced the `123` button on the control pad with a `KB` soft-keyboard toggle (`持物 i | y | n | KB`).
- Removed the `123` button from the top toolbar.
- Automatically hides the control pad whenever the soft keyboard (IME) is open so the game terminal stays spacious above the keyboard, and automatically restores the control pad as soon as the keyboard is closed (via `KB`, Android hide-keyboard button, or Back).
