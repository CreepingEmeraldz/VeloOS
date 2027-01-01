# VeloOS handoff: performance and display fixes (next: firmware 0x1002E, app 2.8)

For the coding agent that takes over. Written 2026-12-31. Read this whole file, then `AGENTS.md` (its rules apply), then
`docs/wp2-display-engine.md`.

**Update, 2026-12-31: Steps 1-8 are coded and built (0x1002E, app 2.8). 0x1002F and app 2.9 only add the real rate of transitions to the
Performance report (`m=` lines). A watch's report of 0x1002F: transitions 54.9 fps, scrolling 23.5. 0x10030 (2027-01-01, same app) gets the
scrolling's pictures ready on a still screen and corrects the report's step and stalls; a watch's report of it: scrolling 27.2. 0x10031 (same app) moves a top bar's blind on the
composer (`BLIND`), gives the grid's pictures more memory and narrows the palm filter. 0x10032 (same app) let the composer carry a moving list on between figOS's frames, and sends sliders as whole frames: on the watch it tore and doubled. 0x10033 (same app) takes that out and fixes `perf` asked for while something moves (it waited on the scheduler, where nothing can: boards/wp2/rtos.c `block`); a watch's report of it: lists 23.4 fps, 210 late pictures in 24 motions. 0x10034 (same app) draws a list's pictures faster and earlier and splits a moving frame's drawing in the report: on the watch lists 27.8 fps, p95 43 ms, a glitch now and then. 0x10035 (same app) draws them on the black frame before anything else: on the watch lists 27.0 fps, longest gap 91 ms. 0x10036 (same app) hands the engine a list's pictures together while figOS draws on, and mends the app drawer's crown and "List view", the crown in the face picker and covering by hand; on the watch it works, by the owner's word, no report. 0x10037 (same app) lets the composer move the home's pages (`SIDE`) and the dialogs; not tried on a watch yet. The text below is the plan as it was written.** 0x10036 and 0x10037 never started on the watch (`#if HOST` is true there too: a 1.4 MB simulator static in the image); 0x10038 fixes it, and `pack.py` refuses an image over 1.5 MB. 0x10038 runs on the watch (lists 21 ms of work a frame). 0x10039 (app 2.10) keeps the top bar between a list's frames, adds the app drawer's long-press menu and groups, mends the black list after the grid, and has VG-Lite as an option that is off at first (docs/wp2-display-engine.md, "The GPU"); its image lacked the GPU code (the OS's weak default won the link). 0x1003A (same app) links the board's objects whole, aligns the frames and puts a stale job away; on the watch the GPU drew shapes only (lists 35.6 fps, texts vanished in the Store and Diagnostics). 0x1003B (same app) draws long texts a line at a time and tall rows in pieces, gives a moving list's texts memory first, hands the GPU a list's pictures as one job in the background and logs why its check refuses them; on the watch lists fell to 26.4 fps (pictures had no room, lowest free RAM 23 KB). 0x1003C (app 2.11, its Kotlin not compiled yet: no Java on this PC) halves the glyph cache, makes the grid's pictures fit, times the GPU against the Display Engine, scrolls text pages as pictures (ui/textview.c), opens the app drawer as One UI does, swipes cards away, shows messages' pictures and keeps WhatsApp's chats; not tried on a watch yet.

**Nothing in "The work" below has been coded yet.** The causes were read out of the code; the ones marked *hypothesis* are not
proven. Everything older is finished and delivered: firmware 0x1002D and app 2.7.

## 1. The project

- figOS (a small OS in C) customised for the **CMF Watch Pro 2**. Firmware and Android app are both named **VeloOS**
  ("Based on figOS"). Repository `F:\CMFfigos\figOS`, branch `custom-wearos-wp2`, Windows 11.
- The owner tests on their own watch and sends back photos and feedback. They write Egyptian Arabic: answer in short Egyptian
  Arabic with English technical terms. Code, comments and docs stay in English.

