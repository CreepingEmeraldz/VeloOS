#include "fig_os.h"
#include "gfx.h"
#include "shapes.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "board.h"
#include "settings.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_task_wdt.h"
#include "esp_system.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "mbedtls/base64.h"
#include "esp_rom_crc.h"
#include "console.h"
#include "shot_codec.h"

// The frame is 8 bits a channel (651 KB of PSRAM), so blending and gradients keep their precision; it becomes the
// panel's 16 bits only on the way out, with an ordered dither, so the tube's long gradients don't band. There are two:
// one is drawn while the other goes to the panel, from the second core.
typedef struct { int x0, y0, x1, y1; } rect_t;
static uint8_t *fbs[2], *fb;
static int cur;                          // the frame being drawn
// The board shows whole frames itself (board_lcd_frame), and may read all of one: it isn't cleared once sent but when it's
// drawn again, and a retained frame is drawn over what the panel shows (keep), so what's posted is always whole.
static bool board_frames;               // (set by the first send: known from the third frame on, see gfx_retain_ok)
static bool keep_next, keep;
static rect_t last_r;                   // what the last frame changed on the panel
static rect_t last_rs[8];               // the parts of it, when it was drawn as parts that may stand far apart (0: all of it)
static int last_n;
static int begun;                       // frames, to 2
static rect_t drawn[2];                  // what each frame has drawn on it (cleared before it's drawn again)
static rect_t now;
#define RAW_N 8
static rect_t raw[RAW_N];                // what writers touched outside the frame clip (gfx_retain clears it): a few boxes
static int nraw;
static bool fc_on;                       // gfx_frame_clip: every writer is clipped to fc
static rect_t fc;
static bool retain;                      // gfx_retain: this frame redraws only fc; the panel keeps the rest
volatile bool gfx_want_snap;            // the next gfx_end copies the frame for a screenshot                       // drawn on this frame so far
static bool all = true;
static int cov_y0 = 0, cov_y1 = FIG_H;   // gfx_cov_clip (panel px)
#if GFX_SCALED
static int cov_ry0 = 0, cov_ry1 = FIG_REF_H;   // what was asked for (reference px), for gfx_cov_clip_get
static rect_t fc_req;                    // the frame clip asked for (reference px), for gfx_frame_clip_get
#endif
static SemaphoreHandle_t idle[2];        // given when a frame has been sent and can be drawn again
static QueueHandle_t to_send;

#define BAND_LINES 8
static uint16_t *band[2];
static uint16_t *volatile shadow;        // `panel on`: every pixel sent, where it landed (PSRAM; the panel's memory as we wrote it)
// `burst`: the shadow copied after each EVERYth send, each with its time; the sender's, until `burst free`
static struct { uint16_t *frames; uint32_t *off; size_t cap, used; int64_t *at; int max, every, skip; volatile int n; volatile bool on; } bs;

/// `burst` keeps one whole frame, the newest, and for each frame before it what the next one changed: the frames differ in
/// a thin band, and whole frames left room for 2 with Wi-Fi up (dither makes them poor at run-length coding too). bs.frames
/// is the newest frame, then the changes: [index high, index low, count, count old pixels]. False: no room left.
#define BURST_PX (FIG_W * FIG_H)
static bool burst_keep(const uint16_t *p)
{
    uint16_t *cur = bs.frames;
    if (bs.n == 0) { memcpy(cur, p, BURST_PX * 2); bs.used = BURST_PX; bs.off[0] = BURST_PX; return true; }
    size_t o = bs.used;
    bs.off[bs.n] = (uint32_t)o;
    for (uint32_t i = 0; i < BURST_PX;) {
        if (p[i] == cur[i]) { i++; continue; }
        uint32_t e = i + 1;                       // a run, to the next 8 unchanged pixels (a new header costs 3)
        for (uint32_t same = 0; e < BURST_PX && e - i < 65535; e++) {
            if (p[e] == cur[e]) { if (++same >= 8) { e -= 7; break; } } else same = 0;
        }
        uint32_t n = e - i;
        if (o + 3 + n > bs.cap) {                 // full: this frame is dropped, and the newest frame must be the last one kept
            for (size_t q = bs.used; q < o;) {
                uint32_t qi = (uint32_t)bs.frames[q] << 16 | bs.frames[q + 1], qn = bs.frames[q + 2];
                memcpy(cur + qi, bs.frames + q + 3, qn * 2);
                q += 3 + qn;
            }
            return false;
        }
        bs.frames[o++] = (uint16_t)(i >> 16); bs.frames[o++] = (uint16_t)i; bs.frames[o++] = (uint16_t)n;
        memcpy(bs.frames + o, cur + i, n * 2); memcpy(cur + i, p + i, n * 2);
        o += n; i = e;
    }
    bs.used = o;
    return true;
}
static void burst_read(int k, uint16_t *out)
{
    memcpy(out, bs.frames, BURST_PX * 2);
    for (int j = bs.n - 1; j > k; j--) {          // back from the newest to frame k
        uint32_t o = bs.off[j], end = j + 1 < bs.n ? bs.off[j + 1] : (uint32_t)bs.used;
        while (o < end) {
            uint32_t i = (uint32_t)bs.frames[o] << 16 | bs.frames[o + 1], n = bs.frames[o + 2];
            memcpy(out + i, bs.frames + o + 3, n * 2);
            o += 3 + n;
        }
    }
}

#define GFX_REGIONS 12
typedef struct { int which; rect_t r; int64_t mark; int8_t nr; bool both, live; rect_t rs[GFX_REGIONS]; } send_t;   // nr > 0: send rs, not r; both: the other frame is free after it too
static rect_t *regs;                     // gfx_frame_region: this retained frame's regions, [GFX_REGIONS] (PSRAM)
static int nreg;
volatile int64_t gfx_mark_t0;            // set by the frame loop when a touch begins: that frame's send is logged
volatile int64_t gfx_send_us, gfx_send_px; volatile int gfx_sends;   // for the frame log: time in send_frame, pixels sent

// Where a send's time goes (the frame log, every 5 s): converting, clearing, in draw_bitmap (which first waits for the
// band before to go), the last wait; per band, and the time between sends finishing (what the eye sees as cadence).
typedef struct {
    int64_t conv, clear, draw, tail, wire_px; int bands, sends;
    int band_h[32];          // band totals, 25 us buckets
    int gap_h[64];           // between sends finishing, 1 ms buckets
    int64_t gap_sum, gap_sq; int gap_n, gap_max;
    int64_t begin_wait, ldraw, ldraw_max, px; int frames;
    int ahead, behind, te_missed;                          // sends started at once / after waiting for their window / untimed
} gfx_stats_t;
static int64_t t_begin, mark_queued;
volatile int64_t gfx_begin_wait_us;      // the last gfx_begin's wait for a free frame
bool gfx_stats_quiet_slow;
static gfx_stats_t *stp;                // in PSRAM: internal RAM is the scarce kind
#define st (*stp)
static int64_t last_start;

// Each band goes out by DMA while the next is filled. The panel driver sends a band's window (CASET/RASET) only after
// the band before it has gone, so once band n+1 is issued, band n's buffer is free; a no-op command at the end waits
// for the last one. (Counting the driver's on_color_trans_done instead lost one now and then, and the loop waited for
// ever.)
// RGB888 → RGB565 through tables with the dither built in: index = value + a centred offset (−4…+3 for red and blue's
// 8-step buckets, −2…+1 for green's 4-step ones), out = the 5/6-bit level already shifted into place and byte-swapped
// for the panel. Three lookups and two ORs a pixel (it was conversion, not the panel clock, that set the send time:
// 215 ns a pixel at 40 MHz and at 80). Centred, so black stays black (the old offsets were all positive and lifted it).
static uint16_t *TR, *TG, *TB;                       // [264] each in PSRAM, index v + 4
static const uint8_t bayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };

static void tables_init(void)
{
    if (!TR) {
        uint16_t *t = heap_caps_malloc(3 * 264 * sizeof *t, MALLOC_CAP_SPIRAM);
        if (!t) { ESP_LOGE("gfx", "no memory for dither tables"); return; }
        TR = t; TG = t + 264; TB = t + 528;
    }
    for (int i = 0; i < 264; i++) {
        int v = i - 4;
        int r = v < 0 ? 0 : v > 255 ? 255 : v;
        uint16_t pr = (r >> 3) << 11, pg = (r >> 2) << 5, pb = r >> 3;
        if (board_lcd_direct()) { TR[i] = pr; TG[i] = pg; TB[i] = pb; continue; }   // a panel in memory: native order
        TR[i] = (pr >> 8) | (pr << 8); TG[i] = (pg >> 8) | (pg << 8); TB[i] = (pb >> 8) | (pb << 8);
    }
}


// One row of the frame (RGB888 at src, absolute column x, row y) into w panel pixels at out.
volatile int gfx_conv_variant;           // which conversion: 0 the four-column loop; 2 by column (faster alone, slower in use: see performance.md)
static inline __attribute__((always_inline)) void conv_row_bytes(const uint8_t *src, uint16_t *out, int w, int x, int y)
{
    const uint8_t *bl = bayer[y & 3];
    // this row's offsets for the four columns of the pattern, as table bases (+4 centres the index)
    const uint16_t *tr[4], *tg[4], *tb[4];
    for (int c = 0; c < 4; c++) {
        int d = gfx_trunc ? 8 : bl[(x + c) & 3];        // (a frame with its dither in it already: 8 is no offset)
        tr[c] = TR + (d >> 1); tg[c] = TG + 2 + (d >> 2); tb[c] = TB + (d >> 1);
    }
    int i = 0;
    for (; i + 4 <= w; i += 4, src += 12) {
        out[0] = tr[0][src[0]] | tg[0][src[1]] | tb[0][src[2]];
        out[1] = tr[1][src[3]] | tg[1][src[4]] | tb[1][src[5]];
        out[2] = tr[2][src[6]] | tg[2][src[7]] | tb[2][src[8]];
        out[3] = tr[3][src[9]] | tg[3][src[10]] | tb[3][src[11]];
        out += 4;
    }
    for (; i < w; i++, src += 3) { int c = i & 3; *out++ = tr[c][src[0]] | tg[c][src[1]] | tb[c][src[2]]; }
}

// The same, one column of the 4 × 4 pattern at a time: each pass needs only its three table bases (the four-column
// loop had twelve, more than the registers, so the compiler kept reloading them), two pixels an iteration.
static inline __attribute__((always_inline)) void conv_row_cols(const uint8_t *src, uint16_t *out, int w, int x, int y)
{
    const uint8_t *bl = bayer[y & 3];
    for (int c = 0; c < 4 && c < w; c++) {
        int d = bl[(x + c) & 3];
        const uint16_t *tr = TR + (d >> 1), *tg = TG + 2 + (d >> 2), *tb = TB + (d >> 1);
        const uint8_t *s = src + 3 * c;
        uint16_t *o = out + c;
        int n = (w - c + 3) >> 2;               // pixels c, c + 4, c + 8, … below w
        for (; n >= 2; n -= 2, s += 24, o += 8) {
            o[0] = tr[s[0]] | tg[s[1]] | tb[s[2]];
            o[4] = tr[s[12]] | tg[s[13]] | tb[s[14]];
        }
        if (n) o[0] = tr[s[0]] | tg[s[1]] | tb[s[2]];
    }
}

void gfx__conv_row(const uint8_t *src, uint16_t *out, int w, int x, int y)
{
    if (gfx_conv_variant == 2) conv_row_cols(src, out, w, x, y);
    else conv_row_bytes(src, out, w, x, y);
}

__attribute__((weak)) uint16_t *board_lcd_row(int x0, int x1, int y) { (void)x0; (void)x1; (void)y; return NULL; }
__attribute__((weak)) bool board_lcd_direct(void) { return false; }
__attribute__((weak)) bool board_lcd_frame(const uint8_t *f, int x0, int y0, int x1, int y1) { (void)f; (void)x0; (void)y0; (void)x1; (void)y1; return false; }

static void send_frame(uint8_t *f, rect_t r)
{
    int x0 = r.x0 & ~1, y0 = r.y0 & ~1, x1 = (r.x1 + 1) & ~1, y1 = (r.y1 + 1) & ~1;   // the CO5300: even windows
    if (x1 > FIG_W) x1 = FIG_W & ~1;
    if (y1 > FIG_H) y1 = FIG_H & ~1;
    if (x0 >= x1 || y0 >= y1) return;
    int64_t tf = esp_timer_get_time();
    // (as it is: what changed is known before drawing, gfx_damage. Hashing the rows here to trim them cost the watch
    // ~16 ms of every full frame)
    if (board_lcd_frame(f, x0, y0, x1, y1)) {
        board_frames = true;                             // the board shows the frame as it is (gfx_begin clears it)
        st.draw += esp_timer_get_time() - tf; st.bands++; st.wire_px += (x1 - x0) * (y1 - y0);
        return;
    }
    int k = 0;
    const int rx0 = x0, rx1 = x1;
    for (int y = y0; y < y1;) {
        // bands on fixed 8-row boundaries (the first one cut short), so a row is sent with the same chord whatever
        // rectangle it's part of: what lands outside the glass is then the same as in a full send
        int yb = y & ~(BAND_LINES - 1), h = yb + BAND_LINES - y;
        if (h > y1 - y) h = y1 - y;
        // only the part of the band inside the round glass: the widest of its rows' chords (even-aligned), cut to the
        // rectangle being sent. A full frame is 21% fewer bytes
        int cx0 = FIG_W, cx1 = 0;
        for (int j = 0; j < BAND_LINES && yb + j < FIG_H; j++) { int a, b; shape_round_inset(yb + j, &a, &b); if (a < cx0) cx0 = a; if (b > cx1) cx1 = b; }
        x0 = (cx0 > rx0 ? cx0 : rx0) & ~1; x1 = ((cx1 < rx1 ? cx1 : rx1) + 1) & ~1;
        if (x1 > FIG_W) x1 = FIG_W & ~1;
        if (x0 >= x1) {                     // nothing of it inside the glass: cleared, not sent
            for (int j = 0; j < h; j++) memset(f + ((y + j) * FIG_W + rx0) * 3, 0, (rx1 - rx0) * 3);
            y += h;
            continue;
        }
        int w = x1 - x0;
        int64_t tb0 = esp_timer_get_time();
        uint16_t *out = band[k];
        bool direct = false;
        for (int j = 0; j < h; j++) {
            // a panel in memory takes the row where it's shown: no band, no copy
            uint16_t *to = board_lcd_row(x0, x1, y + j);
            if (to) direct = true; else to = out;
            gfx__conv_row(f + ((y + j) * FIG_W + x0) * 3, to, w, x0, y + j);
            if (shadow) memcpy(shadow + (y + j) * FIG_W + x0, to, w * 2);   // (`panel on`: what the wire carries)
            out += w;
            int64_t tc = esp_timer_get_time();
            // sent: this row of the frame goes back to black now, while it's in the cache (no separate clear pass)
            memset(f + ((y + j) * FIG_W + rx0) * 3, 0, (rx1 - rx0) * 3);   // the whole rectangle, outside the glass too
            int64_t td = esp_timer_get_time();
            st.clear += td - tc; st.conv -= td - tc;
        }
        int64_t tb1 = esp_timer_get_time();
        st.conv += tb1 - tb0;
        esp_err_t e = direct ? ESP_OK : esp_lcd_panel_draw_bitmap(board_lcd(), x0, y, x1, y + h, band[k]);
        if (e != ESP_OK) ESP_LOGE("gfx", "draw_bitmap %d,%d %d,%d: %s", x0, y, x1, y + h, esp_err_to_name(e));
        int64_t tb2 = esp_timer_get_time();
        st.draw += tb2 - tb1; st.bands++; st.wire_px += w * h;
        int hb = (int)((tb2 - tb0) / 25); st.band_h[hb > 31 ? 31 : hb]++;
        k ^= 1;
        y += h;
    }
    int64_t tn = esp_timer_get_time();
    board_lcd_sync();                                                    // returns once all is sent
    st.tail += esp_timer_get_time() - tn;
}

static int hist_pct(const int *h, int n, int total, float p)
{
    int want = (int)(total * p + 0.999f), c = 0;
    for (int i = 0; i < n; i++) { c += h[i]; if (c >= want) return i; }
    return n - 1;
}

volatile bool gfx_stats_hold;          // a measuring window (perf.c "pwin") is open: the periodic log leaves the counts alone
void gfx_log_stats_quiet(void) { memset(&st, 0, sizeof st); }

void gfx_log_stats(void) { if (!gfx_stats_hold) gfx_log_stats_now(); }

char gfx_speed[96];
#ifndef gfx_trunc
bool gfx_trunc;
#endif
void gfx_log_stats_now(void)
{
    gfx_stats_t s = st;
    memset(&st, 0, sizeof st);
    if (!s.sends) return;
    float n = s.sends;
    if (s.frames) ESP_LOGI("gfx", "loop: %d frames, drawing %.2f ms (max %.1f), waiting for a buffer %.2f ms, %.0fk px damaged a frame",
                           s.frames, s.ldraw / 1000.0 / s.frames, s.ldraw_max / 1000.0, s.begin_wait / 1000.0 / s.frames, s.px / 1000.0 / s.frames);
    ESP_LOGI("gfx", "send split per send: conv %.2f clear %.2f draw_bitmap %.2f tail %.2f ms; %d bands, %.0fk px on the wire",
             s.conv / n / 1000, s.clear / n / 1000, s.draw / n / 1000, s.tail / n / 1000, (int)(s.bands / n), s.wire_px / n / 1000);
    extern int64_t qspi_us_issue, qspi_us_wait;
    ESP_LOGI("gfx", "qspi per send: queueing %.2f ms, waiting %.2f ms", qspi_us_issue / n / 1000, qspi_us_wait / n / 1000);
    qspi_us_issue = qspi_us_wait = 0;
    ESP_LOGI("gfx", "band us p50 %d p95 %d max<%d", hist_pct(s.band_h, 32, s.bands, 0.5f) * 25 + 25,
             hist_pct(s.band_h, 32, s.bands, 0.95f) * 25 + 25, hist_pct(s.band_h, 32, s.bands, 1.0f) * 25 + 25);
    if (s.gap_n > 1) {
        double m = (double)s.gap_sum / s.gap_n, sd = sqrt((double)s.gap_sq / s.gap_n - m * m);
        if (s.ahead + s.behind + s.te_missed) ESP_LOGI("gfx", "refresh-timed sends: %d at once, %d waited for their window, %d with no window or no refresh edges", s.ahead, s.behind, s.te_missed);
        ESP_LOGI("gfx", "present interval ms: mean %.2f sd %.2f p50 %d p95 %d p99 %d max %.1f (n %d)", m / 1000, sd / 1000,
                 hist_pct(s.gap_h, 64, s.gap_n, 0.5f) + 1, hist_pct(s.gap_h, 64, s.gap_n, 0.95f) + 1,
                 hist_pct(s.gap_h, 64, s.gap_n, 0.99f) + 1, s.gap_max / 1000.0, s.gap_n);
        if (s.gap_n >= 20 && s.frames)
            snprintf(gfx_speed, sizeof gfx_speed, "A frame in %d ms (p95 %d), draw %d (max %d), send %d, n %d",
                     hist_pct(s.gap_h, 64, s.gap_n, 0.5f) + 1, hist_pct(s.gap_h, 64, s.gap_n, 0.95f) + 1,
                     (int)(s.ldraw / 1000 / s.frames), (int)(s.ldraw_max / 1000), (int)(s.draw / n / 1000), s.gap_n);
    }
}

// Sends are timed against the panel's refresh (its tearing-effect line, board.c), so a frame never lands half over the
// last one. Each refresh blanks for ~0.6 ms after its edge, then scans the rows top to bottom in the rest of the
// ~16.8 ms period. Writing rows y0…y1 in S (predicted from the last sends, with margin) is tear-free when, for some
// refresh k, the writes stay behind refresh k − 1's scan (it shows all of the old frame) and ahead of refresh k's (it
// shows all of the new): rows are written at an even rate, so it's enough to check the first and last row. The send
// starts at the earliest such moment: right away when it fits (a fast send just after an edge, or a slow one once
// the scan has passed its first row), otherwise when the next window opens. "te" 0 (setting) sends at once, as before.
volatile int gfx_te_mode = 1;
volatile int gfx_sent_px;                // the last send's pixels
volatile int64_t gfx_send_occ_us;        // the last send, from taking the frame to its end (the frame loop paces by it)
static float ns_px = 100;                // what a pixel of the damaged rectangle has been costing (predicts sends)
#ifndef HOST
// the send timer wakes the sender with a task notification (a semaphore cost ~90 B of internal RAM)
static TaskHandle_t sender_task;
static esp_timer_handle_t at_timer;
static void at_fire(void *arg) { xTaskNotifyGive(sender_task); }
static void wait_until(int64_t t)
{
    int64_t d = t - esp_timer_get_time();
    if (d < 50) return;
    esp_timer_stop(at_timer);                // (still armed if the last wait timed out)
    ulTaskNotifyTake(pdTRUE, 0);             // a stale wake from a wait that timed out
    esp_timer_start_once(at_timer, d);
    // a wake can come early (a stale notification): wait until the time is reached
    for (int i = 0; i < 4 && esp_timer_get_time() < t - 50; i++) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS((t - esp_timer_get_time()) / 1000 + 2));
}
#endif

__attribute__((weak)) bool board_live_frame(const uint8_t *f, const board_bands_t *bands) { (void)f; (void)bands; return false; }
__attribute__((weak)) bool board_bands(void) { return false; }
__attribute__((weak)) void board_live_flat(void) {}
__attribute__((weak)) uint32_t board_hw_timeouts(void) { return 0; }
__attribute__((weak)) bool board_live_lost(void) { return false; }
static const board_bands_t *dir_bands(int which);
static void dir_refused(int which);

static void sender(void *arg)
{
    send_t job;
    int held = -1;                           // the live frame the display keeps
#ifndef HOST
    sender_task = xTaskGetCurrentTaskHandle();
    const esp_timer_create_args_t ta = { .callback = at_fire, .name = "send-at" };
    esp_timer_create(&ta, &at_timer);
#endif
    for (;;) {
        xQueueReceive(to_send, &job, portMAX_DELAY);
        int px = (job.r.x1 - job.r.x0) * (job.r.y1 - job.r.y0);
        int64_t edge = 0;
        int64_t got = esp_timer_get_time();
#ifndef HOST
        if (gfx_te_mode && px > 0) {
            int64_t e;
            board_te_count(&e);
            int P = board_te_period_us();
            if (P > 0 && got - e < 3 * P) {
                const int blank = 620, scan = P - blank, margin = 200;
                int64_t S = (int64_t)(ns_px * px * 1.15f / 1000) + 300;
                int64_t r0 = blank + (int64_t)job.r.y0 * scan / FIG_H, r1 = blank + (int64_t)job.r.y1 * scan / FIG_H;
                int64_t start = -1;
                for (int k = 0; k < 4 && start < 0; k++) {
                    int64_t ek = e + (int64_t)k * P;
                    int64_t lo = got, v;
                    if ((v = ek - P + r0) > lo) lo = v;           // behind refresh k − 1 at the first row
                    if ((v = ek - P + r1 - S) > lo) lo = v;       // … and at the last
                    int64_t hi = ek + r0;                         // ahead of refresh k at the first row
                    if ((v = ek + r1 - S) < hi) hi = v;           // … and at the last
                    if (lo + margin <= hi - margin) start = lo + margin;
                }
                if (start < 0) { start = got; st.te_missed++; }  // longer than any window: as soon as possible
                else if (start - got > 300) st.behind++; else st.ahead++;
                wait_until(start);
                edge = e;
            } else st.te_missed++;
        }
#endif
        int64_t t0 = esp_timer_get_time();
        if (last_start && t0 - last_start < 1000000) {
            int g = (int)(t0 - last_start);
            st.gap_sum += g; st.gap_sq += (int64_t)g * g; st.gap_n++; if (g > st.gap_max) st.gap_max = g;
            st.gap_h[g / 1000 > 63 ? 63 : g / 1000]++;
        }
        last_start = t0;
        bool keeps = job.live && board_live_frame(fbs[job.which], dir_bands(job.which));
        if (job.live && !keeps) dir_refused(job.which);
        if (keeps) { }
        else if (job.nr > 0) for (int k = 0; k < job.nr; k++) send_frame(fbs[job.which], job.rs[k]);   // a frame of regions
        else send_frame(fbs[job.which], job.r);
        int64_t t1 = esp_timer_get_time();
        gfx_send_us += t1 - t0;
        { extern volatile bool fig__perf_on; extern volatile int64_t gfx__perf_send_us; if (fig__perf_on) gfx__perf_send_us = t1 - t0; }
        gfx_send_px += px;
        gfx_sends++;
        if (px > 20000) ns_px = ns_px * 0.8f + 0.2f * (t1 - t0) * 1000.0f / px;
        gfx_send_occ_us = t1 - got;
        gfx_sent_px = px;
        if (job.mark) {
            // the frame drawn from the touch's first sample: when it was queued, when its send started (at or after the
            // refresh edge), and when the scan shows its first changed row (ahead: as the row is written; behind: one
            // period after the scan passed it)
            int P = 16825;
#ifndef HOST
            if (board_te_period_us() > 0) P = board_te_period_us();
#endif
            const int blank = 620, scan = P - blank;
            int64_t row = edge ? edge + blank + (int64_t)job.r.y0 * scan / FIG_H : t0;
            while (edge && row < t0) row += P;
            ESP_LOGI("gfx", "touch to photon: sampled +0, queued +%.1f, send starts +%.1f, its first row on the glass ~+%.1f ms (rect y %d-%d)",
                     (mark_queued - job.mark) / 1000.0, (t0 - job.mark) / 1000.0, (row - job.mark) / 1000.0, job.r.y0, job.r.y1);
        }
        st.sends++;
        if (bs.on && job.r.x0 < job.r.x1 && ++bs.skip >= bs.every) {
            bs.skip = 0;
            if (!burst_keep(shadow)) bs.on = false;      // full: it ends with what it has
            else {
                bs.at[bs.n] = esp_timer_get_time();
                if (bs.n + 1 >= bs.max) bs.on = false;
                bs.n++;
            }
        }
        if (!keeps) xSemaphoreGive(idle[job.which]);
        if (held >= 0 && held != job.which) xSemaphoreGive(idle[held]);
        held = keeps ? job.which : -1;
        if (job.both) xSemaphoreGive(idle[job.which ^ 1]);
    }
}

