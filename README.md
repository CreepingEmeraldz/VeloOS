<p align="center"><img src="docs/images/veloos/logo.svg" width="96" alt="The VeloOS logo"></p>

<h1 align="center">VeloOS</h1>

<p align="center">
<b>The Wear OS feel, on a CMF Watch Pro 2.</b><br>
A full replacement for the watch's own interface: faces, apps, notifications, health and a store,<br>
with Material 3 controls and spring motion.
</p>

<p align="center">
<img src="docs/images/veloos/hero.webp" width="812" alt="Three watches running VeloOS: the activity rings and heart rate, the watch face picker, and a notification arriving and the notification list">
</p>

<p align="center">
<a href="https://idk-watch-store.vercel.app"><b>Store and phone app</b></a> ·
<a href="#whats-new"><b>What's new</b></a> ·
<a href="#what-it-does"><b>Features</b></a> ·
<a href="#how-it-got-fast"><b>How it got fast</b></a> ·
<a href="#build-it"><b>Build it</b></a> ·
<a href="AGENTS.md"><b>Write an app</b></a>
</p>

The CMF Watch Pro 2 ships with a simple, closed interface. VeloOS replaces it with one that looks and moves like Wear
OS 6: a round app drawer, tiles, quick settings, a crown that scrolls, cards you throw away with a finger, and apps you
install from a store. It runs on the same hardware, an Actions ATS3089C with a 466 × 466 round AMOLED, and keeps the
maker's drivers, Bluetooth and updater underneath.

> [!WARNING]
> **Flashing can break your watch for good.** VeloOS is unofficial firmware, and you install it at your own risk. If a flash goes
> wrong, the watch may not start, may lose Bluetooth, and may not be recoverable. It can also void your warranty.
>
> - **CMF Watch Pro 2 only**, no other watch, not even another CMF one. Never flash a file made for another watch, or one you don't trust.
> - Charge the watch to at least **40%**, and keep the phone or computer right next to it.
> - Don't turn off Bluetooth, close the app or page, or restart the watch until it has finished.
> - Keep a firmware that works on your phone before you try a new one.