| Part | Where |
| --- | --- |
| The OS (frame loop, buttons, navigation, renderer) | `components/figos/sys/os.c`, `sys/nav.c`, `sys/recents_ui.c`, `core/gfx.c`, `ui/list.c` |
| The watch's board layer | `boards/wp2/board.c`, `boards/wp2/wp2.h` |
| Display on the watch (Rust) | `boards/wp2/firmware/shell/src/surface.rs`, `shell/src/de.rs`, `stub/src/fx.rs`, shared `motion.rs` |
| Android app | `companion/android/app/src/main/java/com/idk/companion/` |
| Store website | `store/` (live on Vercel) |
| Simulator | `tools/host/` |

## 2. Rules that must not be broken

1. **163 files are changed or new and not committed.** That is weeks of finished work. Never run `git reset`, `git checkout -- …`,
   `git stash`, `git clean`, or anything that overwrites them. Commit or push only when the owner asks; never to `main`.
2. **`boards/wp2/firmware/proof.key` is secret.** Never print, commit, copy or publish it. Don't read `store/.env.local`. No API
   keys in files or logs.
3. Don't flash or install anything on the watch or the phone. Build the files; the owner installs them.
4. Don't deploy the store and don't publish the firmware image. The store deploy is on hold until the owner says the display is
   right, and needs their OK.
5. Heart rate, health records, location and notification contents are personal: never in logs or in the performance report.
6. Never trigger a real SOS or phone call.
7. No code copied from `cmf-watch-utils` or Gadgetbridge (AGPL). Addresses and facts are fine.
8. `STOCK_MIN_FREE` (1024 KB) stays. Static RAM budget on the watch is 17.5 KB, 15.0 used: buffers go in PSRAM.
9. Say so when `components/figos` changes: it is the OS every app shares.
10. Leave out of any commit: `wasm-apps/_template/app.wasm`, `wasm-apps/ai/app.wasm`.
11. Be honest in reports. The simulator can't show the watch's real speed; only the watch confirms speed and look.

## 3. What the owner asked for (the open request)

1. Everything at 55–60 fps; when it can't, a **steady 30**, not a mix.
2. Scrolling still sticks.
3. A press of the crown (knob) acts late.
4. Opening an app shows a **square** instead of a circle, and glitches.
5. The brightness control draws over itself.
6. A **Performance Diagnose** option in the app, and a **file they can send** that describes the watch's parts and measurements.

### What the watch said on 0x1002D (their Diagnostics photos)

Frame 21 ms (p95 64), draw 19 (max 129), send 7, 117 frames. CPU 187 MHz. Moves 29.2 and 26.5 fps, longest gap 401/402 ms.
Row pictures 734 used, 28 missed. Stock memory 1563 KB free, lowest 1075. figOS heap 427/607 KB. Frames lost 0, refused 0.
(0x1002B was frame 51, draw 41, send 39.)

## 4. The work, in order

### Step 1. Brightness draws over itself

Files: `surface.rs`, `motion.rs`, `fx.rs`, `board.c`.

What is known:
- Every brightness step makes the stock post the view again by itself. `fx.rs post()` gives such a post figOS's last frame through
  the **one** descriptor `Motion::still`.
- figOS has two frame buffers, A and B. `board.c post_frame()` returns, and lets figOS draw into the other buffer, when the
  surface's count `in_flight` (surface +0x38) is back at 0.
- Read in the stock's composer (0x10101264): a layer whose byte +0x1B (`resident`) is 0 gets a reference on its graphic_buffer
  until the frame is out (word +0x1C of the buffer; 1 is ours). The pixels' address is copied when the layer is queued. The
  cleanup callback is kept separately, so both work together.

*Hypothesis:* posts made by the stock count `in_flight` down without having counted it up, so it reaches 0 (or −1) too early, and
figOS draws into a buffer the composer still reads. Films in the simulator are not proof either way: it has no composer.

