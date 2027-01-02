// The watch's VG-Lite GPU for figOS's solid shapes (core/shapes.h shape_gpu): circles, rounded rectangles, arcs, lines and
// polygons drawn into the frame, and for the pictures of a moving list (core/gfx.h gfx_gpu_pics). Text and plain rectangles stay with the CPU and the Display Engine. When it is
// on, and what happens after it failed, is sys/gpu_draw.c's.
// After CreepingEmeraldz's port of figOS (github.com/CreepingEmeraldz/figOS, new-release-port, gpudraw.c; Apache-2.0),
// with a wait that ends (firmware/shell/src/gpu.rs).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "fig_os.h"
#include "figos.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "shapes.h"
#include "wp2.h"

#define EVEN_ODD 0x1900u
#define NON_ZERO 0x1901u
// the stock's vg_lite_init_path (1.0.0.73). It takes the path's box as floats in FPU registers, as the stock is built.
typedef int __attribute__((pcs("aapcs-vfp"))) init_path_fn(void *path, int format, int quality, uint32_t bytes, void *data, float x0, float y0, float x1, float y1);
#define INIT_PATH ((init_path_fn *)0x10192BF9u)

#define POINTS 1100             // the most shapes.c sends, and what its clip adds
#define ALIGN_ROWS 32           // 32 rows of the frame are a multiple of 64 bytes, as the GPU's target must start
#define STRIDE (FIG_W * 3)
#define CHECK_H 64              // rows of the spare picture: two of the GPU's 32-row blocks

static int16_t *data;           // the path: 3 a point, then END
static uint32_t path[32];       // vg_lite_path_t
static bool swapped;            // the GPU's red and blue are the other way round in memory
static bool premultiply;        // it wants a see-through colour already multiplied by its alpha
static const char *failed;
static bool failedHung, dead;   // dead: it hung in this run, and isn't asked again before figOS starts again

// the contours over what is in `frame`. 0, or wp2_gpu_path's answer
static int fill(uint8_t *frame, const float *xy, const int *ends, int nc, bool even_odd, uint8_t r, uint8_t g, uint8_t b, uint8_t a, int y0, int y1)
{
    const int top = y0 - y0 % ALIGN_ROWS;
    int k = 0, lx = INT16_MAX, ly = INT16_MAX, hx = INT16_MIN, hy = INT16_MIN;
    if (!nc || ends[nc - 1] > POINTS) return -7;
    for (int c = 0, i = 0; c < nc; c++)
        for (bool first = true; i < ends[c]; i++, first = false) {   // 1/16 px
            const int x = (int)lroundf(xy[2 * i] * 16), y = (int)lroundf((xy[2 * i + 1] - top) * 16);
            data[k++] = first ? 2 : 4;                  // MOVE, LINE
            data[k++] = (int16_t)x;
            data[k++] = (int16_t)y;
            if (x < lx) lx = x;
            if (x > hx) hx = x;
            if (y < ly) ly = y;
            if (y > hy) hy = y;
        }
    data[k++] = 0;                                      // END
    const uint32_t bytes = (uint32_t)k * sizeof data[0];
    memset(path, 0, sizeof path);
    INIT_PATH(path, 1 /* S16 */, 0 /* 16× antialiasing */, bytes, data, lx, ly, hx, hy);
    static const float m[9] = { 1.0f / 16, 0, 0, 0, 1.0f / 16, 0, 0, 0, 1 };
    if (premultiply) { r = (r * a + 127) / 255; g = (g * a + 127) / 255; b = (b * a + 127) / 255; }
    const uint32_t color = (uint32_t)a << 24 | (uint32_t)(swapped ? r : b) << 16 | (uint32_t)g << 8 | (swapped ? b : r);
    int error = 0;
    return wp2_gpu_path(frame + top * STRIDE, FIG_W, y1 + 1 - top, path, bytes, m, color, even_odd ? EVEN_ODD : NON_ZERO, &error);
}

static const char *why(int r)
{
    static char s[40];
    if (r == -6) { dead = true; return "GPU stopped answering"; }
    snprintf(s, sizeof s, r == -1 ? "The GPU isn't started" : r == -5 ? "The GPU is in use" : "GPU refused (%d)", r);
    return s;
}