// What changed, by tiles (gfx.h, gfx_op): the frame's hash again for each of TN × TN tiles, each of only the calls whose
// box reaches it. Two frames' tiles compared say where they differ, and only that is drawn and sent (gfx_damage).
#define TN GFX_DAMAGE_MAX
typedef struct { uint32_t t[TN * TN], wide; } tiles_t;   // wide: what was hashed with no box, so it may be anywhere
static tiles_t *tiles;                   // [2], PSRAM: the panel's frame's (tl_panel) and this pass's
static int tl_panel;
static bool tl_valid;                    // the panel's tiles describe what it shows
static bool panel_valid;                 // panel_hash describes the panel
static bool tl_no;                       // this pass drew part of itself under a clip of its own (nav's rows): no tiles

void gfx_init(void)
{
    for (int i = 0; i < 2; i++) {
        uint8_t *raw = heap_caps_calloc(1, FIG_W * FIG_H * 3 + 63, MALLOC_CAP_SPIRAM);
        fbs[i] = raw ? (uint8_t *)(((uintptr_t)raw + 63) & ~(uintptr_t)63) : NULL;   // (a GPU's target starts on 64 bytes; never freed)
        band[i] = heap_caps_malloc(FIG_W * BAND_LINES * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        idle[i] = xSemaphoreCreateBinary();
        xSemaphoreGive(idle[i]);
        drawn[i] = (rect_t){ 0, 0, 0, 0 };
    }
    fb = fbs[0];
    stp = heap_caps_calloc(1, sizeof *stp, MALLOC_CAP_SPIRAM);
    if (!stp) stp = calloc(1, sizeof *stp);
    tables_init();
    tiles = heap_caps_calloc(2, sizeof *tiles, MALLOC_CAP_SPIRAM);   // (no room: whole frames)
#ifndef HOST
    char tv[4] = "";
    if (settings_get("te", tv, sizeof tv) && tv[0] == '0') gfx_te_mode = 0;
#endif
    to_send = xQueueCreate(1, sizeof(send_t));
    // above the tube's strips on the second core: it wakes for each band and keeps the panel's DMA fed
    xTaskCreatePinnedToCore(sender, "send", 4096, NULL, 6, NULL, 1);
    { extern void gfx_capture_init(void); gfx_capture_init(); }
}

static bool strip_on;
static void pics_settle(void), pics_feed(void);
static int nsent, nout;
static bool dir_on, op_boxed;            // (below, with the pictures)
static void dir_flat(void), dir_under(rect_t r), dir_bake(void), dir_release(void);
uint8_t *gfx_rgb(void)
{
    pics_settle();
    if (dir_on && !op_boxed) dir_flat();    // (it didn't say where it draws)
    return fb;
}
bool gfx__on_frame(void) { return fb == fbs[0] || fb == fbs[1]; }
const uint8_t *gfx_shown(void) { dir_bake(); return board_frames ? fbs[cur ^ 1] : NULL; }
uint8_t *gfx__frame(int i) { return fbs[i & 1]; }

void gfx_invalidate(void) { all = true; }

// ----- a transition the board shows (gfx.h gfx_move) -----
__attribute__((weak)) bool board_moves(void) { return false; }
__attribute__((weak)) void board_move(uint8_t *top, uint8_t *under, board_move_t how, float out, float speed, const float from[3]) { (void)from; (void)top; (void)under; (void)how; (void)out; (void)speed; }
static bool move_next, moving;           // fbs[cur] kept back by gfx_end, fbs[cur ^ 1] the panel's; both idle taken
void gfx_move_next(void) { gfx_live_end(); move_next = true; }
bool gfx_moving(void) { return moving; }
void gfx_move(int how, bool fresh_top, float out, float speed, const float from[3]) { board_move(fbs[fresh_top ? cur : cur ^ 1], fbs[fresh_top ? cur ^ 1 : cur], (board_move_t)how, out, speed, from); }
// What stays over two pages that slide (gfx.h gfx_move_over): its rows, the pages under them as they are now, and it drawn on them. Two of
// them, for the display reads one.
__attribute__((weak)) bool board_move_over(const uint8_t *px, int x0, int y0, int x1, int y1) { (void)px; (void)x0; (void)y0; (void)x1; (void)y1; return false; }
__attribute__((weak)) bool board_move_over_busy(const uint8_t *px) { (void)px; return false; }
static bool hz_hold, op_any, probing;
static uint8_t *over_px[2];              // PSRAM, while pages move and a little after
static int over_rows, over_idle;
/// Drawn into the rows y0… of the glass at px, as if they were the frame's.
static void rows_draw(uint8_t *px, int y0, void (*draw)(void))
{
    uint8_t *const was_fb = fb;
    const rect_t was = now;
    const int raws = nraw, c0 = cov_y0, c1 = cov_y1;
    const bool any = op_any, on = strip_on, held = hz_hold, pr = probing;
    strip_on = hz_hold = true; probing = false;
    fb = (uint8_t *)((uintptr_t)px - (uintptr_t)y0 * FIG_W * 3);
    shape_clip_reset(); cov_y0 = 0; cov_y1 = FIG_H;
    gfx__frame_clip_set_px(0, y0, FIG_W, FIG_H);
    draw();
    gfx_frame_clip_off();
    shape_clip_reset();
    fb = was_fb; now = was; nraw = raws; op_any = any; strip_on = on; hz_hold = held; probing = pr; cov_y0 = c0; cov_y1 = c1;
}
static bool over_free(void)
{
    if (moving || !over_rows || (over_px[0] && board_move_over_busy(over_px[0])) || (over_px[1] && board_move_over_busy(over_px[1]))) return false;
    for (int k = 0; k < 2; k++) { heap_caps_free(over_px[k]); over_px[k] = NULL; }
    over_rows = 0;
    return true;
}
bool gfx_move_over(bool fresh_top, float out, int x0, int x1, int y0, void (*draw)(void))
{
    if (!moving) return false;
    x0 &= ~1; y0 &= ~1; x1 = (x1 + 1) & ~1;
    over_idle = 0;
    if (over_rows && over_rows != FIG_H - y0) return false;
    over_rows = FIG_H - y0;
    int k = -1;
    for (int i = 0; i < 2; i++) {
        if (!over_px[i] && !(over_px[i] = heap_caps_malloc((size_t)over_rows * FIG_W * 3, MALLOC_CAP_SPIRAM))) continue;
        if (!board_move_over_busy(over_px[i])) { k = i; break; }
    }
    if (k < 0) return false;
    const int at = (int)(FIG_W * (out < 0 ? 0 : out > 1 ? 1 : out)) & ~1, mid = at < x0 ? x0 : at > x1 ? x1 : at;
    const uint8_t *right = fbs[fresh_top ? cur : cur ^ 1], *left = fbs[fresh_top ? cur ^ 1 : cur];
    for (int y = y0; y < FIG_H; y++) {
        uint8_t *o = over_px[k] + (y - y0) * FIG_W * 3;
        memcpy(o + x0 * 3, left + (y * FIG_W + x0 - at + FIG_W) * 3, (size_t)(mid - x0) * 3);
        memcpy(o + mid * 3, right + (y * FIG_W + mid - at) * 3, (size_t)(x1 - mid) * 3);
    }
    rows_draw(over_px[k], y0, draw);
    return board_move_over(over_px[k], x0, y0, x1, FIG_H);
}
void gfx_move_mark(bool landed, int y0, bool anew, void (*draw)(void))
{
    if (!moving) return;
    uint8_t *px = fbs[landed ? cur : cur ^ 1] + y0 * FIG_W * 3;
    if (anew) memset(px, 0, (size_t)(FIG_H - y0) * FIG_W * 3);
    rows_draw(px, y0, draw);
}
void gfx_move_end(bool landed)
{
    if (!moving) return;
    moving = false;
    const rect_t whole = { 0, 0, FIG_W, FIG_H };
    // whole: the panel shows the two wherever they were
    send_t job = { .which = landed ? cur : cur ^ 1, .r = whole, .both = true };
    xQueueSend(to_send, &job, portMAX_DELAY);
    last_r = whole; last_n = 0;
    if (landed) cur ^= 1;
    else { all = true; panel_valid = tl_valid = false; }        // (the hash and the tiles are the kept frame's)
}
// ----- frames one after another (gfx.h gfx_live_next) -----
static bool live_next, live;             // fbs[cur ^ 1] stays with the display
// Which engine puts a moving list's pictures. The GPU places them between pixels; which of the two is quicker no simulator can say, so the
// watch finds out: a motion with one, the next with the other, till each had RACE_N frames that drew no picture on the way.
#define RACE_N 80
gfx_race_t gfx_race;
static bool gpu_on;                      // this motion's pictures go to the GPU
static int race_put;                     // pictures put in this frame
#define GPU_MAY (gfx_gpu_pics && !(gfx_race.done && !gfx_race.gpu))
void gfx_live_next(bool on)
{
    if (on && !live && !live_next) gpu_on = gfx_gpu_pics && (gfx_race.done ? gfx_race.gpu : gfx_race.n[1] <= gfx_race.n[0]);
    live_next = on;
}
bool gfx_live(void) { return live; }
void gfx_live_end(void)
{
    if (!live) return;
    live = false;
    dir_bake();
    last_r = (rect_t){ 0, 0, FIG_W, FIG_H }; last_n = 0;
    send_t job = { .which = cur ^ 1, .r = last_r };
    xQueueSend(to_send, &job, portMAX_DELAY);
}

/// The round glass's corners go black: a zoom out shows them.
static void corners_black(uint8_t *f)
{
    for (int y = 0; y < FIG_H; y++) {
        int a, b; shape_round_inset(y, &a, &b);
        memset(f + y * FIG_W * 3, 0, a * 3); memset(f + (y * FIG_W + b) * 3, 0, (FIG_W - b) * 3);
    }
}

// ----- retained frames (gfx.h: a screen's moving part, API 1.9) -----

void gfx_frame_clip(int x0, int y0, int x1, int y1)
{
#if GFX_SCALED
    fc_req = (rect_t){ x0 < 0 ? 0 : x0, y0 < 0 ? 0 : y0, x1 > FIG_REF_W ? FIG_REF_W : x1, y1 > FIG_REF_H ? FIG_REF_H : y1 };
    x0 = (int)floorf(gfx_px(x0)); y0 = (int)floorf(gfx_px(y0)); x1 = (int)ceilf(gfx_px(x1)); y1 = (int)ceilf(gfx_px(y1));
#endif
    gfx__frame_clip_set_px(x0, y0, x1, y1);
}
void gfx__frame_clip_set_px(int x0, int y0, int x1, int y1)
{
    // on even pixels, as the panel takes its windows (send_frame): everything sent is drawn
    x0 &= ~1; y0 &= ~1; x1 = (x1 + 1) & ~1; y1 = (y1 + 1) & ~1;
    fc = (rect_t){ x0 < 0 ? 0 : x0, y0 < 0 ? 0 : y0, x1 > FIG_W ? FIG_W : x1, y1 > FIG_H ? FIG_H : y1 };
    if (fc.x1 < fc.x0) fc.x1 = fc.x0;
    if (fc.y1 < fc.y0) fc.y1 = fc.y0;
    fc_on = tl_no = true;
    shape__clip_apply();
}
void gfx_frame_clip_off(void) { fc_on = false; shape__clip_apply(); }
bool gfx__frame_clip_px(int *x0, int *y0, int *x1, int *y1)
{
    if (!fc_on) return false;
    *x0 = fc.x0; *y0 = fc.y0; *x1 = fc.x1; *y1 = fc.y1;
    return true;
}
bool gfx_frame_clip_get(int *x0, int *y0, int *x1, int *y1)
{
#if GFX_SCALED
    if (!fc_on) return false;
    *x0 = fc_req.x0; *y0 = fc_req.y0; *x1 = fc_req.x1; *y1 = fc_req.y1;
    return true;
#else
    return gfx__frame_clip_px(x0, y0, x1, y1);
#endif
}
void gfx_retain(void) { if (fc_on || nreg) retain = true; }
void gfx_retain_next(void) { keep_next = true; }
static int ring_r, ring_box[4];          // gfx_ring_next: the next frame's (0: none)
bool gfx_ring_ok(void) { return board_frames && !GFX_SCALED; }
void gfx_ring_next(int r, const int box[4]) { keep_next = true; ring_r = r; memcpy(ring_box, box, sizeof ring_box); }
static void clear_rect(rect_t r);
static void clear_part(int x0, int y, int x1) { memset(fb + (y * FIG_W + x0) * 3, 0, (x1 - x0) * 3); }
static void dither_part(int x0, int y, int x1) { gfx__dither(fb, x0, y, x1, y + 1); }
/// What a ring's frame redraws, a row at a time: outside the circle, and the box.
static void ring_rows(void (*part)(int x0, int y, int x1))
{
    const int bx0 = ring_box[0] < 0 ? 0 : ring_box[0], bx1 = ring_box[2] > FIG_W ? FIG_W : ring_box[2];
    for (int y = 0; y < FIG_H; y++) {
        const int dy = 2 * y + 1 - FIG_H, q = 4 * ring_r * ring_r - dy * dy;     // (in half pixels, to the row's middle)
        const int in = q > 0 ? (int)(sqrtf((float)q) / 2) : 0;                   // how far each side of the middle it keeps
        part(0, y, FIG_W / 2 - in);
        part(FIG_W / 2 + in, y, FIG_W);
        if (y >= ring_box[1] && y < ring_box[3] && bx0 < bx1) part(bx0, y, bx1);
    }
}
/// The frame clip now is one of this retained frame's regions (os.c: a screen's moving parts, .moving_boxes): each is
/// drawn under its own clip, after this, and gfx_end sends each on its own (the panel keeps what's between them).
void gfx_frame_region(void)
{
    if (!regs) regs = heap_caps_calloc(GFX_REGIONS, sizeof(rect_t), MALLOC_CAP_SPIRAM);
    if (regs && fc_on && nreg < GFX_REGIONS) regs[nreg++] = fc;
    if (keep) clear_rect(fc);
}

// ----- the frame's hash (gfx.h, "unchanged frames are not drawn or sent") -----

static uint32_t hz;                      // the running hash of what this pass draws
static bool hz_dirty;                    // something drew that the hash can't describe
static bool probing;
static uint32_t panel_hash;              // the hash of the frame last sent (what the panel shows)
static bool last_stable;                 // the last frame drawn equalled the one before it
volatile int gfx_skipped;
bool gfx_skip_off;

static bool hz_hold;                     // gfx_hash_hold: a token stands for what's drawn now

static bool tl_commit;                   // the frame being drawn is a gfx_damage's: its hash and tiles are its probe's
static uint32_t probe_hz;
static bool op_any;                      // this pass had one
static bool op_on;                       // between gfx_op and gfx_op_skip
static rect_t op_r;                      // its box
static uint32_t op_h, st_h[GFX_STATES];  // its hash; the clips' it's drawn under
static int st_on = -1;

static inline uint32_t mix(uint32_t h, uint32_t w) { h = (h ^ w) * 16777619u; return h ^ h >> 15; }
static inline void hz_word(uint32_t w)
{
    if (op_on) { op_h = mix(op_h, w); return; }
    hz = mix(hz, w);
    if (st_on >= 0) st_h[st_on] = mix(st_h[st_on], w);
    else if (tiles) { uint32_t *q = &tiles[tl_panel ^ 1].wide; *q = mix(*q, w); }
}
void gfx_state(int which)
{
    if (hz_hold) return;
    st_on = which;
    if (st_on >= 0) st_h[st_on] = 0;
}
void gfx_op(float x0, float y0, float x1, float y1)
{
    // three pixels more each side: antialiasing, and what rounds outward (NaN: that side's edge)
    const float lo = -8, hx = FIG_W + 8, hy = FIG_H + 8;
    op_r.x0 = (int)(x0 > lo ? x0 < hx ? x0 : hx : lo) - 3; op_r.y0 = (int)(y0 > lo ? y0 < hy ? y0 : hy : lo) - 3;
    op_r.x1 = (int)(x1 < hx ? x1 > lo ? x1 : lo : hx) + 4; op_r.y1 = (int)(y1 < hy ? y1 > lo ? y1 : lo : hy) + 4;
    op_h = 2166136261u;
    op_on = op_any = true;
}
bool gfx_op_skip(void)
{
    op_boxed = op_on;
    if (!op_on) return probing;
    op_on = false;
    if (!hz_hold) {
        uint32_t h = op_h;
        hz = mix(hz, h);
        if (tiles) {
            for (int i = 0; i < GFX_STATES; i++) h = mix(h, st_h[i]);
            int x0 = op_r.x0 < 0 ? 0 : op_r.x0, y0 = op_r.y0 < 0 ? 0 : op_r.y0;
            int x1 = op_r.x1 > FIG_W ? FIG_W : op_r.x1, y1 = op_r.y1 > FIG_H ? FIG_H : op_r.y1;
            if (x0 < x1 && y0 < y1) {
                x0 = x0 * TN / FIG_W; x1 = (x1 - 1) * TN / FIG_W; y0 = y0 * TN / FIG_H; y1 = (y1 - 1) * TN / FIG_H;
                for (int y = y0; y <= y1; y++) {
                    uint32_t *q = tiles[tl_panel ^ 1].t + y * TN;
                    for (int x = x0; x <= x1; x++) q[x] = mix(q[x], h);
                }
            }
        }
    }
    if (probing || (fc_on && (op_r.x1 <= fc.x0 || op_r.x0 >= fc.x1 || op_r.y1 <= fc.y0 || op_r.y0 >= fc.y1))) return true;
    if (strip_on) { if (nsent < nout) pics_feed(); }
    else { pics_settle(); if (dir_on) dir_under(op_r); }
    return false;
}

// ----- pictures of what moves (gfx.h gfx_sprite) -----
__attribute__((weak)) bool board_picture(uint8_t *px, int pitch, int w, int h, const uint16_t *src, int spitch, int sw, int sh, int alpha, bool fresh) { (void)spitch; (void)fresh; (void)px; (void)pitch; (void)w; (void)h; (void)src; (void)sw; (void)sh; (void)alpha; return false; }
__attribute__((weak)) void board_pictures_begin(uint8_t *px, size_t n) { (void)px; (void)n; }
__attribute__((weak)) bool board_pictures_done(void) { return true; }
__attribute__((weak)) bool board_pictures_room(void) { return true; }
#define SPRITES 32
#define SPR_STEP 52                                 // rows of one drawn ahead at a time: half a list's row
#define SPR_QUICK 34                                // … while the frames come at every refresh: a third
#define SPR_STEP_PX (414 * SPR_STEP)                // and a moving frame's share of pixels: that, or the grid's icons two or three whole
#define SPRITE_ROOM ((size_t)414 * 104 * 8 * 2)     // bytes at most: what the glass holds of a list's rows, and some each way (the rest: packed, below)
// kept free while pictures wait at rest. (An allocation that finds nothing takes them back, gfx_sprites_give. With 320, half
// of the grid's icons had no room on the watch and were drawn in a scroll's first frame: 133 ms)
#define SPRITE_MORE ((size_t)1000 * 1024)           // … and while there is this much left after it, past that: the grid's fourteen lines were ten pictures, made again each way
#define SPRITE_MORE_KB 170
#define SPRITE_SPARE_KB 128
// and in a motion (at 23 KB the texts' memory went, and rows were drawn again in every frame: a watch's report of 0x1003B)
#define SPRITE_LOW_KB 72
typedef struct { uint32_t id, look, epoch; int w, h, pitch, done, seen, shown, again, lent, old, olds; bool fresh, rough; uint16_t *px, *mem; size_t bytes; } sprite_t;   // rough: some of it drawn the quick way (gfx_sprites_hurry); done: its rows drawn so far; seen: the last frame that asked for it, lent: the last the display was to put it in itself, shown: that put it; fresh: not all of it given to the board yet; again: a text of it had no memory, drawn anew from that frame on (0: all there)
                                                    // look: the hash of what it shows (0: can't be told), true at that epoch
extern uint32_t text_failed;                        // (text.c)
static sprite_t *sprs;                              // [SPRITES], PSRAM (px NULL: none)
static size_t spr_sum;
static int spr_frame;                               // the frame being drawn (gfx_begin)
static const void *spr_of;                          // whose
static bool spr_no;                                 // the board can't: drawn, this motion
static bool spr_took;                               // this frame drew some of one
static uint32_t spr_epoch = 1, spr_ready;           // what the pictures show may have changed since (gfx_sprites_recheck); the epoch all were ready at
static bool spr_want;                               // something on the screen could have its pictures ready
static bool spr_rest, spr_did;                      // this probe is a still screen's, for them; it drew some of one
static bool spr_quick;                              // (gfx_sprites_quick)
void gfx_sprites_quick(bool on) { spr_quick = on; }
static bool spr_busy;                               // one is being drawn: not to be given back
static uint8_t *strip;                              // SPR_STEP rows of a frame, PSRAM: where pictures are drawn (NULL: on the frame, as before it)
// The simulator alone has the strip in a static buffer with a frame's guard either side. Not HOST by itself: the watch is built
// with HOST too, and those 1.4 MB in its image (0x10036, 0x10037) left no room for figOS: the stock clock came instead.
#ifndef STRIP_GUARD
#if defined(HOST) && !defined(FIG_FRAME_HZ)
#define STRIP_GUARD 1
#else
#define STRIP_GUARD 0
#endif
#endif
static int spr_now = -1;                            // the picture being drawn: not to go for the memory its texts need
static bool strip_on;                               // fb is there, or a picture is being drawn on the frame: no pics_settle
static uint32_t spr_back;                           // what the pictures lie on, 0xRRGGBB (gfx_sprites_on)
static int spr_most, spr_drawn;                     // pictures a frame may draw (0: all it needs), and did
static int spr_ahead_px;                            // pixels drawn ahead in this frame
static int spr_steps;                               // steps of one drawn ahead in this frame, or this probe
static int64_t spr_since;                           // when the probe began
uint32_t gfx_sprites_late;                           // since boot: drawn in a frame that was moving
gfx_live_cost_t gfx_live_cost;                       // what `perf` says of a moving list's frames (perf_rec.c)
void gfx_live_part(int part, int64_t t0)
{
    if (probing) return;
    gfx_live_cost.part[part].n++; gfx_live_cost.part[part].us += (uint32_t)(esp_timer_get_time() - t0);
}
uint32_t gfx_sprites_made, gfx_sprites_missed;      // since boot: pictures taken, rows drawn for want of memory (Diagnostics)
__attribute__((weak)) uint32_t board_mem_beside_kb(void) { return 0; }
static bool spr_low(size_t n)                        // little memory is left (after n bytes more): pictures out of sight go before another is taken
{
    board_mem_stats_t m = { 0 };
    return board_mem_stats(&m) && m.free_kb + board_mem_beside_kb() < SPRITE_LOW_KB + n / 1024;
}
// Rows kept packed. A row's picture is 86 KB, and a list drew each again whenever it came back in sight: three quarters of what a moving
// list's frames cost (a watch's report of 0x10041). Most of a row is one colour, so one that goes out of sight, and on a still screen every
// row of the list, is kept in a tenth of that, band by band, and made a picture again from there. A ring: the oldest go for the next.
#define PACK_RING (192 * 1024)                       // at most: what is free but for SPRITE_LOW_KB, and 64 KB at least
#define PACK_AFTER_KB 520                            // six rows' pictures
#define PACK_W 300                                  // as wide at least: an icon is all colours
#define PACKS 128
typedef struct { uint32_t id, look, epoch, at, len, age; int shown; int16_t w, h, r0, r1; } pack_t;   // look 0: none here; shown: the last frame it was put in as it is
typedef struct { pack_t e[PACKS]; uint32_t head, age, cap; bool full; uint16_t line[2][FIG_W]; uint8_t out[FIG_W * 3]; _Alignas(4) uint8_t ring[]; } packs_t;
static bool spr_making;                            // memory is asked for a picture
static packs_t *pk;                                 // PSRAM, while a list has pictures
static uint32_t pk_epoch;                           // all of the list was looked at, that epoch
uint32_t gfx_sprites_unpacked;                      // since boot: pictures that were ready this way
/// One row of w px as words after o: 0 as the row above; n px as they are; or 0x8000 | n, one colour n times. At most w + 2 words.
static uint16_t *pack_line(uint16_t *o, const uint16_t *p, const uint16_t *above, int w)
{
    if (above && !memcmp(p, above, (size_t)w * 2)) { *o++ = 0; return o; }
    int s = 0;
    for (int i = 0; i < w;) {
        int n = 1;
        while (i + n < w && p[i + n] == p[i]) n++;
        if (n >= 4) {
            if (i > s) { *o++ = (uint16_t)(i - s); memcpy(o, p + s, (size_t)(i - s) * 2); o += i - s; }
            *o++ = (uint16_t)(0x8000 | n); *o++ = p[i];
            s = i + n;
        }
        i += n;
    }
    if (w > s) { *o++ = (uint16_t)(w - s); memcpy(o, p + s, (size_t)(w - s) * 2); o += w - s; }
    return o;
}
static inline void px_888(uint8_t *p, uint16_t c);
static void unpack(const uint16_t *s, uint16_t *q, int pitch, int w, int rows)
{
    for (int y = 0; y < rows; y++, q += pitch) {
        if (!*s) { s++; memcpy(q, q - pitch, (size_t)w * 2); continue; }
        for (int x = 0; x < w;) {
            const int t = *s++, n = t & 0x7FFF;
            if (t & 0x8000) { const uint16_t c = *s++; for (int i = 0; i < n; i++) q[x + i] = c; }
            else { memcpy(q + x, s, (size_t)n * 2); s += n; }
            x += n;
        }
    }
}
static pack_t *pack_find(uint32_t id, int w, int h, int r0)
{
    for (int i = 0; pk && i < PACKS; i++) { pack_t *e = &pk->e[i]; if (e->look && e->id == id && e->r0 == r0 && e->w == w && e->h == h) return e; }
    return NULL;
}
/// len bytes at from into the ring. more: only where nothing is lost for it (false: it is full).
static bool pack_put(pack_t n, const void *from, bool more)
{
    pack_t *was = pack_find(n.id, n.w, n.h, n.r0), *to = NULL;
    if (was) was->look = 0;
    if (n.len > pk->cap) return false;
    n.at = pk->head + n.len > pk->cap ? 0 : pk->head;
    for (int i = 0; i < PACKS; i++) {
        pack_t *e = &pk->e[i];
        if (e->look && e->at < n.at + n.len && n.at < e->at + e->len) { if (more) { pk->full = true; return false; } if (e->shown == spr_frame) return false; e->look = 0; }
        if (!to || (to->look && (!e->look || e->age < to->age))) to = e;
    }
    if (to->look && more) { pk->full = true; return false; }
    if (to->look && to->shown == spr_frame) return false;
    memcpy(pk->ring + n.at, from, n.len);
    n.age = ++pk->age;
    *to = n;
    pk->head = n.at + n.len;
    return true;
}
/// Picture k, all there, kept packed too: the bands of it that aren't.
static void pack_pic(int k, bool more)
{
    const sprite_t *q = &sprs[k];
    if (!pk || !strip || strip_on || q->w < PACK_W || !q->px || q->done < q->h || q->again || !q->look || q->id & (1 | GFX_SPRITE_RICH)) return;
    for (int r0 = 0; r0 < q->h; r0 += SPR_STEP) {
        pack_t *e = pack_find(q->id, q->w, q->h, r0);
        if (e && e->look == q->look) { e->epoch = q->epoch; continue; }
        const int r1 = r0 + SPR_STEP < q->h ? r0 + SPR_STEP : q->h;
        uint16_t *o = (uint16_t *)strip;
        for (int y = r0; y < r1; y++) o = pack_line(o, q->px + y * q->pitch, y > r0 ? q->px + (y - 1) * q->pitch : NULL, q->w);
        const uint32_t len = ((uint32_t)((uint8_t *)o - strip) + 3) & ~3u;
        if (!pack_put((pack_t){ .id = q->id, .look = q->look, .epoch = q->epoch, .len = len, .w = (int16_t)q->w, .h = (int16_t)q->h, .r0 = (int16_t)r0, .r1 = (int16_t)r1 }, strip, more)) return;
    }
}
/// What picture k has still to get, from the packed ones. False: it isn't all there yet.
static bool pack_fill(int k)
{
    sprite_t *q = &sprs[k];
    while (q->done < q->h) {
        const pack_t *e = q->look ? pack_find(q->id, q->w, q->h, q->done) : NULL;
        if (!e || e->look != q->look) return false;
        unpack((const uint16_t *)(pk->ring + e->at), q->px + e->r0 * q->pitch, q->pitch, q->w, e->r1 - e->r0);
        q->done = e->r1;
    }
    return true;
}
static bool dir_lent(int k);                        // the display may still read it
static void dir_release(void);
static void spr_free(int k) { if (sprs && sprs[k].px) { if (dir_lent(k)) dir_release(); heap_caps_free(sprs[k].mem); spr_sum -= sprs[k].bytes; } if (sprs) sprs[k].px = NULL, sprs[k].seen = 0; }

// A moving frame's pictures are put down together: gfx_sprite only notes them, pics_go blackens what they won't cover (they are opaque)
// and hands them all to the board, and the first thing drawn after them waits (pics_settle, from gfx_op_skip and gfx_rgb). One
// at a time, each waited for, they were 6.6 ms of a frame with the CPU idle, and blackening the whole frame first 3.6 (a watch's report, 0x10035).
typedef gfx_pic_t pic_job_t;
uint32_t (*gfx_gpu_pics)(uint8_t *fb, const gfx_pic_t *q, int n);
bool (*gfx_gpu_pics_end)(void);
uint32_t gfx_gpu_pics_done;
static int ngpu;                                    // jobs the GPU was given and wasn't waited for yet, of them …
static uint32_t gpu_took;                           // … those it took
#define PIC_JOBS 32
static pic_job_t *jobs;                             // [PIC_JOBS], PSRAM
static int njobs, nout, nsent;                      // noted; handed over, of them with the board so far (pics_feed)
static bool nbad;                                   // it refused one
static bool lazy;                                   // this frame isn't blackened yet: lazy_r of it has the picture before last
static rect_t lazy_r;
// what was drawn on each of the two frames while it was a moving one, a box a thing: the next time it is black only there (the rows have
// barely moved: a third of what lies round them), all of drawn[] when there were more
#define SPOTS 24
static rect_t (*spots)[SPOTS];                      // [3], PSRAM, with jobs: a frame's each, and the one being drawn's from before
static int nspot[2] = { -1, -1 }, lazy_n = -1;      // (-1: not known)
static int band_y;                                  // rows above it are the top bar's in this frame (gfx_band; 0: none)
static uint32_t band_key[2];                        // what each frame has there (0: something else)
static uint32_t band_was;                           // … had, before this one was begun
static bool band_hit;                               // something else was drawn there
static long rect_px(rect_t r) { return (long)(r.x1 - r.x0) * (r.y1 - r.y0); }
static void spot_add(rect_t r)
{
    const int n = nspot[cur];
    if (n < 0 || !spots) return;
    if (r.y0 < band_y) { r.y0 = band_y; if (r.y0 >= r.y1) return; }
    rect_t *s = spots[cur];
    if (n) {
        rect_t *l = &s[n - 1];
        const rect_t u = { l->x0 < r.x0 ? l->x0 : r.x0, l->y0 < r.y0 ? l->y0 : r.y0, l->x1 > r.x1 ? l->x1 : r.x1, l->y1 > r.y1 ? l->y1 : r.y1 };
        if (rect_px(u) <= rect_px(*l) + rect_px(r) + 600) { *l = u; return; }
    }
    if (n == SPOTS) { nspot[cur] = -1; return; }
    s[n] = r; nspot[cur] = n + 1;
}
static uint8_t *fb_pics;                            // the frame they go on (fb is the strip meanwhile)
volatile int64_t gfx_pic_wait_us;                   // this frame: the thread stood still for the board's pictures (the frame loop's pace)
/// As board_picture, for the one it failed.
static void pic_soft(const pic_job_t *q)
{
    const uint32_t back = fig__picture_back(q->alpha);
    for (int y = 0; y < q->h; y++) {
        uint8_t *p = fb + ((q->y + y) * FIG_W + q->x) * 3;
        const uint16_t *s = q->px + (y * 2 + 1) * q->sh / (q->h * 2) * q->pitch;
        for (int x = 0; x < q->w; x++, p += 3) {
            const uint16_t c = s[(x * 2 + 1) * q->sw / (q->w * 2)];
            const int v[3] = { (c >> 11) * 33 >> 2, (c >> 5 & 63) * 65 >> 4, (c & 31) * 33 >> 2 };
            for (int k = 0; k < 3; k++) p[k] = (uint8_t)((v[k] * q->alpha + (int)(back >> (16 - 8 * k) & 255) * (255 - q->alpha)) / 255);
        }
    }
}
/// A packed row put down by the CPU, as pic_soft: for one there was no memory to make a picture of. (Drawn as shapes beside pictures it cost
/// five times as much, and looked another way: a flicker.)
/// n pixels of one colour at p.
static inline void px_run(uint8_t *p, const uint8_t c[3], int n)
{
    if (c[0] == c[1] && c[1] == c[2]) { memset(p, c[0], (size_t)n * 3); return; }
    if (n >= 8) {                                   // (four pixels are three words)
        uint8_t b[12];
        uint32_t v[3];
        for (int i = 0; i < 12; i++) b[i] = c[i % 3];
        memcpy(v, b, 12);
        for (; n >= 4; n -= 4, p += 12) memcpy(p, v, 12);
    }
    for (; n > 0; n--, p += 3) { p[0] = c[0]; p[1] = c[1]; p[2] = c[2]; }
}
static void pic_packed(const pic_job_t *q)
{
    const uint32_t back = fig__picture_back(q->alpha), dx = ((uint32_t)q->sw << 16) / (uint32_t)q->w;
    const int A = q->alpha, B[3] = { (int)(back >> 16 & 255) * (255 - A), (int)(back >> 8 & 255) * (255 - A), (int)(back & 255) * (255 - A) };
    const pack_t *e = NULL;
    const uint16_t *s = NULL;
    uint8_t *const l = pk ? pk->out : NULL;         // the row as it goes on the frame: made once for all that are the same
    int at = -1, same = -1, made = -1;              // the last row read; the last one that wasn't the same as the one above it, and the one in l
    const uint16_t *from = NULL;                    // that one's words
    for (int y = 0; y < q->h; y++) {
        const int sy = q->s0 + (y * 2 + 1) * q->sh / (q->h * 2);
        while (at < sy) {
            at++;
            if (!e || at >= e->r1) {
                const int r0 = at / SPR_STEP * SPR_STEP;
                if (!(e = pack_find(q->id, q->srcw, q->srch, r0))) break;
                s = (const uint16_t *)(pk->ring + e->at);
                if (sy >= e->r1) { at = e->r1 - 1; continue; }
                at = r0;
            }
            if (!*s) { s++; continue; }
            from = s; same = at;
            for (int x = 0; x < q->srcw;) { const int t = *s++; x += t & 0x7FFF; s += t & 0x8000 ? 1 : t; }
        }
        uint8_t *p = fb + ((q->y + y) * FIG_W + q->x) * 3;
        if (!e) { memset(p, 0, (size_t)q->w * 3); continue; }
        if (made != same) {
            made = same;
            // pixel i shows column sx0 + (dx / 2 + i * dx >> 16): a run of one colour is filled, the rest pixel by pixel
            const uint16_t *w = from;
            uint32_t last = 0x10000;
            uint8_t c3[3] = { 0 };
            int i = 0;
            for (int x = -q->sx0; x < q->srcw - q->sx0 && i < q->w;) {      // (from the first column that shows)
                const int t = *w++, n = t & 0x7FFF;
                int end = 0;                        // the first pixel past it
                if (x + n > 0) end = (int)((((uint32_t)(x + n) << 16) - dx / 2 + dx - 1) / dx);
                if (end > q->w) end = q->w;
                if (t & 0x8000) {
                    const uint16_t c = *w++;
                    if (end > i) {
                        if (c != last) { px_888(c3, c); if (A < 255) for (int k = 0; k < 3; k++) c3[k] = (uint8_t)((c3[k] * A + B[k]) / 255); last = c; }
                        px_run(l + i * 3, c3, end - i);
                        i = end;
                    }
                } else {
                    uint32_t u = dx / 2 + (uint32_t)i * dx;
                    uint8_t *o = l + i * 3;
                    for (; i < end; i++, u += dx, o += 3) {
                        const uint16_t c = w[(int)(u >> 16) - x];
                        if (c != last) { px_888(c3, c); if (A < 255) for (int k = 0; k < 3; k++) c3[k] = (uint8_t)((c3[k] * A + B[k]) / 255); last = c; }
                        o[0] = c3[0]; o[1] = c3[1]; o[2] = c3[2];
                    }
                    w += n;
                }
                x += n;
            }
        }
        memcpy(p, l, (size_t)q->w * 3);
    }
}
/// What r has outside the noted pictures, black: in bands between their edges, where the same of them stand side by side.
static void clear_round(rect_t r)
{
    if (r.y0 < band_y) r.y0 = band_y;
    if (r.x0 >= r.x1 || r.y0 >= r.y1) return;
    int ys[2 * PIC_JOBS + 1], n = 0;
    ys[n++] = r.y1;
    for (int k = 0; k < njobs; k++) for (int e = 0; e < 2; e++) {
        const int y = jobs[k].y + (e ? jobs[k].h : 0);
        if (y > r.y0 && y < r.y1) ys[n++] = y;
    }
    for (int y = r.y0; y < r.y1;) {
        int next = r.y1, x0[PIC_JOBS], x1[PIC_JOBS], m = 0;
        for (int i = 0; i < n; i++) if (ys[i] > y && ys[i] < next) next = ys[i];
        for (int k = 0; k < njobs; k++) {
            const pic_job_t *q = &jobs[k];
            if (q->y > y || q->y + q->h <= y) continue;
            int i = m++;
            for (; i > 0 && x0[i - 1] > q->x; i--) { x0[i] = x0[i - 1]; x1[i] = x1[i - 1]; }
            x0[i] = q->x; x1[i] = q->x + q->w;
        }
        for (; y < next; y++) {
            int x = r.x0;
            for (int i = 0; i < m && x < r.x1; i++) {
                if (x0[i] > x) clear_part(x, y, x0[i] < r.x1 ? x0[i] : r.x1);
                if (x1[i] > x) x = x1[i];
            }
            if (x < r.x1) clear_part(x, y, r.x1);
        }
    }
}
static void clear_round_pics(void)
{
    lazy = false;
    if (lazy_n < 0) clear_round(lazy_r);
    else for (int k = 0; k < lazy_n; k++) clear_round(spots[2][k]);
}
/// The next ones to the board, as many as it takes now: from pics_go, and from every shape drawn apart meanwhile.
static void pics_feed(void)
{
    while (nsent < nout && !nbad && board_pictures_room()) {
        const int64_t t0 = esp_timer_get_time();
        const pic_job_t *q = &jobs[nsent];
        if (!board_picture(fb_pics + (q->y * FIG_W + q->x) * 3, FIG_W * 3, q->w, q->h, q->px, q->pitch, q->sw, q->sh, q->alpha, q->fresh)) { nbad = true; break; }
        nsent++;
        gfx_live_cost.pics++; gfx_live_cost.pics_us += (uint32_t)(esp_timer_get_time() - t0);
    }
}
static void gpu_wait(void)
{
    if (!ngpu) return;
    const int64_t t0 = esp_timer_get_time();
    if (!gfx_gpu_pics_end()) for (int k = 0; k < ngpu; k++) if (gpu_took >> k & 1) pic_soft(&jobs[k]);
    ngpu = 0;
    gfx_pic_wait_us += esp_timer_get_time() - t0;
    gfx_live_part(GFX_PART_WAIT, t0);
}
static void pics_wait(void)
{
    gpu_wait();
    if (!nout) return;
    const int64_t t0 = esp_timer_get_time();
    int good = 0;                                   // those surely in the frame
    for (;;) {
        pics_feed();
        if (!board_pictures_done()) { nbad = true; break; }
        good = nsent;
        if (nbad || nsent == nout) break;
    }
    if (nbad) { spr_no = true; for (int k = good; k < nout; k++) pic_soft(&jobs[k]); }   // (software, and the rows are drawn from the next frame on)
    nout = nsent = 0; nbad = false;
    gfx_pic_wait_us += esp_timer_get_time() - t0;
    gfx_live_part(GFX_PART_WAIT, t0);
}
static void pics_go(void)
{
    pics_wait();                                    // (the board has one lot at a time)
    if (lazy) {
        const int64_t t0 = esp_timer_get_time();
        clear_round_pics();
        gfx_live_cost.clears++; gfx_live_cost.clears_us += (uint32_t)(esp_timer_get_time() - t0);
    }
    int pics = 0;                                   // (the packed ones now: the board has the rest while the CPU goes on, and its caches are seen to after)
    for (int k = 0; k < njobs; k++) if (jobs[k].px) jobs[pics++] = jobs[k]; else { const int64_t pt = esp_timer_get_time(); pic_packed(&jobs[k]); gfx_live_part(GFX_PART_PACKED, pt); }
    njobs = pics;
    if (dir_on) { for (int k = 0; k < njobs; k++) { const int64_t pt = esp_timer_get_time(); pic_soft(&jobs[k]); gfx_live_part(GFX_PART_PACKED, pt); } njobs = 0; }   // (the engine has the panel's frames)
    if (njobs && gpu_on && gfx_gpu_pics) {
        const int64_t t0 = esp_timer_get_time();
        const uint32_t did = gpu_took = gfx_gpu_pics(fb, jobs, njobs);
        int left = 0, all_n = njobs;
        if (did) ngpu = njobs;
        bool all_did = did;
        for (int k = 0; k < all_n; k++) all_did = all_did && did >> k & 1;
        if (!all_did) gpu_wait();                   // (the rest are the board's, after them)
        for (int k = 0; k < all_n && !all_did; k++) if (!(did >> k & 1)) jobs[left++] = jobs[k];
        njobs = left;
        gfx_gpu_pics_done += (uint32_t)(all_n - left);
        gfx_live_cost.pics += (uint32_t)(all_n - left); gfx_live_cost.pics_us += (uint32_t)(esp_timer_get_time() - t0);
    }
    if (!njobs) return;
    int y0 = FIG_H, y1 = 0;
    for (int k = 0; k < njobs; k++) { if (jobs[k].y < y0) y0 = jobs[k].y; if (jobs[k].y + jobs[k].h > y1) y1 = jobs[k].y + jobs[k].h; }
    board_pictures_begin(fb + y0 * FIG_W * 3, (size_t)(y1 - y0) * FIG_W * 3);
    fb_pics = fb;
    nout = njobs; nsent = 0; njobs = 0;
    pics_feed();
}
static void pics_settle(void)
{
    if (probing || strip_on || !(lazy || njobs || nout || ngpu)) return;
    pics_go();
    pics_wait();
}

// ----- pictures the display puts down itself (board.h board_band_t) -----
// Copied into the frame, they went through the one queue the frame for the panel goes through too, band by band: some stood between two bands
// of it, the panel's scan overtook the writing, and the glass tore and flickered, the worse the faster the list went (read in the stock's code; the
// owner saw it in 0x10041). Now a moving frame only says where they are, and the display lays each over the frame as it sends it, as a transition's two
// screens: nothing is copied, nothing else is asked of the engine. What is drawn over one is in the frame, so that part of the picture is put there
// too, by the CPU (dir_under). The panel gets what has something on it, now or in the frame before, and no more.
#define DIRS 12
typedef struct { rect_t r; const uint16_t *px; int pitch, sw, sh, y, h; } dir_t;      // all of it is h rows from y on; r: what the display has to show of it
typedef struct {
    board_bands_t to;
    dir_t d[DIRS]; int nd;                         // the pictures of it that aren't in its pixels
    rect_t box[DIRS + SPOTS + 1]; int nbox;        // where it has anything (-1: not known)
    bool flat;                                     // they are in its pixels by now
} dirs_t;
static dirs_t *dirs;                               // [2], PSRAM: the frames'
static bool dir_lost = true;                       // the panel may have something else than the last one
static bool dir_out;                               // the display may have pictures
static int dir_at[2];                              // the last two such frames, the newest first (spr_frame): it may have both till another is begun
static bool dir_lent(int k) { return dir_out && sprs[k].lent && sprs[k].lent >= dir_at[probing]; }
static int band_h[2];                              // what gfx_band_kept left at the top of each
static const board_bands_t *dir_bands(int which) { return dirs ? &dirs[which].to : NULL; }
/// Rows y0…y1 of the glass of a picture, into the frame at f.
static void dir_blit(uint8_t *f, const dir_t *q, int y0, int y1)
{
    const int w = q->r.x1 - q->r.x0;
    const uint32_t dx = ((uint32_t)q->sw << 16) / (uint32_t)w;
    int was = -1;
    for (int y = y0; y < y1; y++) {
        uint8_t *p = f + (y * FIG_W + q->r.x0) * 3;
        const int sy = ((y - q->y) * 2 + 1) * q->sh / (q->h * 2);
        if (sy == was) { memcpy(p, p - FIG_W * 3, (size_t)w * 3); continue; }
        was = sy;
        const uint16_t *s = q->px + sy * q->pitch;
        uint32_t last = 0x10000, u = dx / 2;
        uint8_t c3[3] = { 0 };
        for (int x = 0; x < w; x++, u += dx, p += 3) {
            const uint16_t c = s[u >> 16];
            if (c != last) { px_888(c3, c); last = c; }
            p[0] = c3[0]; p[1] = c3[1]; p[2] = c3[2];
        }
    }
}
/// Rows y0…y1 of picture k go into the frame being drawn.
static void dir_part(const dir_t *q, int y0, int y1)
{
    const int64_t t0 = esp_timer_get_time();
    dir_blit(fb, q, y0, y1);
    gfx_touch(q->r.x0, y0, q->r.x1, y1);
    gfx_live_part(GFX_PART_PACKED, t0);
}
static void dir_gone(int k) { dirs_t *s = &dirs[cur]; dir_part(&s->d[k], s->d[k].r.y0, s->d[k].r.y1); s->d[k] = s->d[--s->nd]; }
static void dir_flat(void) { if (dir_on && !probing && !strip_on) { pics_settle(); while (dirs[cur].nd) dir_gone(dirs[cur].nd - 1); } }
/// Something is about to be drawn at r: what lies there is in the frame first, from there to the picture's nearer end.
static void dir_under(rect_t r)
{
    r.x0 += 2; r.y0 += 2; r.x1 -= 3; r.y1 -= 3;                         // (gfx_op's three pixels more: no row has a neighbour that near)
    dirs_t *s = &dirs[cur];
    for (int k = s->nd - 1; k >= 0; k--) {
        dir_t *q = &s->d[k];
        if (r.x0 >= q->r.x1 || r.x1 <= q->r.x0 || r.y0 >= q->r.y1 || r.y1 <= q->r.y0) continue;
        const int h = q->r.y1 - q->r.y0, top = (r.y1 < q->r.y1 ? r.y1 : q->r.y1) - q->r.y0, low = q->r.y1 - (r.y0 > q->r.y0 ? r.y0 : q->r.y0);
        const int cut = top <= low ? top : low;
        if (h - cut < 12) { dir_gone(k); continue; }
        if (top <= low) { dir_part(q, q->r.y0, q->r.y0 + cut); q->r.y0 += cut; }
        else { dir_part(q, q->r.y1 - cut, q->r.y1); q->r.y1 -= cut; }
    }
}
/// The frame before this one has its pictures in its own pixels from now on.
static void dir_bake_of(int which)
{
    if (!dirs || dirs[which].flat) return;
    dirs_t *s = &dirs[which];
    s->flat = true;
    for (int k = 0; k < s->nd; k++) {
        const rect_t r = s->d[k].r;
        dir_blit(fbs[which], &s->d[k], r.y0, r.y1);
        rect_t *w = &drawn[which];
        if (w->x0 >= w->x1) *w = r;
        else *w = (rect_t){ w->x0 < r.x0 ? w->x0 : r.x0, w->y0 < r.y0 ? w->y0 : r.y0, w->x1 > r.x1 ? w->x1 : r.x1, w->y1 > r.y1 ? w->y1 : r.y1 };
        nspot[which] = -1;
    }
    s->nd = s->to.n = 0;
}
static void dir_bake(void) { dir_bake_of(cur ^ 1); }
static void dir_refused(int which) { dir_bake_of(which); dir_lost = true; }   // (the sender's: it goes as any other frame)
/// Before a picture's memory is another's, or its look changes: the display has none of them any more.
static void dir_release(void)
{
    if (!dir_out) return;
    const int64_t t0 = esp_timer_get_time();
    dir_out = false;
    gfx_live_cost.released++;
    dir_bake();
    board_live_flat();
    gfx_live_part(GFX_PART_LET, t0);
}
static bool dir_grow(const dirs_t *s, int y0, int y1, rect_t *u)            // false: not known
{
    for (int i = 0; i < s->nbox; i++) {
        const rect_t *b = &s->box[i];
        const int a = b->y0 > y0 ? b->y0 : y0, e = b->y1 < y1 ? b->y1 : y1;
        if (a >= e || b->x0 >= b->x1) continue;
        if (b->x0 < u->x0) u->x0 = b->x0;
        if (b->x1 > u->x1) u->x1 = b->x1;
        if (a < u->y0) u->y0 = a;
        if (e > u->y1) u->y1 = e;
    }
    return s->nbox >= 0;
}
/// The rows y0…y1 (even) of the frame, with picture q (NULL: none), as a band, if anything is or was there.
static void dir_band(dirs_t *s, const dirs_t *was, const dir_t *q, int y0, int y1)
{
    rect_t u = { FIG_W, FIG_H, 0, 0 };
    const int mid = FIG_H / 2 < y0 ? y0 : FIG_H / 2 >= y1 ? y1 - 1 : FIG_H / 2;
    int a, b; shape_round_inset(mid, &a, &b);
    const bool ours = dir_grow(s, y0, y1, &u);
    if (!ours || !was || !dir_grow(was, y0, y1, &u)) u = (rect_t){ 0, y0, FIG_W, y1 };
    if (u.x0 >= u.x1) return;
    if (u.x0 < a) u.x0 = a;
    if (u.x1 > b) u.x1 = b;
    if (q) { if (q->r.x0 < u.x0) u.x0 = q->r.x0; if (q->r.x1 > u.x1) u.x1 = q->r.x1; }
    if (u.x0 >= u.x1) return;
    board_band_t *o = &s->to.b[s->to.n++];
    *o = (board_band_t){ .x0 = (int16_t)(u.x0 & ~1), .y0 = (int16_t)(u.y0 & ~1), .x1 = (int16_t)((u.x1 + 1) & ~1), .y1 = (int16_t)((u.y1 + 1) & ~1), .bare = ours };
    if (!q) { o->bare = false; return; }
    int s0 = ((q->r.y0 - q->y) * q->sh + q->h / 2) / q->h, s1 = ((q->r.y1 - q->y) * q->sh + q->h / 2) / q->h;
    if (s1 - s0 < 2) { s0 = s0 + 2 > q->sh ? q->sh - 2 : s0; s1 = s0 + 2; }
    o->px = q->px + s0 * q->pitch; o->pitch = q->pitch; o->sw = (int16_t)q->sw; o->sh = (int16_t)(s1 - s0);
    o->x = (int16_t)q->r.x0; o->y = (int16_t)q->r.y0; o->w = (int16_t)(q->r.x1 - q->r.x0); o->h = (int16_t)(q->r.y1 - q->r.y0);
    for (int i = s->nd; i < s->nbox; i++) {                             // (the pictures' own are the first nd)
        const rect_t *r = &s->box[i];
        if (r->x0 < o->x1 && r->x1 > o->x0 && r->y0 < o->y1 && r->y1 > o->y0) { o->bare = false; break; }
    }
}
/// The frame is drawn: the bands it goes to the panel in.
static void dir_end(void)
{
    dirs_t *s = &dirs[cur];
    const dirs_t *was = &dirs[cur ^ 1];
    if (board_live_lost()) dir_lost = true;
    if (gfx_want_snap) dir_flat();                                       // (who wants the frame's pixels wants them too)
    for (;;) {                                                           // one under the other, an even row between two: the smallest go into the frame till it is so
        for (int i = 1; i < s->nd; i++) for (int k = i; k > 0 && s->d[k].r.y0 < s->d[k - 1].r.y0; k--) { const dir_t t = s->d[k]; s->d[k] = s->d[k - 1]; s->d[k - 1] = t; }
        for (int k = 1; k < s->nd; k++) {                                // (two that meet on an odd row: that one row goes, not a picture)
            const dir_t *p = &s->d[k - 1]; dir_t *q = &s->d[k];
            if (p->r.y1 & 1 && q->r.y0 == p->r.y1 && q->r.y1 - q->r.y0 >= 12) { dir_part(q, q->r.y0, q->r.y0 + 1); q->r.y0++; }
        }
        int out = -1;
        for (int k = 1; k < s->nd && out < 0; k++) if (((s->d[k - 1].r.y1 + 1) & ~1) > s->d[k].r.y0) out = rect_px(s->d[k].r) < rect_px(s->d[k - 1].r) ? k : k - 1;
        if (out < 0 && s->nd > BOARD_BANDS) { out = 0; for (int k = 1; k < s->nd; k++) if (rect_px(s->d[k].r) < rect_px(s->d[out].r)) out = k; }
        if (out < 0) break;
        dir_gone(out);
    }
    s->flat = !s->nd;
    s->nbox = 0;
    for (int k = 0; k < s->nd; k++) s->box[s->nbox++] = s->d[k].r;
    if (band_key[cur]) s->box[s->nbox++] = (rect_t){ 0, 0, FIG_W, band_h[cur] };
    if (nspot[cur] < 0 || !spots) s->nbox = -1;
    else for (int k = 0; k < nspot[cur]; k++) s->box[s->nbox++] = spots[cur][k];
    s->to.n = 0;
    if (!s->nd) { dir_lost = false; dir_at[1] = dir_at[0]; dir_at[0] = spr_frame; return; }      // (all of it goes)
    const dirs_t *const last = live && !dir_lost ? was : NULL;
    const int top = s->d[0].r.y0 & ~1, end = (s->d[s->nd - 1].r.y1 + 1) & ~1;
    int spare = BOARD_BANDS - s->nd;
    const bool over = spare > 0 && top >= 16, under = spare - over > 0 && end <= FIG_H - 16;      // (narrower there: fewer pixels)
    if (over) dir_band(s, last, NULL, 0, top);
    for (int k = 0; k < s->nd; k++)
        dir_band(s, last, &s->d[k], k ? (s->d[k].r.y0 & ~1) : over ? top : 0, k + 1 < s->nd ? s->d[k + 1].r.y0 & ~1 : under ? end : FIG_H);
    if (under) dir_band(s, last, NULL, end, FIG_H);
    dir_lost = false; dir_out = true;
    dir_at[1] = dir_at[0]; dir_at[0] = spr_frame;
    gfx_live_cost.pics += (uint32_t)s->nd;
}
void gfx_sprites_go(void) { if (!probing && !strip_on && njobs) pics_go(); }
bool gfx_sprites_apart(void) { return strip != NULL; }
void gfx_sprites_drop(void)
{
    pics_settle();                                  // (a moving frame's, which the board still reads)
    dir_flat();
    dir_release();
    if (!spr_of) return;
#if !STRIP_GUARD
    heap_caps_free(strip);
#endif
    strip = NULL;
    heap_caps_free(pk); pk = NULL; pk_epoch = 0;
    if (sprs) {
        for (int k = 0; k < SPRITES; k++) spr_free(k);
        heap_caps_free(sprs);
        sprs = NULL;
    }
    spr_sum = 0;
    spr_of = NULL; spr_no = false; spr_ready = 0;
}
bool gfx_sprites_give(void)
{
    if (over_free()) return true;
    if (!spr_sum && !pk) return false;
    if (spr_busy || live_next) {                    // some are in use: the one longest out of sight alone
        int k = -1;                                 // (one only drawn ahead too: words in sight come first)
        for (int j = 0; sprs && j < SPRITES; j++) if (sprs[j].px && j != spr_now && sprs[j].shown < spr_frame - 1 && (k < 0 || sprs[j].shown < sprs[k].shown)) k = j;
        if (k < 0 && (!pk || spr_making)) return false;     // (not for a picture: the packed row is put down in its place)
        // (rows of this frame are to be put down from there: without it they were black in it)
        if (k < 0 && live_next) for (int i = 0; i < PACKS; i++) if (pk->e[i].look && pk->e[i].shown == spr_frame) return false;
        if (k < 0) { heap_caps_free(pk); pk = NULL; }
        else spr_free(k);
        return true;
    }
    gfx_sprites_drop();
    return true;
}
bool gfx_pics_padded(void) { return GPU_MAY; }
void gfx_race_frame(float us)
{
    if (!gfx_gpu_pics || gfx_race.done || spr_took || spr_ahead_px || race_put < 3) return;
    gfx_race.us[gpu_on] += us; gfx_race.n[gpu_on]++;
    if (gfx_race.n[0] < RACE_N || gfx_race.n[1] < RACE_N) return;
    const float de = gfx_race.us[0] / gfx_race.n[0], gpu = gfx_race.us[1] / gfx_race.n[1];
    gfx_race.gpu = gpu <= de * 1.08f + 300;                         // (as good as: it moves them between pixels)
    gfx_race.done = true;
}
void gfx_sprites_recheck(void) { spr_epoch++; }
int gfx_sprites_kb(void) { return (int)((spr_sum + (pk ? sizeof *pk + pk->cap : 0) + (strip ? FIG_W * 3 * SPR_STEP : 0)) / 1024); }
void gfx_sprites_most(int n) { spr_most = n; }
void gfx_sprites_on(uint32_t rgb) { spr_back = rgb; }
bool gfx_sprites_backed(void) { return spr_back != 0; }
bool gfx_live_now(void) { return live_next; }
uint32_t gfx_panel_rgb(uint32_t c)
{
    uint32_t o = 0;
    for (int s = 0; s < 24; s += 8) { const uint32_t v = ((c >> s & 255) * 249 + 1014) >> 11; o |= (v << 3 | v >> 2) << s; }
    return o;
}
static bool spare(size_t n)
{
    board_mem_stats_t m = { 0 };
    return !board_mem_stats(&m) || m.free_kb >= SPRITE_SPARE_KB + n / 1024;
}
void gfx_sprites_spare(void)
{
    while (spr_sum && !spare(0)) {
        int k = -1;
        for (int j = 0; j < SPRITES; j++) if (sprs[j].px && (k < 0 || sprs[j].seen < sprs[k].seen)) k = j;
        if (k < 0) return;
        spr_free(k);
    }
}
void gfx_sprites_rest(bool on)
{
    if (!on && spr_rest && !spr_did) spr_ready = spr_epoch;
    spr_rest = on; spr_did = false;
}
static bool spr_away;
void gfx_sprites_away(bool on) { spr_away = on; }
void gfx_under(int y0, int y1) { if (dir_on && !probing && !strip_on) { pics_settle(); dir_under((rect_t){ -2, y0 - 2, FIG_W + 3, y1 + 3 }); } }
bool gfx_sprites_due(void) { return spr_want && spr_ready != spr_epoch; }
bool gfx_ahead_ok(void)
{
    extern bool fig__finger(void);
    // (a fixed share of every frame with no late one: waiting for a frame with time to spare, which the watch's never had, every
    // row that came in cost its frame the whole picture)
    if (!probing) return live_next && !spr_took && spr_ahead_px < (spr_quick ? 414 * 24 : SPR_STEP_PX);
    spr_want = true;
    return spr_rest || fig__finger();
}
/// A place for a picture of n bytes: the one longest out of sight goes while there is no room. -1: all are in sight. put: it is one of
/// this frame's, and one only drawn ahead goes for it too (drawn as shapes beside pictures, a row flickered).
static bool first_six(size_t n) { return spr_sum + n <= PACK_AFTER_KB * 1024 && board_bands(); }
static bool spr_room(size_t n)
{
    if (spr_sum + n <= SPRITE_ROOM) return true;
    board_mem_stats_t m = { 0 };
    return spr_sum + n <= SPRITE_MORE && board_mem_stats(&m) && m.free_kb >= SPRITE_MORE_KB + n / 1024;
}
static int spr_new(size_t n, bool put)
{
    if (!sprs) return -1;
    const size_t al = GPU_MAY ? 64 : 0;                        // (where the GPU wants one to begin)
    n += al;
    bool low = spr_low(pk ? n : 0);                             // (a row can be put down packed: what is left stays)
    // what is in sight is worth more than texts kept to be drawn again: once it is a picture, they aren't
    if (low && first_six(n)) {
        while (spr_low(n) && text_trim()) {}
        if (spr_low(n)) text_half_give();
        // (a ring from when there was more, on a still screen: the next one is as big as there is room for)
        if (spr_low(n) && probing && pk && pk->cap > 64 * 1024) { heap_caps_free(pk); pk = NULL; pk_epoch = 0; }
        low = spr_low(pk ? n : 0);
    }
    bool gave = false;
    for (bool last = false;;) {
        int k = 0;
        for (int j = 1; j < SPRITES; j++) if (sprs[j].seen < sprs[k].seen) k = j;
        if (!sprs[k].px && (!low || last) && (al ? spr_sum + n <= SPRITE_ROOM + 60 * 1024 : spr_room(n))) {
            spr_making = true;
            uint16_t *m = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
            spr_making = false;
            if (!m && !probing && !pk) { text_trim(); m = heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }
            if (m) { sprs[k].mem = m; sprs[k].bytes = n; sprs[k].px = al ? (uint16_t *)(((uintptr_t)m + al - 1) & ~(uintptr_t)(al - 1)) : m; spr_sum += n; return k; }
        }
        for (int j = 0; j < SPRITES; j++) if (sprs[j].px && (!sprs[k].px || sprs[j].seen < sprs[k].seen)) k = j;
        if (put && sprs[k].px && sprs[k].seen >= spr_frame - 1)
            for (int j = 0; j < SPRITES; j++) if (sprs[j].px && sprs[j].shown < sprs[k].shown) k = j;
        if (!sprs[k].px || (put ? sprs[k].shown : sprs[k].seen) >= spr_frame - 1) {
            if (low && put && !last && !pk) { last = true; continue; }     // (all are in sight: it has to come from what is left)
            // (one in sight with no picture is drawn as shapes beside the others, which shows: the texts' memory first)
            if (put && !probing && !gave && !pk) { gave = true; text_half_give(); while (text_trim()) {} continue; }
            return -1;
        }
        if (dir_lent(k)) { if (!probing) return -1; dir_release(); }
        const int64_t kt = esp_timer_get_time();
        pack_pic(k, probing);
        if (live_next) gfx_live_part(GFX_PART_KEEP, kt);
        // its memory as it is, for one about as big: given back and asked for again, something else had taken a piece of it meanwhile
        if (sprs[k].bytes >= n && sprs[k].bytes <= n + n / 4) {
            sprs[k].px = al ? (uint16_t *)(((uintptr_t)sprs[k].mem + al - 1) & ~(uintptr_t)(al - 1)) : sprs[k].mem;
            return k;
        }
        spr_free(k);
        if (low) last = true;                                       // (one out, one in)
    }
}
// The two loops of a picture, four pixels at a time: most of a row is one colour, and a block like the one before it costs two or
// three words. Pixel by pixel they took most of a picture's 22 ms on the watch.
static inline uint16_t px_565(const uint8_t *p)               // the nearest of 5 bits a colour; black stays black
{
    const uint32_t g5 = (p[1] * 249u + 1014) >> 11;
    return p[0] | p[1] | p[2] ? (uint16_t)(((p[0] * 249u + 1014) >> 11) << 11 | g5 << 6 | g5 >> 4 << 5 | (p[2] * 249u + 1014) >> 11) : 0;
}
static inline void px_888(uint8_t *p, uint16_t c)             // (with the low bits a level stands for, or the dither takes it a level down)
{
    const uint32_t r = c >> 11, g = c >> 6 & 31, b = c & 31;
    p[0] = (uint8_t)(r << 3 | r >> 2); p[1] = (uint8_t)(g << 3 | g >> 2); p[2] = (uint8_t)(b << 3 | b >> 2);
}
/// n pixels of the frame at p put by in q, to the bits the panel shows.
void gfx__px_save(const uint8_t *p, uint16_t *q, int n)
{
    uint32_t a[3] = { 0 }, v[3], o[2] = { 0 };
    int i = 0;
    for (; i + 4 <= n; i += 4, p += 12, q += 4) {
        memcpy(v, p, 12);
        if (v[0] != a[0] || v[1] != a[1] || v[2] != a[2]) {
            uint16_t t[4];
            for (int k = 0; k < 4; k++) t[k] = (uint16_t)(p[3 * k] >> 3 << 11 | p[3 * k + 1] >> 2 << 5 | p[3 * k + 2] >> 3);
            memcpy(o, t, 8); memcpy(a, v, 12);
        }
        memcpy(q, o, 8);
    }
    for (; i < n; i++, p += 3, q++) *q = (uint16_t)(p[0] >> 3 << 11 | p[1] >> 2 << 5 | p[2] >> 3);
}
/// n pixels of the frame at p into q as a picture's, and what q had back into the frame.
void gfx__px_swap(uint8_t *p, uint16_t *q, int n)
{
    uint32_t a[3] = { 0 }, v[3], o[2] = { 0 }, was[2] = { 0 }, w[2], f[3] = { 0 };
    int i = 0;
    for (; i + 4 <= n; i += 4, p += 12, q += 4) {
        memcpy(v, p, 12); memcpy(w, q, 8);
        if (v[0] != a[0] || v[1] != a[1] || v[2] != a[2]) {
            uint16_t t[4];
            for (int k = 0; k < 4; k++) t[k] = px_565(p + 3 * k);
            memcpy(o, t, 8); memcpy(a, v, 12);
        }
        if (w[0] != was[0] || w[1] != was[1]) {
            uint8_t t[12];
            for (int k = 0; k < 4; k++) px_888(t + 3 * k, q[k]);
            memcpy(f, t, 12); memcpy(was, w, 8);
        }
        memcpy(q, o, 8); memcpy(p, f, 12);
    }
    for (; i < n; i++, p += 3, q++) { const uint16_t c = *q; *q = px_565(p); px_888(p, c); }
}
/// n pixels of a black frame that a picture was drawn on, into q (zeroed before), and the frame black again.
void gfx__px_lift(uint8_t *p, uint16_t *q, int n)
{
    uint32_t a[3] = { 0 }, v[3], o[2] = { 0 };
    int i = 0;
    for (; i + 4 <= n; i += 4, p += 12, q += 4) {
        memcpy(v, p, 12);
        if (!(v[0] | v[1] | v[2])) continue;
        if (v[0] != a[0] || v[1] != a[1] || v[2] != a[2]) {
            uint16_t t[4];
            for (int k = 0; k < 4; k++) t[k] = px_565(p + 3 * k);
            memcpy(o, t, 8); memcpy(a, v, 12);
        }
        memcpy(q, o, 8); memset(p, 0, 12);
    }
    for (; i < n; i++, p += 3, q++) { *q = px_565(p); p[0] = p[1] = p[2] = 0; }
}
/// This frame is black so far, and a picture can be drawn on it with nothing to keep.
static bool spr_black(void) { return !probing && live_next && board_frames && !keep && !spr_back && gfx_blank(); }
/// sprite_take in the strip, SPR_STEP rows at a time: fb is moved so that they are the rows they'd have on the frame. (Everything that draws
/// keeps to the frame clip, gfx__frame_clip_px: what didn't would write past the strip.) out NULL: packed (one step, and its bytes), left in the strip.
static void strip_take(int x, int y, int w, int r0, int r1, uint16_t *out, int pitch, uint32_t *packed, void (*draw)(void *ctx, int x, int y), void *ctx)
{
    uint8_t *const was_fb = fb;
    const rect_t was = now;
    const int raws = nraw;
    const bool any = op_any, on = strip_on;
    strip_on = true;
    for (int r = r0; r < r1; r += SPR_STEP) {
        const int e = r + SPR_STEP < r1 ? r + SPR_STEP : r1;
        fb = (uint8_t *)((uintptr_t)strip - (uintptr_t)(y + r) * FIG_W * 3);
        for (int j = r; j < e; j++) {
            uint8_t *b = fb + ((y + j) * FIG_W + x) * 3;
            memset(b, 0, (size_t)w * 3);
            if (spr_back) for (uint8_t *z = b + w * 3; b < z; b += 3) { b[0] = (uint8_t)(spr_back >> 16); b[1] = (uint8_t)(spr_back >> 8); b[2] = (uint8_t)spr_back; }
        }
        shape_clip_reset(); cov_y0 = 0; cov_y1 = FIG_H;
        gfx__frame_clip_set_px(x, y + r, x + w, y + e);
        fc.y0 = y + r; fc.y1 = y + e; shape__clip_apply();             // (to the row: it rounds to even ones)
        now = (rect_t){ FIG_W, FIG_H, 0, 0 };
        draw(ctx, x, y);
        gfx_frame_clip_off();
        const rect_t d = now;
        if (!out && !pk) { *packed = 0; break; }                       // (its texts had that memory)
        if (!out) {                                                    // (packed where it stands: it takes less than the rows it has read)
            uint16_t *o = (uint16_t *)strip, *a = pk->line[0], *b = pk->line[1];
            for (int j = r; j < e; j++) {
                memset(a, 0, (size_t)w * 2);
                if (spr_back) gfx__px_swap(fb + ((y + j) * FIG_W + x) * 3, a, w); else gfx__px_lift(fb + ((y + j) * FIG_W + x) * 3, a, w);
                o = pack_line(o, a, j > r ? b : NULL, w);
                uint16_t *t = a; a = b; b = t;
            }
            *packed = ((uint32_t)((uint8_t *)o - strip) + 3) & ~3u;
            break;
        }
        for (int j = r; j < e; j++) memset(out + j * pitch, 0, (size_t)w * 2);
        if (spr_back) for (int j = r; j < e; j++) gfx__px_swap(fb + ((y + j) * FIG_W + x) * 3, out + j * pitch, w);
        else {
            const int xa = d.x0 > x ? (d.x0 - x) & ~3 : 0, xb = d.x1 < x + w ? d.x1 - x : w, ya = d.y0 > y + r ? d.y0 - y : r, yb = d.y1 < y + e ? d.y1 - y : e;
            for (int j = ya; j < yb && xa < xb; j++) gfx__px_lift(fb + ((y + j) * FIG_W + x + xa) * 3, out + j * pitch + xa, xb - xa);
        }
    }
#if STRIP_GUARD
    for (const uint8_t *g = strip - FIG_W * 3 * FIG_H; g < strip + FIG_W * 3 * (SPR_STEP + FIG_H); g++)
        if (*g != 0xA5 && (g < strip || g >= strip + FIG_W * 3 * SPR_STEP)) { ESP_LOGE("gfx", "a picture drawn past its strip, at %d", (int)(g - strip)); abort(); }
#endif
    fb = was_fb; now = was; nraw = raws; op_any = any; strip_on = on;
}
bool gfx_band(int y1)
{
    if (!live_next || !board_frames || keep || fc_on || GFX_SCALED || spr_back || (!probing && !strip) || !gfx_blank()) return false;
    if (!probing) { band_y = y1; band_hit = false; }
    return true;
}
bool gfx_band_kept(uint32_t key)
{
    if (probing) return true;
    const int y1 = band_y;
    pics_settle();                                  // (what the frame is black round is known: nothing of it above y1)
    band_y = 0;
    const bool kept = key && band_was == key && !band_hit;
    if (!kept) clear_rect((rect_t){ 0, 0, FIG_W, y1 });
    band_key[cur] = key; band_h[cur] = y1;
    if (now.y0 > 0) now.y0 = 0;                     // (it is this frame's, for the one that clears it)
    if (now.y1 < y1) now.y1 = y1;
    now.x0 = 0; now.x1 = FIG_W;
    return kept;
}
bool gfx_board_busy(void) { return nout > 0 || ngpu > 0; }
/// What draw puts into the rows r0…r1 of w × h px at the middle of the frame, into out; the frame is left as it was (to the bits the panel
/// shows of one without a dither). The picture has 5 bits of each colour, the nearest (green's sixth repeats its first), so a
/// grey stays a grey, faded too. black: nothing is on the frame yet, so there is nothing to keep.
static void (*spr_filler)(void *ctx, uint16_t *out, int pitch, int r0, int r1);
void gfx_sprite_fill(void (*fill)(void *ctx, uint16_t *out, int pitch, int r0, int r1)) { spr_filler = fill; }
static void sprite_take(int w, int h, int r0, int r1, uint16_t *out, int pitch, bool black, void (*draw)(void *ctx, int x, int y), void *ctx)
{
    if (spr_filler) { spr_filler(ctx, out, pitch, r0, r1); return; }
    extern volatile bool fig__perf_on;
    extern volatile int64_t gfx__perf_pic_us;
    int64_t pt0 = fig__perf_on ? esp_timer_get_time() : 0;
    const int x = (FIG_W - w) / 2 & ~1, y = (FIG_H - h) / 2 & ~1, row = w * 3;
    if (strip && !black) {
        const int s0 = cov_y0, s1 = cov_y1;
        const bool held = hz_hold;
        hz_hold = true;
        strip_take(x, y, w, r0, r1, out, pitch, NULL, draw, ctx);
        hz_hold = held;
        shape_clip_reset(); cov_y0 = s0; cov_y1 = s1;
        if (pt0) gfx__perf_pic_us += esp_timer_get_time() - pt0;
        return;
    }
    if (black && lazy) clear_rect((rect_t){ x, y + r0, x + w, y + r1 });   // (only so far black where a picture is drawn)
    else if (!black) pics_settle();
    const bool on = strip_on;
    strip_on = true;
    uint8_t *at = fb + (y * FIG_W + x) * 3;
    for (int j = r0; j < r1 && black; j++) memset(out + j * pitch, 0, (size_t)w * 2);
    for (int j = r0; j < r1 && !black; j++) {
        gfx__px_save(at + j * FIG_W * 3, out + j * pitch, w);
        memset(at + j * FIG_W * 3, 0, row);
        if (spr_back) for (uint8_t *b = at + j * FIG_W * 3, *e = b + row; b < e; b += 3) { b[0] = (uint8_t)(spr_back >> 16); b[1] = (uint8_t)(spr_back >> 8); b[2] = (uint8_t)spr_back; }
    }
    const int c0 = cov_y0, c1 = cov_y1;
    const bool held = hz_hold;
    shape_clip_reset(); cov_y0 = 0; cov_y1 = FIG_H;
    gfx__frame_clip_set_px(x, y + r0, x + w, y + r1);
    hz_hold = true;
    const rect_t was = now;
    const bool any = op_any;
    if (black) now = (rect_t){ FIG_W, FIG_H, 0, 0 };
    draw(ctx, x, y);
    hz_hold = held;
    gfx_frame_clip_off();
    shape_clip_reset(); cov_y0 = c0; cov_y1 = c1;
    if (black) {                                                        // what it drew, and the frame is black again
        const rect_t d = now;
        const int xa = d.x0 > x ? (d.x0 - x) & ~3 : 0, xb = d.x1 < x + w ? d.x1 - x : w, ya = d.y0 > y + r0 ? d.y0 - y : r0, yb = d.y1 < y + r1 ? d.y1 - y : r1;
        for (int j = ya; j < yb && xa < xb; j++) gfx__px_lift(at + (j * FIG_W + xa) * 3, out + j * pitch + xa, xb - xa);
        if (was.x0 < now.x0) now.x0 = was.x0;
        if (was.y0 < now.y0) now.y0 = was.y0;
        if (was.x1 > now.x1) now.x1 = was.x1;
        if (was.y1 > now.y1) now.y1 = was.y1;
        op_any = any;
    }
    for (int j = r0; j < r1 && !black; j++) gfx__px_swap(at + j * FIG_W * 3, out + j * pitch, w);   // the two change places
    strip_on = on;
    if (pt0) gfx__perf_pic_us += esp_timer_get_time() - pt0;
}
/// What draw would put there, as a hash (nothing is drawn, this pass's own hash stays). 0: it can't be told.
static uint32_t spr_look(int w, int h, void (*draw)(void *ctx, int x, int y), void *ctx)
{
    const uint32_t hz0 = hz, oh0 = op_h;
    const bool dirty0 = hz_dirty, any0 = op_any, on0 = op_on, hold0 = hz_hold, probing0 = probing;
    const rect_t or0 = op_r;
    const int st0 = st_on, c0 = cov_y0, c1 = cov_y1;
    uint32_t sth[GFX_STATES];
    memcpy(sth, st_h, sizeof sth);
    __typeof__(tiles) const tiles0 = tiles;
    tiles = NULL; probing = true; hz_hold = false; hz = 2166136261u; hz_dirty = op_on = false; st_on = -1;
    shape_clip_reset(); cov_y0 = 0; cov_y1 = FIG_H;
    draw(ctx, (FIG_W - w) / 2 & ~1, (FIG_H - h) / 2 & ~1);
    if (spr_back) hz_word(spr_back);
    const uint32_t look = hz_dirty ? 0 : hz ? hz : 1;
    shape_clip_reset(); cov_y0 = c0; cov_y1 = c1;
    memcpy(st_h, sth, sizeof sth);
    tiles = tiles0; probing = probing0; hz_hold = hold0; hz = hz0; hz_dirty = dirty0; op_on = on0; op_any = any0; op_h = oh0; op_r = or0; st_on = st0;
    return look;
}
/// Picture k as it should look now: drawn again when it doesn't (looked at once an epoch).
/// Picture k is to be drawn again. The display may still read it: for two or three frames more it is put down as it was, by the CPU, and then
/// nobody does (false: not yet). Making the display let go took a frame of 100 ms, for every icon that came into the store's list as it moved.
static bool spr_ours(int k)
{
    if (!dir_lent(k)) { sprs[k].olds = 0; return true; }
    if (dir_on && sprs[k].done >= sprs[k].h && ++sprs[k].olds < 8) { sprs[k].old = spr_frame; return false; }
    sprs[k].olds = 0;
    dir_release();
    return true;
}
static bool spr_hurry;                   // gfx_sprites_hurry
void gfx_sprites_hurry(bool on) { spr_hurry = on; }
bool gfx_sprites_hurried(void) { return spr_hurry && !probing && live_next; }
static void spr_check(int k, void (*draw)(void *ctx, int x, int y), void *ctx)
{
    if (sprs[k].old == spr_frame) return;
    if (sprs[k].again && spr_frame >= sprs[k].again) { if (!spr_ours(k)) return; sprs[k].again = 0; sprs[k].done = 0; sprs[k].fresh = true; }
    if (sprs[k].epoch == spr_epoch) return;
    const int64_t lt = esp_timer_get_time();
    const int was_now = spr_now;
    spr_now = k;                                    // (its texts may ask for memory)
    const uint32_t look = spr_look(sprs[k].w, sprs[k].h, draw, ctx);
    spr_now = was_now;
    if (live_next) gfx_live_part(GFX_PART_LOOKS, lt);
    if (!look || look != sprs[k].look) { if (!spr_ours(k)) return; sprs[k].done = 0; sprs[k].fresh = true; }
    sprs[k].look = look; sprs[k].epoch = spr_epoch;
}
/// The colour a picture of board_picture's fades over, in place of black: it adds half a level of the panel's to every pixel. A
/// moving list's frames have no dither, and the panel drops the bits it has no room for: a row at 95 % fell a level in red and
/// blue, not in green, and went from navy to green as it moved. (Green has 6 bits: its half level keeps black black.)
uint32_t fig__picture_back(int alpha)
{
    if (alpha >= 255) return 0;
    const int rb = 4 * 255 / (255 - alpha), g = 3 * 255 / (255 - alpha);
    const int R = rb + (int)(spr_back >> 16 & 255), G = g + (int)(spr_back >> 8 & 255), B = rb + (int)(spr_back & 255);
    return (uint32_t)(R > 255 ? 255 : R) << 16 | (uint32_t)(G > 255 ? 255 : G) << 8 | (uint32_t)(B > 255 ? 255 : B);
}
bool gfx_blank(void) { return !op_any && !hz_dirty; }
static int spr_find(uint32_t id, int sw, int sh)
{
    for (int k = 0; sprs && k < SPRITES; k++) if (sprs[k].px && sprs[k].id == id && sprs[k].w == sw && sprs[k].h == sh) return k;
    return -1;
}
static bool spr_table(void)
{
    if (!jobs && (jobs = heap_caps_malloc(PIC_JOBS * sizeof *jobs + 3 * sizeof *spots, MALLOC_CAP_SPIRAM))) spots = (void *)(jobs + PIC_JOBS);
    if (sprs) return true;
    if (!jobs || !(sprs = heap_caps_calloc(SPRITES, sizeof *sprs, MALLOC_CAP_SPIRAM))) return false;
#if STRIP_GUARD
    static uint8_t host_strip[FIG_W * 3 * (FIG_H * 2 + SPR_STEP)];      // (a frame's rows either side: strip_guard)
    memset(host_strip, 0xA5, sizeof host_strip);
    if (board_frames) strip = host_strip + FIG_W * 3 * FIG_H;
#else
    if (!strip && board_frames) strip = heap_caps_malloc(FIG_W * 3 * SPR_STEP, MALLOC_CAP_SPIRAM);
#endif
    return true;
}
static int spr_make(uint32_t id, int sw, int sh, bool put)
{
    if (!spr_table()) return -1;
    board_mem_stats_t m = { 0 };
    if (!pk && sw >= PACK_W && strip && !(id & GFX_SPRITE_RICH)) {
        const uint32_t free_kb = board_mem_stats(&m) ? m.free_kb : 4096;
        // (the pictures in sight first: the display puts those down itself, a packed one costs the CPU some ms in every frame. The ring took all
        // that was free, and on a watch with less than a megabyte two rows of five were the CPU's: 5 ms a frame, a report of 0x10041)
        const uint32_t first = SPRITE_LOW_KB + 8 + (board_bands() ? PACK_AFTER_KB : 0), rest = free_kb > first + 64 ? free_kb - first : 64;
        uint32_t ring = rest < PACK_RING / 1024 ? rest * 1024 & ~0xFFFu : PACK_RING;
        // (in one piece: a smaller one where there is none that big)
        for (; !pk && ring >= 64 * 1024 && free_kb >= SPRITE_LOW_KB + (sizeof *pk + ring) / 1024; ring -= ring / 4 & ~0xFFFu)
            if ((pk = heap_caps_calloc(1, sizeof *pk + ring, MALLOC_CAP_SPIRAM))) pk->cap = ring;
    }
    const bool pad = GPU_MAY && !spr_back;                     // (black round it, for the GPU: gfx_pic_t)
    const int pitch = pad ? (sw + GFX_PIC_L + 3 + 15) & ~15 : sw, rows = pad ? sh + GFX_PIC_T + 3 : sh;
    const int k = spr_new((size_t)pitch * rows * 2, put);
    if (k < 0) return -1;
    if (pad) { memset(sprs[k].px, 0, (size_t)pitch * rows * 2); sprs[k].px += GFX_PIC_T * pitch + GFX_PIC_L; }
    gfx_sprites_made++;
    sprs[k] = (sprite_t){ .id = id, .w = sw, .h = sh, .pitch = pitch, .fresh = true, .px = sprs[k].px, .mem = sprs[k].mem, .bytes = sprs[k].bytes, .seen = spr_frame, .shown = put ? spr_frame : 0 };
    return k;
}
static bool ahead(const void *of, uint32_t id, int sw, int sh, void (*draw)(void *ctx, int x, int y), void *ctx)
{
    if (!board_moves() || GFX_SCALED || fc_on || spr_no || (!probing && (!live_next || spr_took)) || sw < 2 || sh < 2 || sw > FIG_W || sh > FIG_H) return false;
    int k = spr_of == of ? spr_find(id, sw, sh) : -1;
    if (k >= 0 && sprs[k].rough && !gfx_sprites_hurried() && sprs[k].old != spr_frame) {         // (drawn the quick way on a fling: well, now that there is time)
        if (!spr_ours(k)) return false;
        sprs[k].rough = false; sprs[k].done = 0; sprs[k].fresh = true;
    }
    if (k >= 0) { sprs[k].seen = spr_frame; spr_check(k, draw, ctx); }  // (soon in sight: not the one to go)
    if (k >= 0 && sprs[k].done >= sh) return false;
    // in a probe the frame to be drawn next lends its middle, if the display is done with it
    if (spr_rest && spr_of != of) {                                     // (two lists on one screen: the first has them)
        static uint32_t owned;
        if (owned == spr_epoch) return false;
        owned = spr_epoch;
    }
    if (k < 0 && spr_rest && !spare((size_t)sw * sh * 2) && !first_six((size_t)sw * sh * 2)) return false;
    if (spr_of != of) { gfx_sprites_drop(); spr_of = of; }
    const bool rest = probing, lent = rest && spr_table() && !strip;
    if (lent && (spr_away || xSemaphoreTake(idle[cur], 0) != pdTRUE)) return false;
    if (k < 0 && (k = spr_make(id, sw, sh, false)) >= 0) spr_check(k, draw, ctx);
    const int had = k >= 0 ? sprs[k].done : 0;
    if (k >= 0 && (pack_fill(k) || sprs[k].done > had)) { spr_ahead_px += sw * (sprs[k].done - had) / 4; spr_did = true; spr_steps++; }
    else if (k >= 0) {
        uint8_t *const was = fb;
        const rect_t touched = now;
        const int raws = nraw;
        const bool black = !strip && spr_black();
        if (rest) { fb = fbs[cur]; probing = false; }
        const bool hurry = gfx_sprites_hurried();
        const int step = spr_quick && !rest && !hurry ? SPR_QUICK : SPR_STEP;
        const int to = sw * sh > 414 * step && sprs[k].done + step < sh - step / 3 ? sprs[k].done + step : sh;
        const uint32_t lost = text_failed;
        spr_now = k;
        sprite_take(sw, sh, sprs[k].done, to, sprs[k].px, sprs[k].pitch, black, draw, ctx);
        spr_now = -1;
        if (text_failed != lost) sprs[k].again = spr_frame + 6;
        spr_ahead_px += sw * (to - sprs[k].done);
        sprs[k].done = to; spr_did = true; spr_steps++;
        if (hurry) sprs[k].rough = true;
        if (rest) { fb = was; probing = true; }
        now = touched; nraw = raws;
    }
    if (lent) xSemaphoreGive(idle[cur]);
    return k >= 0;
}
bool gfx_sprite_ahead(const void *of, uint32_t id, int sw, int sh, void (*draw)(void *ctx, int x, int y), void *ctx)
{
    // a probe's: two steps, and more while it is quick (a finger rests a tenth of a second before it moves)
    if (probing && spr_steps >= 2 && (spr_steps >= 6 || esp_timer_get_time() - spr_since > 12000)) return false;
    const bool held = hz_hold;
    spr_busy = hz_hold = true;                                          // (what it does to the clips isn't this pass's)
    const int64_t at = esp_timer_get_time();
    const bool did = ahead(of, id, sw, sh, draw, ctx);
    if (did && live_next) gfx_live_part(GFX_PART_AHEAD, at);
    spr_busy = false; hz_hold = held;
    return did;
}
/// The rows r0… of a row of a list, drawn and packed. more: only where nothing is lost for it. False: it isn't kept.
static bool pack_band(pack_t n, bool more, void (*draw)(void *ctx, int x, int y), void *ctx)
{
    const int c0 = cov_y0, c1 = cov_y1, raws = nraw;
    const bool held = hz_hold, rest = probing, busy = spr_busy;
    const uint32_t lost = text_failed;
    uint8_t *const was = fb;
    const rect_t touched = now;
    n.r1 = (int16_t)(n.r0 + SPR_STEP < n.h ? n.r0 + SPR_STEP : n.h);
    spr_busy = hz_hold = true; probing = false;
    if (rest) fb = fbs[cur];
    strip_take((FIG_W - n.w) / 2 & ~1, (FIG_H - n.h) / 2 & ~1, n.w, n.r0, n.r1, NULL, 0, &n.len, draw, ctx);
    spr_busy = busy; hz_hold = held; probing = rest; fb = was;
    shape_clip_reset(); cov_y0 = c0; cov_y1 = c1; now = touched; nraw = raws;
    return pk && text_failed == lost && pack_put(n, strip, more);
}
static bool pack_may(int sw, int sh) { return pk && strip && !strip_on && !spr_no && !GFX_SCALED && !fc_on && sw >= PACK_W && sh >= 2 && sw <= FIG_W && sh <= FIG_H; }
/// A row in sight with no memory for a picture: all its bands packed, drawn now if they weren't.
static bool pack_ready(uint32_t id, int sw, int sh, void (*draw)(void *ctx, int x, int y), void *ctx)
{
    uint32_t look = 0;
    for (int r0 = 0; r0 < sh; r0 += SPR_STEP) {
        if (!pack_may(sw, sh)) return false;
        pack_t *e = pack_find(id, sw, sh, r0);
        if (!e || e->epoch != spr_epoch) {
            if (!look && !(look = spr_look(sw, sh, draw, ctx))) return false;
            if (!e || e->look != look) {
                spr_took = true; gfx_sprites_late++;
                if (!pack_band((pack_t){ .id = id, .look = look, .epoch = spr_epoch, .w = (int16_t)sw, .h = (int16_t)sh, .r0 = (int16_t)r0 }, false, draw, ctx)) return false;
                e = pack_find(id, sw, sh, r0);
            }
        }
        e->epoch = spr_epoch; e->shown = spr_frame;
    }
    return true;
}
bool gfx_sprites_keep(void) { return probing && spr_rest && pk && !pk->full && pk_epoch != spr_epoch; }
void gfx_sprites_kept(void) { if (pk) pk_epoch = spr_epoch; }
int gfx_sprite_keep(const void *of, uint32_t id, int sw, int sh, void (*draw)(void *ctx, int x, int y), void *ctx)
{
    if (!gfx_sprites_keep() || spr_of != of || !pack_may(sw, sh)) return 0;
    const int k = spr_find(id, sw, sh);
    uint32_t look = 0;
    for (int r0 = 0; r0 < sh; r0 += SPR_STEP) {
        pack_t *e = pack_find(id, sw, sh, r0);
        if (e && e->epoch == spr_epoch) continue;
        if (spr_steps >= 2 && esp_timer_get_time() - spr_since > 12000) { spr_did = true; return 2; }
        if (k >= 0 && sprs[k].done >= sh && sprs[k].epoch == spr_epoch) {      // (it is a picture: from there)
            if (!sprs[k].look || sprs[k].again) return 0;
            pack_pic(k, true);
            spr_steps++; spr_did = true;
            return pk->full ? 0 : 1;
        }
        if (!look && !(look = spr_look(sw, sh, draw, ctx))) return 0;
        if (!pk) return 0;                                              // (its texts had the memory)
        if ((e = pack_find(id, sw, sh, r0)) && e->look == look) { e->epoch = spr_epoch; continue; }
        spr_steps++; spr_did = true;
        return pack_band((pack_t){ .id = id, .look = look, .epoch = spr_epoch, .w = (int16_t)sw, .h = (int16_t)sh, .r0 = (int16_t)r0 }, true, draw, ctx);
    }
    return 0;
}
/// Picture k's index for a moving list's row, drawn now if it isn't ready. -1: none (no memory, or the next frames').
static int spr_have(uint32_t id, int sw, int sh, void (*draw)(void *ctx, int x, int y), void *ctx)
{
    int k = spr_find(id, sw, sh);
    if (!probing && spr_most && spr_drawn >= spr_most && (k < 0 || sprs[k].done < sh)) return -1;   // (the next frames')
    if (k < 0 && !probing) k = spr_make(id, sw, sh, true);
    if (k >= 0 && !probing) { sprs[k].seen = spr_frame; spr_check(k, draw, ctx); }   // (in sight: not the one to go for the memory its texts need)
    if (k < 0) return -1;
    if (sprs[k].done < sh) {
        if (probing) return -1;
        const int64_t kt = esp_timer_get_time();
        const bool all_there = pack_fill(k);
        gfx_live_part(GFX_PART_KEEP, kt);
        if (all_there) { gfx_sprites_unpacked++; return k; }
        gfx_sprites_late++;
        const int64_t late0 = esp_timer_get_time();
        const uint32_t lost = text_failed;
        spr_now = k;
        sprite_take(sw, sh, sprs[k].done, sh, sprs[k].px, sprs[k].pitch, spr_black(), draw, ctx);
        spr_now = -1;
        if (text_failed != lost) sprs[k].again = spr_frame + 6;     // (kept as it was, the words were missing till the list stopped)
        sprs[k].done = sh; spr_took = true; spr_drawn++;
        if (spr_hurry) sprs[k].rough = true;
        gfx_live_part(GFX_PART_LATE, late0);
    }
    return k;
}
void gfx_sprite_ready(const void *of, uint32_t id, int sw, int sh, void (*draw)(void *ctx, int x, int y), void *ctx)
{
    if (probing || !live_next || fc_on || GFX_SCALED || spr_no || !gfx_blank() || sw < 2 || sh < 2 || sw > FIG_W || sh > FIG_H) return;
    if (spr_of != of) { gfx_sprites_drop(); spr_of = of; }
    const int k = spr_find(id, sw, sh);
    if (k >= 0 && sprs[k].done >= sh && sprs[k].epoch == spr_epoch && !sprs[k].again) { sprs[k].seen = sprs[k].shown = spr_frame; return; }
    const int got = spr_have(id, sw, sh, draw, ctx);
    if (got >= 0) sprs[got].seen = sprs[got].shown = spr_frame;                           // (in sight: not the one to go for the next row's)
}
bool gfx_sprite(const void *of, uint32_t id, int sw, int sh, void (*draw)(void *ctx, int x, int y), void *ctx,
                float fx, float fy, float fw, float fh, int y0, int y1, float a)
{
    if (!live_next || fc_on || GFX_SCALED || sw < 2 || sh < 2 || sw > FIG_W || sh > FIG_H) return false;
    if (spr_of != of) { gfx_sprites_drop(); spr_of = of; }
    if (spr_no) return false;
    // the GPU's: the pixels it touches at all (a hair less: 52.0001 isn't the next one); the board's: whole ones
    const bool fine = gpu_on && gfx_gpu_pics && !spr_back;
    int x = (int)floorf(fx + (fine ? 0.02f : 0.5f)), y = (int)floorf(fy + (fine ? 0.02f : 0.5f));
    const int w = fine ? (int)ceilf(fx + fw - 0.02f) - x : (int)(fw + 0.5f), h = fine ? (int)ceilf(fy + fh - 0.02f) - y : (int)(fh + 0.5f);
    // (an icon that grows as it moves: about its middle, or corner and size, rounded each by itself, shook it)
    if (!fine && sw == sh) { x = (int)floorf(fx + (fw - w) / 2 + 0.5f); y = (int)floorf(fy + (fh - h) / 2 + 0.5f); }
    if (w < 2 || h < 2) return false;
    // (one on its way out at a side, a card swiped away: the columns of it that are on the glass)
    const int c0 = x < 0 ? -x : 0, c1 = x + w > FIG_W ? FIG_W - x : w;
    if (c1 - c0 < 2) return true;
    const int k = spr_have(id, sw, sh, draw, ctx);
    const bool packed = k < 0 && !probing && !(id & GFX_SPRITE_RICH) && pack_ready(id, sw, sh, draw, ctx);
    if (k < 0 && !packed) { if (!probing && !(spr_most && spr_drawn >= spr_most)) gfx_sprites_missed++; return false; }   // (the next frames' isn't for want of memory)
    if (!probing && !packed) sprs[k].seen = sprs[k].shown = spr_frame;
    const uint16_t *px = packed ? NULL : sprs[k].px;
    const float v[5] = { fine ? fx : (float)x, fine ? fy : (float)y, fine ? fw : (float)w, fine ? fh : (float)h, a };
    gfx_op(x + c0, y, x + c1, y + h); gfx_hash_f(201, v, 5); gfx_hash_bytes(&px, sizeof px); gfx_hash_bytes(&id, sizeof id);
    strip_on = true;                                                // (put down with the others, not drawn now)
    const bool skip = gfx_op_skip();
    strip_on = false;
    if (skip) return true;
    if (y0 < band_y) y0 = band_y;
    if (y1 > FIG_H) y1 = FIG_H;
    // cut at the glass's end: whole rows of the picture, so the cut edge may sit half a row off (at the rim, moving)
    int s0 = 0, s1 = sh, d0 = y, d1 = y + h;
    if (y + h - y0 < 2) return true;
    if (d0 < y0 && band_y && y0 == band_y && !fine) {                                // (under the bar where the cut falls on a whole row of it, or what is left shook: all but black there)
        int best = h;
        for (int d = y0; d < y0 + 8 && d < y + h; d++) {
            const int e = (d - y) * sh % h, off = e < h - e ? e : h - e;
            if (off < best) { best = off; d0 = d; s0 = ((d - y) * sh + h / 2) / h; }
        }
    } else if (d0 < y0) { s0 = (y0 - y) * sh / h; d0 = y0; }
    if (d1 > y1) { s1 = (y1 - y) * sh / h; d1 = y1; }
    const int alpha = (int)(a * 255 + 0.5f);
    if (d1 - d0 < 2 || s1 - s0 < 2 || alpha <= 0) return true;
    if (nout || ngpu || njobs == PIC_JOBS) pics_go();                       // (after what was drawn over the last lot, or there is no more room)
    pics_wait();
    race_put++;
    const int sx0 = c0 * sw / w;
    int sx1 = c1 == w ? sw : c1 * sw / w;
    if (sx1 - sx0 < 2) sx1 = sx0 + 2 <= sw ? sx0 + 2 : sw;
    if (dir_on && !packed && alpha >= 255 && (c1 - c0) * 12 >= sx1 - sx0 && (d1 - d0) * 12 >= s1 - s0) {                                // the display's own
        dirs_t *s = &dirs[cur];
        if (sprs[k].fresh) { board_pictures_begin((uint8_t *)(uintptr_t)px, (size_t)sprs[k].pitch * sh * 2); sprs[k].fresh = false; }
        if (sprs[k].old == spr_frame) {
            pics_settle();
            const dir_t q = { { x + c0, d0, x + c1, d1 }, px + s0 * sprs[k].pitch + sx0, sprs[k].pitch, sx1 - sx0, s1 - s0, d0, d1 - d0 };
            dir_part(&q, d0, d1);
            return true;
        }
        if (s->nd == DIRS) { int i = 0; for (int j = 1; j < DIRS; j++) if (rect_px(s->d[j].r) < rect_px(s->d[i].r)) i = j; dir_gone(i); }
        sprs[k].lent = spr_frame;
        s->d[s->nd++] = (dir_t){ { x + c0, d0, x + c1, d1 }, px + s0 * sprs[k].pitch + sx0, sprs[k].pitch, sx1 - sx0, s1 - s0, d0, d1 - d0 };
        return true;
    }
    if (packed) {
        jobs[njobs++] = (pic_job_t){ .sw = sx1 - sx0, .sh = s1 - s0, .x = x + c0, .y = d0, .w = c1 - c0, .h = d1 - d0, .alpha = alpha > 255 ? 255 : alpha, .srcw = sw, .srch = sh, .id = id, .s0 = s0, .sx0 = sx0 };
        gfx_touch(x + c0, d0, x + c1, d1);
        return true;
    }
    jobs[njobs++] = (pic_job_t){ px + s0 * sprs[k].pitch + sx0, sprs[k].pitch, sx1 - sx0, s1 - s0, x + c0, d0, c1 - c0, d1 - d0, alpha > 255 ? 255 : alpha, sprs[k].fresh,
                                  px, sw, sh, fx, fy, fw / sw, fh / sh };
    if (fine || (!s0 && s1 == sh && !sx0 && sx1 == sw)) sprs[k].fresh = false;           // (the GPU's side sees to all of it, cut or not)
    gfx_touch(x + c0, d0, x + c1, d1);
    return true;
}
static void pass_begin(void)             // a pass of drawing, probe or not, hashes from nothing
{
    hz = 2166136261u; hz_dirty = tl_no = op_on = op_any = false; st_on = -1;
    memset(st_h, 0, sizeof st_h);
    if (tiles) memset(&tiles[tl_panel ^ 1], 0, sizeof *tiles);
}
void gfx_hash_hold(bool on) { hz_hold = on; }
void gfx_hash_f(int tag, const float *v, int n)
{
    if (hz_hold) return;
    hz_word(0x9E370000u | (uint32_t)tag);
    for (int i = 0; i < n; i++) { uint32_t w; memcpy(&w, &v[i], 4); hz_word(w); }
}
void gfx_hash_bytes(const void *p, size_t n)
{
    if (hz_hold) return;
    const uint8_t *b = p;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    hz_word(h ^ (uint32_t)n);
}
void gfx_hash_dirty(void) { if (!hz_hold) hz_dirty = true; }
bool gfx_probing(void) { return probing; }
bool gfx_probe_worth(void) { return !gfx_skip_off && last_stable && panel_valid && !all && !gfx_want_snap; }
bool gfx_retain_ok(void) { return !gfx_skip_off && panel_valid && !all && !gfx_want_snap && begun >= 2; }
uint32_t gfx_probe_hash(bool *dirty)
{
    probing = false;
    if (dirty) *dirty = hz_dirty;
    return hz;
}
static void clip_reset(void)   // every pass starts unclipped
{
    shape_clip_reset(); cov_y0 = 0; cov_y1 = FIG_H;
#if GFX_SCALED
    cov_ry0 = 0; cov_ry1 = FIG_REF_H;
#endif
}
void gfx_probe_begin(void) { probing = true; spr_want = false; spr_steps = 0; spr_since = esp_timer_get_time(); clip_reset(); pass_begin(); }
bool gfx_probe_end(void)
{
    probing = false;
    bool same = !hz_dirty && panel_valid && hz == panel_hash;
    if (!same) last_stable = false;
    return same;
}
bool gfx_damage_worth(void) { return tiles && tl_valid && gfx_retain_ok(); }
int gfx_damage(int r[GFX_DAMAGE_MAX][4])
{
    probing = false;
    const tiles_t *was = &tiles[tl_panel], *is = &tiles[tl_panel ^ 1];
    if (hz_dirty || tl_no || was->wide != is->wide) return -1;
    #define EDGE(i, size) (((i) * (size) + TN - 1) / TN)      // the tile's first pixel (gfx_op_skip's x · TN / FIG_W)
    int n = 0;
    for (int y = 0; y < TN; y++) {
        int a = TN, b = -1;
        for (int x = 0; x < TN; x++) if (was->t[y * TN + x] != is->t[y * TN + x]) { if (x < a) a = x; b = x; }
        if (b < 0) continue;
        r[n][0] = (int)floorf(gfx_ref(EDGE(a, FIG_W))); r[n][2] = (int)ceilf(gfx_ref(EDGE(b + 1, FIG_W)));
        r[n][1] = (int)floorf(gfx_ref(EDGE(y, FIG_H))); r[n][3] = (int)ceilf(gfx_ref(EDGE(y + 1, FIG_H)));
        n++;
    }
    #undef EDGE
    probe_hz = hz;
    if (!n) { last_stable = hz == panel_hash; panel_hash = hz; tl_panel ^= 1; }   // (not stable: something moves, unseen)
    return n;
}
void gfx_damage_commit(void) { tl_commit = true; tl_panel ^= 1; }
void gfx_skip(void) { gfx_skipped++; }
bool gfx_wait_idle(int ms)
{
    bool ok = true;
    for (int i = 0; i < 2; i++) {
        if (xSemaphoreTake(idle[i], pdMS_TO_TICKS(ms)) == pdTRUE) xSemaphoreGive(idle[i]);
        else ok = false;
    }
    return ok;
}

void gfx_frame_clip_end_clean(void)
{
    // what writers that don't clip drew outside the clip goes back to black now (another layer draws there next)
    if (!probing && fc_on)
        for (int k = 0; k < nraw; k++) {
            rect_t q = raw[k];
            for (int y = q.y0; y < q.y1; y++) {
                uint8_t *row = fb + y * FIG_W * 3;
                if (y < fc.y0 || y >= fc.y1) { memset(row + q.x0 * 3, 0, (q.x1 - q.x0) * 3); continue; }
                if (q.x0 < fc.x0) memset(row + q.x0 * 3, 0, ((q.x1 < fc.x0 ? q.x1 : fc.x0) - q.x0) * 3);
                if (q.x1 > fc.x1) { int a = q.x0 > fc.x1 ? q.x0 : fc.x1; memset(row + a * 3, 0, (q.x1 - a) * 3); }
            }
        }
    nraw = 0;
    gfx_frame_clip_off();
}

// ----- a layer kept as a picture (gfx.h gfx_snap_*): a screen that doesn't change while it moves (nav's screen under an
// opening app, or leaving one) is drawn once into a frame of its own, then each frame copied transformed and dimmed, only
// where the other layer leaves room: drawing the launcher (45 ms) and painting the app's disc black (13–25 ms) every
// frame made opening an app 11 fps on the board (2026-11-05) -----
static uint8_t *lsnap;                    // FIG_W × FIG_H × 3, PSRAM, on first use
static int16_t *lsnap_x;                  // each row's drawn extent [x0, x1) in the picture (2 × FIG_H; x0 ≥ x1: none)
static bool lsnap_on;
static uint8_t *lsnap_saved_fb;
static bool lsnap_saved_fc;
static void lsnap_mark(int x0, int y0, int x1, int y1)
{
    for (int y = y0; y < y1; y++) {
        if (x0 < lsnap_x[2 * y]) lsnap_x[2 * y] = (int16_t)x0;
        if (x1 > lsnap_x[2 * y + 1]) lsnap_x[2 * y + 1] = (int16_t)x1;
    }
}
bool gfx_snap_begin(void)
{
    if (probing) return false;
    if (!lsnap) lsnap = heap_caps_calloc(1, FIG_W * FIG_H * 3 + 16, MALLOC_CAP_SPIRAM);     // (black; snap_run reads ahead)
    if (!lsnap_x) lsnap_x = heap_caps_calloc(2 * FIG_H, sizeof(int16_t), MALLOC_CAP_SPIRAM);  // (0, 0: empty rows)
    if (!lsnap || !lsnap_x) return false;
    // only the rows the last picture drew need clearing; then every row starts empty
    for (int y = 0; y < FIG_H; y++) {
        int a = lsnap_x[2 * y], b = lsnap_x[2 * y + 1];
        if (a < b) memset(lsnap + (y * FIG_W + a) * 3, 0, (b - a) * 3);
        lsnap_x[2 * y] = FIG_W; lsnap_x[2 * y + 1] = 0;
    }
    lsnap_on = true;
    lsnap_saved_fb = fb; lsnap_saved_fc = fc_on;
    fb = lsnap; fc_on = false;
    clip_reset(); shape__clip_apply();
    hz_hold = true;
    return true;
}


void gfx_snap_end(void)
{
    hz_hold = false; lsnap_on = false;
    fb = lsnap_saved_fb; fc_on = lsnap_saved_fc;
    nraw = 0;
    clip_reset(); shape__clip_apply();
}
const uint8_t *gfx_snap_px(void) { return lsnap; }
void gfx_snap_release(void)              // the transition is over: its picture (a whole frame) goes back to the heap
{
    heap_caps_free(lsnap); lsnap = NULL;
    heap_caps_free(lsnap_x); lsnap_x = NULL;
}
// pixels x0…x1 of a frame row from the picture's row srow, at weight w (0…256): sx is x0's source x (16.16), step a pixel's.
// Only the drawn part [ex0, ex1) is read, and nothing is written where it's black (the frame is)
static void snap_run(uint8_t *drow, int x0, int x1, const uint8_t *srow, int32_t sx, int32_t step, int ex0, int ex1, uint32_t w)
{
    if (w == 0 || x1 <= x0) return;
    int32_t lo = ex0 << 16, hi = ex1 << 16;
    if (sx < lo) { int n = (lo - sx + step - 1) / step; x0 += n; sx += n * step; }
    if (sx >= hi) return;
    int n = (hi - sx + step - 1) / step;
    if (n > x1 - x0) n = x1 - x0;
    const bool four = step <= 81920;                               // 4 frame pixels take 5 of the picture's at most
    for (uint8_t *d = drow + x0 * 3; n > 0; n--, sx += step, d += 3) {
        const uint8_t *p = srow + (sx >> 16) * 3;
        uint32_t v; memcpy(&v, p, 4);
        if (!(v & 0xFFFFFF)) {
            uint32_t q[3];
            while (four && n > 4 && (memcpy(q, p + 3, 12), !(q[0] | q[1] | q[2]))) { n -= 4; d += 12; sx += 4 * step; p = srow + (sx >> 16) * 3; }
            memcpy(&v, p, 4);
            if (!(v & 0xFFFFFF)) continue;
        }
        if (w < 256) v = (((v & 0xFF00FF) * w >> 8) & 0xFF00FF) | (((v & 0xFF00) * w >> 8) & 0xFF00);
        d[0] = (uint8_t)v; d[1] = (uint8_t)(v >> 8); d[2] = (uint8_t)(v >> 16);
    }
}
void gfx_snap_blit(float k, float tx, float ty, float a, float dcx, float dcy, float dr, float da)
{
    if (probing) { float v[8] = { k, tx, ty, a, dcx, dcy, dr, da }; gfx_hash_f(200, v, 8); hz_dirty = true; return; }
    if (!lsnap || a <= 0.004f || k <= 0.01f) return;
    gfx_hash_dirty();
#if GFX_SCALED
    tx = gfx_px(tx); ty = gfx_px(ty); dcx = gfx_px(dcx); dcy = gfx_px(dcy); dr = gfx_px(dr);
#endif
    int A = (int)(a * 256 + 0.5f); if (A > 256) A = 256;
    int B = (int)(A * (1 - da) + 0.5f); if (B < 0) B = 0;           // under the disc
    const float c = FIG_W / 2.0f;
    int32_t step = (int32_t)(65536.0f / k);                       // source px a destination px, 16.16
    for (int y = 0; y < FIG_H; y++) {
        if (y < cov_y0 || y >= cov_y1 || (fc_on && (y < fc.y0 || y >= fc.y1))) continue;
        int sy = (int)floorf(c + (y + 0.5f - c - ty) / k);
        if (sy < 0 || sy >= FIG_H) continue;
        int ex0 = lsnap_x[2 * sy], ex1 = lsnap_x[2 * sy + 1];          // the picture's drawn part of that row
        if (ex0 >= ex1) continue;
        int x0, x1; shape_round_inset(y, &x0, &x1);                    // the glass
        if (fc_on) { if (x0 < fc.x0) x0 = fc.x0; if (x1 > fc.x1) x1 = fc.x1; }
        // left of the disc, the pixel its edge crosses, under it, its other edge, right of it
        int end[5] = { x1, x1, x1, x1, x1 }, w[5] = { A, A, B, A, A };
        float dy = y + 0.5f - dcy;
        if (dr > 0 && fabsf(dy) < dr) {
            float h = sqrtf(dr * dr - dy * dy), el = dcx - h, er = dcx + h;
            int l = (int)floorf(el), r = (int)ceilf(er);
            end[0] = l; end[1] = l + 1; end[2] = r - 1; end[3] = r;
            w[1] = B + (int)((A - B) * (el - l)); w[3] = B + (int)((A - B) * (r - er));
        }
        for (int q = 0; q < 5 && x0 < x1; q++) {
            int e = end[q] < x1 ? end[q] : x1;
            if (e <= x0) continue;
            snap_run(fb + y * FIG_W * 3, x0, e, lsnap + sy * FIG_W * 3, (int32_t)((c + (x0 + 0.5f - c - tx) / k) * 65536.0f), step, ex0, ex1, w[q]);
            if (w[q]) gfx_touch(x0, y, e, y + 1);
            x0 = e;
        }
    }
}

// ----- a transition as two still pictures the board's hardware moves (gfx_hw_img565: the watch's Display Engine) -----
// Both screens are drawn once, on the transition's first frame, into the empty frame and from there into a picture of the
// panel's own 16 bits; after that the CPU draws neither. 0: the screen under, 1: the one on top. They take what memory
// there is: smaller ones are stretched, and no one reads a screen that moves.
#if !GFX_SCALED
static struct { uint16_t *px; int w; uint32_t ver; } pics[2];
static uint8_t *pics_sav;                 // what is round a disc while the picture over it is laid (rows' ends)
static size_t pics_sav_cap;
static uint32_t pics_ver;                 // (never the same for two pictures: the engine's cache goes by it)
static int pics_last[2];                  // the sizes the last transition had, for a board's diagnostics
static rect_t pics_now;
static bool pics_fc;
bool (*gfx_hw_to565)(uint16_t *dst, int dw, int dh, const uint8_t *src);
void gfx_pics_sizes(int *under, int *top) { *under = pics_last[0]; *top = pics_last[1]; }
void gfx_pics_release(void)
{
    for (int i = 0; i < 2; i++) { heap_caps_free(pics[i].px); pics[i].px = NULL; }
    heap_caps_free(pics_sav); pics_sav = NULL; pics_sav_cap = 0;
}
bool gfx_pics_alloc(void)
{
    if (!gfx_hw_img565) return false;
    if (pics[0].px && pics[1].px) return true;
    static const int16_t W[][2] = { { 466, 466 }, { 352, 466 }, { 312, 466 }, { 234, 466 }, { 312, 352 }, { 234, 312 }, { 234, 234 } };
    for (unsigned k = 0; k < sizeof W / sizeof W[0]; k++) {
        gfx_pics_release();
        for (int i = 1; i >= 0; i--) pics[i].px = heap_caps_malloc((size_t)W[k][i] * W[k][i] * 2, MALLOC_CAP_SPIRAM);
        if (!pics[0].px || !pics[1].px) continue;
        for (int i = 0; i < 2; i++) pics_last[i] = pics[i].w = W[k][i];
        return true;
    }
    gfx_pics_release();
    return false;
}
void gfx_pics_swap(void) { __typeof__(pics[0]) t = pics[0]; pics[0] = pics[1]; pics[1] = t; }
/// The frame must be empty: the screen is drawn there first (gfx_pic_end takes it away again).
bool gfx_pic_begin(void)
{
    if (probing || lsnap_on || now.x0 < now.x1) return false;
    pics_now = now; pics_fc = fc_on;
    fc_on = false; nraw = 0; hz_hold = true;
    clip_reset(); shape__clip_apply();
    return true;
}
static uint16_t to565(uint32_t r, uint32_t g, uint32_t b) { return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3); }
void gfx_pic_end(int i)
{
    const int w = pics[i].w;
    uint16_t *d = pics[i].px;
    pics[i].ver = ++pics_ver;
    if (!gfx_hw_to565 || !gfx_hw_to565(d, w, w, fb)) {
        const int step = (FIG_W << 16) / w;                             // (each pixel two by two of the frame's when it shrinks)
        for (int y = 0; y < w; y++) {
            const int sy = (int)(((int64_t)y * step) >> 16);
            const uint8_t *a = fb + sy * FIG_W * 3, *b = sy + 1 < FIG_H ? a + FIG_W * 3 : a;
            if (w == FIG_W) { for (int x = 0; x < w; x++, a += 3) *d++ = to565(a[0], a[1], a[2]); continue; }
            for (int x = 0, s = 0; x < w; x++, s += step) {
                const int o = (s >> 16) * 3, n = (s >> 16) + 1 < FIG_W ? o + 3 : o;
                *d++ = to565((uint32_t)(a[o] + a[n] + b[o] + b[n]) >> 2, (uint32_t)(a[o + 1] + a[n + 1] + b[o + 1] + b[n + 1]) >> 2,
                             (uint32_t)(a[o + 2] + a[n + 2] + b[o + 2] + b[n + 2]) >> 2);
            }
        }
    }
    if (now.x0 < now.x1) for (int y = now.y0 < 0 ? 0 : now.y0; y < now.y1 && y < FIG_H; y++) memset(fb + y * FIG_W * 3, 0, FIG_W * 3);
    now = pics_now; fc_on = pics_fc; nraw = 0;
    hz_hold = false;
    clip_reset(); shape__clip_apply();
}
/// The columns of a row a disc covers, whole pixels and those its edge crosses; false: none.
static bool disc_row(int y, float cx, float cy, float r, int x0, int x1, int *l, int *e, float *el, float *er)
{
    const float dy = y + 0.5f - cy;
    if (fabsf(dy) >= r) return false;
    const float h = sqrtf(r * r - dy * dy);
    *el = cx - h; *er = cx + h;
    *l = (int)floorf(*el); *e = (int)ceilf(*er);
    if (*l < x0) *l = x0;
    if (*e > x1) *e = x1;
    return *l < *e;
}
static void edge_px(uint8_t *q, const uint8_t *was, float m)            // m of the picture's pixel, the rest what was there
{
    const int k = m <= 0 ? 0 : m >= 1 ? 256 : (int)(m * 256);
    for (int c = 0; c < 3; c++) q[c] = (uint8_t)((was[c] * (256 - k) + q[c] * k) >> 8);
}
bool gfx_pic_blit(int i, float k, float tx, float ty, float a, bool over, float r, int cy0, int cy1)
{
    if (probing || !pics[i].px) return false;
    const int alpha = a >= 1 ? 255 : (int)(a * 255 + 0.5f);
    if (alpha <= 0 || k <= 0.01f) return true;
    const float c = FIG_W / 2.0f, cx = c + tx, cy = c + ty, l = cx - c * k, t = cy - c * k, s = pics[i].w / (FIG_W * k);
    int x0 = (int)lroundf(l), x1 = (int)lroundf(l + FIG_W * k), y0 = (int)lroundf(t), y1 = (int)lroundf(t + FIG_H * k);
    if (x0 < 0) x0 = 0;
    if (x1 > FIG_W) x1 = FIG_W;
    if (y0 < cy0) y0 = cy0;
    if (y1 > cy1) y1 = cy1;
    if (y0 < cov_y0) y0 = cov_y0;
    if (y1 > cov_y1) y1 = cov_y1;
    if (fc_on) {
        if (x0 < fc.x0) x0 = fc.x0;
        if (x1 > fc.x1) x1 = fc.x1;
        if (y0 < fc.y0) y0 = fc.y0;
        if (y1 > fc.y1) y1 = fc.y1;
    }
    if (x1 - x0 < 8 || y1 - y0 < 8) return true;                        // (a sliver: the next frame shows more of it)
    const int W = pics[i].w;
    int sx0 = (int)lroundf((x0 - l) * s), sx1 = (int)lroundf((x1 - l) * s), sy0 = (int)lroundf((y0 - t) * s), sy1 = (int)lroundf((y1 - t) * s);
    if (sx1 > W) sx1 = W;
    if (sy1 > W) sy1 = W;
    if (sx0 > sx1 - 4) sx0 = sx1 - 4;
    if (sy0 > sy1 - 4) sy0 = sy1 - 4;
    if (sx0 < 0) sx0 = 0;
    if (sy0 < 0) sy0 = 0;
    if (sx1 - sx0 < 4 || sy1 - sy0 < 4) return true;
    const int dw = x1 - x0;
    int m0, m1;
    float el, er;
    const bool round = r > 0 && !(k >= 0.999f && fabsf(tx) < 0.5f && fabsf(ty) < 0.5f);
    if (round) {                                                        // what the picture's corners would cover, and its edge's pixels
        size_t need = 0, o = 0;
        for (int y = y0; y < y1; y++) need += disc_row(y, cx, cy, r, x0, x1, &m0, &m1, &el, &er) ? (size_t)(dw - (m1 - m0) + 2) * 3 : (size_t)dw * 3;
        if (need > pics_sav_cap) {
            heap_caps_free(pics_sav);
            pics_sav_cap = (size_t)FIG_W * FIG_H;               // (the square less its disc, 0.22 of it, and the edges: once is enough)
            if (pics_sav_cap < need) pics_sav_cap = need;
            pics_sav = heap_caps_malloc(pics_sav_cap, MALLOC_CAP_SPIRAM);
            if (!pics_sav) { pics_sav_cap = 0; pics_sav = heap_caps_malloc(need, MALLOC_CAP_SPIRAM); if (!pics_sav) return false; pics_sav_cap = need; }
        }
        for (int y = y0; y < y1; y++) {
            const uint8_t *row = fb + y * FIG_W * 3;
            if (!disc_row(y, cx, cy, r, x0, x1, &m0, &m1, &el, &er)) m0 = m1 = x1;
            else { memcpy(pics_sav + o, row + m0 * 3, 3); memcpy(pics_sav + o + 3, row + (m1 - 1) * 3, 3); o += 6; }
            memcpy(pics_sav + o, row + x0 * 3, (size_t)(m0 - x0) * 3); o += (size_t)(m0 - x0) * 3;
            memcpy(pics_sav + o, row + m1 * 3, (size_t)(x1 - m1) * 3); o += (size_t)(x1 - m1) * 3;
        }
    }
    if (!gfx_hw_img565(fb + (y0 * FIG_W + x0) * 3, dw, y1 - y0, pics[i].px + sy0 * W + sx0, W, sx1 - sx0, sy1 - sy0, alpha, over && alpha < 255,
                       pics[i].px, pics[i].ver)) return false;
    if (round) {
        size_t o = 0;
        for (int y = y0; y < y1; y++) {
            uint8_t *row = fb + y * FIG_W * 3;
            if (!disc_row(y, cx, cy, r, x0, x1, &m0, &m1, &el, &er)) m0 = m1 = x1;
            else {
                if (el > m0) edge_px(row + m0 * 3, pics_sav + o, m0 + 1 - el);
                if (er < m1 && m1 - 1 > m0) edge_px(row + (m1 - 1) * 3, pics_sav + o + 3, er - (m1 - 1));
                o += 6;
            }
            memcpy(row + x0 * 3, pics_sav + o, (size_t)(m0 - x0) * 3); o += (size_t)(m0 - x0) * 3;
            memcpy(row + m1 * 3, pics_sav + o, (size_t)(x1 - m1) * 3); o += (size_t)(x1 - m1) * 3;
        }
    }
    gfx_hash_dirty();
    gfx_touch(x0, y0, x1, y1);
    return true;
}
#else
bool (*gfx_hw_to565)(uint16_t *dst, int dw, int dh, const uint8_t *src);
void gfx_pics_sizes(int *under, int *top) { *under = *top = 0; }
void gfx_pics_release(void) {}
bool gfx_pics_alloc(void) { return false; }
void gfx_pics_swap(void) {}
bool gfx_pic_begin(void) { return false; }
void gfx_pic_end(int i) { (void)i; }
bool gfx_pic_blit(int i, float k, float tx, float ty, float a, bool over, float r, int cy0, int cy1)
{
    (void)i; (void)k; (void)tx; (void)ty; (void)a; (void)over; (void)r; (void)cy0; (void)cy1;
    return false;
}
#endif

