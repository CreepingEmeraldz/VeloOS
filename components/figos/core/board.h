// The Waveshare ESP32-S3-Touch-AMOLED-1.75C: round 466 px CO5300 AMOLED, CST9217 touch, ES8311 speaker and ES7210
// two mics, QMI8658 motion sensor, AXP2101 battery chip. The top button (PWR) reaches GPIO3 through an inverter; the
// bottom one is BOOT (GPIO0). Pins and drivers come from Waveshare's BSP; what Meta's Muse Gadget SDK learnt on this
// board (board_waveshare_s3_175c.c, Apache-2.0) is noted where it's used.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "esp_codec_dev.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_types.h"

void board_init(void);

/// What the board has (design/os/multi-size.md section 3.6): BOARD_CAP_* bits, known once board_init has run. A
/// missing part is a normal state, never an error.
enum {
    BOARD_CAP_TOUCH = 1 << 0, BOARD_CAP_TOP = 1 << 1, BOARD_CAP_BOTTOM = 1 << 2, BOARD_CAP_KNOB = 1 << 3,
    BOARD_CAP_IMU = 1 << 4, BOARD_CAP_SPEAKER = 1 << 5, BOARD_CAP_MIC = 1 << 6, BOARD_CAP_BATTERY = 1 << 7,
    BOARD_CAP_POWER_OFF = 1 << 8, BOARD_CAP_LEDS = 1 << 9, BOARD_CAP_TE = 1 << 10,
    BOARD_CAP_EMISSIVE = 1 << 11,   // black pixels are off (AMOLED); an LCD's backlight lights black too
    // a watch's own system (boards/wp2, the stock firmware): the board_hr_*, _gps_*, _health, _media*, _weather and
    // _vibrate calls below
    BOARD_CAP_HEART = 1 << 12, BOARD_CAP_GPS = 1 << 13, BOARD_CAP_HEALTH = 1 << 14, BOARD_CAP_PHONE = 1 << 15,
    BOARD_CAP_VIBRATE = 1 << 16,
};
uint32_t board_caps(void);
/// Where the side buttons sit round the glass, degrees clockwise from 12 o'clock (the 1.75C, measured on the board):
/// the tour's hint arcs and the simulator's bezel draw them there. A board whose one button is the knob has none.
#define BOARD_BTN_TOP_DEG 48.0f
#define BOARD_BTN_BOTTOM_DEG 128.0f
/// The board's name, as Settings › About shows it.
const char *board_name(void);
/// How the last run ended and how fast frames go, for a photo of Settings › About (default, weak: none, no row)
bool board_diag(char *out, int n);
/// Heap memory summary for Settings › System › Memory & storage (KB). Weak fallback uses heap_caps.
typedef struct {
    uint32_t total_kb;     // total heap arena (KB); 0 if unknown
    uint32_t used_kb;      // heap currently in use (KB)
    uint32_t free_kb;      // free heap available (KB)
    uint32_t largest_kb;   // largest free block or unclaimed tail (KB)
} board_mem_stats_t;
bool board_mem_stats(board_mem_stats_t *out);
uint32_t board_mem_beside_kb(void);      // what a big block may still come from beside that heap (weak: 0)
typedef struct {
    uint32_t total_kb;      // /NAND: total capacity (KB), 0 if unavailable
    uint32_t free_kb;       // /NAND: free space (KB)
    uint32_t legacy_count;  // count of non-whitelisted legacy files in /NAND:/wp2apps/
    uint32_t legacy_kb;     // reclaimable KB across legacy files
} board_nand_info_t;
/// Inspect /NAND: capacity and scan /NAND:/wp2apps/ for legacy files (false if unsupported).
bool board_nand_scan(board_nand_info_t *out);
/// Safely delete ONLY non-whitelisted legacy regular files in /NAND:/wp2apps/.
/// Returns count deleted (>= 0) and writes freed KB to *freed_kb (if non-NULL); < 0 if unsupported.
int board_nand_clean_legacy(uint32_t *freed_kb);
/// A call from the watch itself, through the phone it is joined to for calls (Bluetooth hands-free); the board shows it.
/// FIG_OK: it dials; FIG_ERR_OFFLINE: no phone is joined for calls; FIG_ERR_BUSY: one is on; FIG_ERR_UNSUPPORTED.
int board_call(const char *number, const char *name);
/// The knob (a rotary encoder): detents turned since the last call, clockwise positive; 0 without one.
int board_knob_take(void);
/// The knob's own press (the CrowPanel's knob is also a button; the OS reads it as the top button: board_top).
bool board_knob_pressed(void);
/// The LEDs (the CrowPanel's ring of WS2812 under the glass): how many, and their colours (n × RGB, 8 bits each).
int board_led_count(void);
void board_leds(const uint8_t *rgb, int n);
/// The board's I2C bus (an i2c_master_bus_handle_t; the console's `i2c` scan)
void *board_i2c(void);
/// Wait until everything sent to the panel has gone (gfx.c's last band).
void board_lcd_sync(void);
/// The panel's QSPI clock in MHz (setting "pclk").
extern int board_pclk_mhz;

