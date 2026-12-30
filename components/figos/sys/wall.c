#include "wall.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "fig_os.h"
#include "jpeg.h"

#define NS "figos.wall"
#define QUOTA (40 * 1024)
#define PART 3900
#define PARTS ((FIG_WALL_MAX + PART - 1) / PART)
#define KEEP_S 60

static struct { uint16_t *px; int16_t w, h; int32_t len; uint32_t v; double at, again; bool read; } W;   // len: its JPEG's bytes (0: none)

static void look(void)
{
    if (W.read) return;
    struct fstore *st = fig__store();
    if (!st) return;
    W.read = true;
    int32_t n = 0;
    if (fstore_get(st, NS, "n", &n, sizeof n) == sizeof n && n > 0 && n <= FIG_WALL_MAX) W.len = n;
    W.v++;
}
static uint8_t *jpeg_read(void)
{
    struct fstore *st = fig__store();
    uint8_t *b = st && W.len > 0 ? heap_caps_malloc((size_t)W.len, MALLOC_CAP_SPIRAM) : NULL;
    for (int i = 0, at = 0; b && at < W.len; i++, at += PART) {
        char k[12];
        int want = W.len - at < PART ? W.len - at : PART;
        snprintf(k, sizeof k, "%d", i);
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
bool fig__wall_has(void) { look(); return W.len > 0; }
const uint16_t *fig__wall(int *w, int *h, uint32_t *version)
{
    look();
    double t = fig_now();
    if (W.len > 0 && !W.px && t >= W.again) {
        int pw = 0, ph = 0;
        uint8_t *b = jpeg_read();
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
        fig_comp_changed("figos.wall");
        return true;
    }
    int w, h;
    uint16_t *px = decode(jpeg, n, &w, &h);      // (only a picture it can draw is kept)
    if (!px) return false;
    fstore_op_t op[PARTS + 1];
    char k[PARTS][12];
    int32_t len = n;
    int m = 0;
    for (int at = 0; at < n; at += PART, m++) {
        snprintf(k[m], sizeof k[m], "%d", m);
        op[m] = (fstore_op_t){ FSTORE_PUT, k[m], jpeg + at, (uint32_t)(n - at < PART ? n - at : PART) };
    }
    op[m] = (fstore_op_t){ FSTORE_PUT, "n", &len, sizeof len };
    if (fstore_commit(st, NS, QUOTA, op, m + 1) != FIG_OK) { heap_caps_free(px); return false; }
    heap_caps_free(W.px);
    W.px = px; W.w = (int16_t)w; W.h = (int16_t)h; W.len = n; W.at = fig_now(); W.v++;
    fig_comp_changed("figos.wall");
    return true;
}
