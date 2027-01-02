// The board, Wi-Fi, audio, settings and console as the host harness plays them: the panel is a buffer the firmware's
// own RGB565 bands land in; touch, buttons and motion come from the scenario (host.c). An app's own services (its own
// network client) are played by its host extension (host_ext.h).
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "logring.h"
#include <stdlib.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "audio.h"
#include "board.h"
#include "fig_hw.h"
#include "console.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "fig_err.h"
#include "fig_phone.h"
#include "gfx.h"
#include "host.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "net.h"
#include "settings.h"
#include "text.h"

uint16_t host_panel[FIG_W * FIG_H];
int host_panel_bands, host_panel_px;
struct host_in host_in = { .az = 1 };

static struct host_panel { int dummy; } the_panel;
static struct host_panel_io { int dummy; } the_io;

esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t p, int x0, int y0, int x1, int y1, const void *data)
{
    (void)p;
    if (x0 < 0 || y0 < 0 || x1 > FIG_W || y1 > FIG_H || x0 >= x1 || y0 >= y1) {
        fprintf(stderr, "host: draw_bitmap outside the panel: %d,%d %d,%d\n", x0, y0, x1, y1);
        return ESP_FAIL;
    }
    const uint16_t *s = data;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++, s++) host_panel[y * FIG_W + x] = (uint16_t)((*s >> 8) | (*s << 8));   // bytes swapped on the wire
    host_sent(x0, y0, x1, y1);
    host_panel_bands++;
    host_panel_px += (x1 - x0) * (y1 - y0);
    return ESP_OK;
}

// (the phone with IDK Companion: src/companion_host.c)
bool board_health(fig_health_day_t *day, fig_sleep_t *sleep)
{
    if (day) {
        memset(day, 0, sizeof *day);
        day->steps = 6420;
        day->steps_goal = 8000;
        day->kcal = 312;
        day->kcal_goal = 500;
        day->dist_m = 4800;
        day->active_min = 38;
        day->active_goal = 45;
        day->stand = 9;
        day->stand_goal = 12;
        day->hr_min = 58;
        day->hr_max = 134;
        day->hr_last = 72;
        for (int h = 7; h <= 18; h++) {
            day->steps_h[h] = (h == 8 || h == 12 || h == 17) ? 920 : 380;
            day->kcal_h[h] = (h == 8 || h == 12 || h == 17) ? 45 : 18;
            day->active_h[h] = (h == 8 || h == 12 || h == 17) ? 8 : 2;
            day->stand_h[h] = (h <= 15) ? 1 : 0;
        }
    }
    if (sleep) memset(sleep, 0, sizeof *sleep);
    return true;
}

static bool host_legacy_cleaned = false;
bool board_nand_scan(board_nand_info_t *out)
{
    if (!out) return false;
    out->total_kb = 16384;
    if (host_legacy_cleaned) {
        out->free_kb = 9832;
        out->legacy_count = 0;
        out->legacy_kb = 0;
    } else {
        out->free_kb = 9420;
        out->legacy_count = 3;
        out->legacy_kb = 412;
    }
    return true;
}
bool board_nand_tidies(void) { return getenv("FIGOS_HOST_TIDY") != NULL; }
int board_nand_clean_legacy(uint32_t *freed_kb)
{
    if (host_legacy_cleaned) {
        if (freed_kb) *freed_kb = 0;
        return 0;
    }
    host_legacy_cleaned = true;
    if (freed_kb) *freed_kb = 412;
    printf("@NAND clean count=3 freed_kb=412\n");
    return 3;
}

void host_text_line(void)            // (the console's `heap`)
{
    text_stats_t ts = { 0 };
    text_stats(&ts);
    printf("heap: %d glyphs, %zu KB of them in the newer half, %lu flips, %d layers of %zu KB\n", ts.glyphs, ts.glyph_arena_used / 1024, (unsigned long)ts.glyph_flips, ts.layers, ts.layer_bytes / 1024);
}
bool board_mem_stats(board_mem_stats_t *out)
{
    if (!out) return false;
    text_stats_t ts = { 0 };
    text_stats(&ts);
    const uint32_t total = 3584;   // simulate WP2's 3.5 MB figOS heap
    uint32_t used = 420 + (uint32_t)((ts.layer_bytes + ts.glyph_arena_used) / 1024);
    if (used >= total) used = total - 1;
    out->total_kb = total;
    out->used_kb = used;
    out->free_kb = total - used;
    if (getenv("FIGOS_HOST_FREE_KB")) { extern size_t host_heap_left(void); out->free_kb = (uint32_t)(host_heap_left() / 1024); out->used_kb = total - out->free_kb; }   // (a run with as little memory as a watch)
    out->largest_kb = out->free_kb;
    return true;
}

// --whole: a board that shows the frame itself (board_lcd_frame, as the CMF Watch Pro 2), and reads all of it, not only
// the area it was given: every frame's buffer must then be the whole picture. A pixel that changed outside the area is an
// error too: a board that takes only the area would miss it. Its LCDC cuts each channel to the panel's bits, no dither.
bool host_whole;
static void shown_check(void);
static bool host_moved;                          // the panel shows a transition: the next frame is all new
bool board_lcd_frame(const uint8_t *f, int x0, int y0, int x1, int y1)
{
    if (!host_whole) return false;
    shown_check();
    int bad = 0;
    for (int y = 0; y < FIG_H; y++) {
        const uint8_t *p = f + y * FIG_W * 3;
        for (int x = 0; x < FIG_W; x++, p += 3) {
            uint16_t v = (uint16_t)(p[0] >> 3 << 11 | p[1] >> 2 << 5 | p[2] >> 3);
            if (!host_moved && v != host_panel[y * FIG_W + x] && (x < x0 || x >= x1 || y < y0 || y >= y1)) bad++;
            host_panel[y * FIG_W + x] = v;
        }
    }
    if (host_moved && (x0 | y0 || x1 < FIG_W || y1 < FIG_H)) ESP_LOGE("host", "a part of a frame after a transition the board showed");
    host_moved = false;
    if (bad) ESP_LOGE("host", "%d px changed outside the area sent (%d,%d %d,%d)", bad, x0, y0, x1, y1);
    host_sent(0, 0, FIG_W, FIG_H);
    host_panel_bands++;
    host_panel_px += (x1 - x0) * (y1 - y0);
    return true;
}

