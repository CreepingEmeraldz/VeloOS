# CMF Watch Pro 2: the Display Engine, what it gives figOS's renderer, and where the watch's time and memory go

Findings of 2026-12-23 and 24, from the work to make figOS faster on this watch (`boards/wp2`). Firmware JX402 `1.0.0.73`,
`app.bin` (base `0x10000000`). The measurements with dates are in design/os/performance.md ("The watch's small frames
at 60" and the two sections after it); this file is the whole picture: the hardware, how to call it, what was measured,
what is in figOS now, how to measure on a watch, and what is still open.

Confidence: **watch** = run on a watch, **code** = read in the firmware or the vendor's source, **guess** = not checked.

## In short

| Question | Answer | Confidence |
|---|---|---|
| Is there graphics hardware? | Yes: a 2D blitter, the Display Engine (`de_acts`), and a VeriSilicon VG-Lite GPU | code |
| Can figOS's thread use the engine on its own RGB888 frame? | Yes: fill and blend work in place, bytes R, G, B as figOS's | watch |
| Opaque fills through it | No gain: 3.70 ms a whole screen against 3.30 for figOS's loop and 3.05 for `memset` | watch |
| Blends through it | 3.5 to 7.6 times the loops' speed on large areas, level under about 24 × 24 px | watch |
| Does that make scrolls several times faster? | No: text at its own size, what the engine can take, is 6 to 8 % of a scroll's CPU time | host |
| Where a scroll's time goes | A third in the dither's pass over the frame; the rest is the whole glass drawn again each frame, no part over a fifth | host |
| What would make a scroll several times faster | Not drawing again what only moved. The lists' look prevents it today: a decision, below | code |
| In figOS now | Cached text layers of an even width, 3,000 px or more, go through it, on at boot behind a guard | code, host |
| The engine in real frames (while the composer sends one) | Not measured | — |

## The hardware

- SoC Actions ATS3089C ("Leopard"), Cortex-M33. The console's `diag` reported the CPU at 187 MHz during the
  measurements (watch).
- Display Engine `de_acts`: fill, blit, blend of an A8 mask with a colour, compose of up to three layers, scaling and
  rotation, a colour table. The stock's composer and its LVGL both use it, each with its own instance (code).
- VG-Lite GPU, registers at `0x40070000`. An option since 0x10039, off at first and not run on a watch yet ("The GPU", at the end); not in the original figOS (upstream/main 2fc73cf, read 2027-01-01); the stock's own LVGL draws with it (its strings name `lv_draw_vglite`), so
  figOS would share it and its state with the stock's display threads. The vendor's `libvg_lite.a` is hard-float and a different version
  from the stock's build of it (code).
  Read in the stock's image (1.0.0.73, 2027-01-01; nothing run): it holds a whole copy of the library, so figOS could call that one by
  address and needs none of the vendor's. `vg_lite_finish` 0x101915AC, draw a path 0x10192CF8, make a path 0x10192BF8 (names from how the stock's
  `lv_draw_vglite_rect` uses them). It has one global state and two command buffers, and `finish` takes no lock: a call from
  figOS's thread while the stock's UI thread draws would mix the two. Somebody's test on this watch, as told to the owner: 0.3 ms by the
  GPU, 1.3 by the CPU; what was drawn isn't known, nor the Display Engine's time for it.
- Hardware JPEG. Not tried.
- The vendor's SDK is public: `github.com/lvgl/lv_port_actions_technology`, commit
  `26f51e584940d5b141cd1d09d2629d69b595f579` (the one `cmf-watch-utils/emulator/build.py` pins). Under
  `action_technology_sdk/`: `bootloader/drivers/display/engine/private/de_leopard.c` (the driver),
  `bootloader/include/drivers/display/display_engine.h`, `bootloader/framework/dma2d/dma2d_hal.c`,
  `bootloader/framework/display/composer/display_composer.c`. The functions below were checked against the watch's
  binary by disassembly.
- The emulator (`cmf-watch-utils/emulator/hw/ats3089c.c`) models only what the stock UI uses of the engine and the GPU,
  and its display takes a frame at once: engine drawing and composer timing need a watch.

## The engine as the stock exposes it

A Zephyr `struct device` at `0x101DF060`: `{ name, config, api (+8), state, data (+16) }`. Its API table is at
`0x101F6D9C`, one word a function:

| Word | Function | Address |
|---|---|---|
| 0 | control | |
| 1 | open `(dev, flags) → instance` | `0x1010B3A9` |
| 2 | close `(dev, instance)` | `0x101BFDCD` |
| 3 | get_capabilities | `0x1010B205` |
| 4 | register_callback | |
| 5 | fill | `0x2FFB3691` (RAM) |
| 6 | blit | |
| 7 | blend | `0x2FFB35F1` (RAM) |
| 8 | transform | |
| 9 | compose | |
| 10 | set_clut | |
| 11 | poll `(dev, instance, timeout_ms)` | `0x101BFDBB` |

The RAM functions are copied from flash: flash address = RAM address − `0x1FD5EF82` (fill at `0x1025470E`).

- **Capabilities** (watch): output formats `0xA9` = RGB_888, ARGB_8888, BGR_565, XRGB_8888; input formats `0x003FFFE9`;
  at most 512 × 512, pitch 4095.
- **Formats**: `PIXEL_FORMAT_RGB_888 = BIT(0)`, `A8 = BIT(16)`. A colour is ARGB in one word (blue the low byte). On an
  RGB_888 target `0xFF112233` is stored as bytes `11 22 33`, which is figOS's frame's order (watch).