VeloOS is based on [figOS](https://github.com/fmctools/figOS). It is not Wear OS, and it doesn't run Android apps.

<sub>Every animation on this page was recorded from VeloOS in its simulator at 30 frames a second, with made-up data. The speeds
measured on a real watch are in <a href="#how-it-got-fast">How it got fast</a>.</sub>

## What's new

### VeloOS `0x10041` and Companion 2.16 · 2 January 2027

<p align="center">
<img src="docs/images/veloos/update-41.webp" width="812" alt="The face editor's Time page with Arabic numerals, the Mouse app connecting to a PC, a WhatsApp chat with Reply, and the Bluetooth page in Settings">
</p>

- **Faster scrolling.** Lists and the app grid went from 35.9 to 51.8 frames a second between two builds of this version, measured on a
  watch. Moving between the face, tiles and notifications got the same treatment after that, and isn't measured yet.
- **Mouse**, a new app in the Store: your watch moves the pointer of a computer that is paired with your phone. Tilt your wrist or use the glass as a
  touchpad, and choose which in its menu. It is new and has only been tried in the simulator so far.
- **WhatsApp is now a Store app**, with more of a chat's earlier messages, pictures and stickers. If you used the built-in one, install it from the
  Store after the update.
- **More ways to write the time.** The face editor has a Time page: thin, outlined, Arabic numerals and more.
- **Reminders** to drink water and to stand up, set on the watch or the phone.
- **Bluetooth page** in Settings: turn it off until the next restart, or disconnect the phone.
- **Small fixes:** the flashlight reaches full brightness with automatic brightness on, the page dots look the same everywhere, and an
  update finishes on a watch that is nearly full.
- **Which build is this?** Settings › About now says when it was built, for example `0x10041/0102-0717`.
- **Companion 2.15:** a setup and a short tour, a choice of which apps may notify the watch, a clearer design, and the watch drawn in its own colour.
- **Companion 2.16:** the Store tab shows new apps as soon as you open it.
- **The store** counts downloads, without keeping anything about who downloaded.

Thanks to [CreepingEmeraldz](https://github.com/CreepingEmeraldz) for the Bluetooth page, the flashlight fix, the page dots, the upright charging
screen and turning the wrist away to turn the screen off.

## What it does

### Home, apps and groups

<table>
<tr>
<td align="center" width="33%"><img src="docs/images/veloos/faces.webp" width="260" alt="Swiping through the watch faces and picking Dial"></td>
<td align="center" width="33%"><img src="docs/images/veloos/drawer.webp" width="260" alt="The app drawer scrolling and opening Heart rate"></td>
<td align="center" width="33%"><img src="docs/images/veloos/groups.webp" width="260" alt="Making a group called Health and adding two more apps to it"></td>
</tr>
<tr>
<td valign="top"><b>Watch faces</b><br>
Hold the face to choose another and edit its style, colours and slots. Faces can come from the store, or from your own photo. Many have an always-on version.</td>
<td valign="top"><b>App drawer</b><br>
A grid that follows the curve of the glass, or a list. Scroll with a finger or the crown. An app grows out of its icon and goes back into it.</td>
<td valign="top"><b>Groups</b><br>
Hold an app to open it, add it to a group, read about it or uninstall it. A group shows its apps in one icon, and you can rename it or break it up.</td>
</tr>
</table>

### Notifications and chats

<table>
<tr>
<td align="center" width="33%"><img src="docs/images/veloos/notifications.webp" width="260" alt="Notifications arriving, one opened, the list, one swiped away, then Clear all"></td>
<td align="center" width="33%"><img src="docs/images/veloos/whatsapp.webp" width="260" alt="WhatsApp chats, an Arabic conversation and a quick reply being sent"></td>
<td align="center" width="33%"><img src="docs/images/veloos/gemini.webp" width="260" alt="Asking Gemini a question by voice and reading the answer"></td>
</tr>
<tr>
<td valign="top"><b>Notifications</b><br>
A card slides in over whatever is open. Swipe right on the face for the list. Throw a card away and the ones below close the gap, or clear them all.</td>
<td valign="top"><b>WhatsApp</b><br>
Recent chats with faces, photos and stickers. Answer by voice, on the keyboard or with a ready reply. The last chats stay readable with the phone away. Get it from the Store.</td>
<td valign="top"><b>Gemini</b><br>
Ask out loud or type. The phone sends the question, and the answer comes back to your wrist. Earlier answers are kept.</td>
</tr>
</table>

- The phone sends a notification again until the watch says it has it, so a weak connection doesn't lose one.
- Replies go through the notification's own Reply button. If VeloOS isn't sure which chat a reply belongs to, it
  doesn't send it.
- Choose which apps reach the watch. Silent notifications go to the list without a card.
- Arabic is shaped and read right to left, also when it shares a line with English. The keyboard has both.
- The chats are those that arrived as notifications. This is not a separate WhatsApp login.

### Every day

<table>
<tr>
<td align="center" width="33%"><img src="docs/images/veloos/panels.webp" width="260" alt="Quick settings, Do not disturb, then tiles for Timer, Alarms, Weather and Heart rate"></td>
<td align="center" width="33%"><img src="docs/images/veloos/recents.webp" width="260" alt="The recent apps as live cards, one picked"></td>
<td align="center" width="33%"><img src="docs/images/veloos/daily.webp" width="260" alt="Weather, Calendar, Prayer Times and a running Timer"></td>
</tr>
<tr>
<td valign="top"><b>Quick settings and tiles</b><br>
Swipe down for brightness, sound, flashlight and Do not disturb. Swipe left for tiles, and hold one to move, remove or add tiles.</td>
<td valign="top"><b>Recent apps</b><br>
Press the crown twice for the apps you used last, each as a picture of where you left it.</td>
<td valign="top"><b>Weather, calendar, timers</b><br>
The forecast by hour and by day, the calendar on your phone, prayer times, alarms, timers and a stopwatch.</td>
</tr>
</table>

### Health, music and games

<table>
<tr>
<td align="center" width="33%"><img src="docs/images/veloos/health.webp" width="260" alt="Activity rings, steps, heart rate and sleep"></td>
<td align="center" width="33%"><img src="docs/images/veloos/music.webp" width="260" alt="The music player changing songs and its queue"></td>
<td align="center" width="33%"><img src="docs/images/veloos/games.webp" width="260" alt="Snake and 2048"></td>
</tr>
<tr>
<td valign="top"><b>Health</b><br>
Steps, calories, exercise and stand rings, heart rate, blood oxygen, stress and sleep, by hour and over the week. Workouts too.</td>
<td valign="top"><b>Music and media</b><br>
Cover art, volume, and the queue of what plays on the phone, if its player shares one.</td>
<td valign="top"><b>Games and small apps</b><br>
Snake, 2048, Orbit, Tilt Maze, X O, Pairs, a calculator, a metronome, water, breathing, tasbih and more.</td>
</tr>
</table>

### And the rest

- **Phone on your wrist:** calls and favourites, the phone's camera as a viewfinder and shutter, find my phone, and a mouse for
  your computer.
- **SOS and fall detection:** a countdown you can stop, then the phone calls your number or sounds its alarm. Fall
  detection is off until you turn it on. Don't rely on it as a medical or emergency device.
- **Wrist gestures:** turn or shake your wrist to play or pause, skip a song, open recent apps or turn on the light.
- **Flashlight, Level, Storage and Notes**, a charging screen, and raise to wake. Covering the watch with your palm
  turns the screen off.
- **Settings on the watch or the phone:** faces, tiles and a performance report you can read and share.

## The apps

| | |
| --- | --- |
| **Built in** | Timer and Stopwatch, Alarms, Weather, Gemini, Heart rate, Activity, Workout, Sleep, Stress, Blood oxygen, Media, Phone, Storage, Level, Flashlight |
| **Turned on from the Store** | Calendar, Music, Notes, Camera |
| **Installed over Bluetooth** | WhatsApp, Mouse, 2048, Orbit, Tilt Maze, Snake, X O, Pairs, Dice, Pomodoro, Prayer Times, Tasbih, Water, Breathe, Calculator, Metronome, Tally, Claude Usage |
| **Installed faces** | Analog, Chrono, Concentric, Dial, Regulator, Sport |

Installed apps are WebAssembly files, usually around 20 KB. Each runs in its own sandbox with at most 256 KB of memory. If one
crashes or hangs, VeloOS closes it and the watch carries on.

## How it got fast

The watch has little memory to spare and no fast path for drawing a whole screen. The first versions drew everything
again for every frame. Most of the changes below came from
reports the watch recorded itself.

**What changed**

1. **The display hardware moves the picture.** Opening an app, going back, and sliding between the face, tiles and
   notifications draw each screen once. The chip's Display Engine then moves, scales and fades it.
2. **Rows and icons are kept as pictures.** They are made while the screen is still, before your finger lands, and
   reused while you scroll.
3. **Two parts of the chip work at once.** While the Display Engine puts one frame together, VeloOS prepares the next.
4. **Only what changed is drawn.** The top bar is drawn once per scroll, a small moving part is sent alone, and a still
   screen sends nothing.
5. **Memory has a floor.** Saved pictures are dropped before the watch runs short, and large blocks can borrow from
   the system's own memory.
6. **The GPU draws shapes.** VG-Lite has to pass test pictures before it is used, and VeloOS falls back to the Display Engine if it goes
   wrong. You can turn it off in Settings. List rows stay with the Display Engine, which was faster at them in every report.
7. **The watch measures itself.** It records the frames the screen really showed, the longest gap, the worst frames
   and the touch delay, with no personal data.

**What the watch measured**

| Firmware | Opening and closing apps | Scrolling lists | Longest gap while scrolling |
| --- | --- | --- | --- |
| `0x1002F` | 54.9 fps | 23.5 fps | 237 ms |
| `0x10030` | | 27.2 fps | 73 ms |
| `0x10035` | 54.7 fps | 27.0 fps | 91 ms |
| `0x10038` | 54.7 fps | 27.5 fps | 92 ms |
| `0x1003A` | | 35.6 fps | 365 ms |
| `0x1003B` | | 26.4 fps | 128 ms |
| `0x10041`, first builds | | 35.9 to 40.6 fps | 109 ms |
| `0x10041`, 2 January, 04:42 | | **51.8 fps** | under 100 ms |

These are single reports from one watch in normal use, so small differences between rows mean little. An empty cell was not written down.

Transitions are close to the screen's 60 fps, and lists are now near them. What made the difference in `0x10041`: the Display Engine lays each
row of a moving list over the frame as it sends it, so nothing is copied first. The goal is 55 to 60 fps in lists too. The full story, with what failed, is in
[docs/wp2-display-engine.md](docs/wp2-display-engine.md).

## If something goes wrong

- A frozen system restarts by itself. An app that keeps crashing is turned off.
- After four bad starts in a row the watch opens safe mode, without apps.
- If VeloOS can't start, the maker's own clock shows and Bluetooth stays on, so the phone can send a firmware again.
- The watch checks a whole firmware before it replaces the old one. Charge it to 40% first.

If a firmware is so broken that Bluetooth itself doesn't start, the phone app can't bring the watch back. Read the
warning at the top of this page before you flash.

## Get it

**Read the warning at the top of this page first.** Flashing can break the watch for good.

1. Install **VeloOS Companion** on an Android phone from [the store's site](https://idk-watch-store.vercel.app).
2. Charge the watch to at least 40% and keep it next to the phone.
3. In the app, open **Settings › Rescue** and install a `VeloOS-*.bin` file, or build one as below.

A watch that already runs VeloOS can also update from **My watch** on [the store's site](https://idk-watch-store.vercel.app/#watch),
in Chrome or Edge. The site picks the newest firmware by itself. From `0x10041` on a firmware can be open to everybody there; older ones are given
only to a watch that proves it runs VeloOS.

Firmware files are on the store's site, not in this repository, and the watch's own Store app isn't in this repository. The phone app
installs and removes apps, so a build of your own works without it.

## Build it

```bash
git clone --recurse-submodules https://github.com/idk9012/VeloOS && cd VeloOS
bin/figos doctor                       # checks the tools and says what is missing
python tools/watch-sim.py              # the whole watch in a window, with its apps and a pretend phone
boards/wp2/firmware/build --ota        # the firmware image for the watch
```

In the simulator the mouse is your finger, Up is the crown's press, Down is the other button, and the wheel turns the crown. The firmware needs
Rust, `arm-none-eabi-gcc` and the maker's own firmware image, which is not in this repository. The
[firmware guide](boards/wp2/firmware/README.md) has the details.

To write an app, start with the [tutorial](docs/tutorial.md). An installable app is one C file:

```bash
tools/wasm/build.sh wasm-apps/tally/tally.c
```

## Where things are

| | |
| --- | --- |
| `components/figos/` | The OS: drawing, text, motion, the toolkit, the system's screens and the app API |
| `apps/` | The built-in apps |
| `wasm-apps/` | The installable apps, games and faces |
| `boards/wp2/` | The CMF Watch Pro 2: its board layer and firmware build |
| `tools/host/` | The simulator and its tests |
| `docs/` | The guides: [components](docs/components.md), [patterns](docs/patterns.md), [the phone's messages](docs/r1-extensions.md), [health](docs/wp2-health.md), [recovery](docs/recovery.md), [known issues](docs/known-issues.md) |
| [VeloOS Companion](https://idk-watch-store.vercel.app) | The Android app, to download from the store |
| [VeloOS Store](https://idk-watch-store.vercel.app) | Apps, faces, games and firmware |

figOS also runs on two ESP32-S3 boards, and that code is still here: see [Getting started](docs/getting-started.md).

## Licence and credits

The code is under the [Apache License 2.0](LICENSE), and `boards/wp2/firmware` has parts under the MIT License. The VeloOS name and logo are
not: see [BRAND_LICENSE.md](BRAND_LICENSE.md). Third-party work is listed in [NOTICE](NOTICE), and names in
[TRADEMARKS.md](TRADEMARKS.md).

VeloOS is an independent project. It is not affiliated with or endorsed by Nothing, CMF, Google, WhatsApp or the
figOS project. Wear OS, Material, Gemini, Google Sans and Google Sans Flex are trademarks of Google LLC, and WhatsApp is a trademark of its
owner. They are named only to say what VeloOS resembles or works with.

- [figOS](https://github.com/fmctools/figOS), by its authors, under the Apache License 2.0: the system VeloOS is built on.
- [cmf-watch-sdk](https://github.com/fmctools/cmf-watch-sdk), under the MIT License: the watch's loader, updater and
  addresses.
- Google Sans Flex, by Google, under the SIL Open Font License 1.1 (`components/figos/assets/fonts/OFL.txt`,
  `components/figos/assets/fonts/TRADEMARKS.md`). The OS embeds static instances made from it by `tools/fonts/build-fonts.py`.
- Material Symbols icons, by Google, under the Apache License 2.0, taken from Google's Wear OS Material 3 design kit
  and (the weather set and the first wave's icons) from google/material-design-icons, Material Symbols Rounded
  (`components/figos/include/fig_icons.h`, generated from Material Symbols by the maintainers' icon generator; `components/figos/ui/APACHE-2.0.txt`).
- Jetpack Compose and Android, by The Android Open Source Project, under the Apache License 2.0: the springs, the fling
  decay and the velocity tracker in `components/figos/ui/spring.c` follow their algorithms and constants.
- Monocypher, by Loup Vaillant and contributors, under the 2-clause BSD licence or CC0 1.0
  (`components/figos/third_party/monocypher/`): figOS Link's X25519 and ChaCha20-Poly1305.
- Mona Sans and Monaspace Neon, by GitHub, under the SIL Open Font License 1.1 (`components/figos/assets/`, with
  `MonaSans-OFL.txt` and `MonaspaceNeon-OFL.txt`).
- stb_truetype, by Sean Barrett, public domain or MIT (`components/figos/third_party/stb_truetype.h`).
- WAMR (WebAssembly Micro Runtime) 2.4.5, by the Bytecode Alliance and contributors, under the Apache License 2.0
  with LLVM Exceptions (`components/wamr/`): the runtime for installed apps.
- ESP-IDF, by Espressif, and the Waveshare board support package, under the Apache License 2.0 (fetched by the ESP-IDF
  component manager, not included).
- cJSON, by Dave Gamble and contributors, under the MIT License: the board gets it from the ESP-IDF component manager
  (`espressif/cjson`); the host harness carries a copy (`tools/host/third_party/cJSON`, with its LICENSE).
- 2048 (`apps/tiles`): the game and its rules are Gabriele Cirulli's 2048 (github.com/gabrielecirulli/2048, MIT
  License), written again in C for figOS; no code or artwork is copied.
- Weather data (`apps/weather`): Open-Meteo (open-meteo.com), under CC BY 4.0, credited in the app's About. Open-Meteo's
  free API is for non-commercial use (fewer than 10,000 calls a day): a commercial product built on figOS needs its
  commercial plan or another provider. The app calls it every 30 minutes, with no key.
- Date arithmetic in `apps/weather` (days from a civil date): Howard Hinnant's public-domain algorithm.
