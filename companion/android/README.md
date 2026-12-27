# IDK Companion (Android) — CMF Watch Pro 2

Native Kotlin companion app (`minSdk 26`, `targetSdk 34`, pure OLED dark UI) implementing the verified `figOS` R1 BLE protocol (`wp2apps/link.py` `K`-session framing — coexists with Nothing X without bind popups).

## Supported Features
- **Persistent BLE Engine (`BleWatchService`)**: Scans for CMF Watch Pro 2, requests MTU `247`, reads `AT GETSECRET`, syncs time (`R1T`), polls `PING` (`250 ms` idle / `40 ms` during `R1V`), and auto-reconnects.
- **Notifications & Real Chat Replies (`R1R`)**: Caches `RemoteInput` replies using the exact `FNV-1a` `note_key` hash from `components/figos/sys/notify.c`, cleans common emojis to ASCII tags, and sends real replies back to WhatsApp / Discord / Telegram / Instagram / SMS.
- **Voice Reply Receiver (`R1V`)**: Reassembles 8 kHz IMA ADPCM chunks, decodes to PCM/WAV, and exposes playback directly inside the dashboard.
- **Phone Gemini / Voice Assistant Trigger (`R1G`)**: Launches `Intent.ACTION_VOICE_COMMAND` (fallback `ACTION_ASSIST`).
- **Spotify / Media & Queue (`R1M`)**: Uses `MediaSessionManager` to push live Now Playing + Up Next queue (Arabic UTF-8 supported) and handle `Play/Pause/Prev/Next/Vol +/-/Skip to queue`.
- **Dialer & Starred Favorites (`R1D`)**: Syncs starred `ContactsContract` contacts and initiates calls (`ACTION_CALL`, fallback `ACTION_DIAL`).

## Building the APK

### Option A — GitHub Actions (No Local Android SDK Needed)
Push this branch to GitHub (or run **Actions › Build IDK Companion APK › Run workflow**) to download `IDK-Companion-debug.apk`.

### Option B — Local Windows Build
1. Install JDK 17 + Android Studio (or Android command-line tools) and Gradle 8.7:
   ```powershell
   winget install EclipseAdoptium.Temurin.17.JDK Google.AndroidStudio
   ```
2. Open `companion/android` in Android Studio, or run from terminal:
   ```powershell
   cd companion\android
   gradle testDebugUnitTest assembleDebug
   ```
   Output APK: `companion\android\app\build\outputs\apk\debug\app-debug.apk`.