// --moves: and it moves a transition's two pictures by itself, as the watch's composer does (boards/wp2/firmware/motion.rs
// has the maths; this is its picture in software, a pixel at a time).
bool host_moves;
bool board_moves(void) { return host_moves; }
bool board_diag(char *out, int n)        // as long as the watch's own (boards/wp2/board.c), the same each time
{
    if (!host_moves) return false;
    snprintf(out, n, "list 20 ms, 45 at worst, draw 13 send 3. CPU 187 MHz, loop 16, copy 41. Restart 3/0. Stock memory 1510 KB, lowest 1077. "
             "DE:on c3701 i1/12 t1/40 b88, 7+5 px. Moves 35.6 fps, gap 365 ms, 0 kept. Rows 412/68. Heap 424 KB, stack 9120. Frames lost 0/0, palms 1/0. "
             "Touches 12/8 14/10 9/6. No crash kept");
    return true;
}
static const uint8_t *px888(const uint8_t *f, int x, int y)
{
    static const uint8_t black[3];
    return x < 0 || y < 0 || x >= FIG_W || y >= FIG_H ? black : f + (y * FIG_W + x) * 3;
}
/// A list's row from its picture, as the watch's Display Engine scales it (here: the nearest pixel).
typedef struct { uint8_t *px; int pitch, w, h; const uint16_t *src; int spitch, sw, sh, alpha; } pic_t;
static pic_t pics[40];
static int npics;
static void put_picture(uint8_t *px, int pitch, int w, int h, const uint16_t *src, int spitch, int sw, int sh, int alpha)
{
    const uint32_t back = fig__picture_back(alpha);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        const uint16_t c = src[(y * 2 + 1) * sh / (h * 2) * spitch + (x * 2 + 1) * sw / (w * 2)];
        const uint8_t v[3] = { (uint8_t)((c >> 11) * 33 >> 2), (uint8_t)((c >> 5 & 63) * 65 >> 4), (uint8_t)((c & 31) * 33 >> 2) };
        uint8_t *p = px + y * pitch + x * 3;
        for (int k = 0; k < 3; k++) p[k] = (uint8_t)((v[k] * alpha + (int)(back >> (16 - 8 * k) & 255) * (255 - alpha)) / 255);
    }
}
// (put down late, as the watch's engine does: what is drawn on the frame too soon is under them, and a picture changed too soon shows)
bool board_picture(uint8_t *px, int pitch, int w, int h, const uint16_t *src, int spitch, int sw, int sh, int alpha, bool fresh)
{
    (void)fresh;
    if (!host_moves || npics == 40) return false;
    pics[npics++] = (pic_t){ px, pitch, w, h, src, spitch, sw, sh, alpha };
    return true;
}
bool board_pictures_done(void)
{
    for (int i = 0; i < npics; i++) { const pic_t *p = &pics[i]; put_picture(p->px, p->pitch, p->w, p->h, p->src, p->spitch, p->sw, p->sh, p->alpha); }
    npics = 0;
    return true;
}
bool board_pictures_room(void) { static int n; return !npics || ++n % 3 == 0; }
// A moving list's frames one after another, its pictures put down by the display (board.h board_band_t). What the watch does with them later is
// checked here: the bands leave nothing of the frame before on the glass, and a frame and its pictures stay as they were till the display is done with them.
bool board_bands(void) { return host_moves; }
bool board_live_lost(void) { return false; }
static board_bands_t shown_to;
static const uint8_t *shown_f;
static uint16_t shown_px[FIG_W * FIG_H];
uint32_t host_band_px, host_band_frames;
static void show_bands(const uint8_t *f, const board_bands_t *s, uint16_t *panel)
{
    #define PX(p) (uint16_t)((p)[0] >> 3 << 11 | (p)[1] >> 2 << 5 | (p)[2] >> 3)
    for (int i = 0; i < s->n; i++) {
        const board_band_t *b = &s->b[i];
        for (int y = b->y0; y < b->y1; y++) for (int x = b->x0; x < b->x1; x++) panel[y * FIG_W + x] = b->bare ? 0 : PX(f + (y * FIG_W + x) * 3);
        for (int y = 0; b->px && y < b->h; y++) for (int x = 0; x < b->w; x++) {
            const uint16_t c = b->px[(y * 2 + 1) * b->sh / (b->h * 2) * b->pitch + (((uint32_t)b->sw << 16) / b->w * (x * 2 + 1) / 2 >> 16)];
            panel[(b->y + y) * FIG_W + b->x + x] = (uint16_t)((c & 0xF81F) | (c >> 6 & 31) << 6 | (c >> 10 & 1) << 5);
        }
    }
    #undef PX
}
static int glass_diff(const uint16_t *a, const uint16_t *b)
{
    int bad = 0;
    for (int y = 0; y < FIG_H; y++) for (int x = 0; x < FIG_W; x++) {
        const int dx = 2 * x + 1 - FIG_W, dy = 2 * y + 1 - FIG_H;
        if (dx * dx + dy * dy < (FIG_W - 2) * (FIG_W - 2) && a[y * FIG_W + x] != b[y * FIG_W + x]) bad++;
    }
    return bad;
}
static void shown_check(void)                       // the display still had the last one till now
{
    static uint16_t t[FIG_W * FIG_H];
    if (!shown_to.n) return;
    memcpy(t, shown_px, sizeof t);
    show_bands(shown_f, &shown_to, t);
    shown_to.n = 0;
    const int bad = glass_diff(t, shown_px);
    if (bad) ESP_LOGE("host", "%d px of a frame changed while the display had it", bad);
}
bool board_live_frame(const uint8_t *f, const board_bands_t *s)
{
    static uint16_t t[FIG_W * FIG_H];
    if (!host_moves || !host_whole) return false;
    shown_check();
    if (!s || !s->n) { host_moved = true; board_lcd_frame(f, 0, 0, FIG_W, FIG_H); return true; }
    int px = 0, end = 0;
    for (int i = 0; i < s->n; i++) {
        const board_band_t *b = &s->b[i];
        if ((b->x0 | b->y0 | b->x1 | b->y1) & 1 || b->x0 < 0 || b->y0 < end || b->x1 > FIG_W || b->y1 > FIG_H || b->x1 <= b->x0 || b->y1 <= b->y0
            || (b->px && (b->x < b->x0 || b->y < b->y0 || b->x + b->w > b->x1 || b->y + b->h > b->y1 || b->sh < 2 || b->sw < 2)))
            ESP_LOGE("host", "band %d of %d is wrong: %d,%d %d,%d with a picture at %d,%d, %d x %d of %d x %d", i, s->n, b->x0, b->y0, b->x1, b->y1, b->x, b->y, b->w, b->h, b->sw, b->sh);
        end = b->y1;
        px += (b->x1 - b->x0) * (b->y1 - b->y0);
    }
    show_bands(f, s, host_panel);
    for (int i = 0; i < FIG_W * FIG_H; i++) { const uint8_t *p = f + i * 3; t[i] = (uint16_t)(p[0] >> 3 << 11 | p[1] >> 2 << 5 | p[2] >> 3); }
    show_bands(f, s, t);
    const int bad = glass_diff(t, host_panel);
    if (bad) ESP_LOGE("host", "%d px of another frame left on the glass", bad);
    host_moved = false;
    shown_to = *s; shown_f = f; memcpy(shown_px, host_panel, sizeof shown_px);
    host_sent(0, 0, FIG_W, FIG_H);
    host_panel_bands += s->n; host_panel_px += px;
    host_band_px += (uint32_t)px; host_band_frames++;
    return true;
}
void board_live_flat(void) { shown_to.n = 0; }
// (what the watch's shell counts of the composer's frames, surface.rs: here a frame is a call; no moving list)
uint32_t host_motion[2][4];
bool board_motion_stats(bool clear, uint32_t out[2][4])
{
    if (!host_moves) return false;
    memcpy(out, host_motion, sizeof host_motion);
    if (clear) memset(host_motion, 0, sizeof host_motion);
    return true;
}
static struct { const uint8_t *px; int x0, y0, x1, y1; } host_over;
bool board_move_over_busy(const uint8_t *px) { return host_moved && px == host_over.px; }
bool board_move_over(const uint8_t *px, int x0, int y0, int x1, int y1)
{
    if ((x0 | y0 | x1 | y1) & 1 || x0 < 0 || y0 < 0 || x0 >= x1 || y0 >= y1 || x1 > FIG_W || y1 > FIG_H) { ESP_LOGE("board", "board_move_over: %d %d %d %d", x0, y0, x1, y1); return false; }
    host_over = (__typeof__(host_over)){ px, x0, y0, x1, y1 };
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
        const uint8_t *p = px + ((y - y0) * FIG_W + x) * 3;
        host_panel[y * FIG_W + x] = (uint16_t)(p[0] >> 3 << 11 | p[1] >> 2 << 5 | p[2] >> 3);
    }
    return true;
}
void board_move(uint8_t *top, uint8_t *under, board_move_t how, float out, float speed, const float from[3])
{
    (void)speed;
    shown_check();
    static int64_t last;
    const int64_t at = esp_timer_get_time();
    const uint32_t gap = (uint32_t)((at - last) / 1000);
    if (!host_moved) host_motion[0][3]++;
    else { host_motion[0][1] += gap; if (gap > host_motion[0][2]) host_motion[0][2] = gap; }
    host_motion[0][0]++;
    last = at;
    host_moved = true;
    const float C = FIG_W / 2.0f, o = 1 - out;
    if (how == BOARD_MOVE_UP || how == BOARD_MOVE_BLIND) {
        const bool blind = how == BOARD_MOVE_BLIND;
        const int deep = blind ? ((int)from[0] + 1) & ~1 : FIG_H, up = (int)(deep * out) & ~1;
        const float dark = (blind ? 0.65f : 0.5f) * o;
        for (int y = 0; y < FIG_H; y++) for (int x = 0; x < FIG_W; x++) {
            const bool on = y + up < deep;
            const uint8_t *u = px888(under, x, y);
            const uint8_t *t = px888(top, x, y + up);
            int v[3];
            for (int i = 0; i < 3; i++) v[i] = on ? t[i] : (int)(u[i] * (1 - dark));
            host_panel[y * FIG_W + x] = (uint16_t)(v[0] >> 3 << 11 | v[1] >> 2 << 5 | v[2] >> 3);
        }
        return;
    }
    if (how == BOARD_MOVE_SIDE) {
        const int at = (int)(FIG_W * out) & ~1;
        for (int y = 0; y < FIG_H; y++) for (int x = 0; x < FIG_W; x++) {
            const uint8_t *p = x >= at ? px888(top, x - at, y) : px888(under, x - at + FIG_W, y);
            host_panel[y * FIG_W + x] = (uint16_t)(p[0] >> 3 << 11 | p[1] >> 2 << 5 | p[2] >> 3);
        }
        return;
    }
    float k = 1 - 0.2f * out, cx = C, cy = C, alpha = 1, dark = 0;
    if (how == BOARD_MOVE_PAGE) {
        cx += FIG_W * 1.15f * out;
        if (out < 0.75f) alpha = out <= 0.5f ? 1.0f : (0.75f - out) * 4.0f;
        else { alpha = 0; dark = (1.0f - out) * 4.0f; }
    } else if (how == BOARD_MOVE_GROW) {
        const float s = fmaxf(from[2] / C, 0.1f), g = fmaxf((o - 0.2f) / 0.8f, 0);
        k = s + (1 - s) * g; cx = from[0] + (C - from[0]) * g; cy = from[1] + (C - from[1]) * g;
        if (out <= 0.8f) alpha = 1.0f;
        else { alpha = 0; dark = o * 5.0f; }
    } else if (how == BOARD_MOVE_HOME) {
        k = 1 - 0.3f * out;
        if (out < 0.75f) alpha = out <= 0.25f ? 1.0f : (0.75f - out) * 2.0f;
        else { alpha = 0; dark = (1.0f - out) * 4.0f; }
    } else if (how == BOARD_MOVE_DRAWER) {
        cy += FIG_H * 0.55f * out; k = 1 - 0.1f * out;
        if (out < 0.8f) alpha = out <= 0.25f ? 1.0f : (0.8f - out) / 0.55f;
        else { alpha = 0; dark = (1.0f - out) * 5.0f; }
    } else if (how == BOARD_MOVE_DOWN) {
        cy += FIG_H * out; k = 1 - 0.12f * out;
        if (out < 0.75f) alpha = out <= 0.5f ? 1.0f : (0.75f - out) * 4.0f;
        else { alpha = 0; dark = (1.0f - out) * 4.0f; }
    } else {
        cx += FIG_W * out;
        if (out < 0.75f) alpha = out <= 0.5f ? 1.0f : (0.75f - out) * 4.0f;
        else { alpha = 0; dark = (1.0f - out) * 4.0f; }
    }
    if (dark > 1.0f) dark = 1.0f; else if (dark < 0.0f) dark = 0.0f;
    for (int y = 0; y < FIG_H; y++) for (int x = 0; x < FIG_W; x++) {
        int v[3] = { 0, 0, 0 };
        if (alpha > 0) {
            const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            const float b0 = (float)(y / 68 * 68), b1 = fminf(b0 + 68, FIG_H), far = cy < b0 ? b0 - cy : cy > b1 ? cy - b1 : 0, R = C * k;
            const bool on = fabsf(dy) < R && far < R && dx * dx < R * R - far * far;
            if (on) {
                const uint8_t *t = px888(top, (int)floorf(C + dx / k), (int)floorf(C + dy / k));
                for (int i = 0; i < 3; i++) v[i] = (int)(t[i] * alpha);
            }
        } else {
            const uint8_t *u = px888(under, x, y);
            for (int i = 0; i < 3; i++) v[i] = (int)(u[i] * (1 - dark));
        }
        host_panel[y * FIG_W + x] = (uint16_t)(v[0] >> 3 << 11 | v[1] >> 2 << 5 | v[2] >> 3);
    }
}

esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int cmd, const void *param, size_t size)
{
    (void)io; (void)cmd; (void)param; (void)size;
    return ESP_OK;
}

// core/qspi_io.c's counters (gfx.c's frame log reads them; the panel link isn't compiled here)
int64_t qspi_us_issue, qspi_us_wait;

// ----- board.h -----
int board_pclk_mhz = 40;
void board_init(void) {}
esp_lcd_panel_handle_t board_lcd(void) { return &the_panel; }
esp_lcd_panel_io_handle_t board_lcd_io(void) { return &the_io; }
int host_brightness = 100;               // (shots are darkened by it: the screen-off timer's dim shows)
void board_brightness(int pct) { host_brightness = pct; }
static uint8_t host_aod = 0;
static bool host_autobright = false;
int board_aod_get(void) { return (int)host_aod; }
int board_aod_set(uint8_t mode) { host_aod = mode % 3u; printf("@AOD mode=%u\n", (unsigned)host_aod); return (int)host_aod; }
int board_autobright_get(void) { return host_autobright ? 1 : 0; }
int board_autobright_set(bool on) { host_autobright = on; printf("@AB on=%d\n", host_autobright ? 1 : 0); return host_autobright ? 1 : 0; }
static int host_gestures = 1;                                                  // (as a watch whose own system left them on)
int board_gestures(int set)
{
    if (!fig_has(FIG_HW_VIBRATE)) return -1;
    if (set >= 0) { host_gestures = set; printf("@GESTURES on=%d\n", set); }
    return host_gestures;
}
bool host_ambient;                                                             // the scenario's `ambient on`: an always-on display
bool board_ambient(void) { return host_ambient; }
int board_lock_look(void) { return host_aod ? 2 : 0; }    // (`console aod 1|2`, or Settings: as boards/wp2, the always-on face at the lock)
void board_screen(bool on) { if (!on) memset(host_panel, 0, sizeof(uint16_t) * FIG_W * FIG_H); }   // asleep: dark
void board_pmu_longpress(bool on) { (void)on; }
void board_pmu_guard(void) {}
void board_power_off(void) { fprintf(stderr, "host: board_power_off() at t=%.3f (on the board: everything off)\n", host_now()); }
// A finger (`finger on` in a scenario, --sim-opt finger in the window): a contact patch, not a point. The controller
// reports the patch's centroid, which can't come within FINGER_RIM px of the glass's edge (the patch is cut by the
// bezel: a point past it reads at that radius), with a little jitter (±FINGER_JITTER px, from a random stream of its
// own so the apps' esp_random stays as it was). Both are estimates until the board's edges are traced (the profile's
// unverified.touch_edges). The touch is read once a frame, as on the board: with --pace at the board's 59.4, 29.7 or
// 19.8 Hz, otherwise 30 Hz.
#define FINGER_RIM 16.0f
#define FINGER_JITTER 1.5f
static uint32_t frng = 0x2545F491u;
static float jitter(void) { frng ^= frng << 13; frng ^= frng >> 17; frng ^= frng << 5; return ((frng & 0xFFFF) / 65535.0f * 2 - 1) * FINGER_JITTER; }
bool board_touch(int *x, int *y)
{
    if (!host_in.down) return false;
    double t = host_now();
    float k = host_in.t1 > host_in.t0 ? (float)((t - host_in.t0) / (host_in.t1 - host_in.t0)) : 1;
    k = k < 0 ? 0 : k > 1 ? 1 : k;
    float fx = host_in.x0 + (host_in.x1 - host_in.x0) * k, fy = host_in.y0 + (host_in.y1 - host_in.y0) * k;
    if (host_in.finger) {
        fx += jitter(); fy += jitter();
        float dx = fx - FIG_REF_C, dy = fy - FIG_REF_C, r = sqrtf(dx * dx + dy * dy), rmax = FIG_REF_C - FINGER_RIM;
        if (r > rmax) { fx = FIG_REF_C + dx * rmax / r; fy = FIG_REF_C + dy * rmax / r; }
    }
#if FIG_W != FIG_REF_W
    // scenarios and the window give the 466 reference space (fig_gfx.h); the touch chip gives panel pixels: the pixel
    // whose centre is nearest (the OS maps it back to the reference space)
    fx = (fx + 0.5f) * FIG_REF_K - 0.5f; fy = (fy + 0.5f) * FIG_REF_K - 0.5f;
#endif
    *x = (int)lroundf(fx);
    *y = (int)lroundf(fy);
    return true;
}
#if FIG_W == 240
// the 240 build's default device is the CrowPanel (its profile says the same: --profile crowpanel-1.28.json)
uint32_t host_caps = BOARD_CAP_TOUCH | BOARD_CAP_KNOB | BOARD_CAP_LEDS | BOARD_CAP_BOTTOM;
int host_led_n = 5;
#else
uint32_t host_caps = BOARD_CAP_TOUCH | BOARD_CAP_TOP | BOARD_CAP_BOTTOM | BOARD_CAP_IMU | BOARD_CAP_SPEAKER | BOARD_CAP_MIC |
                     BOARD_CAP_BATTERY | BOARD_CAP_POWER_OFF | BOARD_CAP_TE | BOARD_CAP_EMISSIVE;
