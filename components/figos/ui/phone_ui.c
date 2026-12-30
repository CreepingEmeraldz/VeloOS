#include "phone_ui.h"

#include <math.h>
#include <string.h>

#include "arabic.h"
#include "figos.h"
#include "gfx.h"

void fig__phone_page(const fig_xf_t *f, float a, int icon, const char *title, const char *text)
{
    const fig_theme_t *th = fig_theme();
    fig_circle(f, FIG_REF_C, 122, 36, th->surfaceContainerHigh, a);
    fig_icon(f, icon, FIG_REF_C, 122, FIG_ICON_SIZE_M, th->primary, a);
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, title, 390, 2, FIG_TEXT_CENTER);
    float h = l ? l->box_h : 0;
    if (l) fig_layer(l, f, FIG_REF_C - l->box_w / 2, 176, th->onSurface, a);
    l = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, text, 390, 3, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, FIG_REF_C - l->box_w / 2, 176 + h + FIG_SPACE_S, th->onSurfaceVariant, a);
}

void fig__phone_line(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float cx, float y, float max_w, fig_color_t c, float a)
{
    const fig_text_layer_t *l = fig_text_layer(st, s, max_w, 1, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, cx - l->box_w / 2, y - l->box_h / 2, c, a);
}

static void words(const fig_text_style_t *st, const char *s, bool ar, const fig_xf_t *f, float x, float w, float y, fig_color_t c, float a)
{
    const fig_text_layer_t *l = fig_text_layer(st, s, w, 1, ar ? FIG_TEXT_RIGHT : FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, ar ? x + w - l->box_w : x, y - l->box_h / 2, c, a);
}

void fig__phone_row(const fig_xf_t *f, float a, float w, float h, float r, bool pressed, int icon, const char *title, const char *sub)
{
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
    fig_icon(f, icon, 28 + FIG_ICON_SIZE_M / 2, h / 2, FIG_ICON_SIZE_M, th->primary, a);
    float x = 28 + FIG_ICON_SIZE_M + FIG_SPACE_M, tw = w - x - 28;
    bool two = sub && sub[0], ar = fig_arabic_has(title, title + strlen(title));      // (the line under it stands with it)
    words(&FIG_TYPE_LABEL_MEDIUM, title, ar, f, x, tw, two ? h / 2 - 18 : h / 2, th->onSurface, a);
    if (two) words(&FIG_TYPE_LABEL_SMALL, sub, ar, f, x, tw, h / 2 + 20, th->onSurfaceVariant, a);
}

#define ACT_W 260.0f
#define ACT_H 96.0f
#define ACT_Y 242.0f
void fig__phone_action(const fig_xf_t *f, float a, const char *label, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    const float x = FIG_REF_C - ACT_W / 2;
    fig_rrect(f, x, ACT_Y, ACT_W, ACT_H, FIG_RADIUS_FULL(ACT_H), th->surfaceContainerHigh, a);
    if (pressed) fig_rrect(f, x, ACT_Y, ACT_W, ACT_H, FIG_RADIUS_FULL(ACT_H), th->onSurface, a * FIG_STATE_PRESSED);
    fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, label, f, FIG_REF_C, ACT_Y + ACT_H / 2, th->onSurface, a);
}
bool fig__phone_action_hit(float x, float y) { return x > FIG_REF_C - ACT_W / 2 && x < FIG_REF_C + ACT_W / 2 && y > ACT_Y && y < ACT_Y + ACT_H; }

void fig__phone_picture(const fig_xf_t *f, float a, const uint16_t *px, int w, int h, uint32_t version)
{
    const float cx = gfx_px(FIG_X(f, FIG_REF_C)), cy = gfx_px(FIG_Y(f, FIG_REF_C)), r = gfx_px(FIG_REF_C * f->k);
    const int alpha = (int)(a * 256);
    if (!px || w < 2 || h < 2 || r < 2 || alpha <= 0) return;
    int y0 = (int)fmaxf(0, cy - r), y1 = (int)fminf(FIG_H, cy + r + 1), x0 = (int)fmaxf(0, cx - r), x1 = (int)fminf(FIG_W, cx + r + 1);
    const float v[7] = { (float)(version & 0xFFFFF), (float)w, (float)h, cx, cy, r, (float)alpha };
    gfx_op((float)x0, (float)y0, (float)x1, (float)y1);
    gfx_hash_f(142, v, 7);
    if (gfx_op_skip()) return;
    int cx0 = 0, cy0 = 0, cx1 = FIG_W, cy1 = FIG_H;
    if (gfx__frame_clip_px(&cx0, &cy0, &cx1, &cy1)) {
        if (cy0 > y0) y0 = cy0;
        if (cy1 < y1) y1 = cy1;
    }
    // the picture's shorter side is the glass's width; 16.16 steps, two rows blended, then across
    const int step = (int)(65536.0f * (float)(w < h ? w : h) / (2 * r));
    const int ox = (int)(w * 32768.0f - cx * step) - 32768, oy = (int)(h * 32768.0f - cy * step) - 32768;
    uint8_t row[FIG_W * 4];
    for (int y = y0; y < y1; y++) {
        float dy = (float)y + 0.5f - cy, in = r * r - dy * dy;
        if (in <= 0) continue;
        int half = (int)sqrtf(in), a0 = (int)cx - half, a1 = (int)cx + half;
        if (a0 < cx0) a0 = cx0;
        if (a1 > cx1) a1 = cx1;
        if (a0 < 0) a0 = 0;
        if (a1 > FIG_W) a1 = FIG_W;
        if (a1 <= a0) continue;
        int sy = oy + y * step;
        sy = sy < 0 ? 0 : sy > ((h - 1) << 16) - 1 ? ((h - 1) << 16) - 1 : sy;
        const uint16_t *p0 = px + (sy >> 16) * w, *p1 = p0 + w;
        const int fy = sy >> 11 & 31;
        uint8_t *o = row;
        int was = -1, l[3] = { 0 }, q[3] = { 0 };
        for (int x = a0, sx = ox + a0 * step; x < a1; x++, sx += step, o += 4) {
            int s = sx < 0 ? 0 : sx > ((w - 1) << 16) - 1 ? ((w - 1) << 16) - 1 : sx, i = s >> 16, fx = s >> 11 & 31;
            if (i != was) {                              // the two columns either side, blended down
                for (int c = 0; c < 2; c++) {
                    uint16_t u = p0[i + c], d = p1[i + c];
                    int *t = c ? q : l;
                    t[0] = (u >> 11) * (32 - fy) + (d >> 11) * fy;
                    t[1] = (u >> 5 & 63) * (32 - fy) + (d >> 5 & 63) * fy;
                    t[2] = (u & 31) * (32 - fy) + (d & 31) * fy;
                }
                was = i;
            }
            o[0] = (uint8_t)((l[0] * (32 - fx) + q[0] * fx) * 33 >> 12);
            o[1] = (uint8_t)((l[1] * (32 - fx) + q[1] * fx) * 65 >> 14);
            o[2] = (uint8_t)((l[2] * (32 - fx) + q[2] * fx) * 33 >> 12);
            o[3] = 255;
        }
        gfx_rgba_row(a0, y, row, a1 - a0, alpha > 256 ? 256 : alpha);
    }
    gfx_touch(x0, y0, x1, y1);
}
