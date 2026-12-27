# FMC Companion R1 Protocol Extensions (`R1R`, `R1Q`/`R1A`, `R1V`, `R1G`, `R1M` & `R1D`)

Design specification for Phase 5 extensions on the CMF Watch Pro 2 (`boards/wp2`).
All extensions ride on the existing stub host channel — **no changes to stock Nothing X BLE protocols, `stub/`, or `pack.py` are required**.

## 1. Transport Constraints (Verified)
- **Host → Watch (`0x90A5` MSG):** `slot: u8`, `data[1..=128]` (`MSG_MAX = 128` bytes in `wp2-core/src/chan.rs`). Reply `0xB0A5` status.
- **Watch → Host (`0xB0A6` EVENT):** `seq: u8`, `slot: u8`, `data[1..=128]`. Delivered on the next host frame (`PING` poll, default **250 ms** ≈ ~480–512 B/s effective throughput).
- **Existing `R1` prefixes in `boards/wp2/board.c` (`link_poll`) & `sys/wasm_apps.c`:**
  - `R1T` (11 B): Companion time & timezone sync.
  - `R1F` (4 B): Find my phone request/answer (`findphone.c`).
  - `R1I<id>`: OS-injected sender app id tag before each `R1Q` from a WASM app.
  - `R1Q…`: Forwarded to Companion by foreground WASM app (`h_phone_send`, max 128 B).
  - Unrecognized `R1*` replies route to `fig__wasm_phone()` (32-slot PSRAM reply queue).

---

## 2. `R1R` — Notification Quick Replies (Wear OS-Style)

### Watch → Companion (`0xB0A6` EVENT, max 128 B)
```text
[0..3]  "R1R"
[3]     flags (0 = reply text, 1 = dismiss notification)
[4..8]  note_key (u32 LE: FNV-1a hash of app_type + timestamp + title prefix)
[8..N]  reply_utf8 (1..120 bytes UTF-8, no NUL terminator)
```

### Companion → Watch (`0x90A5` MSG, ACK)
```text
[0..3]  "R1R"
[3]     status (1 = sent, 0 = failed/not found, 2 = RemoteInput unavailable)
[4..8]  note_key (u32 LE echo)
```

### Requirements
- **Watch (`boards/wp2/board.c` + `components/figos/sys/notify.c`):**
  - Store `note_key` computed inside `board.c` `post()` when pushing a phone notification into `notify.c`.
  - In `notify.c` detail view (`read_note`), add a compact `Reply` action button opening a preset list (`"OK"`, `"On my way"`, `"Yes"`, `"No"`, `"Call later"`, `"Thanks"`).
  - Route `n == 8 && line[2] == 'R'` in `link_poll()` to a `wp2_reply_answer()` handler for subtle haptic/visual feedback.
- **Android / FMC Companion:**
  - Requires `NotificationListenerService` permission to cache active `StatusBarNotification` entries with `Notification.Action` / `RemoteInput`.
  - Matches `note_key` (or falls back to most recent active notification from that app), attaches reply text via `RemoteInput.addResultsToIntent()`, and fires `PendingIntent.send()`.
  - Works only while FMC Companion is connected with BLE polling active (not Nothing X alone).

---

## 3. `R1Q` / `R1A` — Lightweight AI Assistant (Gemini / Claude)

### Recommended Architecture
Implement as a **WASM app (`wasm-apps/ai/`)** rather than adding native C firmware code:
- Reuses the existing `R1Q` / `fig__wasm_phone()` bridge in `sys/wasm_apps.c`.
- **0 bytes** added to the OS's 15 KB static RAM ceiling.
- Loads ~85 KB from the 3.5 MB heap only while open; can be manually unloaded in `Settings › System › Memory & storage`.