esp_lcd_panel_handle_t board_lcd(void);
/// A panel in memory (a frame buffer the board shows, not a QSPI wire): where row y's pixels x0..x1 go, as native
/// (not byte-swapped) RGB565, or NULL for "send it as bands" (the default, weak in gfx.c). Rows are asked top to bottom
/// within a send; board_lcd_sync ends it.
uint16_t *board_lcd_row(int x0, int x1, int y);
/// true when board_lcd_row can answer: the conversion tables are then built unswapped.
bool board_lcd_direct(void);
/// A board that shows the RGB888 frame itself: rectangle [x0, x1) × [y0, y1) of frame f (FIG_W wide), returning
/// once f may be written again. false: it doesn't (rows go through board_lcd_row or draw_bitmap). Weak default false.
bool board_lcd_frame(const uint8_t *f, int x0, int y0, int x1, int y1);
/// A board whose display moves pictures by itself (the CMF Watch Pro 2's composer) shows a screen transition from two
/// still frames, at its panel's rate, while figOS draws nothing: `top`, a round page, over `under`, which is dimmed while
/// covered. RIGHT: back, off to the right and smaller; UP: a sheet, over the edge; DOWN: the launcher, down; GROW: into (or
/// out of) the circle `from`, x, y, radius: an app and its icon; HOME: smaller and gone where it stands; PAGE: a page's way
/// in, from the right; BLIND: a top bar's blind, a sheet only as deep as its edge (`from`[0], a row); SIDE: two pages side by side, top the right one,
/// neither dimmed (the face, its tiles and the notifications); DRAWER: up from below as it fades in (the app drawer). out: how far top is gone, 0…1; speed: its change a second, for the refreshes before the next call.
/// Called each pass of the frame loop; the frame given to board_lcd_frame next ends it. Weak default: board_moves false.
typedef enum { BOARD_MOVE_RIGHT, BOARD_MOVE_UP, BOARD_MOVE_DOWN, BOARD_MOVE_GROW, BOARD_MOVE_HOME, BOARD_MOVE_PAGE = 6, BOARD_MOVE_BLIND, BOARD_MOVE_SIDE, BOARD_MOVE_DRAWER } board_move_t;
bool board_moves(void);
void board_move(uint8_t *top, uint8_t *under, board_move_t how, float out, float speed, const float from[3]);
/// SIDE, after a board_move: px (RGB888, FIG_W a row, its first row y0) stays at [x0, x1) × [y0, y1), even numbers, over both pages till the next
/// one, or the motion's end. False: it can't now, what was there stays. Busy: the display may read px. Weak defaults: false.
bool board_move_over(const uint8_t *px, int x0, int y0, int x1, int y1);
bool board_move_over_busy(const uint8_t *px);
/// Such a board also takes whole frames one after another without waiting for the display to be done with the last (a
/// list that moves): returns once the frame before f may be written again; f stays with the display until the next one.
/// Weak default: false, it doesn't.
/// bands: what of it is shown where, when the display puts pictures down by itself (board_bands): each rectangle [x0, x1) × [y0, y1), even
/// numbers, top to bottom, of the frame, or of black (bare), and the RGB565 picture px (NULL: none; pitch px a row) stretched from sw × sh over
/// w × h at (x, y) on it. What no band covers stays as the panel has it. n 0: all of the frame. The pictures stay with the display as f does;
/// board_live_flat: it is done with them (f has them in its own pixels by now, and is shown from there).
#define BOARD_BANDS 7
typedef struct { int16_t x0, y0, x1, y1, x, y, w, h, sw, sh; bool bare; int pitch; const uint16_t *px; } board_band_t;
typedef struct { int n; board_band_t b[BOARD_BANDS]; } board_bands_t;
bool board_live_frame(const uint8_t *f, const board_bands_t *bands);
bool board_bands(void);
void board_live_flat(void);
/// Since boot: how often the drawing engine didn't finish in its time (it is left alone till it is through).
uint32_t board_hw_timeouts(void);
/// Something of such a frame may not have come through since the last call: the next one shows all of the glass.
bool board_live_lost(void);
/// A board whose hardware scales pictures: sw × sh px to w × h at px (RGB888, pitch bytes a row) over black, at
/// alpha 0…255; fresh: the CPU wrote src since the last call with it. A moving list's rows go through it (ui/list.c).
/// Weak default: false, it doesn't.
bool board_picture(uint8_t *px, int pitch, int w, int h, const uint16_t *src, int spitch, int sw, int sh, int alpha, bool fresh);
/// Around a frame's board_picture calls, which may then only be queued: begin, with the n bytes of the frame at px that the CPU is done
/// with; done once they are all in the frame (false: one never came). Between the two the CPU leaves that frame and those
/// pictures alone. Weak defaults: nothing to do, board_picture did it.
void board_pictures_begin(uint8_t *px, size_t n);
bool board_pictures_done(void);
/// It takes another one now. (Not while a frame is on its way to the panel and one is queued already: the frame would wait behind them all.)
bool board_pictures_room(void);
uint32_t fig__picture_back(int alpha);        // the colour (0xRRGGBB) it fades over (gfx.c)
/// The panel stays lit while the screen is off (an always-on display the board's system keeps): the OS locks while it
/// holds, draws the ambient face there once a minute, and wakes when it ends. Default (weak in os.c): never.
bool board_ambient(void);
esp_lcd_panel_io_handle_t board_lcd_io(void);
void board_brightness(int pct);
/// The panel asleep (dark, touch still answering) or awake.
void board_screen(bool on);