- **A buffer** (`display_buffer_t`): `buf_size` +0, `pixel_format` +4, `pitch` +8, `width` +12, `height` (u16) +16,
  `px_ofs` (u8) +20, `addr` +24.
- **Its state** (the device's data): open count +0, `display_sync_en` +9, `op_mode` +10, a mutex +0x4C.
- **fill** `(dev, instance, dest, colour)`.
- **blend** `(dev, instance, dest, fg, fg_color, bg, bg_color)`. Background and target may be the same buffer (in place).
  `fg` NULL: a plane of `fg_color`, its alpha the colour's. `fg` an A8 buffer: each pixel is `fg_color`'s colour, its
  alpha the mask's times `fg_color`'s. A layer whose frame isn't its buffer's size is scaled.
- **Alignment** (the vendor's driver): a 16-bit buffer needs an even address and pitch, a 32-bit one multiples of 4;
  8-bit and 24-bit ones have no rule. A pitch that isn't the width runs in "stride" mode. On the watch only masks whose
  pitch is their width were run.
- **PSRAM and the CPU's cache**: the engine reads and writes PSRAM past the CPU's cache. Before a call, flush and
  invalidate the rows it touches, the mask's too (`wp2_core::load::sync_psram`); nothing else may read them until
  `poll` returns. A whole frame's sync took under 1 ms (watch).
- The stock's wake lock that keeps the panel on: `0x101B59A9(0x105)`.

figOS's calls are in `boards/wp2/firmware/shell/src/de.rs`: `wp2_de_fill` (the probe), `wp2_de_rect`, `wp2_de_blend`.
Each opens an instance, syncs the cache, calls, polls up to 500 ms and closes. A poll that times out turns the engine
off for the rest of the boot.

## Measured on the watch

Each pass waited for (`poll`), the screen still, so the composer sent no frame meanwhile. No call was refused.

**Fills** (`detest`), ms a rectangle: the engine 0.04 / 0.21 / 0.77 / 1.50 / 3.50 for 32 × 32 / 200 × 60 / 466 × 100 /
300 × 300 / 466 × 466, about 16 ns a pixel and under 0.04 ms a call. Every pixel right, nothing outside the rectangle.
Against a loop of byte stores that is 3.5 to 4 times faster, but figOS doesn't store bytes: for the whole screen the
engine's call took 3.70 ms, figOS's `fill_rgb` 3.30 and `memset` 3.05. All three are bound by PSRAM. Fills stay the
loop's.

**Blends** (`deblend`), in place over grey, colour FF8000, ms a pass, engine / figOS's loop (`blend_run` for the colour,
`gfx_cov_row`'s loop for the masks). "alpha": the colour at 128, no mask. "text": an A8 mask 60 % empty, the rest mostly
full. "edges": an A8 mask that is a ramp.

| Size | alpha | text | edges |
|---|---|---|---|
| 466 × 466 | 7.00 / 53.40 | 7.80 / 33.90 | 8.00 / 60.60 |
| 466 × 200 | 3.05 / 22.60 | 3.55 / 14.55 | 3.55 / 26.15 |
| 414 × 104 | 1.62 / 10.70 | 1.84 / 6.68 | 1.80 / 12.08 |
| 200 × 40 | 0.16 / 2.12 | 0.66 / 1.18 | 0.56 / 2.12 |
| 300 × 16 | 0.30 / 1.24 | 0.32 / 0.56 | 0.34 / 1.28 |
| 64 × 32 | 0.14 / 0.60 | 0.22 / 0.30 | 0.18 / 0.56 |

The engine: 32 to 37 ns a pixel whatever the mask, 0.1 to 0.2 ms a call. The loops: 246 ns a pixel for a colour at an
alpha, 280 for a ramp, 156 for the text-like mask. The engine's pixels differ from the loops' by at most 2 levels of
255. Under about 24 × 24 and 120 × 8 the two are level.

Two things keep this from being a frame's speed-up as it stands:

- `blend_run` doesn't blend over black, it stores (four black pixels at a time), and most of the UI is on black. The
  246 ns is over grey.
- The renderer blends by spans (a shape's rows, a glyph's rows), the engine by rectangles.

## In figOS now

- **Text layers through the engine** (`gfx_cov_rect` → `gfx_hw_cov`, core/gfx.c; `de_cov`, boards/wp2/board.c): a cached
  text layer drawn at its own size, uncut across, 3,000 px or more (`GFX_HW_COV_MIN`), is one blend. Anything else, and
  any call the engine refuses, is the rows' loop as before. Scaled or turned text and single glyphs don't go through it.
- **Only even widths, the mask's address a multiple of 4** (`de_cov`): what `deblend` ran. 68 of 103 layers that size
  in a scroll of Calendar's agenda have an odd width (337, 223, 271, 243, 275 px) (host), so most text is still the
  loop's until `deblend` runs odd widths on a watch.
- **Not the engine's: the top bar's label blinking with letters missing** (a person's report on the watch, 2026-12-23;
  the simulator's label is the same in every frame). Curved text rasterises each glyph with stb_truetype on text.c's
  88 KB scratch, and nothing reset the scratch for it: once full, every outline and edge list came from the heap, which
  the watch shares with the installed apps, and a glyph that got no memory was kept blank (code). Now the scratch is
  emptied before each glyph, and a glyph without a picture is tried again after the other glyphs go, and not kept
  (`ui/curved_text.c`; `sys-test`). Not confirmed on a watch.
- **Transitions placed by the composer** (upstream's 2fc73cf, ported here 2026-12-31; `boards/wp2/firmware/shell/src/motion.rs`,
  `surface.rs`, `de.rs`, the stub's hooks, `sys/nav.c`): figOS draws the screen a transition goes to once, at rest, and hands the
  composer both screens as layers with the motion; the stub's hook sets each layer's place, size and alpha at every refresh of the
  panel (18 ms), so the CPU draws nothing on the way. It replaces the earlier `gfx_hw_pic`, which blended one picture a frame.
  From 0x1002C on the top screen is also scaled there (`boards/wp2/firmware/motion.rs`, `look`): an app grows out of its icon, a page
  and the launcher come in a little smaller. The composer cuts a frame into up to 7 bands and the engine scales one layer in
  each, so the screen's disc is cut in steps: what lies under it goes dark in the motion's first fifth, before the steps show.
- **Lists and grids as sprites** (`gfx_sprite`, core/gfx.c; `board_picture`, board.c; `wp2_de_copy`): a row, a launcher icon or a
  recent app's picture is drawn once when a motion begins and then copied to its place each frame by the engine. Only while
  something moves (`fig__list_moves`), for boxes wholly inside the glass across, opaque; else the CPU's loop. The pictures are
  RGB565, the nearest 5 bits a colour. A faded one is blended over `fig__picture_back`'s colour, not black: that adds half a level
  before the panel drops the low bits (without it a navy row at 95 % was green while it moved, and navy again at rest).
  From 0x1002D on they are drawn ahead (`gfx_sprite_ahead`): under a resting finger the rows in sight, two steps a round, and in a
  motion the row about to come in, half a row a frame. In the simulator a Settings scroll that drew 5 rows in its first frame, and
  one whole row every second frame after, drew none inside a moving frame but those half rows.
  A watch's report of 0x1002F said it wasn't enough: transitions 54.9 fps, but scrolling 23.5 with a gap of 237 ms, and 110 to 156 ms
  of pictures in the first frames of a scroll of the grid or Settings. They were thrown away 1.2 s after a scroll and at a finger's
  lift, and a drag gave no time to make them again. From 0x10030 on a still screen gets them ready itself (`gfx_sprites_rest`,
  0.12 s after it last changed, `fig__rest_ms` keeps the loop awake for it) and keeps them till the screen goes. What a picture shows
  is hashed, and looked at again when a finger comes down, a motion starts without one, or the screen drew something
  (`gfx_sprites_recheck`): one that would look otherwise is drawn again. (0x1002F could show an old one: Battery 63 % on a moving row
  at 17 %, handoff/tools/scn/stale.scn.) At rest 320 KB stay free of them (128 from 0x10031 on), and an allocation that finds no memory gets theirs
  (`gfx_sprites_give`, boards/wp2/rtos.c). In a motion paced at 30 the step ahead may start up to 18 ms into the frame, not 8.5.
  Simulator: no picture drawn in a moving frame, grid and Settings (handoff/tools/scn/scroll.scn).
  A watch's report of 0x10030: scrolling 27.2 fps, the longest gap 73 ms (was 237), but the grid still drew 111 to 133 ms of
  icons in a scroll's first frame. The lowest free memory was 147 KB, so 320 KB kept free of the pictures is the likely reason:
  there was no room for them at rest. From 0x10031 on 128 KB stay free, the recent apps count the pictures' memory as free, and
  a frame of the grid draws two icons' pictures at most, the others the quick way till their turn. Not measured on a watch.
  A watch's report of 0x10033: lists 23.4 fps on the screen, 210 pictures drawn late in 24 motions at about 22 ms each, and the
  eight slowest frames (115 to 157 ms) all a motion's with 96 to 127 ms of them. The step ahead waited for a frame with time to
  spare, which the watch's frames (23 ms of other drawing) never had. In 0x10034 the loops that save the frame and read a
  picture go four pixels at a time (`gfx__px_save`, `gfx__px_swap`: the same pixels, 2.7 times as fast on a PC), a late picture is
  drawn before the rest of the frame, where there is nothing to save (`gfx_sprite_ready`), each moving frame may draw one
  step ahead whatever the time is, and a still screen's round draws up to six steps in place of two. Of the 23 ms, clearing and
  the engine's copies are 7; what the rest is isn't known, so `perf` has five more lines (`looks`, `screen(whole)`, `bars`,
  `over`, `end`: gfx.h `GFX_PART_*`; `screen(whole)` includes the pictures, `looks` and `bars`). Not measured on a watch.
  A watch's report of 0x10034: lists 27.8 fps (23.4 before), p95 43 ms (89), the worst list frame 96 ms (157), and the owner saw it
  steadier. Left: 218 late pictures in 26 motions at about 13 ms (63 ms in the worst first frame), 42 rows with no room for
  theirs while 319 KB was free, and now and then a glitch in a moving picture. In 0x10035 all of a moving frame's pictures, the
  late ones and the share drawn ahead (`SPR_STEP_PX`), are drawn before anything else of it, on a black frame: nothing is put by, and
  only what the row drew is read back (`gfx__px_lift`). Drawn after the rows, the middle of a frame came back at 5 bits a colour;
  that is the likely glitch, not a proven one. A row in sight now takes the place of one only drawn ahead (`shown`), and a still screen
  starts after 0.03 s in place of 0.12. Where a moving frame's 24 ms goes, by that report: the engine's copies 5.9, pictures 7.4,
  clearing 3.4, the indicator and bottom button 1.7, the rest of the screen 3.7, the hand-over 0.6. 60 fps needs under 10.
  A watch's report of 0x10035: lists 27.0 fps, the longest gap 91 ms, 118 late pictures in 19 motions, none without memory (66 KB of
  PSRAM free at the least), transitions 54.7 fps. In 0x10036 (it and 0x10037 never started on a watch: a simulator-only static made the image 2.6 MiB, fixed in 0x10038; not measured on a watch; the simulator can't show its speed):
  - the engine's copies are noted and handed over together (`board_pictures_begin`, `_done`, `_room`; `wp2_de_put`), and the
    pictures drawn ahead are drawn in a strip of their own (`strip`, about 73 KB) while it works;
  - there is one command queue, and a frame for the panel stands behind what is in it. So while one may still be on its way
    (`live_settled`) pictures go one at a time, and more only once the panel has the last frame. The engine's count of open
    commands is the one its own poll reads (0x3801F29C + 0x34 an instance, +8; stock 1.0.0.73);
  - only what no picture will cover is blackened (`clear_round_pics`), and a still screen whose look changed (Music's covers)
    makes its pictures again before the next scroll (`gfx_sprites_recheck`);
  - `perf` has a line `wait`: the time figOS waited for the engine.
  The simulator puts pictures down late too (tools/host/src/board_host.c), so drawing on them too soon shows in the tests.
  A watch's report of 0x10038, the first with the changes of 0x10036 and 0x10037 running: lists 27.5 fps (longest gap 92 ms), 20.4 ms of
  drawing a frame against 24.6 in 0x10035's report (another use of the watch, so roughly), transitions 54.7 fps, 2 stalls over 100 ms.
  The engine's copies cost 2.5 ms of waiting in place of 6.6, but 8.8 ms of `screen(whole)` are in none of its parts (2.6 before). Not
  known why: `board_pictures_begin`'s cache sync of all the pictures' rows is timed by nothing, and the CPU shares the PSRAM with
  the engine now. A list goes past 30 fps only when its frame is done in 15.5 ms with the CPU's share under 10 (`fig__frame_period`).
- **Carrying a moving list on between figOS's frames: tried in 0x10032, taken out in 0x10033.** The stub showed the last picture again
  at each refresh with its rows moved on by their speed, as a second layer over the same picture. The simulator only checked the
  speeds. On the watch (owner's word, no report) it tore, stuttered and showed a doubled picture. The doubled part is
  the lower layer, seen for as many rows as the upper one moved. The tearing's cause is not proven; the likely one: twice the posts and two layers to
  read while figOS and its engine calls use the same PSRAM. A transition has 55 fps because figOS draws nothing meanwhile: a list would need
  that too (rows drawn once into a tall picture that the composer moves, one layer at any row), not a faster hook.
- **Sliders** (0x10032): a moving pill slider goes out as a list's whole frames, not as regions; a list's row that says where its
  screen's moving part goes (`fig_list_t.live`: Display's brightness, a health page's loading indicator) is never a picture, or
  the part was missing while the list moved. `busy()` in surface.rs waits for either pair of descriptions of a picture.
- **A top bar's blind** (0x10031; `BLIND` in motion.rs, `fig__menu_move` in ui/menu.c): each frame drew the dimmed screen, the
  blind's shape and all of its rows by the CPU. It is a transition now, the open blind and the bare screen as two still pictures
  moved by the composer, by a tap, a finger or a swipe back. Its look changed for it: it comes down as a sheet, as quick settings,
  not out of its capsule. A board without `board_moves` keeps the old one, and so does one with a dialog or a card over it. Its
  rows scroll as pictures too, on its colour in place of black (`gfx_sprites_on`). Simulator: handoff/tools/scn/blind.scn. Not
  measured on a watch.
- **The home's pages and the dialogs** (0x10037; `SIDE` in motion.rs, `fig__home_move` in sys/home.c, `fig__dialog_move` in
  ui/dialog.c): the face, its tiles and the notifications were drawn whole at each frame of a swipe, and so was a dialog with the
  screen behind it. Now the page that comes is drawn once and the composer puts the two side by side, no pixel of both; a
  dialog comes and goes as HOME does, over the screen or over the alert it answers. Changed looks: the page indicator comes in
  with its page, and a dialog grows from 0.7 in place of shrinking from 1.25. The crown over several pages moves them one
  pair after another, with a page's drawing between two. With a card, the charging screen or a blind on its way over them they are
  drawn as before, and so is an answer that pushes a page. Still drawn frame by frame: lists and the grid, the recent apps, the
  face picker, a notification card, a blind's submenus. Simulator: handoff/tools/scn/pages.scn. Not measured on a watch.
- **The stock's own buffers never show** (0x1002D; `Motion::still`, `surface`): the stub puts figOS's last frame in place of the
  view's surface in every post, whoever asked for it. Before, a frame was put into the stock's surface and its old buffer given
  back after, so any later post (the charger, the brightness, the volume) showed an older or an empty picture: frames that came
  twice, a charging screen that went away (code; not confirmed on a watch).
- **An installed app's drawing is run once a frame** (`draw_call`, sys/wasm_apps.c): the loop asks for it to find what changed and
  again for each part it sends, and the interpreter ran the app each time. Now the calls are written down and read back. Orbit's
  5 s: 325 runs of `draw` before, 151 after, one a frame; 121 pictures of the games and faces are the same to the byte
  (simulator). Solid shapes stay the CPU's: the engine is no faster at them (Fills, above).
- **Pictures** (`img565`, board.c): the phone's pictures and the camera's frames are scaled and turned to RGB565 by the engine.
- **A frame the composer refused is sent again**, and the picture is drawn once more, whole, when a motion settles, so a lost last
  frame can't leave the glass black until a button. The launcher's list, grid, list going black was a person's report on the watch;
  the simulator never showed it. **None of this section's 2026-12-31 work is confirmed on a watch yet.**
- **Its guard.** It is on at boot without having been measured in real frames. The setting `de.try` counts the boots
  that used the engine and did not stay up 5 minutes; after two it stays off until the console's `de on`. Off in safe
  mode. What the guard doesn't catch: text drawn wrong without a crash.
- **The host never runs it** (its pixels aren't the loops'), so goldens and the check against the full re-render stay
  the loops'. `-DGFX_HW_COV_SELFTEST` plays the hook with the loop: the bench's 49,607 frames keep their hashes, the
  hook called over 25,000 times, about 5,900 px a call.
- **Small frames at 60** (`fig__frame_period`, sys/os.c): the watch's loop runs at 30 a second and doubles while frames
  are small (under 10 ms of figOS's thread, a moving list's too, its pixels sent inside 14 ms, twice in a row); two that aren't end it, and then it
  takes twelve (0x1002D: it flipped between the two before). Rounds wait on the panel's refreshes,
  one or two (`board_te_wait`, the composer's own count). On the
  watch 282 loop rounds ran at 60 during a run of app opens and closes (watch); how it looks was not judged.
- **Solid fills through the engine** were written, measured and taken out.

The watch's console, for this work:

| Command | |
|---|---|
| `detest [W [H [N]]]` | the engine's fill against a byte loop, figOS's loop and `memset` |
| `deblend [W [H [N]]]` | the engine's blend against figOS's loops, and the worst difference in a pixel |
| `de`, `de on`, `de off` | the layers, pixels and refusals since the last `de`; the switch |
| `spans on`, a motion, `spans` | the time in the fill, blend, mask and image loops by span length (≤ 8, ≤ 32, ≤ 128, ≤ 300, more), against the frame loop's work. Temporary, `-DFIG_SPAN_PROF` in boards/wp2/Makefile; turns the core's cycle counter on |
| `fps` twice | the frames sent between the two, the loop rounds at 60, `@SEND` (the composer's times), `@WORK` (ms of figOS's work a frame sent) |
| `perf start\|stop\|reset\|N`, `perf parts [N]` | PSRAM frame-loop recorder (`sys/perf_rec.c`, `<= 128 B` lines over BLE): per-kind fps/p95/gaps, phase breakdown (`step`, `probe`, `draw`, `pic`, `dither`, `wait`, `send`), 16 worst frames, input latency, stalls > 100 ms, hardware parts (`VG-Lite(present,unused)`), and from 0x1002F what the composer showed of transitions and moving lists (`m=trans`, `m=list`: frames, motions, longest gap, fps). Judge a transition by `m=trans` only: the loop is idle during one. A gap of 500 ms or more isn't counted. From 0x10032 `m=pics(motions:late,gap:nomem)` (a moving list's pictures put, `ms` in them; `run`: rows drawn on the way, `gap`: rows with no memory for one) and `m=clears` (`ms` blackening the frame): their fps means nothing. From 0x10041 (rebuilt 2 Jan 2027) the GPU draws shapes only, never a list's rows (`VG-Lite(shapes,…)`), and `packed` counts rows that came back from their packed copy (core/gfx.c `pack_t`) in place of being drawn again. Before 0x10030 `step` was wrong for a frame whose step took under a ms (the watch's clock turns once a ms): the whole frame was counted as `step`, and `pic` again beside it |
| `awake S` | the panel kept on for S seconds (900 at most), for a measurement with nobody at the watch |
| `diag` | how the last run ended, the CPU's clock, the stock's free memory |

## Measuring on a watch from a computer

- Build `boards/wp2/firmware/build --ota`, send `target/fw-wp2.bin` with cmf-watch-utils' `tools/ota_client.py` (about
  2.5 MB, 3 minutes, the watch restarts). When the watch refuses the update session, `tools/cmf_watch.py pair` first;
  the phone's app must then bind again.
- **A console session that binds unloads figOS.** `wasm.py console` (wp2apps `with_watch`) resumes a cached session
  key; after any restart of the watch that key is stale, so it binds again, and the stock opens its "Paired" popup over
  figOS's view. figOS is unloaded (the stub answers running slot `0xFF`, "no ABI 1.1 app runs") until someone presses
  a key on the watch. It looked like figOS dying a minute after every update. The way round is a session on the
  stub's own key, `link.Session().open_channel(gatt)` in place of `handshake`: no bind, no popup, console lines and
  `AT` commands work on it. With figOS already unloaded: `AT REBOOT` on such a session, 45 s, then the console.
- macOS keeps the watch's connection after a session, and the next one doesn't find it: turn the computer's Bluetooth
  off and on. The watch doesn't advertise while the phone holds it.
- The tools print the pairing secret, the session key and the watch's serial number: never copy their output into a
  log, an issue or a commit.

## Not measured

- The engine while the composer sends a frame: every timing above is with the screen still.
- `spans` on real motion: where a scroll's or a transition's frame goes. The firmware has it; the watch was out of
  reach when it was built.
- What the text layers' route saves in a real frame, and whether text looks right through it.
- The engine's blend with an odd width, an odd mask pitch, or a mask that doesn't start at an allocation: `deblend 337
  105` is the first (its mask rows are the same, so a wrong pitch shows as rows that differ from the first).
- One `fps` window over eight app opens and closes read 312 frames in 46.8 s and 119 ms of work a frame sent. The
  window includes the pauses between commands, and what the 119 ms holds was not taken apart: no conclusion from it.

## Where a scroll's time goes, and the decision it leaves

The simulator's profile of 2026-12-24 (design/os/performance.md, "Where a scroll's CPU time goes"; the table and how it
was taken are there). In short, of the code the watch also runs, Settings and Calendar's agenda scrolled:

- `gfx__dither`, 32 %: the pass at `gfx_end` that puts every pixel on the panel's levels. It rewrites 37 to 43 % of the
  pixels it visits, because the dimmed rows' containers and apps' own colours are flat colours off those levels.
- Text 23 to 33 % (at its own size 6 to 8 %, by the callers of `gfx_cov_row`; the rest is the shrunk rows'), round shapes about 10 %, fills and blends 10
  to 14 %.
- The frame's hash was 13 % in Settings: every icon hashed by its bytes at every draw. Fixed (an icon is known by its id
  and size), same frames.

So no loop is the cost: the cost is that every frame of a scroll draws the whole glass. The stock is fast on the same
hardware because it moves ready pictures (code). figOS's lists can't as they look now: a row shrinks and dims as it
nears the edge, and that zone is 35 to 60 % of the list's height at each end (`ui/scaling_list.c`, Wear's
`min_trans_h`…`max_trans_h`), so nearly every row is another picture at every frame.

**The decision, not taken** (asked 2026-12-24; the owner will decide later):

1. Lists on the watch without the rows' shrinking: full size, cut by the glass at the edge. A scroll's frame is then
   the last one moved and the strip that came in. Guess: 3 to 5 times less work a frame. The lists stop looking like
   Wear's, and text may be cut at the very edge.
2. The shrinking kept to a narrow band at each end (say 15 % of the height); the middle moves. Guess: 1.5 to 2 times.
3. The look kept. Then what is left is smaller: a cheaper dither (flat fills written on the panel's levels in the first
   place, the pass kept to what was blended) and the engine for text once odd widths are run on a watch.

1 and 2 can be checked for pixels on a computer (the simulator compares each frame with a full re-render). Their speed
needs a watch.

## Not tried, in the order worth trying

1. **The screen on top of a transition as a picture too.** The one under it is (above). It takes a second whole frame of memory
   (651 KB), and its round edge needs an alpha the RGB888 picture hasn't.
2. **A list's scroll as a blit.** Move what is drawn and draw only the strip that came in. With the lists' look as it
   is almost no row keeps its shape (the section above): it needs the decision there.
3. **Translucent shapes**: merge equal spans of following rows into a rectangle and blend it once. Worth it only where
   the picture under them isn't black; `spans` says how often that is.
4. **Scaled text**: its rows into a mask, then one blend.
5. **VG-Lite.** The largest piece of work: the stock's library is another version than the vendor's.

## Memory, as far as it was looked at

Nothing here was measured apart from the first line; the console's `mem` gives the heap's totals.

- figOS takes one arena of 2,560 to 2,944 KB from the heap it shares with the stock (`take_arena`, shell/src/main.rs).
  The stock then had 1,598 KB free, 1,089 at its lowest since boot (`diag`, watch). At 0 the watch resets.
- The largest users, by the code: two whole RGB888 frames, 651 KB each (core/gfx.c, `fbs`); a screen's picture for
  transitions, 434 KB, allocated at the first one; the text layers' cache, up to 192 KB (`TEXT_LAYER_BUDGET`); an
  installed app's memory, up to 256 KB each; the glyph cache (its size wasn't looked up).
