# R1 messages between the watch and IDK Companion

The watch's side is `components/figos/core/companion.c` (`R1H`, `R1W`, `R1T`: `boards/wp2/board.c`), the phone's
`companion/android/…/protocol/R1Protocol.kt`. All of it rides on the stub's host channel: no change to the stock Nothing X
protocol, `stub/` or `pack.py`.

| Message | What for |
| --- | --- |
| `R1N` `R1R` | a reply to a notification: which one, and the words |
| `R1V` | recorded speech, for a reply or a question to Gemini |
| `R1G` | Gemini's answer on the watch; the phone's own assistant |
| `R1M` | the player, its queue, the volume |
| `R1D` | a call, the favourite contacts |
| `R1F` (5 bytes) | a fall or an SOS |
| `R1H` `R1W` `R1T` | telemetry, the wallpaper, the time |
| `R1I` `R1Q` `R1A` | an installed app's own questions |
| `R1J` | pictures: covers, icons, the camera, the wallpaper |
| `R1E` `R1B` | the calendar; the watch's faces, changed from the phone |
| `R1K` | the phone's notifications and chats, without another app |

## 1. Transport Constraints (Verified)
- **Host → Watch (`0x90A5` MSG):** `slot: u8`, `data[1..=128]` (`MSG_MAX = 128` bytes in `wp2-core/src/chan.rs`). Reply `0xB0A5` status.
- **Watch → Host (`0xB0A6` EVENT):** `seq: u8`, `slot: u8`, `data[1..=128]`. The stub sends one at once (`wp2_kick`) while the radio's buffer has room, and what is left after the phone's next frame. So the phone polls with `PING` (`0x90A7`): every 10 ms while a clip comes, 200 ms for 10 s after the watch said something, 15 s at rest, with Android's connection priority high, balanced and low power beside them (`WatchLink.pace`: every ping and every connection event wakes the watch).
- **Queues:** 4 messages each way. `0xB0A5` says 0 OK, 5 BUSY, 7 no app, 8 full, 9 paused: the phone sends a BUSY or full one again.
- **Existing `R1` prefixes in `boards/wp2/board.c` (`link_poll`) & `sys/wasm_apps.c`:**
  - `R1T` (11 B): Companion time & timezone sync.
  - `R1F` (4 B): Find my phone request/answer (`findphone.c`).
  - `R1I<id>`: OS-injected sender app id tag before each `R1Q` from a WASM app.
  - `R1Q…`: Forwarded to Companion by foreground WASM app (`h_phone_send`, max 128 B).
  - Unrecognized `R1*` replies route to `fig__wasm_phone()` (32-slot PSRAM reply queue).

---

## 2. `R1N` and `R1R`: a reply to a notification

Watch → phone, `R1N` before each reply (once a key), so the phone finds the notification by its words:
```text
"R1N" key:u32le title (≤ 44 bytes) 0 text (≤ 76 bytes)
```
Watch → phone, the reply in words, or the notification dismissed:
```text
"R1R" flags (0 reply, 1 dismiss) key:u32le text (1…120 bytes of UTF-8)
```
Phone → watch: `"R1R" status key:u32le`, status 1 sent, 0 not found, 2 it takes no reply.

The phone replies through the notification's own `RemoteInput` (`WatchNotificationListener`, which needs notification
access). A key it can't match to one notification is "not found": it never falls back to another chat.

---

## 3. `R1Q` / `R1A` — Lightweight AI Assistant (Gemini / Claude)

The bridge an installed app's `fig_phone_send` uses (`sys/wasm_apps.c`). Questions to Gemini are the Gemini app's now
(section 4); the old `wasm-apps/ai` is no longer in the store.