static void clear_rect(rect_t r)
{
    for (int y = r.y0; y < r.y1 && r.x0 < r.x1; y++) memset(fb + (y * FIG_W + r.x0) * 3, 0, (r.x1 - r.x0) * 3);
}

void gfx_begin(void)
{
    // sent, so it can be drawn again (never more than a few ms; if the panel ever stops answering, say so and draw on)
    static int late;
    gfx_move_end(false);                             // (a frame of its own in the middle of a transition)
    int64_t tw = esp_timer_get_time();
    if (xSemaphoreTake(idle[cur], pdMS_TO_TICKS(500)) != pdTRUE) {
        // a board that shows whole frames shares its display (the watch's stock firmware): a frame waits there while the
        // screen is off or something covers figOS, and that is no fault. Restarted here, the watch froze and rebooted
        if (board_frames) ESP_LOGW("gfx", "frame %d still with the display after 500 ms", cur);
        else {
            ESP_LOGE("gfx", "frame %d not sent after 500 ms", cur);
            if (++late >= 3) esp_restart();             // the panel stopped answering: start over
        }
    } else late = 0;
    t_begin = esp_timer_get_time();
    st.begin_wait += t_begin - tw;
    gfx_begin_wait_us = t_begin - tw;
    fb = fbs[cur];
    gpu_wait();                                          // (none: a frame isn't sent before)
    lazy = nbad = false; njobs = nout = nsent = 0; gfx_pic_wait_us = 0;
    spr_frame++; spr_took = false; spr_drawn = spr_steps = spr_ahead_px = race_put = 0;
    // nothing to clear: the sender zeroed every row it sent, and what this buffer drew is inside what it sent
    keep = keep_next && board_frames; keep_next = false;
    static bool ring_was;                                // (between two ring frames only the ring changed, and it's redrawn)
    if (keep) dir_bake();
    dir_on = false;
    if (live_next && !keep && board_frames && !gpu_on && !GFX_SCALED && board_bands()) {
        if (!dirs && (dirs = heap_caps_calloc(2, sizeof *dirs, MALLOC_CAP_SPIRAM))) dirs[0].flat = dirs[1].flat = true;
        dir_on = dirs != NULL;
    }
    if (dirs) dirs[cur].nd = dirs[cur].to.n = 0, dirs[cur].flat = true;
    if (keep && !(ring_r && ring_was)) {                 // the frame before last, brought up to the last
        for (int k = 0; k < (last_n ? last_n : 1); k++) {
            const rect_t q = last_n ? last_rs[k] : last_r;
            for (int y = q.y0; y < q.y1; y++) {
                size_t o = (y * FIG_W + q.x0) * 3;
                memcpy(fb + o, fbs[cur ^ 1] + o, (q.x1 - q.x0) * 3);
            }
        }
    } else if (board_frames && !keep) {
        if (live_next) {                                               // (pics_go)
            lazy = true; lazy_r = drawn[cur];
            if ((lazy_n = spots ? nspot[cur] : -1) > 0) memcpy(spots[2], spots[cur], lazy_n * sizeof spots[0][0]);
        } else clear_rect(drawn[cur]);
    }
    nspot[cur] = live_next && spots ? 0 : -1;
    band_y = 0;
    band_was = band_key[cur]; band_key[cur] = 0;     // (a frame that has none of it is black there)
    if (!keep) ring_r = 0;
    if (ring_r) ring_rows(clear_part);
    ring_was = ring_r;
    now = (rect_t){ FIG_W, FIG_H, 0, 0 };
    nraw = 0;
    fc_on = retain = false;
    clip_reset();
    pass_begin();
}

