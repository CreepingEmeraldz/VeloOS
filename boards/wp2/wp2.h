// What the Rust side of the figOS image (firmware/shell/src/main.rs) gives the platform layer: the stock bridge, as
// plain C calls. Everything here runs on figOS's thread.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// event kinds: cmf-watch-sdk wp2_core::events
enum { WP2_TOUCH_DOWN = 1, WP2_TOUCH_UP = 2, WP2_CROWN = 3, WP2_BUTTON = 4, WP2_PAUSE = 5, WP2_RESUME = 6,
       WP2_TOUCH_MOVE = 12, WP2_MOTION = 13, WP2_COVER = 0x40 /* the shell's own: a palm over the glass */,
       WP2_REPAINT = 0x41 /* the shell's own: the panel lost figOS's picture */, WP2_HOLD = 0x42 /* the crown held */,
       WP2_GESTURE = 0x43 /* the wrist: x 0 turned, 1 shaken */ };
struct wp2_event { uint8_t kind, pad; int16_t x, y, delta; };   // a touch's delta: wp2_millis() as it happened, the low half

uint32_t wp2_millis(void);
// ms on the stock's PMU clock, 125 ms steps: it runs in deep sleep, where wp2_millis stands still
uint64_t wp2_clock(void);
void wp2_clock_sync(void);           // rtos.c: what deep sleep took from the tick, given back to esp_timer_get_time
// the watch awake and its panel lit in ms from now, out of deep sleep too (0: not any more). The stub keeps it: figOS's
// view may be gone by then, it starts again with the panel
void wp2_wake_in(uint32_t ms);
// figOS's thread asleep for ms, the stock's threads running (console output waiting for the BLE outbox)
void wp2_sleep(uint32_t ms);
// waits up to timeout_ms for the next input event; false on a timeout
bool wp2_event(uint32_t timeout_ms, struct wp2_event *ev);
// seconds since 1970 UTC, or -1 before the phone set the clock
int64_t wp2_unix_time(void);
// the phone's offset from UTC in seconds (set by its time sync), INT32_MIN before one
int32_t wp2_zone(void);
// percent, or -1 when unknown
int wp2_battery(bool *charger, bool *charging);
// the motor at duty_permille (0 stops it)
void wp2_vibrate(uint16_t duty_permille);
// figOS's RGB888 frame posted as is (area inclusive): 0 queued, 1 the last one still on its way, < 0 not shown (paused)
int wp2_present_rgb(const uint8_t *px, int x0, int y0, int x1, int y1);
// the frame wp2_present_rgb posted is still being read
bool wp2_rgb_busy(void);
// a transition's two pictures, moved by the composer at each vsync until the next wp2_present_rgb: how as board_move_t,
// out and speed (a second) with 1 = 65536, icon as board_move's from; the stats since the last call: frames, ms, the longest gap
void wp2_move(uint8_t *top, uint8_t *under, uint32_t how, int32_t out, int32_t speed, const int32_t icon[3]);
// board.h board_move_over, _busy
bool wp2_move_over(const uint8_t *px, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1);
bool wp2_move_over_busy(const uint8_t *px);
void wp2_move_stats(uint32_t out[3]);
// the same for transitions [0] and moving lists [1] since the last clear, and how many there were
void wp2_move_kinds(bool clear, uint32_t out[2][4]);
uint32_t wp2_holds_lost(void);       // transitions whose last picture was let go without figOS's own frame
// whole frames one after another, each at the next vsync, without the surface: a frame (false: not shown, send it as
// any); it waits for its vsync; the one before it is still being read
// (bands: n of board.h's board_band_t, 0: all of it; format: what the engine calls their pictures')
bool wp2_live_frame(const uint8_t *px, const void *bands, uint32_t n, uint32_t format);
bool wp2_live_lost(void);
bool wp2_live_flat(bool first);          // the frames have their pictures in their own pixels (first: from now on); true: nobody reads the pictures
uint32_t wp2_de_timeouts(void);
bool wp2_live_due(void);
bool wp2_live_read(void);
// the memory the C heap lives in: one arena of the stock's RES heap, taken when the view was laid out
void *wp2_arena(size_t *bytes);
/// A big passing buffer from the stock's own heap, only while its reserve stays free (NULL); free: false, not one of them
void *wp2_res_alloc(uint32_t n);
bool wp2_res_free(void *p);
// keeps the panel lit while on
void wp2_keep_screen_on(bool on);
void wp2_sleep_now(void);   // the panel asleep now, as a palm over the glass
// the screen sleeps into the always-on display figOS draws (the AOD setting on, figOS on top)
bool wp2_ambient(void);
// figOS's stored blob (/NAND:/wp2apps/S.dat): its length (0: none), < 0 an error; save replaces it
int wp2_load(char *buf, int n);
int wp2_save(const char *data, int n);
// n bytes at off of the file at path (NUL-terminated), read into buf or written from it in place: bytes done, < 0 an
// error (no such file); the file is closed again before it returns (boards/wp2/part_wp2.c)
int wp2_file_io(const char *path, uint32_t off, void *buf, uint32_t n, bool write);
int wp2_file_remove(const char *path);
// the host channel (the stub's MSG and EVENT over BLE): the oldest message from the host (its length, 0 none, < 0 buf
// too small), and one to it (1..128 bytes: 0 queued, < 0 no host listening or the outbox full)
int wp2_link_recv(void *buf, uint32_t cap);
void wp2_proof_cmd(const char *a, const char *rest);       // proof.c: this watch shows the store it runs this firmware
int wp2_link_send(const void *data, uint32_t len);
// the console's sramtest: the UI thread runs code(arg) twice where it is linked and twice from a copy of its first len
// bytes on its own stack, timing the second of each (false: one under way, or len too long); the result is [PSRAM ms,
// copy ms, the copy's address] once it ran
bool wp2_bench_start(uint32_t code, uint32_t len, uint32_t arg);
bool wp2_bench_result(uint32_t out[3]);
// the console's detest: w × h px at px (pitch bytes a row, PSRAM) filled with argb n times by the stock's Display Engine
// (firmware/shell/src/de.rs). out: its output formats (bit 0: RGB888), its state (0: may draw), open's answer, the last
// fill's and the last poll's (each < 0: refused), ms for the fills, the slowest one's, ms for one cache sync of the rows
void wp2_de_fill(uint8_t *px, uint32_t pitch, uint32_t w, uint32_t h, uint32_t argb, uint32_t n, int32_t out[8]);
// one fill as a renderer would ask for it (detest times it): 0 done; < 0 not (-1 it gave up once, -2 idle asked and a frame is still with
// the composer, -3 no instance, -4 refused, -5 not finished in 500 ms)
int32_t wp2_de_rect(uint8_t *px, uint32_t pitch, uint32_t w, uint32_t h, uint32_t argb, bool idle);
// one blend in place the same way (deblend times it): argb over the w × h px, its alpha the colour's (mask NULL), or an
// A8 mask (mpitch bytes a row, PSRAM) in argb's colour, its alpha times the mask
int32_t wp2_de_blend(uint8_t *px, uint32_t pitch, uint32_t w, uint32_t h, uint32_t argb, uint8_t *mask, uint32_t mpitch);
void wp2_rim_free(bool free);              // nothing to tap at the glass's rim now: a palm that began there is one
// src stretched over to at alpha 0…255, on black or over what is there (fresh: the CPU wrote src since the last call); answers
// as wp2_de_rect. format: the engine's, 1 RGB888, else 2 bytes a pixel
struct wp2_de_px { void *at; uint32_t pitch, w, h, format; };
// the same on black, many at a time: begin (the CPU is done with n bytes at `at`), put queues one (0, < 0 refused), done waits for all (< 0: never)
void wp2_de_begin(void *at, uint32_t n);
// firmware/shell/src/gpu.rs: a path filled over a picture by the VG-Lite GPU (boards/wp2/gpudraw.c)
struct wp2_gpu_pic {                        // a picture put down by it: RGB565, scaled, placed between pixels
    void *src; int32_t stride, width, height;       // 64-aligned, its rows a multiple of 16 pixels
    float m[9];                                     // its pixels to the frame's
    int32_t box[4];                                 // x0, y0, x1, y1: nothing outside is touched
    uint32_t color, back, blend;                    // blend 0: as it is; else times color over back
    uint32_t fresh;                                 // the CPU drew in it
};
int wp2_gpu_pictures(uint8_t *px, int width, int height, const struct wp2_gpu_pic *q, int n, uint32_t format, int *error);   // started: 30 at most
int wp2_gpu_end(void);                      // … and there: 0, or -6
int wp2_gpu_busy(void);                     // 0 free; 1 a job out, 2 work queued (somebody else's); -1 never started
void wp2_sync_psram(void *at, uint32_t len);
int wp2_gpu_path(uint8_t *px, int width, int height, uint32_t *path, uint32_t bytes, const float *matrix, uint32_t color, uint32_t rule, int *error);
int32_t wp2_de_put(const struct wp2_de_px *to, const struct wp2_de_px *src, uint32_t alpha, bool fresh, uint32_t back);
int32_t wp2_de_done(void);
bool wp2_de_room(void);                   // one more goes in without a frame for the panel having to wait for several
int32_t wp2_de_copy(const struct wp2_de_px *to, const struct wp2_de_px *src, uint32_t alpha, bool over, bool fresh, uint32_t back);
// the phone app of the stock (Nothing X) connected over Bluetooth: the stock's link flag, set by that app's time sync
bool wp2_phone_link(void);
// bluetooth.c: turned off in Settings (until a restart); its upkeep while it is
bool wp2_bt_off(void);
void wp2_bt_tick(void);
// FMC Companion connected (it talks to the stub, so the link flag stays off)
bool wp2_host_link(void);
// findphone.c: FMC Companion's answer to a ring, whether the phone rings
void wp2_find_answer(bool on);
// the stock's newest notification (its message list entry, 252 B: +1 app type, +8 title, +0x44 text) when it arrived
// since the last call; the first call only notes the newest
bool wp2_note(uint8_t entry[252]);
// the stock's message list entry of this recency (1 the newest … 10), false when none
bool wp2_message(int rank, uint8_t entry[252]);
// the speaker (firmware/shell/src/audio.rs): 16 kHz mono 16-bit PCM; bytes taken (fewer when its ring is full), or
// −12: no track could be made (until wp2_audio_close)
int wp2_audio_write(const void *pcm, uint32_t bytes);
// bytes not yet sent to the track
uint32_t wp2_audio_queued(void);
// the track goes, what waits is dropped
void wp2_audio_close(void);
void wp2_audio_volume(uint8_t percent);
// the mic on or off; wp2_mic_read: bytes of 16 kHz 16-bit PCM as the recorder makes it (mono, or two channels
// interleaved: told apart by the rate), or −12: the recorder could not be made
void wp2_mic(bool on);
int wp2_mic_read(void *buf, uint32_t cap);