### Text / Preset Prompt (`R1Q`, Watch → Companion, max 128 B)
```text
[0..3]  "R1Q"
[3]     req_id (u8, wrapping)
[4]     cmd (0x01 = ask text, 0x02 = cancel)
[5..N]  prompt_utf8 (up to 123 bytes UTF-8)
```
*(Note: OS automatically precedes this with `R1I<app_id>` so the Companion knows which WASM app sent it.)*

### Chunked Response (`R1A`, Companion → Watch, max 128 B/chunk)
```text
[0..3]  "R1A"
[3]     req_id (u8)
[4]     chunk_idx (u8, 0-based)
[5]     flags (bit 0 = last chunk, bit 1 = error)
[6..N]  text_utf8 (up to 122 bytes UTF-8; split on UTF-8 codepoint boundaries)
```
A 400-character concise answer fits in **4 chunks (~1.0 s at default 250 ms polling)**. Companion should instruct the LLM to keep watch replies short (≤ 3–4 sentences, plain text, no markdown).

### Optional Future Voice Extension (`R1V` — IMA ADPCM)
WP2's mic (`boards/wp2/board.c`) records 16 kHz mono PCM (`REC_MAX = 30 s`), and `apps/notes/adpcm.c` already implements IMA ADPCM WAV encoding (**8 KB/s**).
- At 250 ms polling (~500 B/s), 16 kHz ADPCM is too slow (~65 s for a 4 s clip).
- To support push-to-talk voice later:
  1. Downsample to **8 kHz mono IMA ADPCM** (4 KB/s → 16 KB for 4 s).
  2. Have Companion temporarily drop `PING` poll interval to **20–30 ms** during active `R1V` transfer (~3–5 KB/s → 4 s clip in ~3–5 s).
  3. Frame chunks as `"R1V" <req_id:u8> <seq:u8> <flags:u8> <adpcm[<=122]>` (Companion transcribes via STT → forwards to Gemini/Claude → streams `R1A` back).
  4. Either add a small `fig_voice_send` hostcall to `wasm_apps.c` or implement voice capture in a tiny PSRAM-backed native app.

---

## 4. `R1G` — Phone Voice Assistant / Gemini Trigger (Zero AI on Watch)

Allows launching **Gemini** (or the default Android voice assistant) directly on the paired phone without storing API keys or running an LLM on the watch.

### Watch → Companion (`0xB0A6` EVENT, 4 bytes)
```text
[0..3]  "R1G"
[3]     flags (0 = launch default phone voice assistant / Gemini)
```

### Companion → Watch (`0x90A5` MSG, optional 4-byte ACK)
```text
[0..3]  "R1G"
[3]     status (1 = launched, 0 = failed/unavailable)
```

### Android Companion Intent Hook
When FMC Companion (or a lightweight Android helper) receives `"R1G"`:
```kotlin
val intent = Intent(Intent.ACTION_VOICE_COMMAND).apply {
    addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
}
try {
    context.startActivity(intent)
} catch (_: ActivityNotFoundException) {
    val fallback = Intent(Intent.ACTION_ASSIST).apply {
        addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
    }
    context.startActivity(fallback)
}
```
With Bluetooth HFP connected to the watch, Android automatically routes voice input/output through the watch's microphone and speaker when Gemini listens.

---

## 5. `R1M` — Media Controls & Spotify Queue

Complements stock Nothing X media (`ux2sys 0x4C..0x4F`) so `apps/media/` can control playback and show upcoming tracks (including Arabic RTL titles) when FMC Companion is connected.

### Watch → Companion (`0xB0A6` EVENT, 5 bytes)
```text
[0..3]  "R1M"
[3]     cmd (1=play, 2=pause, 3=prev, 4=next, 5=vol+, 6=vol-, 7=play queue index, 8=refresh queue)
[4]     arg (queue index for cmd=7; 0 otherwise)
```