// ----- a moving list's pictures: each at its real place and size, between pixels -----
static uint32_t picFormat;      // what the driver calls our RGB565: found by the check
static uint32_t picBlend;       // how it fades one over a colour: found too (0: it can't, those stay with the Display Engine)
static bool picWhite;           // … with the colour given not multiplied by its alpha
static float picUs;             // a frame's pictures of late
static int picSlow;
static bool tooSlow;
static float picShift;          // where it takes a pixel's middle to be, in pixels from ours: found by the check
static char rowsNo[72];         // why the check didn't let it have them
#define SLOW_US 9000            // more than half a refresh
// The lists' rows are the Display Engine's alone. The GPU was slower with them in every report (0x10040 19.8 ms a frame against 12.8, 0x10041
// 20.1 against 11.8), and the trial that found it out showed: the first scrolls after each start changed hands, and the rows their look. 1: the trial again
#define GPU_ROWS 0

static void pic_of(struct wp2_gpu_pic *p, const gfx_pic_t *q)
{
    const uint32_t a = (uint32_t)q->alpha, k = picWhite ? 255 : a, back = fig__picture_back(q->alpha);   // (its red and blue are the same)
    *p = (struct wp2_gpu_pic){ .src = (void *)(uintptr_t)(q->src - GFX_PIC_T * q->pitch - GFX_PIC_L), .stride = q->pitch * 2, .width = q->pitch, .height = q->srch + GFX_PIC_T + 3,
        .m = { q->sx, 0, q->fx - GFX_PIC_L * q->sx + picShift, 0, q->sy, q->fy - GFX_PIC_T * q->sy + picShift, 0, 0, 1 }, .box = { q->x, q->y, q->x + q->w, q->y + q->h },
        .color = a << 24 | k << 16 | k << 8 | k, .back = 0xFF000000u | back, .blend = q->alpha < 255 ? picBlend : 0, .fresh = q->fresh };
}
#define LOT 30                  // wp2_gpu_pictures' most
static struct wp2_gpu_pic *lot; // [LOT], PSRAM
static uint8_t *outAt;          // the frame's rows it has now
static uint32_t outLen;
static int64_t outUs;           // what starting took
static void sent_wrong(int r)
{
    gfx_gpu_pics = NULL; shape_gpu = NULL;
    failed = why(r);
    failedHung = r == -6;
}
static uint32_t pictures(uint8_t *fb, const gfx_pic_t *q, int n)
{
    const int64_t t0 = esp_timer_get_time();
    struct wp2_gpu_pic *const p = lot;
    uint32_t did = 0;
    int y0 = FIG_H, y1 = 0, m = 0;
    for (int i = 0; i < n; i++) {
        // all of a picture the CPU drew in, whoever puts it down: it isn't said again
        if (q[i].fresh) wp2_sync_psram((void *)(uintptr_t)(q[i].src - GFX_PIC_T * q[i].pitch - GFX_PIC_L), (uint32_t)(q[i].pitch * (q[i].srch + GFX_PIC_T + 3) * 2));
        if (m == LOT || q[i].pitch < q[i].srcw + GFX_PIC_L + 3 || q[i].pitch % 16 || (q[i].alpha < 255 && !picBlend)) continue;
        pic_of(&p[m], &q[i]);
        p[m++].fresh = 0;
        did |= 1u << i;
        if (q[i].y < y0) y0 = q[i].y;
        if (q[i].y + q[i].h > y1) y1 = q[i].y + q[i].h;
    }
    if (!m) return 0;
    outAt = fb + y0 * STRIDE; outLen = (uint32_t)(y1 - y0) * STRIDE;
    wp2_sync_psram(outAt, outLen);
    int error = 0;
    const int r = wp2_gpu_pictures(fb, FIG_W, FIG_H, p, m, picFormat, &error);
    outUs = esp_timer_get_time() - t0;
    if (!r) return did;
    if (r != -5 && r != -7) sent_wrong(r);          // (busy: the Display Engine, this once)
    return 0;
}
static bool pictures_end(void)
{
    const int64_t t0 = esp_timer_get_time();
    const int r = wp2_gpu_end();
    wp2_sync_psram(outAt, outLen);                  // (nothing of them is in the cache from before)
    if (r) { sent_wrong(r); return false; }
    const float us = (float)(esp_timer_get_time() - t0 + outUs);    // what the frame loop stood still for them
    picUs = picUs > 0 ? picUs + (us - picUs) * 0.1f : us;
    picSlow = us > SLOW_US ? picSlow + 2 : picSlow > 0 ? picSlow - 1 : 0;
    if (picSlow > 60) { tooSlow = true; gfx_gpu_pics = NULL; }      // (30 such frames more than good ones)
    return true;
}
const char *board_gpu_rows(void) { return rowsNo; }
uint32_t board_gpu_pics_us(void) { return (uint32_t)picUs; }
bool board_gpu_slow(void) { return tooSlow; }