void gfx_touch(int x0, int y0, int x1, int y1)
{
    if (probing) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > FIG_W) x1 = FIG_W;
    if (y1 > FIG_H) y1 = FIG_H;
    if (x0 >= x1 || y0 >= y1) return;
    if (lsnap_on) lsnap_mark(x0, y0, x1, y1);
    if (fc_on) {
        if (x0 < fc.x0 || y0 < fc.y0 || x1 > fc.x1 || y1 > fc.y1) {
            // a writer that doesn't clip (a bitmap blit): keep its box to clear at gfx_end; past RAW_N, merged into the
            // nearest one
            rect_t b = { x0, y0, x1, y1 };
            if (nraw < RAW_N) raw[nraw++] = b;
            else {
                int best = 0; long ba = -1;
                for (int i = 0; i < RAW_N; i++) {
                    rect_t u = { raw[i].x0 < b.x0 ? raw[i].x0 : b.x0, raw[i].y0 < b.y0 ? raw[i].y0 : b.y0,
                                 raw[i].x1 > b.x1 ? raw[i].x1 : b.x1, raw[i].y1 > b.y1 ? raw[i].y1 : b.y1 };
                    long ar = (long)(u.x1 - u.x0) * (u.y1 - u.y0);
                    if (ba < 0 || ar < ba) { ba = ar; best = i; }
                }
                rect_t *r = &raw[best];
                if (b.x0 < r->x0) r->x0 = b.x0;
                if (b.y0 < r->y0) r->y0 = b.y0;
                if (b.x1 > r->x1) r->x1 = b.x1;
                if (b.y1 > r->y1) r->y1 = b.y1;
            }
        }
        if (x0 < fc.x0) x0 = fc.x0;
        if (y0 < fc.y0) y0 = fc.y0;
        if (x1 > fc.x1) x1 = fc.x1;
        if (y1 > fc.y1) y1 = fc.y1;
        if (x0 >= x1 || y0 >= y1) return;
    }
    if (live_next && !strip_on) { if (y0 < band_y) band_hit = true; spot_add((rect_t){ x0, y0, x1, y1 }); }
    if (x0 < now.x0) now.x0 = x0;
    if (y0 < now.y0) now.y0 = y0;
    if (x1 > now.x1) now.x1 = x1;
    if (y1 > now.y1) now.y1 = y1;
}