### Companion → Watch (`0x90A5` MSG, max 128 B)
- **Now Playing (`0x10`):**
```text
[0..3]  "R1M"
[3]     0x10
[4]     playing (0=paused, 1=playing)
[5..N]  "title|artist" (UTF-8, max 123 B)
```
- **Queue Item (`0x11`):**
```text
[0..3]  "R1M"
[3]     0x11
[4]     idx (0-based, max 7)
[5]     total (0 clears queue, max 8)
[6..N]  "title|artist" (UTF-8, max 122 B)
```

---

## 6. `R1D` — Dialer & Favorites Sync

Allows `apps/dialer/` to initiate calls on the paired phone and keep a small synced favorites list (cached in `FSTORE` on the watch, Arabic contact names supported).

### Watch → Companion (`0xB0A6` EVENT, max 28 B)
- **Dial number (`0x01`):**
```text
[0..3]  "R1D"
[3]     0x01
[4..N]  number_ascii (up to 24 bytes: '0'-'9', '+', '*', '#')
```
- **Request favorites sync (`0x02`):**
```text
[0..3]  "R1D"
[3]     0x02
```

### Companion → Watch (`0x90A5` MSG, max 128 B)
- **Favorite Contact (`0x10`):**
```text
[0..3]  "R1D"
[3]     0x10
[4]     idx (0-based, max 11)
[5]     total (0 clears list, max 12)
[6..N]  "name|number" (UTF-8, max 122 B)
```

---

## 7. `R1H` — Health & Watch Telemetry Sync

### Companion → Watch (`0x90A5` MSG, 4 bytes)
```text
[0..3]  "R1H"
[3]     0x01 (request telemetry burst)
```

### Watch → Companion (`0xB0A6` EVENT, 3 compact packets)
- **`0x10` Battery & Activity (12 B):**
  `"R1H" <0x10> <battery_pct:u8> <charging:u8> <steps:u32le> <kcal:u16le>`
- **`0x11` Last Sleep Summary (15 B):**
  `"R1H" <0x11> <asleep_min:u16le> <eff_pct:u8> <deep_m:u16le> <light_m:u16le> <rem_m:u16le> <awake_m:u16le>`
- **`0x12` Memory, Storage & HR (15 B):**
  `"R1H" <0x12> <heap_free_kb:u16le> <heap_total_kb:u16le> <nand_free_kb:u16le> <nand_total_kb:u16le> <legacy_cnt:u8> <wasm_cnt:u8> <hr_bpm:u8>`

---

## 8. `R1W` — Custom Watch Face Wallpaper (`RGB565`)

Uploads a cropped RGB565 background (max `116×116`, PSRAM-backed) shown dimmed behind the `Minimal` face in active mode only (AOD stays pure `#000000`).

### Companion → Watch (`0x90A5` MSG, max 128 B)
- **`0x01` Begin:** `"R1W" <0x01> <w:u16le> <h:u16le>`
- **`0x02` Chunk:** `"R1W" <0x02> <byte_offset:u32le> <rgb565_bytes[<=119]>`
- **`0x03` Commit:** `"R1W" <0x03>` → Watch replies `"R1W" <0x01>` ACK
- **`0x04` Clear:** `"R1W" <0x04>` → Watch replies `"R1W" <0x00>` ACK

---

## 9. `R1F` — Fall Detection & Emergency SOS (5 bytes)

Non-colliding with the 4-byte `R1F` Find My Phone message (`n == 4`).

### Watch → Companion (`0xB0A6` EVENT, 5 bytes)
```text
[0..3]  "R1F"
[3]     kind (0x10 = fall detected, 0x11 = manual SOS)
[4]     reason (0 = default)
```

### Companion → Watch (`0x90A5` MSG, 5 bytes ACK)
```text
[0..3]  "R1F"
[3]     0x10
[4]     status (1 = dialed, 2 = dry-run alert only, 0 = disabled / no number)
```

On the watch, `Fall Detection` is **OFF by default** and always shows a mandatory **25-second countdown (`I'm OK`)** before transmitting `R1F`. On Android, `Auto-Call on SOS` is **OFF by default** and `Dry-Run Test Mode` is **ON by default**.