static bool near(const uint8_t *p, int r, int g, int b, int by) { return abs(p[0] - r) <= by && abs(p[1] - g) <= by && abs(p[2] - b) <= by; }
// a picture of two colours put down three ways: on whole pixels (each colour exact to what the panel shows, the box kept to),
// half a pixel on (the colours meet in between), and faded. Whether the GPU may have the lists' pictures, and how
static bool pics_right(uint8_t *px, int rows)
{
    enum { W = 41, H = 20, P = 48, AT = 100, TOP = 20 };
    snprintf(rowsNo, sizeof rowsNo, "Rows: no memory for their check");
    uint8_t *raw = heap_caps_calloc(1, P * (H + GFX_PIC_T + 3) * 2 + 64, MALLOC_CAP_SPIRAM);
    if (!raw) return false;
    uint16_t *s = (uint16_t *)(((uintptr_t)raw + 63) & ~(uintptr_t)63) + GFX_PIC_T * P + GFX_PIC_L;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) s[y * P + x] = x < 20 ? 28 << 11 | 32 << 5 | 4 : 4 << 11 | 48 << 5 | 24;
    const int A[3] = { 231, 130, 33 }, B[3] = { 33, 195, 198 };
    gfx_pic_t q = { .pitch = P, .x = AT, .y = TOP, .w = W, .h = H, .alpha = 255, .fresh = true, .src = s, .srcw = W, .srch = H, .fx = AT, .fy = TOP, .sx = 1, .sy = 1 };
    const uint8_t *row = px + (TOP + 10) * STRIDE;
    bool ok = false;
    #define TRY(err) ({ struct wp2_gpu_pic p; pic_of(&p, &q); memset(px, 0x33, STRIDE * rows); wp2_sync_psram(px, STRIDE * rows); \
        int r_ = wp2_gpu_pictures(px, FIG_W, rows, &p, 1, picFormat, &(err)); if (!r_) r_ = wp2_gpu_end(); wp2_sync_psram(px, STRIDE * rows); if (r_ == -6) dead = true; \
        if (r_) snprintf(rowsNo, sizeof rowsNo, "Rows: refused %d (%d)", r_, err); r_ == 0; })
    picBlend = 0;
    // VG_LITE_BGR565, RGB565: whichever gives our order in this frame; and where a pixel's middle is for it. Close is enough: its weights
    // between two pixels are coarse, so an edge may have a little of what is beside it. Outside the box nothing may change
    uint32_t least = UINT32_MAX;
    for (int f = 0; f < 6 && !ok && !dead; f++) {
        int e = 0;
        picFormat = f & 1 ? 0x0404 : 0x0405;
        picShift = f < 2 ? 0 : f < 4 ? 0.5f : -0.5f;
        if (!TRY(e)) continue;
        uint32_t wrong = 0;
        int wx = 0, wy = 0;
        for (int y = 0; y < rows; y++) for (int x = 0; x < FIG_W; x++) {
            const uint8_t *p = px + y * STRIDE + x * 3;
            const int dx = x - AT, dy = y - TOP, *c = dx < 20 ? A : B;
            const bool in = dx >= 0 && dx < W && dy >= 0 && dy < H, rim = in && (!dx || dx == W - 1 || !dy || dy == H - 1);
            if (in && (dx == 19 || dx == 20)) continue;         // (the colours meet: looked at next)
            if (in ? near(p, c[0], c[1], c[2], rim ? 32 : 9) : near(p, 0x33, 0x33, 0x33, 0)) continue;
            if (!wrong++) { wx = dx; wy = dy; }
        }
        ok = !wrong;
        if (wrong && wrong < least) {
            const uint8_t *p = px + (TOP + wy) * STRIDE + (AT + wx) * 3;
            least = wrong;
            snprintf(rowsNo, sizeof rowsNo, "Rows: way %d, %lu px wrong, %d,%d is %d %d %d", f, (unsigned long)wrong, wx, wy, p[0], p[1], p[2]);
        }
    }
    if (ok) {                                                   // between two pixels
        int e = 0;
        q.fx += 0.5f; q.w++; q.fresh = false;
        const uint8_t *m = row + (AT + 20) * 3;
        ok = TRY(e);
        if (ok && !(near(m, (A[0] + B[0]) / 2, (A[1] + B[1]) / 2, (A[2] + B[2]) / 2, 32) && near(row + (AT + 8) * 3, A[0], A[1], A[2], 9)
            && near(row + AT * 3, A[0] / 2, A[1] / 2, A[2] / 2, 40) && near(row + (AT - 1) * 3, 0x33, 0x33, 0x33, 0))) {
            ok = false;
            snprintf(rowsNo, sizeof rowsNo, "Rows: half a pixel on is %d %d %d, %d %d %d", m[0], m[1], m[2], row[AT * 3], row[AT * 3 + 1], row[AT * 3 + 2]);
        }
        q.fx -= 0.5f; q.w--;
    }
    if (ok) rowsNo[0] = 0;
    static const struct { uint8_t blend; bool white; } ways[] = { { 1, false }, { 1, true }, { 0xF, false }, { 0xF, true } };
    const int a = 150;
    const uint32_t back = fig__picture_back(a);
    q.alpha = a;
    for (int i = 0, got = 0; ok && !got && i < 4 && !dead; i++) {
        int e = 0;
        picBlend = ways[i].blend; picWhite = ways[i].white;
        got = TRY(e);
        for (int x = 4; x < 36 && got; x += 28) {
            const int *c = x < 20 ? A : B;
            int w[3];
            for (int k = 0; k < 3; k++) w[k] = (c[k] * a + (int)(back >> (16 - 8 * k) & 255) * (255 - a)) / 255;
            got = near(row + (AT + x) * 3, w[0], w[1], w[2], 9);
        }
        if (!got) picBlend = 0;
    }
    #undef TRY
    if (ok) snprintf(rowsNo, sizeof rowsNo, "%s", picBlend ? "" : "Rows: the faded ones stay with the Display Engine");
    heap_caps_free(raw);
    return ok && !dead;
}