Fix:
1. `Motion.still: [[AtomicU32; 8]; 2]`, one descriptor per frame buffer, plus `shows: AtomicU32` (which one).
   `post_rgb` finds the descriptor of this `px` (or describes a free one), then stores `shows`.
2. In `fx.rs post()` use `still[shows]` and set `l.resident = 0` on that layer, so the composer holds a reference.
3. `busy()` stays true while the *other* descriptor's word 7 is > 1. Give up after about 300 ms, and always when paused, so
   figOS can't hang. A frame kept by a lost reference must not stop the watch.
4. `board_brightness()` in `board.c`: remember the last value and skip an equal one. Forget it on wake, on resume and when
   automatic brightness changes, because the stock then sets its own value.
5. `Motion` is shared by the shell (in PSRAM) and the stub (in NOR). They are built together, so its layout may change, but
   check that both use the same `motion.rs`.

The volume control uses the same pill slider: check it too.

### Step 2. Opening an app: a circle again, and faster

Files: `motion.rs` (`look`, `band`, tests), `fx.rs` (`compose`, `scale_top`), `tools/host/src/board_host.c` (`board_move`, the
simulator's copy of the same maths), `nav.c` only if needed.

Cause: the composer cuts a frame into at most 7 horizontal bands, and `band()` cuts the moving picture's disc to a rectangle in
each. The picture's corners are black. Over an under picture that is only dimmed, or still lit (HOME), those steps show as a square.
Reading two whole pictures a frame also costs about twice the memory traffic: 26–29 fps instead of 60.

Design: **fade through black, one picture at a time.**
- For most of the way only the top picture is shown, scaled and moved, on black. Black corners on black are a perfect circle.
- For the last part (`out` above about 0.75–0.8) only the under picture is shown, coming up from black.
- The switch happens in the dark: the top one fades by its alpha over black just before it. GROW (an app and its icon) doesn't
  fade: it grows from the icon's circle. For RIGHT (a finger's back) fade from about `out` 0.5, gone at 0.75.
- UP (the quick settings sheet) stays as it is.
- At `out` 0 only the top at rest; at `out` 1 only the under at rest, not dimmed.

Engine limits: one scaled and one blended layer a command, at most 3 layers, downscale at most 15×. A layer list whose only layer
has no pixels may be refused. The form known to work is the under layer with its pixels set to null and colour `0xFF000000`
(what `hides` does today), with the top one over it. Do that for every band, and handle a band with nothing of the top in it.

Also:
- `m.last` isn't reset between two motions, so a pause under 500 ms counts as a gap and spoils the fps number ("gap 401 ms").
  Reset it when a motion starts.
- Consider drawing a transition's destination without dither; it is drawn whole again on landing anyway.
- Update the tests `looks_begin_and_end_at_rest` and `bands_meet`, and add one: never both pictures in one look (except UP).

### Step 3. The crown's press acts at once

File: `components/figos/sys/os.c`, `buttons()` (about line 500) and `TOP_DOUBLE`, `TOP_SETTLE` (about line 338).

Cause: a press waits the whole 0.30 s in case a second one comes. On this watch the stock also tells the press only as the crown
comes **up**, so it is all delay.

Fix: run `top_press()` on the release straight away. If a second press comes within about 0.34 s (`board_top_twice()`, or the
existing window), call `fig__recent_open()` from wherever the first press went; finish the running transition first, so the recents don't start
from a half-way screen. Holds (`TOP_HOLD`), an app's `.on_top_press`, a locked screen and the charging cover must behave as now.

The first press now leaves the app before the recents open. `recents_ui.c fig__recent_note` takes the app's picture as it is left:
check that the picture and the order of the list are right.

Update the wording in `AGENTS.md` ("Buttons and gestures"), `design/os/power.md`, `design/round-shell/nav-model.md`,
`components/figos/include/figos.h`, `tools/host/README.md`, and the scenarios with `button top double`: `p2-buttons`,
`p13-recents`, `p13-optional-app`.