int host_led_n;
#endif
uint8_t host_leds[3 * 16];
uint32_t board_caps(void) { return host_caps; }
// (no refreshes to count: the watch's loop, built here too, goes by its timer)
uint32_t board_te_count(int64_t *t_rise) { if (t_rise) *t_rise = 0; return 0; }
bool board_te_wait(int waiter, uint32_t n, int timeout_ms) { (void)waiter; (void)n; (void)timeout_ms; return false; }
int board_te_period_us(void) { return 0; }
const char *board_name(void) { return host_caps & BOARD_CAP_KNOB ? "Elecrow CrowPanel 1.28\" Rotary Display" : "Waveshare ESP32-S3 Touch AMOLED 1.75\""; }
int board_knob_take(void) { int n = host_in.knob; host_in.knob = 0; return n; }
bool board_knob_pressed(void) { return host_in.knob_down; }
int board_led_count(void) { return host_caps & BOARD_CAP_LEDS ? host_led_n : 0; }
void board_leds(const uint8_t *rgb, int n)
{
    if (n > host_led_n) n = host_led_n;
    if (n > 0) memcpy(host_leds, rgb, 3 * n);
}
void board_lcd_sync(void) {}
// the CrowPanel's knob press is its top button (the OS's input map: design/os/multi-size.md D2)
bool board_top(void) { return host_in.top || host_in.knob_down; }
bool board_bottom(void) { return host_in.bottom; }
bool board_accel(float *ax, float *ay, float *az) { *ax = host_in.ax; *ay = host_in.ay; *az = host_in.az; return true; }
// the IMU service's sensor (core/imu.c): the chip's axes, from the screen-axis readings the scenarios give (accel /
// tilt / shake), through the inverse of imu.c's own mapping: the simulator goes through the board's mapping and
// scenarios stay in screen axes
bool board_imu_read(float a[3], float g[3])
{
    extern void fig__imu_chip_from_screen(const float screen[3], float chip[3]);
    const float s[3] = { host_in.ax, host_in.ay, host_in.az };
    fig__imu_chip_from_screen(s, a);
    g[0] = g[1] = g[2] = 0;
    return true;
}
void board_imu_power(bool on) { (void)on; }
// a fall's samples: what `accel` was set to since the last read (each value once at least, however short), then what it is
double fig_now(void);
static struct { bool on; double at; int n; float g[64]; } shock;
static float host_g(void) { return sqrtf(host_in.ax * host_in.ax + host_in.ay * host_in.ay + host_in.az * host_in.az); }
void board_shock_watch(bool on) { shock.on = on; shock.n = 0; shock.at = fig_now(); }
void host_shock(void) { if (shock.on && shock.n < 64) shock.g[shock.n++] = host_g(); }
int board_shock_read(float *g, int max)
{
    int n = 0;
    if (!shock.on) return 0;
    while (n < shock.n && n < max) { g[n] = shock.g[n]; n++; }
    shock.n = 0;
    if (fig_now() - shock.at > 2) shock.at = fig_now() - 2;
    while (n < max && fig_now() - shock.at >= 1.0 / BOARD_SHOCK_HZ) { shock.at += 1.0 / BOARD_SHOCK_HZ; g[n++] = host_g(); }
    return n;
}
bool board_imu_present(void) { return host_caps & BOARD_CAP_IMU; }
int host_battery = 82; bool host_usb = false, host_charging = false;
int board_battery(bool *usb, bool *charging) { if (usb) *usb = host_usb; if (charging) *charging = host_charging; return host_battery; }
int board_battery_mv(void) { return 3700 + host_battery * 5; }
int board_wake_arm(void) { return 0; }
void *board_i2c(void) { return NULL; }
void board_wake_disarm(void) {}