### Text / Preset Prompt (`R1Q`, Watch → Companion, max 128 B)
```text
[0..3]  "R1Q"
[3]     req_id (u8, wrapping)
[4]     cmd (0x01 = ask text, 0x02 = cancel, 0x20 = Claude's usage)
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
`cmd 0x20` (`wasm-apps/claude-usage`): the answer is `SESSION% SECS WEEK% SECS AGE` as decimal numbers: how much of the
session and of the week is used, the seconds until each starts again, how old the numbers are. The phone reads them from
the store's site with the code the user put in its Settings (`ClaudeUsage`); `tools/claude-usage.mjs` puts them there.

A 400-character concise answer fits in **4 chunks (~1.0 s at default 250 ms polling)**. Companion should instruct the LLM to keep watch replies short (≤ 3–4 sentences, plain text, no markdown).

---

## 4. `R1V` and `R1G`: speech and Gemini

Watch → phone, a clip of 8 kHz mono IMA ADPCM (4 KB a second):
```text
"R1V" flags (bit 0 first, bit 1 last) key:u32le seq:u16le [rate:u16le, in the first] adpcm
```
`key` is the notification's, or `0xFFFFFFFF` for a question to Gemini. Phone → watch: `"R1V" status key:u32le`

| Status | |
| --- | --- |
| 2 | it has the whole clip and works on it |
| 1 | the words were sent as the reply |
| 0 | that didn't work |
| 3 | nobody spoke |
| 4 | no Gemini key in IDK Companion |
| 5 | a part is missing: the watch sends the clip once more |
| 6 | the phone has no internet |

Before each clip the watch sends one line of text for the companion's log, how its mic did and nothing of what it heard:
`@MIC clip: 4631 ms, 2 ch, 63200 B/s, gain 5.6, try 1`; `@MIC refused: …` or `@MIC gives nothing: …` when it couldn't start.

A reply goes as text: Android's notifications take no audio.

`R1G`, watch → phone: `0x00` open the phone's own assistant (answered by the 4 bytes `"R1G" ok`), `0x03` stop asking.
Phone → watch, for the question of an `R1V` clip:
```text
"R1G" 0x20 flags (bit 0 last) text          what was heard
"R1G" 0x21 part flags (bit 0 last) text     the answer, in parts from 0, cut between characters
"R1G" 0x2F code                             1 no key, 2 nobody spoke, 3 no internet, 4 refused
```
The key lives on the phone only (`GeminiClient`); the watch never sees it. A model that is busy, over its quota or
silent for 9 s gives way to a smaller one, and is asked last for the next ten minutes.

---

## 5. `R1M` — Media Controls & Spotify Queue

`apps/media/` has no other source: without IDK Companion it says so and controls nothing.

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
[5]     total (0: nothing up next, max 8)
[6..N]  "title|artist" (UTF-8, max 122 B)
```
  The watch shows the queue once it has all of it, and asks again (`cmd 8`) when a part doesn't come.
- **State (`0x12`):** `"R1M" 0x12 code`: 0 nothing plays, 1 IDK Companion has no notification access, 2 this player shares no queue.
- **Where it is (`0x13`):** `"R1M" 0x13 position_s:u16le length_s:u16le volume` (0…100).

Watch → phone also: `"R1M" 0x09 text` looks for songs, `"R1M" 0x0A i` plays the i-th found. Phone → watch: `"R1M" 0x14 i
total title|artist` a song found (total 0: none), `"R1M" 0x15 name` whose player it is, `"R1M" 0x16 why` the search failed (1
no internet, else the site). Covers are section 16's pictures.