### Step 4. Scrolling, 60 fps with a steady 30

Files: `os.c` (frame pacing, about 1545; `fig__frame_period`), `ui/list.c` (pictures ahead, about 156–200), `gfx.c`, `board.c`
(`settle_at`, `SETTLE_MS`).

Suspects, in order of likelihood; the recorder of step 5 will say which:
1. When a list stops, the whole screen is drawn again with dither (up to 129 ms). A finger that starts again then waits for it.
   Skip or put off that redraw while a finger is down or within about 250 ms of a touch.
2. Row pictures made ahead while the finger starts to move. Make them only when the round has time left.
3. Row pictures missed for memory (28 of 734).
4. Uneven pacing: 60, 30 and 20 mixed. Hold 60 while frames fit in 16.7 ms; after a few late ones hold 30, and go back up only
   after a longer run of quick ones, so it doesn't flap.

If time is short, build step 5 first and let the owner's report decide.

### Step 5. The recorder in the firmware

A new OS-internal file, e.g. `components/figos/sys/perf.c` + `perf.h`. Add it to `components/figos/CMakeLists.txt`,
`tools/host/Makefile` and `boards/wp2/Makefile` (search for `sys/usage.c` to see where). Its buffer in PSRAM.

Record, separately for *rest*, *list* and *transition*:
- frames, work time (average, p95, max), time between frames as a histogram: ≤17, ≤33, ≤50, ≤67, >67 ms;
- where the time went: step, probe, draw, pictures, dither, waiting for the display, send;
- the 16 worst frames: how long ago, screen name, kind, ms by phase;
- from a button press, and from a touch, to the first new frame;
- stalls of the loop, lowest memory.

Console command `perf` (registered with `fig_console_add`): `perf start`, `perf stop`, `perf reset`, `perf N` (line N).
**One line per answer, at most 128 bytes** (the Bluetooth message size): `@OK perf N/M …`. `board_diag()` in `board.c` (about 1128)
already has most of the present numbers. The command runs on the console's task: set a flag and let the frame loop act.

Also `perf parts`, the watch's components: SoC ATS3089C ("Leopard", Cortex-M33 at 187 MHz), Display Engine state and formats, the
VG-Lite GPU (present, not used), panel 466 × 466 and its refresh period, memory, storage, battery, sensors found (`fig_has`), firmware version,
installed apps. No personal data. Cost when not recording: about nothing.

### Step 6. The app: Settings › Performance, version 2.8

- `service/BleWatchService.kt`: `console(command, vararg starts, waitMs)` (line 535) already sends a console command and returns the
  first line of the answer. Loop over `perf 0…M`.
- A parser of its own (`protocol/PerfReport.kt`) with a unit test beside `PhoneNotesTest.kt`.
- `ui/SettingsPage.kt`: a panel in the style of `RescuePanel` (about line 199): Start and Stop, live fps, what is slow in plain words,
  and **Share report**.
- The report: one text or JSON file with the app's version, the firmware's version, `perf`, `perf parts` and the diagnostics text. Share it through
  Android's share sheet (the manifest has no `FileProvider` yet: add one, with only that folder) or save it.
- An older firmware answers `@ERR`: say "update the watch first", don't show an empty page.
- `app/build.gradle.kts`: `versionCode = 10`, `versionName = "2.8"`.

### Step 7. Check everything, step 8. Build

See below. Then update `docs/wp2-display-engine.md`, `docs/r1-extensions.md` (the `perf` command), `AGENTS.md` (if behaviour
changed) and `docs/report-ar.md`.

## 5. Commands (Git Bash, from the repository root)

