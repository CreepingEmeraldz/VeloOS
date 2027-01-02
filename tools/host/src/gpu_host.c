// The watch's GPU as the simulator plays it (--moves only): the contours core/shapes.c sends are filled here, 8 × 8
// samples a pixel, so its geometry can be looked at. The console's `gpufake right|refuse|hang` says what the next shape
// gets (boards/wp2/gpudraw.c is the watch's own).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "fig_console.h"
#include "gfx.h"
#include "shapes.h"

extern bool host_moves;
static int plays;                        // 0 right, 1 refuses, 2 hangs
static const char *failed;
static bool failedHung;

static bool draw(uint8_t *frame, const float *xy, const int *ends, int nc, bool even_odd, uint8_t r, uint8_t g, uint8_t b, uint8_t a, int x0, int y0, int x1, int y1)
{
    if (plays) {
        shape_gpu = NULL;
        failed = plays == 2 ? "GPU stopped answering" : "GPU refused (1)";
        failedHung = plays == 2;
        return false;
    }
    for (int i = 0; i < ends[nc - 1]; i++)
        if (xy[2 * i] < x0 - 0.01f || xy[2 * i] > x1 + 1.01f || xy[2 * i + 1] < y0 - 0.01f || xy[2 * i + 1] > y1 + 1.01f) { fprintf(stderr, "host: a GPU shape leaves its box\n"); abort(); }
    static int16_t hit[FIG_W * 8 + 1];   // a sample row: how the winding changes at each sample
    static uint8_t cov[FIG_W];
    for (int y = y0; y <= y1; y++) {
        memset(cov, 0, sizeof cov);
        for (int s = 0; s < 8; s++) {
            const float sy = y + (s + 0.5f) / 8;
            memset(hit, 0, sizeof hit);
            for (int c = 0, from = 0; c < nc; from = ends[c++])
                for (int i = from; i < ends[c]; i++) {
                    const float *u = xy + 2 * i, *v = xy + 2 * (i + 1 < ends[c] ? i + 1 : from);
                    if ((u[1] <= sy) == (v[1] <= sy)) continue;
                    int at = (int)ceilf((u[0] + (v[0] - u[0]) * (sy - u[1]) / (v[1] - u[1])) * 8 - 0.5f);
                    if (at < 0) at = 0;
                    if (at > FIG_W * 8) at = FIG_W * 8;
                    hit[at] += v[1] > u[1] ? 1 : -1;
                }
            // (even-odd: each crossing flips, whichever way it goes: a crossing each way at one sample cancels in both)
            for (int k = 0, wind = 0; k < FIG_W * 8; k++) { wind += hit[k]; if (even_odd ? wind & 1 : wind) cov[k / 8]++; }
        }
        for (int x = x0; x <= x1; x++) if (cov[x]) shape_blend_px(frame + (y * FIG_W + x) * 3, r, g, b, (cov[x] * a + 32) / 64);
    }
    return true;
}

// the pictures of a moving list, each pixel between the four it falls among (bilinear, as the watch's asks for)
static float texel(const gfx_pic_t *q, int u, int v, int c)
{
    if (u < -GFX_PIC_L || v < -GFX_PIC_T || u >= q->srcw + 3 || v >= q->srch + 3) return 0;
    const uint16_t p = q->src[v * q->pitch + u];
    if ((u < 0 || v < 0 || u >= q->srcw || v >= q->srch) && p) { fprintf(stderr, "host: a GPU picture's border isn't black\n"); abort(); }
    return c == 0 ? (float)((p >> 11) * 33 >> 2) : c == 1 ? (float)((p >> 5 & 63) * 65 >> 4) : (float)((p & 31) * 33 >> 2);
}
static uint32_t pics(uint8_t *fb, const gfx_pic_t *q, int n)
{
    uint32_t did = 0;
    if (plays) {
        gfx_gpu_pics = NULL; shape_gpu = NULL;
        failed = plays == 2 ? "GPU stopped answering" : "GPU refused (1)";
        failedHung = plays == 2;
        return 0;
    }
    for (int k = 0; k < n; k++, q++) {
        if (q->pitch < q->srcw + GFX_PIC_L + 3) continue;
        const uint32_t back = fig__picture_back(q->alpha);
        for (int y = q->y; y < q->y + q->h; y++) for (int x = q->x; x < q->x + q->w; x++) {
            const float u = (x + 0.5f - q->fx) / q->sx - 0.5f, v = (y + 0.5f - q->fy) / q->sy - 0.5f;
            const int iu = (int)floorf(u), iv = (int)floorf(v);
            for (int c = 0; c < 3; c++) {
                const float s = (texel(q, iu, iv, c) * (iu + 1 - u) + texel(q, iu + 1, iv, c) * (u - iu)) * (iv + 1 - v)
                              + (texel(q, iu, iv + 1, c) * (iu + 1 - u) + texel(q, iu + 1, iv + 1, c) * (u - iu)) * (v - iv);
                fb[(y * FIG_W + x) * 3 + c] = (uint8_t)((s * q->alpha + (float)(back >> (16 - 8 * c) & 255) * (255 - q->alpha)) / 255 + 0.01f);
            }
        }
        did |= 1u << k;
    }
    return did;
}

static bool pics_end(void) { return true; }

const char *board_gpu(bool on)
{
    if (!host_moves) return "";
    // (rows too only when asked: GPU_ROWS is 0 on the watch, boards/wp2/gpudraw.c)
    gfx_gpu_pics = on && getenv("FIGOS_HOST_GPU_ROWS") ? pics : NULL; gfx_gpu_pics_end = pics_end;
    shape_gpu = NULL; shape_gpu_alpha = false;
    if (!on) return NULL;
    if ((uintptr_t)gfx__frame(0) % 64 || (uintptr_t)gfx__frame(1) % 64) { gfx_gpu_pics = NULL; return "Frames are not aligned"; }   // (as boards/wp2/gpudraw.c)
    shape_gpu_done = shape_gpu_missed = 0;
    shape_gpu_alpha = true;
    shape_gpu = draw;
    return NULL;
}
const char *board_gpu_failed(bool *hung)
{
    const char *s = failed;
    *hung = failedHung;
    failed = NULL; failedHung = false;
    return s;
}
void host_gpu_fake(const char *a, const char *rest) { (void)rest; plays = a && !strcmp(a, "hang") ? 2 : a && !strcmp(a, "refuse") ? 1 : 0; }