// ----- the power service (core/pm.h) on the Mac: no locks, sleep or radio. The frame loop's wait with the screen off
// polls on the fake clock every 30 ms at most (as the board's loop did before it slept), so a scenario's tap or
// button, and its `open`/`home`, are seen without a kick; what runs while it's off (on_frame only when due, API 1.17)
// is the board's. -----
#include "pm.h"
void pm_init(void) {}
bool pm_enabled(void) { return true; }
void pm_screen(bool on) { (void)on; }
void pm_busy(pm_busy_t what, bool on) { (void)what; (void)on; }
bool pm_awake(void) { return true; }
void pm_kick(void) {}
bool pm_wait(int ms) { vTaskDelay(pdMS_TO_TICKS(ms < 0 || ms > 30 ? 30 : ms > 0 ? ms : 1)); return false; }
int64_t pm_woken_at(void) { return 0; }
void pm_sleep_stats(int64_t *us, uint32_t *n) { if (us) *us = 0; if (n) *n = 0; }
void pm_log(char what, float a, float b) { (void)what; (void)a; (void)b; }
int64_t pm_log_due(void) { return INT64_MAX; }
esp_codec_dev_handle_t board_speaker(void) { return NULL; }
esp_codec_dev_handle_t board_mic(void) { return NULL; }