- The first thing to check: the stock's surface has two buffers of its own. If figOS draws into its own frames and
  copies, one or both of them (0.65 to 1.3 MB) could go.
- Smaller: free the transition's picture after the transition (an allocation of 434 KB a transition); smaller text
  caches (text rasterised again more often).

## The GPU (VG-Lite), an option

Since 0x1003A (0x10039 had the switch, but the linker left `gpudraw.c` out of the image: "no GPU"): Settings › System › VG-Lite drawing, VeloOS Companion, or the console's `gpu on|off` (`gpu`: its state, `gpu log N`).
Code: `sys/gpu_draw.c` (when it is on, what happens after a failure), `boards/wp2/gpudraw.c` (its check, paths, pictures),
`firmware/shell/src/gpu.rs` (the calls). 0x1003A ran on the watch with it on: the GPU drew shapes, but its check didn't let it have the lists'
pictures, so those stayed with the Display Engine (lists 35.6 fps, longest gap 365 ms, 68 rows without memory). Why isn't known: 0x1003B puts
the reason in the GPU's log ("Rows: …") and the report says `VG-Lite(on, rows)` or `(on, no rows)`. The rest here is **code**.

- It fills figOS's solid shapes, and puts a moving list's pictures (`gfx_gpu_pics`) where they really are, between pixels too, with its
  bilinear filter; the Display Engine puts them on whole pixels. Each picture has a black border for that, so the pictures take about 8 % more memory.
