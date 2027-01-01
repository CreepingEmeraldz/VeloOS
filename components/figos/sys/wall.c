#include "wall.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "fig_os.h"
#include "jpeg.h"

#define NS "figos.wall"
#define QUOTA (128 * 1024)
#define PART 3900
#define PARTS ((FIG_WALL_MAX + PART - 1) / PART)
#define KEEP_S 60

static struct { uint16_t *px; int16_t w, h; int32_t len; uint32_t v; double at, again; bool read; } W;   // len: its JPEG's bytes (0: none)

// The frames of one that moves: their JPEGs wait in memory only while they play, one frame's pixels at a time.
static struct { uint8_t *b[FIG_WALL_FRAMES]; uint16_t len[FIG_WALL_FRAMES]; uint16_t *px; int16_t w, h; int n, at; double from; bool on; uint32_t v; } A;
static void play_end(void)
{
    for (int i = 0; i < FIG_WALL_FRAMES; i++) { heap_caps_free(A.b[i]); A.b[i] = NULL; }
    heap_caps_free(A.px);
    A.px = NULL; A.on = false;
}

static void look(void)
{
    if (W.read) return;
    struct fstore *st = fig__store();
    if (!st) return;
    W.read = true;
    int32_t n = 0;
    if (fstore_get(st, NS, "n", &n, sizeof n) == sizeof n && n > 0 && n <= FIG_WALL_MAX) W.len = n;
    if (fstore_get(st, NS, "fn", &n, sizeof n) == sizeof n && n > 0 && n <= FIG_WALL_FRAMES) A.n = n;
    W.v++;
}
/// frame 0: the picture; 1…: one that moves ("f1.0", "f1.1").
static uint8_t *jpeg_read(int frame, int len)
{
    struct fstore *st = fig__store();
    uint8_t *b = st && len > 0 ? heap_caps_malloc((size_t)len, MALLOC_CAP_SPIRAM) : NULL;
    for (int i = 0, at = 0; b && at < len; i++, at += PART) {
        char k[12];
        int want = len - at < PART ? len - at : PART;
        if (frame) snprintf(k, sizeof k, "f%d.%d", frame, i); else snprintf(k, sizeof k, "%d", i);
        if (fstore_get(st, NS, k, b + at, want) != want) { heap_caps_free(b); b = NULL; }
    }
    return b;
}
static uint16_t *decode(const uint8_t *b, int n, int *w, int *h)
{
    if (!fig__jpeg_size(b, n, w, h) || *w < 16 || *h < 16 || *w > FIG_REF_W || *h > FIG_REF_H) return NULL;
    uint16_t *px = heap_caps_malloc((size_t)(*w * *h) * 2, MALLOC_CAP_SPIRAM);
    if (px && !fig__jpeg(b, n, px, *w, *h)) { heap_caps_free(px); px = NULL; }
    return px;
}
void fig__wall_play(void)
{
    look();
    if (!A.n || !W.len) return;
    play_end();
    A.on = true; A.from = -1; A.at = -1;
}
/// The frame for now, or NULL: they don't play (any more).
static const uint16_t *playing(double t)
{
    if (!A.on) return NULL;
    if (A.from < 0) {                            // the first look: their JPEGs come in
        for (int i = 0; i < A.n; i++) {
            char k[12];
            int32_t n = 0;
            snprintf(k, sizeof k, "f%d", i + 1);
            if (fstore_get(fig__store(), NS, k, &n, sizeof n) != sizeof n || n <= 0 || n > FIG_WALL_FRAME_MAX || !(A.b[i] = jpeg_read(i + 1, n))) { play_end(); return NULL; }
            A.len[i] = (uint16_t)n;
        }
        A.from = t;
    }
    const int k = (int)((t - A.from) * FIG_WALL_FPS);
    if (k >= 2 * A.n) { play_end(); W.v++; return NULL; }
    if (k != A.at) {
        const int i = k % A.n;
        int w, h;
        if (!fig__jpeg_size(A.b[i], A.len[i], &w, &h) || w > FIG_WALL_SIDE || h > FIG_WALL_SIDE) { play_end(); return NULL; }
        if (!A.px) { A.px = heap_caps_malloc((size_t)(w * h) * 2, MALLOC_CAP_SPIRAM); A.w = (int16_t)w; A.h = (int16_t)h; }
        if (!A.px || w != A.w || h != A.h || !fig__jpeg(A.b[i], A.len[i], A.px, w, h)) { play_end(); return NULL; }
        A.at = k;
        A.v++;
    }
    return A.px;
}
bool fig__wall_has(void) { look(); return W.len > 0; }
const uint16_t *fig__wall(int *w, int *h, uint32_t *version)
{
    look();
    double t = fig_now();
    const uint16_t *moving = playing(t);
    if (moving) { *w = A.w; *h = A.h; if (version) *version = 0x80000000u | A.v; W.at = t; return moving; }
    if (W.len > 0 && !W.px && t >= W.again) {
        int pw = 0, ph = 0;
        uint8_t *b = jpeg_read(0, W.len);
        W.px = b ? decode(b, W.len, &pw, &ph) : NULL;
        heap_caps_free(b);
        W.w = (int16_t)pw; W.h = (int16_t)ph;
        if (!W.px) W.again = t + 30;             // no memory now: not tried at every frame
    }
    W.at = t;
    if (W.px) { *w = W.w; *h = W.h; if (version) *version = W.v; }
    return W.px;
}
void fig__wall_step(void)
{
    if (A.on && A.from >= 0 && fig_now() - A.from > 2.0 * A.n / FIG_WALL_FPS + 1) play_end();   // (the face went before they ended)
    else if (A.on && A.from >= 0 && (int)((fig_now() - A.from) * FIG_WALL_FPS) != A.at) fig_comp_changed("figos.wall");
    if (W.px && fig_now() - W.at > KEEP_S) { heap_caps_free(W.px); W.px = NULL; }
}
bool fig__wall_set(const uint8_t *jpeg, int n)
{
    struct fstore *st = fig__store();
    look();
    if (!st || n < 0 || n > FIG_WALL_MAX) return false;
    if (!n) {
        fstore_op_t op = { FSTORE_CLEAR, "", NULL, 0 };
        if (fstore_commit(st, NS, QUOTA, &op, 1) != FIG_OK) return false;
        heap_caps_free(W.px);
        W.px = NULL; W.len = 0; W.v++;
        play_end(); A.n = 0;
        fig_comp_changed("figos.wall");
        return true;
    }
    int w, h;
    uint16_t *px = decode(jpeg, n, &w, &h);      // (only a picture it can draw is kept)
    if (!px) return false;
    fstore_op_t op[PARTS + 2];
    char k[PARTS][12];
    int32_t len = n;
    int m = 0;
    for (int at = 0; at < n; at += PART, m++) {
        snprintf(k[m], sizeof k[m], "%d", m);
        op[m] = (fstore_op_t){ FSTORE_PUT, k[m], jpeg + at, (uint32_t)(n - at < PART ? n - at : PART) };
    }
    op[m] = (fstore_op_t){ FSTORE_PUT, "n", &len, sizeof len };
    op[m + 1] = (fstore_op_t){ FSTORE_DEL, "fn", NULL, 0 };   // (the frames before it: written over by the next ones)
    if (fstore_commit(st, NS, QUOTA, op, m + 2) != FIG_OK) { heap_caps_free(px); return false; }
    play_end(); A.n = 0;
    heap_caps_free(W.px);
    W.px = px; W.w = (int16_t)w; W.h = (int16_t)h; W.len = n; W.at = fig_now(); W.v++;
    fig_comp_changed("figos.wall");
    return true;
}
bool fig__wall_frame(int i, const uint8_t *jpeg, int n)
{
    struct fstore *st = fig__store();
    int w, h;
    look();
    if (!st || !W.len || i < 1 || i > FIG_WALL_FRAMES || i > A.n + 1 || n <= 0 || n > FIG_WALL_FRAME_MAX) return false;
    if (!fig__jpeg_size(jpeg, (size_t)n, &w, &h) || w < 16 || h < 16 || w > FIG_WALL_SIDE || h > FIG_WALL_SIDE) return false;
    char k[3][12];
    int32_t len = n, count = i;
    fstore_op_t op[4];
    int m = 0;
    for (int at = 0; at < n; at += PART, m++) {
        snprintf(k[m], sizeof k[m], "f%d.%d", i, m);
        op[m] = (fstore_op_t){ FSTORE_PUT, k[m], jpeg + at, (uint32_t)(n - at < PART ? n - at : PART) };
    }
    snprintf(k[2], sizeof k[2], "f%d", i);
    op[m++] = (fstore_op_t){ FSTORE_PUT, k[2], &len, sizeof len };
    op[m++] = (fstore_op_t){ FSTORE_PUT, "fn", &count, sizeof count };
    if (fstore_commit(st, NS, QUOTA, op, m) != FIG_OK) return false;
    play_end();
    A.n = i;
    return true;
}