float host_level = -1;
bool host_mic_dead;                      // `voice dead`: the mic is asked for and gives up a second later, as the watch's
// ----- audio.h: recording gives back a made-up clip as long as it ran (a tone at the `voice` level); nothing plays -----
static bool recording;
static int16_t *clip;
static double rec_t0;
static float recPeak;                    // the loudest `voice` while it ran: words, then quiet
extern double fig_now(void);
void audio_init(void) {}
void audio_volume(int pct) { (void)pct; }
void audio_rec_start(bool chime) { if (chime) host_sfx(FIG_SFX_START); recording = true; rec_t0 = fig_now(); recPeak = host_level; }
const int16_t *audio_rec_stop(size_t *n)
{
    *n = 0;
    if (!recording) return clip;
    recording = false;
    if (host_level > recPeak) recPeak = host_level;
    size_t k = (size_t)((fig_now() - rec_t0) * 16000);
    if (k > 16000 * 30) k = 16000 * 30;
    if (!clip) clip = malloc(16000 * 30 * sizeof *clip);
    if (!clip) return NULL;
    // FIGOS_SIM_MIC_WAV=clip.wav (16 kHz mono 16-bit PCM): what the microphone hears instead, whatever the length held
    const char *mw = getenv("FIGOS_SIM_MIC_WAV");
    FILE *wf = mw && *mw ? fopen(mw, "rb") : NULL;
    if (wf) {
        fseek(wf, 44, SEEK_SET);
        size_t got = fread(clip, sizeof *clip, 16000 * 30, wf);
        fclose(wf);
        *n = got;
        return clip;
    }
    // words a quarter second long with near-silence between (voice activity hears speech); `voice 0`: the room alone
    float amp = recPeak > 0 ? recPeak * 8000 : recPeak == 0 ? 20 : 2000;
    for (size_t i = 0; i < k; i++) clip[i] = (int16_t)(amp * ((i / 36) % 2 ? 1 : -1) * ((i / 4000) % 2 ? 1.0f : 0.05f));
    *n = k;
    return clip;
}
bool audio_recording(void) { if (recording && host_mic_dead && fig_now() - rec_t0 > 1) recording = false; return recording; }
void audio_play(const int16_t *s, size_t n) { (void)s; (void)n; }
void audio_play_end(void) {}
float audio_level(void) { if (host_level > recPeak) recPeak = host_level; return host_level; }
bool audio_speaking(void) { return false; }
void audio_tone(void) {}
int host_sfx_total;
char host_sfx_log[512];
void host_sfx(int kind)
{
    static const char *n[] = { "click", "start", "success", "failure", "armed", "notify", "alarm" };
    host_sfx_total++;
    size_t l = strlen(host_sfx_log);
    if (l < sizeof host_sfx_log - 16) snprintf(host_sfx_log + l, sizeof host_sfx_log - l, "%s%s", l ? " " : "", kind >= 0 && kind < 7 ? n[kind] : "?");
}
void fig_sfx(fig_sfx_t kind) { extern void fig__leds_sfx(int k); fig__leds_sfx(kind); if (!recording) host_sfx(kind); }
void fig_sfx_gain(fig_sfx_t kind, float gain) { (void)gain; extern void fig__leds_sfx(int k); fig__leds_sfx(kind); if (!recording) host_sfx(kind); }