static void snap_take(void);
static bool coarse;
void gfx_coarse(void) { coarse = !probing; }

/// gfx_trunc's dither, in the frame itself: every channel to 5 bits with one threshold for all three, so a grey is made of
/// two greys the panel has, never of a green or a red. A level the panel has (l << 3 | l >> 2) stays as it is: flat
/// colours at rest have no grain (theme.c), and a pixel kept from an earlier frame may pass twice.
static inline uint32_t dither4(uint32_t v, uint32_t off)       // four channels at once
{
    uint32_t h = (v - (v >> 5 & 0x07070707) + off) & 0xF8F8F8F8;
    return h | (h >> 5 & 0x07070707);
}
volatile int64_t gfx__perf_dither_us, gfx__perf_pic_us, gfx__perf_send_us;

void gfx__dither(uint8_t *f, int x0, int y0, int x1, int y1)
{
    extern volatile bool fig__perf_on;
    int64_t dt0 = fig__perf_on ? esp_timer_get_time() : 0;
    for (int y = y0; y < y1; y++) {
        int xa, xb;                                                        // the row's part inside the round glass
        shape_round_inset(y, &xa, &xb);
        const int ca = xa > x0 ? xa : x0, cb = xb < x1 ? xb : x1;
        if (ca >= cb) continue;
        xa = ca & ~3; xb = (cb + 3) & ~3;
        if (xb > FIG_W) xb = FIG_W;
        // (the pattern goes by fours: what is past the area asked for stays as it is, or those few pixels changed unsent)
        uint8_t ka[9], kb[9];
        uint8_t *const pa = f + (y * FIG_W + xa) * 3, *const pb = f + (y * FIG_W + cb) * 3;
        memcpy(ka, pa, (size_t)(ca - xa) * 3); memcpy(kb, pb, (size_t)(xb - cb) * 3);
        uint8_t o[12];
        for (int i = 0; i < 12; i++) o[i] = bayer[y & 3][i / 3] >> 1;      // 0…7
        uint32_t o0, o1, o2, a = 0, b = 0, c = 0, na = 0, nb = 0, nc = 0;
        memcpy(&o0, o, 4); memcpy(&o1, o + 4, 4); memcpy(&o2, o + 8, 4);
        uint8_t *p = f + (y * FIG_W + xa) * 3, *end = f + (y * FIG_W + xb) * 3;
        for (; p + 12 <= end; p += 12) {                                   // 4 px, the pattern's width
            uint32_t u, v, w;
            memcpy(&u, p, 4); memcpy(&v, p + 4, 4); memcpy(&w, p + 8, 4);
            if (!(u | v | w)) continue;
            if (u != a || v != b || w != c) {                              // (most are like the 4 before them)
                a = u; b = v; c = w;
                na = dither4(u, o0); nb = dither4(v, o1); nc = dither4(w, o2);
            }
            if (u == na && v == nb && w == nc) continue;
            memcpy(p, &na, 4); memcpy(p + 4, &nb, 4); memcpy(p + 8, &nc, 4);
        }
        for (int i = 0; p < end; p++, i++) *p = (uint8_t)dither4(*p, o[i]);
        memcpy(pa, ka, (size_t)(ca - xa) * 3); memcpy(pb, kb, (size_t)(xb - cb) * 3);
    }
    if (dt0) gfx__perf_dither_us += esp_timer_get_time() - dt0;
}