```bash
bash handoff/tools/sim-build.sh watch generic          # the simulators; seconds when little changed
bash handoff/tools/sim-run.sh wp2 handoff/tools/watch.list                       # the watch, plain
FLAGS=--moves T=-moves bash handoff/tools/sim-run.sh wp2 handoff/tools/watch.list handoff/tools/scn/*.scn
FLAGS=--whole T=-whole bash handoff/tools/sim-run.sh wp2de handoff/tools/scn/tr.scn handoff/tools/scn/brightness.scn
bash handoff/tools/sim-run.sh os-test handoff/tools/generic.list                 # the generic 466 px board
cd tools/host && build/os-test/figos-host.exe sys-test                           # also textview-test, link-test
python tools/watch-sim.py                              # the whole watch in a window
```

- Pictures: `handoff/out/<build><T>/<scenario>/contact.png` and `*.film.png`. **Look at them**, don't only read the exit code. Judge colours and
  transitions with `--moves` or `--whole` only.
- `scn/tr.scn` films every transition; `scn/brightness.scn` the brightness slider; `lr*.scn` lists; `rec*.scn` recents.

`motion.rs` tests:

```bash
export PATH=/c/msys64/clang64/bin:$PATH; mkdir -p handoff/out
rustc --edition 2021 --test boards/wp2/firmware/motion.rs -o handoff/out/motion.exe && handoff/out/motion.exe
```

Firmware (offline, about a minute; it must be MSYS2's bash, Git Bash's fails):

```bash
MSYSTEM=CLANG64 /c/msys64/usr/bin/bash handoff/tools/fw.sh 0x1002E
```

It puts the image in `boards/wp2/firmware/target/0x1002E/send/VeloOS-0x1002E.bin`: **that is the file to send**, not `S.pkg`.
One version higher each time. (`fw.sh` is the script that built 0x1002D, with the version and folders made general; that new form
has not built an image yet. The two simulator scripts and `dis.sh` were run once in this form and work.)

APK: with an Android SDK, `gradle testDebugUnitTest assembleDebug` in `companion/android` (Gradle 8.7), on **this** PC, so
`~/.android/debug.keystore` signs it and it installs over 2.7. This PC had no SDK, so 2.7 was made by the scripts in
`handoff/tools/apk/` (`align.py`, then `apk.py OUT.apk`), which need the 1.7 GB of tools and libraries in
`C:\Users\idk\AppData\Local\Temp\claude\s\148111196998\scratchpad\kt` (run them there; a clean-up of Temp deletes it).

`handoff/tools/dis.sh 0xSTART 0xEND` disassembles the stock firmware (JX402 1.0.0.73) to read an address.

## 6. Results to compare with (0x1002D's code)

Some tests failed before this work too. Only *new* failures are yours.

| Run | Known result |
| --- | --- |
| `wp2`, `watch.list`, plain | 73 pass, 4 fail: `level-edge-sweep`, `level-tour`, `p12-2048`, `p12-face` |
| `wp2 --moves`, `watch.list` + own scenarios | 85 pass, 3 fail: `level-tour`, `p12-2048`, `p12-face` |
| `wp2de --whole` | all of 18 pass but `calendar-tour` (it expects another date and state) |
| `os-test`, `generic.list` | 64 pass, 5 fail: `p10-time`, `p13-optional-app`, `p13-wrist`, `p13-tiles`, `p15-welcome` |
| Unit tests | textview 98/0, sys 1638/0, link 57/0 |
| `make test` in `tools/host` | fails about 589 checks on the committed code already; don't chase these |

## 7. Done when

- [ ] The films in `--moves` show a circle at every frame of opening, closing, home and back; no square, no step in brightness.
- [ ] One press of the crown acts on the first frame after it; two open the recents; a hold still works.
- [ ] No new failure against section 6; `motion.rs` tests pass; static RAM within budget.
- [ ] `perf` answers line by line; the app shows it and shares a file with nothing personal in it.
- [ ] 0x1002E and APK 2.8 are built and handed over, with what is and isn't verified said plainly.

Then the owner installs (app: Settings › Rescue › "Something is wrong with the watch" › Firmware from a file; battery 40 % or
more), records a report while scrolling, opening apps and changing brightness, and sends the file back. That report decides
the next round.