/// The panel's tearing-effect line (GPIO 13 on this board, found by probing: high for ~0.6 ms of vertical blanking at
/// the start of each refresh, every ~16.8 ms). The count of rising edges so far, and the time of the last (us).
uint32_t board_te_count(int64_t *t_rise);
/// Wait until the count reaches n (one waiter: the frame loop, woken by a task notification); false after timeout_ms
/// (the panel asleep).
bool board_te_wait(int waiter, uint32_t n, int timeout_ms);
/// The refresh period measured from the edges (us), 0 until known.
int board_te_period_us(void);

/// The AXP2101's 10 s PWR-hold power-off (REG 22H bit 1): on during boot, off once the OS runs (the PWR key is the
/// top button, the apps').
void board_pmu_longpress(bool on);
/// fig_run's first line: the PMU's 10 s power-off on, before anything else of the boot (board.c).
void board_pmu_guard(void);
/// Everything off through the AXP2101 (its software power-off, REG 10H bit 0); the PWR key turns the board back on.
void board_power_off(void);

/// One finger, in pixels; false when nothing touches.
bool board_touch(int *x, int *y);
/// Seconds since the finger did what board_touch just said, on a board that knows better than "now". Weak default 0.
float board_touch_age(void);

/// The top button (talk) and the bottom one, held now.
bool board_top(void);
bool board_bottom(void);

/// Acceleration in g, gravity included (the chip's axes; on only while the IMU service runs: imu.h).
bool board_accel(float *ax, float *ay, float *az);
/// The QMI8658's acceleration (g) and rotation (°/s), the chip's axes; false when it can't be read.
bool board_imu_read(float a[3], float g[3]);
/// Accelerometer and gyro powered on (the chip's low-pass filters on) or off (imu.c: off while no app uses them).
void board_imu_power(bool on);
bool board_imu_present(void);
/// For falls: while watched, how hard each of the accelerometer's samples was (g, whatever the direction), the screen off
/// too; read gives those since the last call, oldest first, BOARD_SHOCK_HZ a second.
#define BOARD_SHOCK_HZ 25
void board_shock_watch(bool on);
int board_shock_read(float *g, int max);

/// Battery percent (-1 when unknown), whether USB power is in, and whether it's charging.
int board_battery(bool *usb, bool *charging);
/// The battery's voltage in mV (the AXP2101's ADC; 0 when unknown).
int board_battery_mv(void);

/// The screen off: the buttons' and the touch controller's lines armed as wake sources (a level interrupt each, and a
/// light-sleep wake), each calling pm.c's pm__input_isr. Returns how many were left unarmed because they're active
/// now (held), plus one while console input is being played: then the caller polls.
int board_wake_arm(void);
void board_wake_disarm(void);

esp_codec_dev_handle_t board_speaker(void);
esp_codec_dev_handle_t board_mic(void);