The queue is the player's `MediaSession` queue. A player may share none (Android leaves it to the app): then code 2, and the
watch says so.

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
- **The call (`0x11`):** `"R1D" 0x11 status`: 1 it dials, 2 the number is on the phone's dial screen (IDK Companion may not call by itself, or Android keeps that number for the user), 0 it failed.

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
- **`0x12` Memory, Storage, HR & firmware (19 B; 15 before figOS 0x10020):**
  `"R1H" <0x12> <heap_free_kb:u16le> <heap_total_kb:u16le> <nand_free_kb:u16le> <nand_total_kb:u16le> <legacy_cnt:u8> <wasm_cnt:u8> <hr_bpm:u8> <build:u32le>`
  (build: the installed firmware's version code, 0 when the build had none)
- **`0x13` What the watch measures by itself, its limits, goals and reminders:** `"R1H" <0x13> <n:u8> <value:i16le> × n`, in the order of
  `fig_health_setting_t` (`fig_health.h`); −1: this watch can't. The answer to `"R1H" <0x20>` (read them) and to
  `"R1H" <0x21> <which:u8> <value:i16le>` (change one). Companion: `WatchSettings.kt`.

---

## 8. `R1W` — Custom Watch Face Wallpaper (`RGB565`)

Uploads a cropped RGB565 background (max `116×116`, PSRAM-backed) shown dimmed behind the `Minimal` face in active mode only (AOD stays pure `#000000`).

### Companion → Watch (`0x90A5` MSG, max 128 B)
- **`0x01` Begin:** `"R1W" <0x01> <w:u16le> <h:u16le>`
- **`0x02` Chunk:** `"R1W" <0x02> <byte_offset:u32le> <rgb565_bytes[<=119]>`
- **`0x03` Commit:** `"R1W" <0x03>` → Watch replies `"R1W" <0x01>`, or `<0x02>` when a part is missing (send it again)
- **`0x04` Clear:** `"R1W" <0x04>` → Watch replies `"R1W" <0x00>` ACK

---

## 9. `R1F`: a fall, or an SOS (5 bytes; 4 bytes is Find my phone)

Watch → phone: `"R1F" kind (0x10 a fall, 0x11 asked for) id`, again every few seconds until it is answered. The id is the
same each time: the phone gives the same answer and places no second call (`SosAlarm`).

Phone → watch: `"R1F" 0x10 status`

| Status | |
| --- | --- |
| 1 | the phone calls the number |
| 2 | its alarm rings; no number, auto-call off, or Test mode |
| 3 | its alarm rings and the number is on its dial screen: Android leaves the last press of a public emergency number to the user |
| 0 | it failed |

On the watch, Fall detection is off until the user turns it on (Workout, at the end of its list). A fall is a drop, a knock
and then a still wrist; a countdown of 25 s ("I'm OK") comes before anything is sent, 10 s for an SOS the user asked for.
On the phone, auto-call is on by default and Test mode off.

---

## 10. `R1P`: the weather

Watch → phone: `"R1P" 01` (at most once in 10 s). The phone also sends it by itself, about once an hour.

| Phone → watch | |
| --- | --- |
| `"R1P" 10` now | `temp:i8 code:u8 feels:i8 humidity:u8 wind_kmh:u8 flags:u8 first_hour:u8 sunrise:u32le sunset:u32le city:utf8`. code: WMO's weather codes; flags bit 0: day; first_hour: the hour of day `11` begins with; sunrise and sunset in UTC seconds |
| `"R1P" 11` 24 hours | 24 × `temp:i8 code:u8` |
| `"R1P" 12` 7 days | 7 × `low:i8 high:i8 code:u8` |
| `"R1P" 13 why:u8` | 1 no internet, 5 the phone doesn't know where it is, else the site |

The phone asks Open-Meteo.com for the city the user wrote, or for its own place rounded to about a kilometre, read only
while its app is open (`WeatherBridge`).

## 11. `R1C`: the phone's camera

Watch → phone: `"R1C" cmd arg` (5 bytes, cmd below 0x20: a longer one is an installed app's id, FigLinkBridge). cmd 1
open, 2 take a photo (arg: after so many seconds), 3 the other camera, 4 close, 5 still looking (every 4 s; the phone
closes its camera when they stop for 13 s), 6 photos (0) or videos (1), 7 stop (0) or start (1) a video, 8 open the phone's
own camera app, 9 zoom (× 10), 10 the lamp (1: on).

| Phone → watch | |
| --- | --- |
| `"R1C" 10 state value flags zoom valueHi` | 1 opening, 2 ready, 3 counting (value: seconds left), 4 taken, 5 waits for a touch on the phone, 6 failed (value 1: the camera isn't allowed), 7 recording (value and valueHi: seconds so far), 8 the phone's own camera app is open; flags bit 0: the front camera, 1: videos, 2: the lamp; zoom × 10 |

What it sees comes as pictures (section 16, kind 1), one after another while the watch says it still looks.

## 12. `R1S`: the store

Watch → phone: `"R1S" 01` its list, `"R1S" 02 id` install that app, `"R1S" 03 id` more about it.

| Phone → watch | |
| --- | --- |
| `"R1S" 10 i total flags kb:u16le id\|name\|about` | one app, 32 at most; flags 1 installed, 2 an update, 4 a watch face, 8 a game, bits 4…6 its category (1 productivity, 2 health, 3 faith, 4 tools; 0 none); total 0: the store is empty |
| `"R1S" 11 1 pct`, `11 2 0`, `11 0 why` | on its way, installed, not installed |
| `"R1S" 12 why` | no list |
| `"R1S" 13 part flags text` | about the app, in parts; flags bit 0: the last one, bits 4…7: how many screenshots it has |

why: 1 no internet, 2 the site, 3 no room on the watch, 4 battery, else the watch refused it.

## 13. `R1U`: a new firmware

Watch → phone: `"R1U" 01` is there one, `"R1U" 02` install it. Phone → watch: `"R1U" 10 state value version\|notes`, state 1
none, 2 there is one, 3 the phone downloads it (value: percent), 4 the phone has it, 5 it installs, 6 it failed (value: why,
as R1S). The phone compares the site's build with `R1H` 0x12's.

The site gives the image only to a watch that runs this firmware: the phone sends the console line `proof HEX64` (the site's
question), the watch answers `@OK proof BUILD HEX64` (`boards/wp2/proof.c`, `store/lib/proof.js`), or `@ERR proof: …`.

The image doesn't go through these messages: the watch's stock updater takes it (`OtaProtocol`, `WatchLink.update`), figOS
is paused meanwhile, and the watch restarts when it has it. When a transfer breaks, figOS stays paused until the watch is
restarted; the old firmware is still whole.

## 14. Dictation

A recording for a note is sent as `R1V` with the key `FFFFFFFE`; its words come back as an answer does (`R1G` 0x21, and
0x2F when it failed).

## 15. The store's site

`/store` in this repository (its README): `GET /api/apps` and `GET /api/firmware`, read by `StoreSite` and `StoreBridge`. Its
"Install on my watch" opens the app at `idkstore://app/ID`: the app with that id from the store's own list, after a yes.

## 16. `R1J`: pictures

A cover, an icon, a screenshot, what the camera sees, the face's wallpaper: a JPEG in parts, decoded on the watch
(`core/companion.c`, `cp_pic`; at most 400 px a side but the wallpaper).

| | |
| --- | --- |
| watch → phone `"R1J" 01 kind id` | wants that picture. kind: 1 the camera, 2 the cover, 3 a queue item's, 4 a found song's, 5 the wallpaper, 6 a store app's icon, 7 a screenshot, 8 a message's picture or sticker, 9 a chat's face (both: the number section 19's flags give); id: which one |
| phone → watch `"R1J" 10 kind id seq len:u16le at:u16le bytes` | a part, up to 117 bytes from byte `at` of `len`; `seq` changes with the picture |
| phone → watch `"R1J" 11 kind id` | it has none |
| phone → watch `"R1J" 10 05 i …` | frame i (1…12) of a wallpaper that moves, after the still one (id 0) and in order: 240 px a side and 7 KB at most. They play twice, 8 a second, when the face wakes |
| phone → watch `"R1J" 15 05` | its frames are all there: play them now |
| phone → watch `"R1J" 10 08 id …` | a sticker or a GIF that moves comes after its still picture, under the same number: `"MV" n:u8 (10 ms:u8) × n (len:u16le) × n`, then n JPEGs |
| phone → watch `"R1J" 14 05` | the wallpaper taken away |
| watch → phone `"R1J" 13 05 i ok` | the wallpaper (i 0) or its frame i is kept (1), or couldn't be read (0) |

## 17. `R1E`: the calendar

Watch → phone: `"R1E" 01 days`. Phone → watch: `"R1E" 10 i total start:u32le end:u32le flags title|place`, in order by start, and
`"R1E" 12 why` when it couldn't (the calendar isn't allowed). The events stay between the phone and the watch.

## 18. `R1B`: the faces

Phone → watch: `"R1B" 01` the list; `"R1B" 02 00 code` wear it, `03 i code` its style, `04 i code` its colours, `05 hidden code` out of
the picker or back in it, `06 i code|provider` what its slot i shows, `07 i code` how it writes the time.

| Watch → phone | |
| --- | --- |
| `"R1B" 10 k n flags style nstyles palette npalettes nslots RGB… code\|name\|style,style` | face k of n; flags 1 worn, 2 an app's, 4 hidden; three bytes a palette |
| `"R1B" 11 face slot types label\|provider` | a slot, the types it takes, what it shows |
| `"R1B" 12 i n types id\|name` | something a slot can show |
| `"R1B" 13 k look nlooks name,name` | the ways face k writes the time, and the one it has now |

`sys/face.c` (`fig__face_msg`) and the app's `Faces.kt`. `"R1G" 04 text` (section 4) is a question to Gemini in words.

## 19. `R1K`: the phone's notifications and chats

IDK Companion reads the phone's notifications itself and gives them to the watch, so no other app has to run there
(`PhoneNotes.kt`, `NoteSender.kt`; `core/companion.c`, `sys/notify.c`). A notification, the list of chats and a chat's
messages are blobs of up to 4,096 bytes, cut into parts that may come in any order. Strings end with a 0 byte.

| Phone → watch | |
| --- | --- |
| `"R1K" 10 kind number len:u16le at:u16le bytes` | a part, up to 118 bytes; kind: 1 a notification, 2 the chats, 3 a chat's messages |
| `"R1K" 11 id:u32le` | that notification was cleared on the phone |
| `"R1K" 12 why` | the lists can't be had: 1 notification access is off, 2 no such chat |

| Watch → phone | |
| --- | --- |
| `"R1K" 20 id:u32le` | it has the notification: until this comes the phone sends it again |
| `"R1K" 21 app` | the chats, please |
| `"R1K" 22 id:u32le` | that chat's messages, please |
| `"R1K" 23 id:u32le …` | these were cleared on the watch |

The blobs: a notification is `flags (1 silent, 2 takes a reply, 4…64 its picture's number, 128 that is a sticker) wall:u32le id:u32le package app title text`; a chat in the
list `id:u32le wall:u32le unread flags (1 a group, 2…32 its face's number) name last`; the messages `chat:u32le`, then `wall:u32le flags (1 mine, 2…32 its picture's number,
64 that is a sticker) who text` for each. A number is 1 to 31, 0 none; a watch or a phone that doesn't know these bits leaves
them alone. The pictures are `R1J` kinds 8 and 9 (`NotePictures.kt`: the last 31 of each).

The chats are those whose messages came as notifications. The phone keeps them in the app's own storage, out of Android's
backup; the watch's WhatsApp keeps the last it got in its store, and shows them with "Saved" while the phone is away. What WhatsApp
doesn't put in a notification (older messages, a muted chat's) isn't there. None of this is logged.