static bool draw(uint8_t *frame, const float *xy, const int *ends, int nc, bool even_odd, uint8_t r, uint8_t g, uint8_t b, uint8_t a, int x0, int y0, int x1, int y1)
{
    (void)x0; (void)x1;
    const int was = fill(frame, xy, ends, nc, even_odd, r, g, b, a, y0, y1);
    if (!was) return true;
    if (was == -5 || was == -7) return false;           // (busy, or too much for it: the CPU, this once)
    shape_gpu = NULL; gfx_gpu_pics = NULL;              // not asked again; the shape is drawn by the CPU
    failed = why(was);
    failedHung = was == -6;
    return false;
}
const char *board_gpu_failed(bool *hung)
{
    const char *s = failed;
    *hung = failedHung;
    failed = NULL;
    return s;
}

// does it blend a see-through colour as the CPU does? Tries both ways a GPU may want the colour
static bool blends(uint8_t *px)
{
    enum { A = 0x80, BG = 0x33 };
    static const float xy[8] = { 100, 8, 260, 8, 260, 40, 100, 40 };
    static const int ends[1] = { 4 };
    static const uint8_t src[3] = { 0xE0, 0x80, 0x20 };
    for (int way = 0; way < 2 && !dead; way++) {
        premultiply = !way;
        memset(px, BG, STRIDE * CHECK_H);
        const int r = fill(px, xy, ends, 1, false, src[0], src[1], src[2], A, 8, 39);
        if (r == -6) dead = true;
        if (r) return false;
        const uint8_t *p = px + 24 * STRIDE + 150 * 3;
        bool ok = true;
        for (int i = 0; i < 3; i++) ok &= abs(p[i] - (src[i] * A + BG * (255 - A)) / 255) <= 4;
        if (ok) return true;
    }
    return false;
}