- Stock 1.0.0.73 (Thumb addresses): map `0x101DA029`, unmap `0x101DA09F`, draw `0x10192CF9`, clear `0x10191B29`, blit `0x10191E3D`
  `(target, source, matrix, blend, color, filter)`, flush `0x10192749`, `vg_lite_kernel` `0x100FA715` (5: wait, 6: reset). Blit and clear only
  queue; flush starts the GPU. Context `0x38043BAC`: +0x724 scissor on, +0x730 its left, top, right, bottom (both calls cut to it).
  A picture's mode is at +0x50 of its buffer (0x1F00 as it is, 0x1F01 times a colour). RGB565 is 0x0404 or 0x0405: the check finds which.
- A target starts on 64 bytes: `gfx_init` rounds the frames up (newlib's malloc gives 8 bytes past 16). `vg_lite_flush` leaves its job marked as out
  (`0x38044374`) until somebody waits for it, so the stock's last one is put away first (`busy` in gpu.rs).
- One state for everybody and no lock: the scheduler is locked while a job is queued, not while it runs: a list's pictures go in one job (30 at most)
  and figOS draws on meanwhile (`gfx_gpu_pics`, `gfx_gpu_pics_end`). The wait ends after 120 ms.
- +0x72C of the context says the scissor is new: the next target set up then gets the scissor's right and bottom as its size (register 0xA13), and
  what is drawn after it is cut there. +0x718 points to the driver's copy of the last target: while that has memory (+0x14), setting a target
  first sends what is queued and waits. Both are cleared before each operation (`target_anew`).
- The check's tolerance: 9 levels inside, 32 at the picture's rim, 0 outside its box; it tries both RGB565 orders and a pixel's middle at 0, +½, −½.
- A failed check: off, or the lists' pictures alone stay with the Display Engine. Slow (over 9 ms a frame, 30 frames more than not): the same. A hang: reset,
  restart without it, a notification and a line in the log. Down twice within 20 s of turning it on: off at the next start.

## A list's frame (0x10038's report, and what changed)

434 frames: 21 ms of work each (95 %: 43), 19.5 in the screen's draw, of which 3.2 pictures, 2.6 clearing, 2.3 indicator and the rest, 8.5 ms, unnamed:
the top bar with the fade under it, drawn in every frame over the pictures (read and written again, and the engine waited for). 0x10039 keeps those rows between frames
(`gfx_band`), blackens only what was drawn two frames before, draws the indicator every second frame, and paces a list by the average of its frames
(`fig__live_period`), so one late frame doesn't halve the rate for the next twelve. On the watch (0x1003A): 35.6 fps, 20 ms of work a frame, 95 %: 45.

0x1003B (not measured yet): a text of several lines over 24 KB isn't one picture any more but a layer a line (`para_draw`, text.c): a store page's words or
Diagnostics needed a block of 160 to 230 KB, which the heap didn't have while a list moved, and weren't drawn. A row taller than 160 px is pictures of
128 px one under the other (list.c). Pictures out of sight give way to a text in a moving frame too (`gfx_sprites_give`), and a picture that
lost a text is drawn again six frames later. The indicator is drawn only when it moved half a pixel.

## 0x10041, its third build (2027-01-02; not on the watch yet)

The report the owner sent for it came from its first build (`DErows` in the gpu line; later ones say `shapes` and `packed`): lists 29.6 fps, a frame 21 ms,
of it about 8 in 1.6 rows a frame drawn as shapes for want of memory. What is in this build for that, measured in the simulator only:

- A packed row is put down by its runs (`pic_packed`): the same pixels (2,000 rows compared), a third less time on the PC.
- The packed rows' memory is as big as fits (`PACK_RING` 192 KB at most, 64 at least), so there is some with little memory or a broken-up heap. Its
  rows aren't thrown away in the frame they are shown in (they were black in it), and with them a picture no longer takes the last of the memory.
- A crash: that memory given to a text while a row was being packed (`strip_take`), with about 500 KB free.
- The dither kept to the area it was asked for (up to 3 pixels each side were changed unsent).
- The letters' memory is 2 × 128 KB: 354 letters drawn in place of 777 over seven apps opened twice.
- An installed face's `face_draw` is kept over frames (`kept_good`, sys/wasm_apps.c): 12 runs in 10 s in place of one a frame.
- The app drawer comes up from below (`DRAWER`, motion.rs), and the button puts it away the same way.
- The low brightness after a raise of the wrist: figOS dimmed a five-second glance for its last three, and the panel starts (`panel_init`,
  0x100F873E) with the value its driver had last, the 40 % from before it slept, while what figOS asks for too early is lost. A glance isn't dimmed
  now, and the brightness is asked for again 120, 360, 840 and 1,800 ms after each wake (`bright_wake`, board.c).

## 0x10041, its fourth build (2027-01-02; not on the watch yet)

The third build's report: transitions 54.8 fps, lists 40.6 (longest gap 109 ms), a list's frame 14.5 ms, about 7 of it not named. The owner saw tearing,
flicker, and "the Display Engine and the GPU taking turns". Changed for it, measured in the simulator only:

- **Flicker as a list stops.** A row near the glass's rim was faded (`container_alpha`), which the 5 bits a colour of a moving frame turn violet or grey,
  and the still frame's dither gave it its own colour back: 57,800 pixels changed in the last frame, 7,900 now (the edges of letters and shapes). On the
  watch (`gfx_trunc`) rows and the app drawer's rim icons have no fade now.
- **Two hands for one picture.** A moving list's shapes are the CPU's, and the still frame after it gave those over 6,000 px to the GPU, whose edges
  differ. `shape_gpu_hold` keeps the GPU out of lists and the app drawer, moving or still; it still draws the faces, dials and rings.
- **Tearing, a likely cause (read in the code, not seen happening).** The composer's `post` (fx.rs) reads `want`, then hands the frame over, which may
  wait. In between nothing said the frame was about to be read, so figOS could draw into it. `newest` says so now (`TAKING`, `TAKES`, motion.rs) and `wp2_live_read` waits for it.
- **The rate.** `fig__live_period`'s limits sat on what a frame costs (15.8 ms on the whole), so lists went between 30 and 60. They are a little higher.
- The report names three more parts: `late`, `packed`, `ahead`. Of 16 worst frames the last four no longer fit its 32 lines.

## 0x10041, its fifth build (2027-01-02; not on the watch yet)

The fourth on the watch: lists at 39.2 fps, torn and flickering rows once a scroll went on, the first scroll of every screen slow, the app grid worse
than the lists, and with a scroll kept up the watch stopped altogether. Read in the stock's code, not seen on a watch:

- **One queue for two.** A frame goes to the panel in up to 7 bands, commands in the same queue of the engine as figOS's own pictures. Pictures got in between
  two bands, the panel's scan overtook the writing: the tearing.
- **A wait without an end.** The driver's poll (0x2FFB2798) takes its time as that of one look and looks again while a command is out. One the engine
  lost stopped figOS's only thread for good. `de.rs` `finished` counts for itself and gives up after 500 ms; the CPU draws until the command is done.
  `perf`'s `m=wait` line has how often in `run=`, Diagnostics too (`DE: late`).

What changed: **a moving list's pictures are no longer copied into the frame.** figOS says where each is (`board.h` `board_band_t`), and the composer lays
it over the frame as it sends it, scaled by the engine, as a transition's two screens, which the watch showed at 54.8 fps.

- A post without POST_FULL_SCREEN_OPT (flag 4) is one band with its layers' own rectangles (0x10101AD0), so the stub posts a frame's bands one by
  one: FIRST on the first, LAST on the last, two layers each. 21 places, a post is dropped with fewer than 7 free, two frames may wait: 7 bands at most.
- A band goes only as wide as what is, or was in the frame before, on it. One with nothing but its picture has black under it, and the frame isn't read.
- What is drawn over a picture (the scroll indicator, the fade under a top bar) is in the frame, and so is that end of the picture, by the CPU (`gfx.c` `dir_under`).
- While such a frame is out, nothing of figOS's asks the engine (`de.rs` `not_now`): the CPU does it.
- A picture the display may still read isn't freed or drawn again: first the last frame gets them in its own pixels (`dir_release`; `m=packed`'s `run=`).
- **The app grid:** a picture a line (three icons and their badges), not one an icon.
- **The first scroll:** the next screen's pictures are made while the display shows the transition (`os.c` "pictures (a transition)").