## 20. figOS's own optional apps

On the console: `have` answers `@HAVE id on|off` for each and `@OK have`; `have ID on|off` gets or removes one.

## 21. Performance recorder (`perf` / `perf parts`)

Console commands (each reply line <= 128 B over BLE `EVENT`, zero personal data, state kept in PSRAM via `sys/perf_rec.c`):

- `perf start` → `@OK perf 0/0 started` (starts timing rest/list/trans frames, phase sums, input-to-frame latency, stalls > 100 ms, min free RAM, and the 16 worst frames).
- `perf stop` → `@OK perf 0/M stopped frm=N` (stops capture and builds lines `0..M-1`).
- `perf I` (`0..M-1`) → `@OK perf 0/M on=… ms=… frm=… stl=… smax=… mem=… btn=…/… tch=…/…`, kind summaries (`k=rest|list|trans`), phase sums (`p=rest|list|trans`), and worst frames (`w=…`).
- Two lines of these, on a board whose display moves pictures by itself (figOS 0x1002F on the CMF Watch Pro 2): `m=trans|list n=… run=… ms=… gap=… fps=…`, what the display showed since `perf start`: frames, motions, the ms between their frames, the longest gap, the rate. A transition is judged by this line only: during one figOS's own loop (`k=trans`) draws nothing, so its times say nothing of what is seen.
- Until 0x1002F three of these numbers were wrong: `step` (`stp=`, `s=`) held the whole frame when the step itself took under a millisecond, pictures drawn in a probe were in both `prb` and `pic`, and `stl`/`smax` counted the loop's sleep on a still screen as a stall. Fixed in 0x10030, the lines are the same; compare those fields only between reports of 0x10030 and later.
- `perf parts [P]` (`0..4`) → `@OK perf parts 0..4/5` reporting SoC, CPU MHz, firmware build/version, Display Engine formats, VG-Lite GPU status (`VG-Lite(present,unused)`), memory/stock/store/NAND totals, battery, sensors bitmask (`fig_has`), and built-in/installed app counts.
- `perf reset` → `@OK perf 0/0 reset`.