// ----- settings.h, console.h -----
// (net.h: src/net_host.c)
bool settings_init(void) { return true; }
const char *settings_failure(void) { return ""; }
void settings_namespace(const char *ns) { (void)ns; }
// settings: kept in memory for the run (ssid set so quick settings show a network)
// (tour.done: the gesture tour isn't run at the start of every scenario; the scenario word "tour" starts it)
#define NKV 64
static struct { char k[32], v[64]; } kv[NKV] = { { "ssid", "Home-5G" }, { "tour.done", "1" } };
bool settings_get(const char *key, char *out, size_t n)
{
    for (int i = 0; i < NKV; i++) if (kv[i].k[0] && !strcmp(kv[i].k, key)) { snprintf(out, n, "%s", kv[i].v); return out[0] != 0; }
    if (n) out[0] = 0;
    return false;
}
// The simulator keeps them in a file (host_settings_file: key=value lines, NVS's stand-in), read at start and
// written on every set; the tests keep them in memory only.
const char *host_settings_file;
static void settings_save(void)
{
    if (!host_settings_file) return;
    FILE *f = fopen(host_settings_file, "w");
    if (!f) return;
    for (int i = 0; i < NKV; i++) if (kv[i].k[0]) fprintf(f, "%s=%s\n", kv[i].k, kv[i].v);
    fclose(f);
}
static void settings_put(const char *key, const char *value)
{
    int f = -1;
    for (int i = 0; i < NKV; i++) { if (kv[i].k[0] && !strcmp(kv[i].k, key)) { f = i; break; } if (!kv[i].k[0] && f < 0) f = i; }
    if (f < 0) return;
    snprintf(kv[f].k, sizeof kv[f].k, "%s", key); snprintf(kv[f].v, sizeof kv[f].v, "%s", value ? value : "");
}
static char secFile[600];
static void secret_load(void);
void host_settings_load(const char *path)
{
    host_settings_file = path;
    // the secret store sits beside it
    snprintf(secFile, sizeof secFile, "%s", path);
    char *sl = strrchr(secFile, '/');
#ifdef _WIN32
    char *bs = strrchr(secFile, '\\');               // (Windows paths: C:\Users\…\nvs.txt, never the current folder)
    if (bs && (!sl || bs > sl)) sl = bs;
#endif
    snprintf(sl ? sl + 1 : secFile, sizeof secFile - (size_t)(sl ? sl + 1 - secFile : 0), "secret.txt");
    secret_load();
    FILE *f = fopen(path, "r");
    if (!f) { settings_save(); return; }
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '='), *nl = strpbrk(line, "\r\n");
        if (nl) *nl = 0;
        if (!eq) continue;
        *eq = 0;
        settings_put(line, eq + 1);
    }
    fclose(f);
}
bool settings_set(const char *key, const char *value) { if (value && *value) logring_secret_setting(key, value); settings_put(key, value); settings_save(); return true; }
bool settings_get_in(const char *ns, const char *key, char *out, size_t n) { char k[32]; snprintf(k, sizeof k, "%s/%s", ns, key); return settings_get(k, out, n); }
bool settings_set_in(const char *ns, const char *key, const char *value) { char k[32]; snprintf(k, sizeof k, "%s/%s", ns, key); return settings_set(k, value); }
bool settings_erase_apps(void)
{
    for (int i = 0; i < NKV; i++) if (!strncmp(kv[i].k, "a.", 2)) kv[i].k[0] = kv[i].v[0] = 0;
    settings_save();
    return true;
}
int settings_keys(void (*each)(const char *key, void *ctx), void *ctx)
{
    int n = 0;
    for (int i = 0; i < NKV; i++) if (kv[i].k[0] && kv[i].v[0]) { if (each) each(kv[i].k, ctx); n++; }
    return n;
}
bool settings_erase_namespace(const char *ns)
{
    size_t l = strlen(ns);
    for (int i = 0; i < NKV; i++) if (!strncmp(kv[i].k, ns, l) && kv[i].k[l] == '/') kv[i].k[0] = kv[i].v[0] = 0;
    settings_save();
    return true;
}
int settings_count_namespace(const char *ns)
{
    size_t l = strlen(ns);
    int n = 0;
    for (int i = 0; i < NKV; i++) n += kv[i].k[0] && kv[i].v[0] && !strncmp(kv[i].k, ns, l) && kv[i].k[l] == '/';
    return n;
}
void settings_close(void) {}