// ----- a watch's own system (BOARD_CAP_HEART … _VIBRATE; core/watch.c serves them to apps, and its weak defaults are
// "none"). Called on the frame loop. -----
#include "fig_gps.h"
#include "fig_health.h"
#include "fig_phone.h"
/// The heart-rate sensor measuring or not.
void board_hr_power(bool on);
/// The latest bpm (0: none yet, or off the wrist); *worn: on the wrist.
int board_hr_read(bool *worn);
void board_gps_power(bool on);
/// The receiver's state: false when it can't be read (out->fix false: still looking).
bool board_gps_read(fig_gps_t *out);
/// Today's records and the last night's sleep (either may be NULL); false: none kept.
bool board_health(fig_health_day_t *day, fig_sleep_t *sleep);
/// A measurement of what, started or stopped; read once a second meanwhile: its value, or 0 none yet, −1 it gave up,
/// −2 off the wrist.
void board_measure(fig_measure_t what, bool on);
int board_measure_read(fig_measure_t what);
/// The phone: connected, its player, a command to it (false: no phone or nothing to control), its forecast.
bool board_phone_link(void);
/// Bluetooth off (0), on (1), read (-1): on or off now; -1 on a board that can't. Off lasts until a restart.
int board_bt(int set);
bool board_bt_peer(char *name, int cap);   // a device connected, its name ("" when it has none)
void board_bt_disconnect(void);
/// A message to the phone's services (FMC Companion; R1I, R1Q): FIG_OK (on its way), FIG_ERR_OFFLINE (nothing listens),
/// FIG_ERR_BUSY (try again in a moment), FIG_ERR_UNSUPPORTED. Its replies: fig__wasm_phone.
int board_phone_rpc(const void *msg, int n);
/// IDK Companion listens on the link now (core/companion.c, which speaks with it). Weak default: false.
bool board_companion_link(void);
/// Its next message, on a board that hands them over here (0: none; the watch's link gives them to cp_msg itself).
int board_companion_recv(void *buf, int cap);
/// Always-on display mode: 0 Off, 1 Scheduled (all day), 2 Smart; −1 when unsupported.
int board_aod_get(void);
int board_aod_set(uint8_t mode);
/// Safe auto-brightness (ambient light sensor, ux2sys 0x1A bit 0x100): 0 Off, 1 On; −1 when unsupported.
int board_autobright_get(void);
int board_autobright_set(bool on);
bool board_media(fig_media_t *out);
bool board_media_cmd(fig_media_cmd_t cmd);
bool board_weather(fig_weather_t *out);
/// The motor at strength 0…1 for ms, then off by itself (the board turns it off, even with figOS paused).
void board_vibrate(float strength, int ms);
/// Storage / memory / hardware parts info (sys/perf.c `perf parts`).
typedef struct {
    const char *soc;
    const char *cpu;
    int cpu_mhz;
    const char *de_state;
    const char *de_formats;
    const char *gpu;
    int te_ms;
    uint32_t build_code;
    const char *fw_ver;
    uint32_t stock_free_kb;
    uint32_t stock_min_kb;
} board_hw_parts_t;
void board_hw_parts(board_hw_parts_t *out);
/// What such a board's display itself showed of transitions [0] and moving lists [1] (board_move, board_live_frame) since
/// the last clear: frames, the ms between them (a motion's first frame has none), the longest gap, how many motions.
/// figOS's own loop can't tell: it draws nothing meanwhile. Weak default: false, it doesn't say.
bool board_motion_stats(bool clear, uint32_t out[2][4]);

/// A GPU that draws figOS's solid shapes (shapes.h shape_gpu), turned on or off. NULL: done; "": the board has none (the
/// weak default); else why it stayed off. Turning it on draws into a spare picture first and checks it.
const char *board_gpu(bool on);
/// Why the GPU went off by itself since the last call: NULL it didn't. hung: it stopped answering, and was reset.
const char *board_gpu_failed(bool *hung);
/// What a moving frame's pictures take it, µs of late (gfx_gpu_pics); it was too long, and they are the Display Engine's again.
uint32_t board_gpu_pics_us(void);
bool board_gpu_slow(void);
/// Why its check didn't let it have them, or which of them it leaves ("": it has them all).
const char *board_gpu_rows(void);

/// The system's raise to wake (a watch's own: the panel lights when the wrist turns up, and figOS wakes with it): set
/// < 0 reads it, 0 or 1 sets it; −1 when the board has none. Weak default −1.
int board_raise_wake(int set);
/// The system's own do-not-disturb, all day (a watch's: it also turns raise to wake off while on): set < 0 reads it,
/// 0 or 1 sets it, −2 reads whether it is on now (its hours too); −1 when the board has none, and figOS keeps its own.
/// Weak default −1.
int board_dnd(int set);