void gfx_end(void)
{
    pics_settle();
    if (dir_on) { dir_end(); dir_on = false; } else dir_lost = true;
    if (now.x0 >= now.x1) now = (rect_t){ 0, 0, 0, 0 };
    // what changed on the panel: this frame's drawing and the last one's (now cleared)
    rect_t prev = drawn[cur ^ 1], r;
    // (asked for while a retained frame was drawn, as a watch waking does: it drew its clip alone, so the next frame's)
    bool inval = all && !retain;
    if (retain && nreg) {                    // several regions: their union is what this frame touched
        fc = regs[0];
        for (int k = 1; k < nreg; k++) {
            if (regs[k].x0 < fc.x0) fc.x0 = regs[k].x0;
            if (regs[k].y0 < fc.y0) fc.y0 = regs[k].y0;
            if (regs[k].x1 > fc.x1) fc.x1 = regs[k].x1;
            if (regs[k].y1 > fc.y1) fc.y1 = regs[k].y1;
        }
    }
    if (retain) {
        // a retained frame (gfx_retain): it redrew its clip alone; that is what's sent, and the panel keeps the rest. A
        // writer that can't clip (a bitmap blit) may have drawn past it: those pixels are cleared here, unsent (the
        // panel already shows them as they are)
        for (int k = 0; k < nraw && !keep; k++) {
            rect_t q = raw[k];
            for (int y = q.y0; y < q.y1; y++) {
                uint8_t *row = fb + y * FIG_W * 3;
                if (y < fc.y0 || y >= fc.y1) { memset(row + q.x0 * 3, 0, (q.x1 - q.x0) * 3); continue; }
                if (q.x0 < fc.x0) memset(row + q.x0 * 3, 0, ((q.x1 < fc.x0 ? q.x1 : fc.x0) - q.x0) * 3);
                if (q.x1 > fc.x1) { int a = q.x0 > fc.x1 ? q.x0 : fc.x1; memset(row + a * 3, 0, (q.x1 - a) * 3); }
            }
        }
        r = fc;
        // what the panel shows outside it is still the last frames' drawing: the next full frame must clear all of it
        now = (rect_t){ fc.x0 < prev.x0 ? fc.x0 : prev.x0, fc.y0 < prev.y0 ? fc.y0 : prev.y0,
                        fc.x1 > prev.x1 ? fc.x1 : prev.x1, fc.y1 > prev.y1 ? fc.y1 : prev.y1 };
        if (prev.x0 >= prev.x1) now = fc;
    }
    else if (all) { r = (rect_t){ 0, 0, FIG_W, FIG_H }; all = false; }
    else if (prev.x0 >= prev.x1) r = now;
    else if (now.x0 >= now.x1) r = prev;
    else r = (rect_t){ now.x0 < prev.x0 ? now.x0 : prev.x0, now.y0 < prev.y0 ? now.y0 : prev.y0,
                       now.x1 > prev.x1 ? now.x1 : prev.x1, now.y1 > prev.y1 ? now.y1 : prev.y1 };
    drawn[cur] = now;
    last_r = r;
    last_n = 0;
    if (keep && retain && nreg && !nraw && nreg <= (int)(sizeof last_rs / sizeof last_rs[0])) memcpy(last_rs, regs, sizeof regs[0] * (last_n = nreg));
    if (coarse || live_next) { coarse = false; }                 // (in motion nobody sees dither: a third of the frame's time)
    else if (gfx_trunc && ring_r) ring_rows(dither_part);             // (the rest was, when it was drawn)
    else if (gfx_trunc) {                                        // (between the parts it is the last frame's, dithered then)
        for (int k = 0; k < (last_n ? last_n : 1); k++) { const rect_t q = last_n ? last_rs[k] : r; gfx__dither(fb, q.x0, q.y0, q.x1, q.y1); }
    }
    ring_r = 0;
    if (begun < 2) begun++;
    // what the panel will show: stable when it's the frame it showed already (then the next frames are probed first)
    if (tl_commit) { hz = probe_hz; tl_valid = !hz_dirty; }      // (drawn a region at a time: the probe saw all of it)
    else { tl_valid = !hz_dirty && !tl_no; if (tiles) tl_panel ^= 1; }
    tl_commit = false;
    last_stable = !hz_dirty && panel_valid && hz == panel_hash && !inval;
    panel_hash = hz; panel_valid = !hz_dirty;
    { extern volatile int64_t text_raster_us; extern volatile int text_raster_n;
      int64_t d = esp_timer_get_time() - t_begin;
      extern char *nav_prof;
      if (d > 40000 && !gfx_stats_quiet_slow) ESP_LOGW("gfx", "slow frame: drawing %.1f ms, of it %d glyphs rasterised in %.1f ms; %s", d / 1000.0,
                                text_raster_n, text_raster_us / 1000.0, nav_prof ? nav_prof : "");
      text_raster_us = 0; text_raster_n = 0;
      st.ldraw += d; if (d > st.ldraw_max) st.ldraw_max = d; st.frames++;
      st.px += (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0); }
    if (gfx_want_snap) { gfx_want_snap = false; snap_take(); }
    send_t job = { cur, r, gfx_mark_t0, 0 };
    if (retain && nreg && !board_frames && r.x0 == fc.x0 && r.y0 == fc.y0 && r.x1 == fc.x1 && r.y1 == fc.y1) {   // (a retained frame of regions)
        job.nr = (int8_t)nreg;
        memcpy(job.rs, regs, sizeof regs[0] * nreg);
        int64_t px = 0;
        for (int k = 0; k < nreg; k++) px += (int64_t)(regs[k].x1 - regs[k].x0) * (regs[k].y1 - regs[k].y0);
        st.px += px - (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0);   // (the frame log counts what's sent)
    }
    nreg = 0;
    if (gfx_mark_t0) { job.mark = gfx_mark_t0; gfx_mark_t0 = 0; mark_queued = esp_timer_get_time(); }
    retain = fc_on = false;
    if (over_rows && !moving && !move_next && ++over_idle > 30) over_free();
    if (move_next) {                         // kept back; the panel's own frame is with the board until gfx_move_end
        move_next = false; moving = true;
        if (xSemaphoreTake(idle[cur ^ 1], pdMS_TO_TICKS(500)) != pdTRUE) ESP_LOGW("gfx", "frame %d still with the display after 500 ms", cur ^ 1);
        corners_black(fbs[0]); corners_black(fbs[1]);
        return;
    }
    if (live_next || live) { job.nr = 0; last_n = 0; job.r = last_r = (rect_t){ 0, 0, FIG_W, FIG_H }; }
    job.live = live = live_next; live_next = false;
    if (!live) spr_epoch++;                  // (a still screen changed: so may the pictures' looks)
    xQueueSend(to_send, &job, portMAX_DELAY);
    cur ^= 1;
}