// ----- secret.h: the system's secret store, in memory for the tests; in the simulator a file next to the settings
// (secret.txt, 0600: key=hex lines), so `figos sim --link` keeps its identity and pairings -----
#include <sys/stat.h>
#include "secret.h"
static struct { char k[16]; uint8_t v[1200]; int n; } sec[24];
static void secret_save(void)
{
    if (!secFile[0]) return;
    FILE *f = fopen(secFile, "w");
    if (!f) return;
    chmod(secFile, 0600);
    for (int i = 0; i < 24; i++) {
        if (!sec[i].k[0]) continue;
        fprintf(f, "%s=", sec[i].k);
        for (int j = 0; j < sec[i].n; j++) fprintf(f, "%02x", sec[i].v[j]);
        fprintf(f, "\n");
    }
    fclose(f);
}
static void secret_load(void)
{
    FILE *f = fopen(secFile, "r");
    if (!f) return;
    static char line[2600];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        for (int i = 0; i < 24; i++) {
            if (sec[i].k[0]) continue;
            snprintf(sec[i].k, sizeof sec[i].k, "%s", line);
            int n = 0; unsigned b;
            for (const char *h = eq + 1; n < (int)sizeof sec[i].v && sscanf(h, "%2x", &b) == 1; h += 2) sec[i].v[n++] = (uint8_t)b;
            sec[i].n = n;
            break;
        }
    }
    fclose(f);
}
int secret_get(const char *key, void *buf, size_t cap)
{
    for (int i = 0; i < 24; i++) if (sec[i].k[0] && !strcmp(sec[i].k, key)) { if ((size_t)sec[i].n > cap) return -1; memcpy(buf, sec[i].v, (size_t)sec[i].n); return sec[i].n; }
    return -1;
}
bool secret_set(const char *key, const void *buf, size_t n)
{
    if (n > sizeof sec[0].v) return false;
    int f = -1;
    for (int i = 0; i < 24; i++) { if (sec[i].k[0] && !strcmp(sec[i].k, key)) { f = i; break; } if (!sec[i].k[0] && f < 0) f = i; }
    if (f < 0) return false;
    snprintf(sec[f].k, sizeof sec[f].k, "%s", key);
    memcpy(sec[f].v, buf, n); sec[f].n = (int)n;
    secret_save();
    return true;
}
bool secret_erase(const char *key)
{
    for (int i = 0; i < 24; i++) if (sec[i].k[0] && !strcmp(sec[i].k, key)) { memset(&sec[i], 0, sizeof sec[i]); secret_save(); }
    return true;
}
volatile bool console_want_shot;
volatile bool console_poked;
volatile int console_want_rows[2];
volatile bool console_want_tone;
// The console runs on a task of its own, as on the board (core/console.c: "console", 6 KB, priority 3): a scenario's
// `console CMD ARGS` hands the line to it and waits until the command returns, so a command that changes screens itself
// (not through the frame loop) is caught (nav.c: the run stops). Before the OS starts it, a command runs on the caller.
static QueueHandle_t conQ;
static SemaphoreHandle_t conDone;
static struct { char cmd[64]; char a[960]; } conReq;
static void con_run(const char *cmd, const char *a);
static void con_task(void *arg)
{
    (void)arg;
    for (;;) {
        int one;
        xQueueReceive(conQ, &one, portMAX_DELAY);
        con_run(conReq.cmd, conReq.a);
        xSemaphoreGive(conDone);
    }
}
void console_start(void)
{
    conQ = xQueueCreate(1, sizeof(int));
    conDone = xSemaphoreCreateBinary();
    xTaskCreate(con_task, "console", 6144, NULL, 3, NULL);
}
static struct { const char *name; fig_console_fn fn; } cons[40];
static int ncons;
void fig_console_add(const char *name, fig_console_fn fn) { if (ncons < 40) { cons[ncons].name = name; cons[ncons].fn = fn; ncons++; } }
static const char *hsecrets[8] = { "pass" };
static int nhsecrets = 1;
void console_secret(const char *key) { if (nhsecrets < 8) hsecrets[nhsecrets++] = key; char v[100]; if (settings_get(key, v, sizeof v)) logring_secret_value(v); }
int console_secret_count(void) { return nhsecrets; }
const char *console_secret_at(int i) { return i >= 0 && i < nhsecrets ? hsecrets[i] : NULL; }
static void con_run(const char *cmd, const char *a) { for (int i = 0; i < ncons; i++) if (!strcmp(cons[i].name, cmd)) cons[i].fn(a, NULL); }
void host_console(const char *cmd, const char *a)
{
    if (!strcmp(cmd, "mem")) {   // the memory in use: all of the PSRAM (the model's: rtos.c), and the text's part of it
        text_stats_t ts = { 0 };
        text_stats(&ts);
        printf("@MEM %s: PSRAM %u KB free, internal %u KB free, text %u KB in %d layers\n", a && a[0] ? a : "now",
               (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
               (unsigned)(ts.layer_bytes / 1024), ts.layers);
        return;
    }
    if (!conQ) { con_run(cmd, a); return; }
    snprintf(conReq.cmd, sizeof conReq.cmd, "%s", cmd);
    snprintf(conReq.a, sizeof conReq.a, "%s", a ? a : "");
    int one = 1;
    xQueueSend(conQ, &one, portMAX_DELAY);       // the console task (priority 3) runs it now: the firmware's other tasks wait
    xSemaphoreTake(conDone, portMAX_DELAY);
}

// ----- the wall clock: 2026-10-17 15:37:00 UTC plus the fake clock (main sets TZ to UTC), so TimeText reads 3:37 -----
// The firmware may set it (sys/clock.c: by hand, `clock`, `time unset`): from then on it counts from what was set.
static bool wallSet;
static time_t wallBase;
static double wallAt;
void host_wall_set(time_t t) { wallBase = t; wallAt = host_now(); wallSet = true; }
time_t host_time(time_t *out)
{
    extern int host_realtime;
    if (wallSet) { time_t t = wallBase + (time_t)(host_now() - wallAt); if (out) *out = t; return t; }
    if (host_realtime) { time_t t = time(NULL); if (out) *out = t; return t; }   // the simulator: the Mac's clock
    time_t t = (time_t)1792251420 + (time_t)host_now();
    if (out) *out = t;
    return t;
}

// ----- what the watch measures by itself (sys/health_set.c): on, as the stock starts -----
int board_health_auto(int kind, int set)
{
    static int on[3] = { 1, 1, 1 };
    if (set >= 0 && on[kind] != set) { on[kind] = set; printf("health: automatic %s %s\n", kind == 0 ? "heart rate" : kind == 1 ? "oxygen" : "stress", set ? "on" : "off"); }
    return on[kind];
}
int board_health_age(void) { return 25; }