Older firmware answers `@ERR perf: no such command`; IDK Companion 2.8+ loops sequentially over `perf 0..M` and `perf parts 0..4` inside **Settings › Performance** and exports a clean text/JSON file via Android `FileProvider`.

## 22. `R1L`: letters the watch has no font for

The watch's own fonts have Latin, Arabic and a few more. What else a message holds (an emoji, Chinese, Hindi …) the phone draws and the watch keeps in
memory until something newer needs the room (`core/letters.c`; `Letters.kt`).

| | |
| --- | --- |
| watch → phone `"R1L" 01 (len:u8 UTF-8) …` | these, please: a letter or an emoji with its marks each |
| phone → watch `"R1L" 02 key:u32le len:u16le at:u16le bytes` | a part of one, 116 bytes but the last; key: FNV-1a of its UTF-8 |

## 23. `R1X`: the mouse

The phone is the Bluetooth mouse (HID) of a computer paired with it; the watch says how it moves (`MouseBridge.kt`; `fig_mouse_*`). The user is asked on the watch first.

| | |
| --- | --- |
| watch → phone `"R1X" 01`, `"R1X" 02` | begin; end |
| watch → phone `"R1X" 03 dx:i8 dy:i8 buttons wheel:i8` | moved by this since the last; buttons: 1 left, 2 right |
| phone → watch `"R1X" 10 state name` | 1 this phone can't, 2 Bluetooth is off, 3 no computer yet, 4 connecting, 5 on, with the computer's name |

## 24. `W1`: an installed app's own messages

`"W1"` and up to 126 bytes, either way, between the app that is open on the watch and an app of its maker's on the phone. VeloOS reads nothing of them.