The simulator (`--moves`) lays the bands down by the same rules and checks that nothing of an older frame is left on the glass, and that a frame and its
pictures stay as they are while the display has them. It can't tell the speed, nor whether the real engine takes an RGB565 layer scaled over an RGB888 one
in every band: only the watch can. Without the Display Engine (Settings) everything is as before, by the CPU.

## 0x10041, its sixth build (2027-01-02 04:42)

The fifth build's report (102 s on a watch): no wait the engine missed, 92 rows drawn late (753 before), but lists at 35.9 frames a second (39.2 before).
A frame of a list cost 14.4 ms of drawing, 5.05 of them pictures the CPU put into the frame (2.2 a frame), and 6.2 ms of sending. What changed:

- **Memory for the pictures in sight first** (`first_six`, `PACK_AFTER_KB`, gfx.c). The ring of packed rows took what was free before a picture was made, so on
  a watch with 500 to 900 KB two or three rows of five were put down by the CPU in every frame. The ring now leaves room for six pictures, and texts kept to be
  drawn again and the glyphs' older half go for one of the six. Simulator, Settings, pictures a frame by the CPU: 600 KB free 3.3 -> 2.4, 700 KB 2.4 -> 1.5, 900 KB 1.5 -> 0.
- **Only the rows the composer reads leave the cache** (`wp2_live_frame`): the whole frame, 651 KB, was flushed for each. Every other way out of a frame flushes all of it.
- **A row whose look changes while the display may read it** (`spr_ours`; an icon that comes into the store's list) is put down by the CPU as it was for two or three
  frames, then drawn again. Before, the display was made to let go of all of them, a wait and two whole frames written.
- **Two pictures that meet on an odd row**: that row alone goes into the frame, not the smaller picture.
- The report has three more parts: `keep` (rows packed and unpacked), `top` (the top bar and the fade under it), `letgo` (the display made to let go).

The simulator has no clock of the watch's: what this gives in frames a second only the watch's report says.

## 0x10041, its seventh build (2027-01-02 05:16; not on the watch yet)

The sixth build on a watch: no glitches, lists and the grid at 51.8 frames a second (35.9 before), 0 stalls, the pictures never let go. What was left: the grid's
worst frames, 80 to 90 ms (192 lines drawn late, 4.8 ms each on average), and everything that moves sideways, which no picture helped. What changed:

- **The home's pages (notifications, face, tiles) are moved by the display again** (`BOARD_MOVE_SIDE`): each page is drawn once, a finger's drag too. The page dots, for whose sake they
  had been drawn frame by frame, are a third layer over both pages (`board_move_over`, `gfx_move_over`; fx.rs `sides`): they stay where they are. A composer that refuses
  three layers gets the two pages, without the dots until the page has landed. That the stock's composer takes a third one in this place is from reading it: **look at the dots on the watch**.
- **Recent apps, the face picker**: a card with its ring is one picture (`gfx_sprite`); the display puts the middle one down, the CPU the sides. **The tile editor**: the small tile is one, which
  the CPU fades. On the watch a recent app's ring and icon keep their proportion at the sides (they were a little thicker), so that nothing changes as the row stops.
- **The grid**: up to 1000 KB of pictures while 170 KB stay free after (`SPRITE_MORE`; 689 KB were ten lines of a grid of fourteen), and on a fling a line is drawn the quick way
  (`gfx_sprites_hurry`), and well once it is slow or still.
- The simulator's GPU no longer takes rows (`FIGOS_HOST_GPU_ROWS=1`: it does), as on the watch since `GPU_ROWS` is 0. Half of its runs had shown a way the watch never goes.

Not changed: sliders (brightness, the timer's length), which send only the band that moves.