// ----- shapes: spans with integer coverage and blending, in shapes.c -----

void gfx_over(int x, int y, float r, float g, float b, float a)
{
    if ((unsigned)x >= FIG_W || (unsigned)y >= FIG_H || !(a > 0)) return;
    { float v[6] = { (float)x, (float)y, r, g, b, a }; gfx_op(x, y, x, y); gfx_hash_f(2, v, 6); }
    if (gfx_op_skip() || (fc_on && (x < fc.x0 || x >= fc.x1 || y < fc.y0 || y >= fc.y1))) return;
    shape_over_px(fb + (y * FIG_W + x) * 3, shape_u8(r), shape_u8(g), shape_u8(b), shape_u8(a));
}

void gfx_blend(int x, int y, fig_color_t c, float a)
{
    if ((unsigned)x >= FIG_W || (unsigned)y >= FIG_H || !(a > 0)) return;
    { float v[6] = { (float)x, (float)y, c.r, c.g, c.b, a }; gfx_op(x, y, x, y); gfx_hash_f(3, v, 6); }
    if (gfx_op_skip() || (fc_on && (x < fc.x0 || x >= fc.x1 || y < fc.y0 || y >= fc.y1))) return;
    shape_blend_px(fb + (y * FIG_W + x) * 3, shape_u8(c.r), shape_u8(c.g), shape_u8(c.b), shape_u8(a));
}


void gfx_cov_clip(int y0, int y1)
{
    { float v[2] = { (float)y0, (float)y1 }; gfx_state(GFX_STATE_COV); gfx_hash_f(4, v, 2); gfx_state(-1); }
#if GFX_SCALED
    cov_ry0 = y0 < 0 ? 0 : y0; cov_ry1 = y1 > FIG_REF_H ? FIG_REF_H : y1;
    y0 = (int)floorf(gfx_px(y0)); y1 = (int)ceilf(gfx_px(y1));
#endif
    cov_y0 = y0 < 0 ? 0 : y0;
    cov_y1 = y1 > FIG_H ? FIG_H : y1;
}
void gfx__cov_clip_px(int *y0, int *y1) { *y0 = cov_y0; *y1 = cov_y1; }
void gfx__cov_clip_set_px(int y0, int y1)
{
    { float v[2] = { (float)y0, (float)y1 }; gfx_state(GFX_STATE_COV); gfx_hash_f(4, v, 2); gfx_state(-1); }
    cov_y0 = y0 < 0 ? 0 : y0;
    cov_y1 = y1 > FIG_H ? FIG_H : y1;
}
#if GFX_SCALED
void gfx_cov_clip_get(int *y0, int *y1) { *y0 = cov_ry0; *y1 = cov_ry1; }
#else
void gfx_cov_clip_get(int *y0, int *y1) { *y0 = cov_y0; *y1 = cov_y1; }
#endif

void gfx__cov_px(uint8_t *p, const uint8_t *cov, int n, uint32_t rgb, int alpha)
{
    SPAN_IN(n);
    const uint32_t cr = (rgb >> 16) & 255, cg = (rgb >> 8) & 255, cb = rgb & 255, crb = cr | cb << 16;
    for (int i = 0; i < n; i++, p += 3) {
        uint32_t v = cov[i];
        if (!v) {                                         // (glyphs are mostly gaps: four at a time)
            uint32_t w;
            while (i + 5 <= n && (memcpy(&w, cov + i + 1, 4), !w)) { i += 4; p += 12; }
            continue;
        }
        uint32_t k = ((v + (v >> 7)) * (uint32_t)alpha) >> 8;     // 0…256 (255 at full alpha is 256: the colour exactly)
        if (k >= 256) { p[0] = cr; p[1] = cg; p[2] = cb; continue; }
        uint32_t ik = 256 - k, rb = ((p[0] | (uint32_t)p[2] << 16) * ik + crb * k + 0x800080) >> 8;   // red and blue in one
        p[1] = (p[1] * ik + cg * k + 128) >> 8;
        p[0] = rb; p[2] = rb >> 16;
    }
    SPAN_OUT(2);
}
#ifdef FIG_SPAN_PROF
fig_span_t fig__span[4][5];
bool fig__span_on;
#endif