// two squares that overlap, the same way round, into a spare picture as wide as the frame: the colour and its order,
// their place and size, the overlap filled (non-zero) and nothing else touched
static const char *check(void)
{
    enum { H = CHECK_H, BG = 0x33 };
    static const float xy[16] = { 100, 8, 260, 8, 260, 40, 100, 40, 200, 20, 360, 20, 360, 52, 200, 52 };
    static const int ends[2] = { 4, 8 };
    // room to spare after it, in case the GPU reads the row length another way
    uint8_t *raw = heap_caps_malloc(FIG_W * 4 * H + 64, MALLOC_CAP_SPIRAM);
    if (!raw) return "No memory for its check";
    uint8_t *px = (uint8_t *)(((uintptr_t)raw + 63) & ~(uintptr_t)63);
    memset(px, BG, FIG_W * 4 * H);
    swapped = premultiply = false;
    const char *bad = NULL;
    int r = fill(px, xy, ends, 2, false, 0xE0, 0x80, 0x20, 255, 8, 51);
    const uint8_t *c = px + 24 * STRIDE + 150 * 3;
    if (!r && c[0] == 0x20 && c[2] == 0xE0) {           // the other order: once more, asking for it swapped
        swapped = true;
        memset(px, BG, FIG_W * 4 * H);
        r = fill(px, xy, ends, 2, false, 0xE0, 0x80, 0x20, 255, 8, 51);
    }
    if (r) bad = why(r);
    else {
        uint32_t wrong = 0;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < FIG_W; x++) {
                const uint8_t *p = px + y * STRIDE + x * 3;
                const bool in = (x >= 100 && x < 260 && y >= 8 && y < 40) || (x >= 200 && x < 360 && y >= 20 && y < 52);
                const uint8_t want[3] = { in ? 0xE0 : BG, in ? 0x80 : BG, in ? 0x20 : BG };
                wrong += memcmp(p, want, 3) != 0;       // edges on whole pixels: nothing in between
            }
        for (size_t i = H * STRIDE; i < FIG_W * 4 * H; i++) wrong += px[i] != BG;
        if (wrong) bad = "Its check picture is wrong";
        else {
            shape_gpu_alpha = blends(px);               // (no: see-through shapes stay on the CPU)
            if (GPU_ROWS && !dead && pics_right(px, H)) { gfx_gpu_pics = pictures; gfx_gpu_pics_end = pictures_end; }   // (no: the lists' pictures stay with the Display Engine)
        }
        if (dead) bad = why(-6);
    }
    heap_caps_free(raw);                                // (a GPU that hung was reset: it writes no more)
    return bad;
}

const char *board_gpu(bool on)
{
    shape_gpu = NULL; gfx_gpu_pics = NULL;
    picUs = 0; picSlow = 0; tooSlow = false; rowsNo[0] = 0;
    shape_gpu_alpha = false;
    failed = NULL; failedHung = false;
    if (!on) return NULL;
    if (dead) return "It stopped answering; restart first";
    if ((uintptr_t)gfx__frame(0) % 64 || (uintptr_t)gfx__frame(1) % 64) return "Frames are not aligned";
    if (!data) data = heap_caps_malloc((POINTS * 3 + 1) * sizeof data[0], MALLOC_CAP_SPIRAM);
    if (!lot) lot = heap_caps_malloc(LOT * sizeof *lot, MALLOC_CAP_SPIRAM);
    if (!data || !lot) return "No memory";
    int busy = wp2_gpu_busy();
    for (int i = 0; busy > 0 && i < 30; i++) { vTaskDelay(pdMS_TO_TICKS(10)); busy = wp2_gpu_busy(); }   // (the stock's last frame)
    if (busy > 0) return busy == 1 ? "The GPU is in use (a job is out)" : "The GPU is in use (work is queued)";
    const char *bad = check();
    if (bad) { failedHung = dead; return bad; }
    shape_gpu_done = shape_gpu_missed = 0;
    shape_gpu = draw;
    return NULL;
}