void gfx_cov_row(int x, int y, const uint8_t *cov, int n, uint32_t rgb, int alpha)
{
    if (probing) { hz_dirty = true; return; }     // (text.c hashes before it gets here; any other caller can't be hashed)
    if (y < cov_y0 || y >= cov_y1 || alpha <= 0 || n <= 0) return;
    if (alpha > 256) alpha = 256;
    if (x < 0) { cov -= x; n += x; x = 0; }
    if (x + n > FIG_W) n = FIG_W - x;
    if (fc_on) {
        if (y < fc.y0 || y >= fc.y1) return;
        if (x < fc.x0) { cov += fc.x0 - x; n -= fc.x0 - x; x = fc.x0; }
        if (x + n > fc.x1) n = fc.x1 - x;
    }
    if (n <= 0) return;
    if (lsnap_on) lsnap_mark(x, y, x + n, y + 1);
    gfx__cov_px(fb + (y * FIG_W + x) * 3, cov, n, rgb, alpha);
}

bool (*gfx_hw_cov)(uint8_t *px, int w, int h, const uint8_t *cov, uint32_t rgb, int alpha);
bool (*gfx_hw_blend)(uint8_t *px, int w, int h, uint32_t argb);
bool (*gfx_hw_img565)(uint8_t *dst, int dw, int dh, const uint16_t *src, int spitch_px, int sw, int sh, int alpha, bool over_bg, const void *base, uint32_t ver);
#ifdef GFX_HW_IMG565_SELFTEST
static bool img565_selftest(uint8_t *dst, int dw, int dh, const uint16_t *src, int spitch_px, int sw, int sh, int alpha, bool over_bg, const void *base, uint32_t ver)
{
    (void)base; (void)ver;
    if (!dst) return true;
    const int hr = dw > 1 ? (sw - 1) * 4096 / (dw - 1) : 0, vr = dh > 1 ? (sh - 1) * 4096 / (dh - 1) : 0;
    const int a = alpha > 255 ? 255 : alpha < 0 ? 0 : alpha, inv = 255 - a;
    for (int y = 0; y < dh; y++) {
        int sy = (y * vr) >> 12;
        for (int x = 0; x < dw; x++) {
            int sx = (x * hr) >> 12;
            uint16_t p = src[sy * spitch_px + sx];
            int r = ((p >> 11) & 31) * 255 / 31, g = ((p >> 5) & 63) * 255 / 63, b = (p & 31) * 255 / 31;
            uint8_t *q = dst + (y * FIG_W + x) * 3;
            if (over_bg) {
                q[0] = (uint8_t)((r * a + q[0] * inv + 127) / 255);
                q[1] = (uint8_t)((g * a + q[1] * inv + 127) / 255);
                q[2] = (uint8_t)((b * a + q[2] * inv + 127) / 255);
            } else {
                q[0] = (uint8_t)((r * a + 127) / 255);
                q[1] = (uint8_t)((g * a + 127) / 255);
                q[2] = (uint8_t)((b * a + 127) / 255);
            }
        }
    }
    return true;
}
static bool to565_selftest(uint16_t *dst, int dw, int dh, const uint8_t *src)
{
    for (int y = 0; y < dh; y++) for (int x = 0; x < dw; x++) {
        const int sx = x * FIG_W / dw, sy = y * FIG_H / dh;
        const uint8_t *a = src + (sy * FIG_W + sx) * 3, *b = dw < FIG_W && sx + 1 < FIG_W && sy + 1 < FIG_H ? a + FIG_W * 3 + 3 : a;
        *dst++ = (uint16_t)((a[0] + b[0]) >> 4 << 11 | (a[1] + b[1]) >> 3 << 5 | (a[2] + b[2]) >> 4);
    }
    return true;
}
__attribute__((constructor)) static void img565_selftest_on(void) { gfx_hw_img565 = img565_selftest; gfx_hw_to565 = to565_selftest; }
#endif
#ifdef GFX_HW_COV_SELFTEST   // the host plays the board: the bench's frame hashes must stay what they are without it
static bool cov_selftest(uint8_t *px, int w, int h, const uint8_t *cov, uint32_t rgb, int alpha)
{
    for (int j = 0; j < h; j++) gfx__cov_px(px + j * FIG_W * 3, cov + j * w, w, rgb, alpha);
    return true;
}
__attribute__((constructor)) static void cov_selftest_on(void) { gfx_hw_cov = cov_selftest; }
#endif

void gfx_cov_rect(int x, int y, const uint8_t *cov, int w, int h, uint32_t rgb, int alpha)
{
    // the board's blend takes a mask whose rows are w apart: so only one uncut across (rows may be cut), and large
    // enough to pay for the call
    if (gfx_hw_cov && !probing && alpha > 0 && x >= 0 && x + w <= FIG_W && (!fc_on || (x >= fc.x0 && x + w <= fc.x1))) {
        int y0 = y < cov_y0 ? cov_y0 : y, y1 = y + h > cov_y1 ? cov_y1 : y + h;
        if (fc_on) { if (y0 < fc.y0) y0 = fc.y0; if (y1 > fc.y1) y1 = fc.y1; }
        if (y1 > y0 && w * (y1 - y0) >= GFX_HW_COV_MIN
            && !nout && gfx_hw_cov(fb + (y0 * FIG_W + x) * 3, w, y1 - y0, cov + (y0 - y) * w, rgb, alpha > 256 ? 256 : alpha)) {
            if (lsnap_on) lsnap_mark(x, y0, x + w, y1);
            return;
        }
    }
    for (int j = 0; j < h; j++) gfx_cov_row(x, y + j, cov + j * w, w, rgb, alpha);
}

void gfx_rgba_row(int x, int y, const uint8_t *px, int n, int alpha)
{
    if (probing) { hz_dirty = true; return; }     // (text.c hashes the string before it gets here)
    if (y < cov_y0 || y >= cov_y1 || alpha <= 0 || n <= 0) return;
    if (alpha > 256) alpha = 256;
    if (x < 0) { px -= x * 4; n += x; x = 0; }
    if (x + n > FIG_W) n = FIG_W - x;
    if (fc_on) {
        if (y < fc.y0 || y >= fc.y1) return;
        if (x < fc.x0) { px += (fc.x0 - x) * 4; n -= fc.x0 - x; x = fc.x0; }
        if (x + n > fc.x1) n = fc.x1 - x;
    }
    if (n <= 0) return;
    if (lsnap_on) lsnap_mark(x, y, x + n, y + 1);
    SPAN_IN(n);
    uint8_t *p = fb + (y * FIG_W + x) * 3;
    for (int i = 0; i < n; i++, p += 3, px += 4) {
        int a = px[3];
        if (!a) continue;
        int k = ((a + (a >> 7)) * alpha) >> 8, ik = 256 - k;   // what's under it keeps 1 − a·alpha
        p[0] = (uint8_t)((p[0] * ik + px[0] * alpha + 128) >> 8);
        p[1] = (uint8_t)((p[1] * ik + px[1] * alpha + 128) >> 8);
        p[2] = (uint8_t)((p[2] * ik + px[2] * alpha + 128) >> 8);
    }
    SPAN_OUT(3);
}

uint8_t *gfx_solid_row(int x, int y, int n)
{
    if (probing || n <= 0 || x < 0 || x + n > FIG_W || y < cov_y0 || y >= cov_y1) return NULL;
    if (fc_on && (y < fc.y0 || y >= fc.y1 || x < fc.x0 || x + n > fc.x1)) return NULL;
    if (lsnap_on) lsnap_mark(x, y, x + n, y + 1);
    return fb + (y * FIG_W + x) * 3;
}

void gfx_scale_row(int y, int x0, int x1, int k)
{
    if ((unsigned)y >= FIG_H || k >= 256) return;
    { float v[4] = { (float)y, (float)x0, (float)x1, (float)k }; gfx_op(x0, y, x1, y); gfx_hash_f(1, v, 4); }
    if (gfx_op_skip()) return;
    if (x0 < 0) x0 = 0;
    if (x1 > FIG_W) x1 = FIG_W;
    if (fc_on) {
        if (y < fc.y0 || y >= fc.y1) return;
        if (x0 < fc.x0) x0 = fc.x0;
        if (x1 > fc.x1) x1 = fc.x1;
    }
    if (x0 >= x1) return;
    uint8_t *p = fb + (y * FIG_W + x0) * 3;
    int n = (x1 - x0) * 3;
    if (k <= 0) { memset(p, 0, n); return; }
    // (v·k + 128) >> 8 for every byte (0 stays 0), four bytes a word: two bytes a multiply in 16-bit lanes, so a
    // full-screen fade is a quarter of the multiplies and no per-byte branch (it was 40 ms of a frame in PSRAM)
    while (n && ((uintptr_t)p & 3)) { *p = (uint8_t)((*p * k + 128) >> 8); p++; n--; }
    uint32_t *w = (uint32_t *)p;
    for (; n >= 4; n -= 4, w++) {
        uint32_t v = *w;
        if (!v) continue;
        uint32_t lo = ((v & 0x00FF00FF) * k + 0x00800080) >> 8 & 0x00FF00FF;
        uint32_t hi = (((v >> 8) & 0x00FF00FF) * k + 0x00800080) & 0xFF00FF00;
        *w = lo | hi;
    }
    p = (uint8_t *)w;
    for (; n; n--, p++) *p = (uint8_t)((*p * k + 128) >> 8);
}

void gfx_scale_rect(int x0, int y0, int x1, int y1, int k)
{
    if (y0 < 0) y0 = 0;
    if (y1 > FIG_H) y1 = FIG_H;
    for (int y = y0; y < y1; y++) gfx_scale_row(y, x0, x1, k);
}

#if GFX_SCALED
// the app-facing calls take reference px (fig_gfx.h): mapped to the panel here
#define P gfx_px
// (GCC can't see that scaled_xy fills buf before it's read when n ≤ cap)
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
static float *scaled_xy(const float *xy, int n, float *buf, int cap)
{
    float *o = n <= cap ? buf : heap_caps_malloc(sizeof(float) * 2 * n, MALLOC_CAP_SPIRAM);
    if (o) for (int i = 0; i < 2 * n; i++) o[i] = P(xy[i]);
    return o;
}
void fig_gfx_fill_rect(int x, int y, int w, int h, fig_color_t c, float a)
{
    int x0 = (int)lroundf(P(x)), y0 = (int)lroundf(P(y)), x1 = (int)lroundf(P(x + w)), y1 = (int)lroundf(P(y + h));
    shapes_fill_rect_f(x0, y0, x1 - x0, y1 - y0, c, a);
}
void fig_gfx_fill_ellipse(float cx, float cy, float rx, float ry, fig_color_t c, float a) { shapes_fill_ellipse_f(P(cx), P(cy), P(rx), P(ry), c, a); }
void fig_gfx_fill_circle(float cx, float cy, float r, fig_color_t c, float a) { shapes_fill_ellipse_f(P(cx), P(cy), P(r), P(r), c, a); }
void fig_gfx_fill_rrect(float x, float y, float w, float h, float r, fig_color_t c, float a) { shapes_fill_rrect_f(P(x), P(y), P(w), P(h), P(r), c, a); }
void fig_gfx_arc(float cx, float cy, float r, float w, float a0, float a1, fig_color_t c, float a) { shapes_arc_f(P(cx), P(cy), P(r), P(w), a0, a1, c, a); }
void fig_gfx_line(float x0, float y0, float x1, float y1, float w, fig_color_t c, float a)
{
    float xy[4] = { P(x0), P(y0), P(x1), P(y1) };
    shapes_stroke_f(xy, 2, P(w), c, a);
}
void fig_gfx_polyline(const float *xy, int n, float w, fig_color_t c, float a)
{
    float buf[2 * 64], *q = scaled_xy(xy, n, buf, 64);
    if (!q) return;
    shapes_stroke_f(q, n, P(w), c, a);
    if (q != buf) heap_caps_free(q);
}
void fig_gfx_fill_poly(const float *xy, int n, fig_color_t c, float a)
{
    float buf[2 * 64], *q = scaled_xy(xy, n, buf, 64);
    if (!q) return;
    shapes_fill_poly_f(q, n, c, a);
    if (q != buf) heap_caps_free(q);
}
void fig_gfx_quad(float x0, float y0, float cx, float cy, float x1, float y1, float w, fig_color_t c, float a)
{
    float xy[2 * 13];
    for (int i = 0; i <= 12; i++) {
        float t = i / 12.0f, u = 1 - t;
        xy[2 * i] = P(u * u * x0 + 2 * u * t * cx + t * t * x1);
        xy[2 * i + 1] = P(u * u * y0 + 2 * u * t * cy + t * t * y1);
    }
    shapes_stroke_f(xy, 13, P(w), c, a);
}
#undef P
#else
void fig_gfx_fill_rect(int x, int y, int w, int h, fig_color_t c, float a) { shapes_fill_rect_f(x, y, w, h, c, a); }
void fig_gfx_fill_ellipse(float cx, float cy, float rx, float ry, fig_color_t c, float a) { shapes_fill_ellipse_f(cx, cy, rx, ry, c, a); }
void fig_gfx_fill_circle(float cx, float cy, float r, fig_color_t c, float a) { shapes_fill_ellipse_f(cx, cy, r, r, c, a); }
void fig_gfx_fill_rrect(float x, float y, float w, float h, float r, fig_color_t c, float a) { shapes_fill_rrect_f(x, y, w, h, r, c, a); }
void fig_gfx_arc(float cx, float cy, float r, float w, float a0, float a1, fig_color_t c, float a) { shapes_arc_f(cx, cy, r, w, a0, a1, c, a); }

void fig_gfx_line(float x0, float y0, float x1, float y1, float w, fig_color_t c, float a)
{
    float xy[4] = { x0, y0, x1, y1 };
    shapes_stroke_f(xy, 2, w, c, a);
}

void fig_gfx_polyline(const float *xy, int n, float w, fig_color_t c, float a) { shapes_stroke_f(xy, n, w, c, a); }

void fig_gfx_quad(float x0, float y0, float cx, float cy, float x1, float y1, float w, fig_color_t c, float a)
{
    float xy[2 * 13];
    for (int i = 0; i <= 12; i++) {
        float t = i / 12.0f, u = 1 - t;
        xy[2 * i] = u * u * x0 + 2 * u * t * cx + t * t * x1;
        xy[2 * i + 1] = u * u * y0 + 2 * u * t * cy + t * t * y1;
    }
    shapes_stroke_f(xy, 13, w, c, a);
}

void fig_gfx_fill_poly(const float *xy, int n, fig_color_t c, float a) { shapes_fill_poly_f(xy, n, c, a); }

#endif

// ----- the display (fig_gfx.h, multi-size.md §3.2) -----
#ifndef FIG_PX_PER_DP
#define FIG_PX_PER_DP (FIG_W >= 450 ? 2.0f : FIG_W / 192.0f)   // 2 px a dp at 466; 1.25 at 240 (D1's proposal, not decided)
#endif
const fig_display_t *fig_display(void)
{
    static const fig_display_t d = { FIG_W, FIG_H, FIG_CX, FIG_CY, FIG_W / 2.0f, FIG_PX_PER_DP, FIG_W / FIG_PX_PER_DP,
                                     FIG_W / FIG_PX_PER_DP < 225 ? FIG_SCREEN_SMALL : FIG_SCREEN_LARGE, FIG_REF_K };
    return &d;
}

// ----- the frame over the console -----

// Rows as shot_codec.h has them, in base64 through the console (which drops what the Mac doesn't read in time; damaged
// rows are asked for again from the same picture). Three pictures, tools/board/capture.py says which it got:
//   `shot`        the frame buffer of a whole frame drawn for the purpose: gfx_want_snap turns off retained and skipped
//                 frames. It shows what the OS would draw now, which can differ from what the panel holds
//   `shot panel`  the shadow after `panel on`: every pixel that went down the wire, with no frame redrawn for it
//   `burst get I` the shadow as it was after a send, from a `burst`
// Neither is the glass: the panel's memory and optics aren't read (design/os/device-capture.md).
static inline void esp_task_wdt_reset_user_safe(void) { esp_task_wdt_reset(); }   // (the frame loop runs dumps)
static volatile bool snap_ready;
volatile bool gfx_want_panel;           // `shot panel`
static volatile int want_burst = -1;    // `burst get I`
static uint16_t *snap;                  // the picture being sent: panel pixels, kept so damaged rows can be sent again
static int64_t snap_at;
static const char *snap_src = "fb";
static uint8_t *zb;                     // a row, encoded, then in base64 (PSRAM)

static bool send(const char *b, size_t n)
{
    bool ok = fwrite(b, 1, n, stdout) == n;
    fflush(stdout);
    return ok;
}

// the span of row y that is ever sent: its band's widest chord, even-aligned, as send_frame
static void row_span(int y, int *a, int *b)
{
    int yb = y & ~(BAND_LINES - 1), c0 = FIG_W, c1 = 0;
    for (int j = 0; j < BAND_LINES && yb + j < FIG_H; j++) { int p, q; shape_round_inset(yb + j, &p, &q); if (p < c0) c0 = p; if (q > c1) c1 = q; }
    *a = c0 & ~1; *b = (c1 + 1) & ~1;
    if (*b > FIG_W) *b = FIG_W & ~1;
    if (*a > *b) *a = *b;
}

#define ZRAW SHOT_ROW_MAX(FIG_W)
#define ZB64 (ZRAW * 4 / 3 + 48)
void gfx_dump_rows(int y0, int y1)
{
    if (!snap) return;
    if (!zb) zb = heap_caps_malloc(ZRAW + ZB64, MALLOC_CAP_SPIRAM);
    if (!zb) { send("@ERR shot: no memory\n", 21); return; }
    char *out = (char *)zb + ZRAW;
    if (y0 < 0) y0 = 0;
    fflush(stdout);
    for (int y = y0; y < y1 && y < FIG_H; y++) {
        int a, b, ua = 0, ub = 0;
        row_span(y, &a, &b);
        if (y >= 4) row_span(y - 4, &ua, &ub);
        int n = shot_encode_row(snap, FIG_W, y, a, b, ua, ub, zb);
        int h = snprintf(out, ZB64, "@Z %d %d %d %08lx ", y, a, b, (unsigned long)esp_rom_crc32_le(0, zb, n));
        size_t m = 0;
        mbedtls_base64_encode((unsigned char *)out + h, ZB64 - h - 2, &m, zb, n);
        out[h + m] = '\n';
        if (!send(out, h + m + 1)) return;
        if ((y & 31) == 0) esp_task_wdt_reset_user_safe();
    }
    send("@END\n", 5);
}

static void snap_alloc(void) { if (!snap) snap = heap_caps_malloc(FIG_W * FIG_H * 2, MALLOC_CAP_SPIRAM); }

// A whole frame for `shot`, in the panel's pixels: the same dither as the send, so it compares with `shot panel`.
static void snap_take(void)
{
    snap_alloc();
    if (snap) for (int y = 0; y < FIG_H; y++) gfx__conv_row(fb + y * FIG_W * 3, snap + y * FIG_W, FIG_W, 0, y);
    snap_src = "fb";
    snap_at = esp_timer_get_time();
    snap_ready = true;
}

// The shadow with no send under way: both frames idle (the frame loop is the only one that queues them).
static void shadow_take(void)
{
    gfx_live_end();
    snap_alloc();
    if (!snap || !shadow) { send("@ERR shot panel: panel on first\n", 32); return; }
    for (int i = 0; i < 2; i++) xSemaphoreTake(idle[i], portMAX_DELAY);
    memcpy(snap, shadow, FIG_W * FIG_H * 2);
    for (int i = 0; i < 2; i++) xSemaphoreGive(idle[i]);
    snap_src = "panel";
    snap_at = esp_timer_get_time();
    snap_ready = true;
}

void gfx_dump(void)
{
    if (gfx_want_panel) { gfx_want_panel = false; shadow_take(); }
    int k = want_burst;
    if (k >= 0) {
        want_burst = -1;
        snap_alloc();
        if (snap && !bs.on && bs.frames && k < bs.n) {
            burst_read(k, (uint16_t *)snap);
            snap_src = "burst"; snap_at = bs.at[k]; snap_ready = true;
        } else send("@ERR burst get\n", 15);
    }
    if (!snap_ready) return;                              // gfx_end takes the picture before the sender clears it
    snap_ready = false;
    char head[64];
    int n = snprintf(head, sizeof head, "\n@FB %d %d z %s %lld\n", FIG_W, FIG_H, snap_src, (long long)snap_at);
    fflush(stdout);
    if (send(head, n)) gfx_dump_rows(0, FIG_H);
}

// panel on|off|status: the shadow, off until asked for and never kept: 434 KB of PSRAM, and a copy per band on the
// sender. On, every pixel is sent once so the shadow is whole.
static void cmd_panel(const char *a, const char *b)
{
    if (a && !strcmp(a, "on")) {
        if (!shadow) {
            uint16_t *p = heap_caps_calloc(FIG_W * FIG_H, 2, MALLOC_CAP_SPIRAM);
            if (!p) { printf("@ERR panel: no memory\n"); return; }
            shadow = p;
            gfx_invalidate();
        }
    } else if (a && !strcmp(a, "off")) {
        uint16_t *p = shadow;
        if (bs.frames) { printf("@ERR panel: burst free first\n"); return; }
        shadow = NULL;
        gfx_live_end();
        for (int i = 0; i < 2; i++) xSemaphoreTake(idle[i], portMAX_DELAY);    // (the sender is past it)
        for (int i = 0; i < 2; i++) xSemaphoreGive(idle[i]);
        heap_caps_free(p);
    }
    printf("@OK panel %s\n", shadow ? "on" : "off");
}

// burst N [EVERY]: the next N sends (every EVERYth) kept as they went out; burst get I; burst status; burst free
static void cmd_burst(const char *a, const char *b)
{
    if (!a) { printf("@ERR burst N [EVERY] | get I | status | free\n"); return; }
    if (!strcmp(a, "status")) { printf("@OK burst %d of %d%s\n", bs.n, bs.max, bs.on ? " running" : ""); return; }
    if (!strcmp(a, "get") && b) { want_burst = atoi(b); console_poked = true; printf("@OK burst get\n"); return; }
    bool anew = strcmp(a, "free");
    if (bs.on) bs.on = false;
    gfx_live_end();
    for (int i = 0; i < 2; i++) xSemaphoreTake(idle[i], portMAX_DELAY);
    for (int i = 0; i < 2; i++) xSemaphoreGive(idle[i]);
    heap_caps_free(bs.frames); heap_caps_free(bs.at); heap_caps_free(bs.off);
    bs.frames = NULL; bs.at = NULL; bs.off = NULL; bs.n = bs.max = 0; bs.used = 0;
    if (!anew) { printf("@OK burst free\n"); return; }
    if (!shadow) { printf("@ERR burst: panel on first\n"); return; }
    int want = atoi(a), every = 1;
    if (b) every = atoi(b);
    if (want < 1) want = 1;
    if (want > 240) want = 240;
    size_t room = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM), keep = 512 * 1024;
    size_t bytes = room > keep ? room - keep : 0;
    if (bytes < BURST_PX * 2 + 64 * 1024) { printf("@ERR burst: no room\n"); return; }
    if (bytes > 1536 * 1024) bytes = 1536 * 1024;   // (Wi-Fi and TLS want PSRAM too)
    bs.frames = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    bs.at = heap_caps_malloc(want * sizeof(int64_t), MALLOC_CAP_SPIRAM);
    bs.off = heap_caps_malloc(want * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    if (!bs.frames || !bs.at || !bs.off) {
        heap_caps_free(bs.frames); heap_caps_free(bs.at); heap_caps_free(bs.off);
        bs.frames = NULL; bs.at = NULL; bs.off = NULL;
        printf("@ERR burst: no room\n");
        return;
    }
    bs.cap = bytes / 2; bs.used = 0;
    bs.max = want; bs.every = every < 1 ? 1 : every; bs.skip = 0; bs.n = 0; bs.on = true;
    printf("@OK burst %d\n", want);
}

void gfx_capture_init(void) { fig_console_add("panel", cmd_panel); fig_console_add("burst", cmd_burst); }
uint16_t *gfx__shadow(void) { return shadow; }
int gfx__burst_count(void) { return bs.n; }
