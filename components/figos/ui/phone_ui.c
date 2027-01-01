#include "phone_ui.h"

#include <math.h>
#include <string.h>

#include "arabic.h"
#include "esp_heap_caps.h"
#include "figos.h"
#include "gfx.h"
#include "shapes.h"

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

#define THUMB 72.0f
void fig__phone_row_pic(const fig_xf_t *f, float a, float w, float h, float r, bool pressed, int icon, const uint16_t *px, int pw, int ph, uint32_t v,
                        const char *title, const char *sub)
{
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
    const float ix = FIG_SPACE_L - 4, iy = (h - THUMB) / 2, x = ix + THUMB + FIG_SPACE_M, tw = w - x - 28;
    if (px) fig__phone_image(f, a, px, pw, ph, v, ix, iy, THUMB, THUMB, FIG_RADIUS_S);
    else {
        fig_rrect(f, ix, iy, THUMB, THUMB, FIG_RADIUS_S, th->surfaceContainerHigh, a);
        fig_icon(f, icon, ix + THUMB / 2, h / 2, FIG_ICON_SIZE_M, th->primary, a);
    }
    const bool two = sub && sub[0], ar = fig_arabic_has(title, title + strlen(title));
    words(&FIG_TYPE_LABEL_MEDIUM, title, ar, f, x, tw, two ? h / 2 - 18 : h / 2, th->onSurface, a);
    if (two) words(&FIG_TYPE_LABEL_SMALL, sub, ar, f, x, tw, h / 2 + 20, th->onSurfaceVariant, a);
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

#define RB(c) (((c) >> 11) << 16 | ((c) & 31))
/// A row of the picture, smoothed: n pixels from (ox, sy) on, 16.16, each step further. k: bytes a pixel (3, or 4 with a whole alpha).
static void sample(const uint16_t *px, int w, int h, int sx, int sy, int step, uint8_t *o, int n, int k)
{
    sy = sy < 0 ? 0 : sy > ((h - 1) << 16) - 1 ? ((h - 1) << 16) - 1 : sy;
    const uint16_t *p0 = px + (sy >> 16) * w, *p1 = p0 + w;
    const uint32_t fy = sy >> 11 & 31;
    uint32_t lrb = 0, lg = 0, qrb = 0, qg = 0;           // red and blue in one word, 16 bits each
    int was = -1;
    for (; n > 0; n--, sx += step, o += k) {
        int s = sx < 0 ? 0 : sx > ((w - 1) << 16) - 1 ? ((w - 1) << 16) - 1 : sx, i = s >> 16;
        const uint32_t fx = s >> 11 & 31;
        if (i != was) {                                  // the two columns either side, blended down
            if (i == was + 1 && was >= 0) { lrb = qrb; lg = qg; }
            else { const uint32_t u = p0[i], d = p1[i]; lrb = RB(u) * (32 - fy) + RB(d) * fy; lg = (u >> 5 & 63) * (32 - fy) + (d >> 5 & 63) * fy; }
            const uint32_t u = p0[i + 1], d = p1[i + 1];
            qrb = RB(u) * (32 - fy) + RB(d) * fy; qg = (u >> 5 & 63) * (32 - fy) + (d >> 5 & 63) * fy;
            was = i;
        }
        const uint32_t rb = lrb * (32 - fx) + qrb * fx, g = lg * (32 - fx) + qg * fx;
        o[0] = (uint8_t)((rb >> 16) * 33 >> 12);
        o[1] = (uint8_t)(g * 65 >> 14);
        o[2] = (uint8_t)((rb & 0xFFFF) * 33 >> 12);
        if (k == 4) o[3] = 255;
    }
}
static void clear_outside_round(int y0, int y1, int x0, int x1, float cx, float cy, float r, bool glass)
{
    uint8_t *fb = gfx_rgb();
    for (int y = y0; y < y1; y++) {
        int a, b;
        if (glass) shape_round_inset(y, &a, &b);
        else {
            float dy = (float)y + 0.5f - cy, in = r * r - dy * dy;
            if (in <= 0) { a = b = x0; }
            else { int h = (int)sqrtf(in); a = (int)floorf(cx - h); b = (int)ceilf(cx + h); }
        }
        if (a < x0) a = x0;
        if (b > x1) b = x1;
        uint8_t *row = fb + y * FIG_W * 3;
        if (a > x0) memset(row + x0 * 3, 0, (size_t)(a - x0) * 3);
        if (x1 > b) memset(row + b * 3, 0, (size_t)(x1 - b) * 3);
    }
}

static bool hw_crop_map(int x0, int y0, int x1, int y1, int ox, int oy, int step, int w, int h, int *sx0, int *sy0, int *sw, int *sh)
{
    int a = (ox + x0 * step) >> 16, b = (oy + y0 * step) >> 16;
    int c = (ox + x1 * step + 65535) >> 16, d = (oy + y1 * step + 65535) >> 16;
    if (a < 0) a = 0;
    if (b < 0) b = 0;
    if (a > w - 2) a = w - 2;
    if (b > h - 2) b = h - 2;
    if (c > w) c = w;
    if (d > h) d = h;
    if (c - a < 4) { if (a + 4 <= w) c = a + 4; else a = w - 4, c = w; }
    if (d - b < 4) { if (b + 4 <= h) d = b + 4; else b = h - 4, d = h; }
    if (a < 0 || b < 0 || c - a < 4 || d - b < 4 || x1 - x0 < 8 || y1 - y0 < 8) return false;
    *sx0 = a; *sy0 = b; *sw = c - a; *sh = d - b;
    return true;
}

static int corner_cov(int xx, int yy, float X0, float Y0, float X1, float Y1, float R)
{
    const float qx = (float)xx + 0.5f, py = (float)yy + 0.5f;
    const float ey = fminf(1.0f, fminf(py + 0.5f - Y0, Y1 - py + 0.5f));
    const float dx = qx < X0 + R ? X0 + R - qx : qx > X1 - R ? qx - (X1 - R) : 0.0f;
    const float dy = py < Y0 + R ? Y0 + R - py : py > Y1 - R ? py - (Y1 - R) : 0.0f;
    float c = fminf(ey, fminf(qx + 0.5f - X0, X1 - qx + 0.5f));
    if (dx > 0.0f && dy > 0.0f) c = fminf(c, R - sqrtf(dx * dx + dy * dy) + 0.5f);
    return c <= 0.0f ? 0 : c >= 1.0f ? 256 : (int)(c * 256.0f);
}

static uint8_t *corner_sav;
static size_t corner_cap;

void fig__phone_picture(const fig_xf_t *f, float a, const uint16_t *px, int w, int h, uint32_t version)
{
    const float cx = gfx_px(FIG_X(f, FIG_REF_C)), cy = gfx_px(FIG_Y(f, FIG_REF_C)), r = gfx_px(FIG_REF_C * f->k);
    const int alpha = (int)(a * 256);
    if (!px || w < 2 || h < 2 || r < 2 || alpha <= 0) return;
    int y0 = (int)fmaxf(0, cy - r), y1 = (int)fminf(FIG_H, cy + r + 1), x0 = (int)fmaxf(0, cx - r), x1 = (int)fminf(FIG_W, cx + r + 1);
    // while a page moves, a quarter of the samples, each two pixels across and two down: nobody sees it there, and the page
    // moves at a better pace
    const bool fast = alpha < 256 && fig_nav_moving();
    const float v[8] = { (float)(version & 0xFFFFF), (float)w, (float)h, cx, cy, r, (float)alpha, fast };
    const bool blank = gfx_blank();
    gfx_op((float)x0, (float)y0, (float)x1, (float)y1);
    gfx_hash_f(142, v, 8);
    if (gfx_op_skip()) return;
    int cx0 = 0, cy0 = 0, cx1 = FIG_W, cy1 = FIG_H;
    if (gfx__frame_clip_px(&cx0, &cy0, &cx1, &cy1)) {
        if (cy0 > y0) y0 = cy0;
        if (cy1 < y1) y1 = cy1;
        if (cx0 > x0) x0 = cx0;
        if (cx1 < x1) x1 = cx1;
    }
    // the picture's shorter side is the glass's width
    const int step = (int)(65536.0f * (float)(w < h ? w : h) / (2 * r));
    const int ox = (int)(w * 32768.0f - cx * step) - 32768, oy = (int)(h * 32768.0f - cy * step) - 32768;
    const bool full_glass = r >= FIG_W / 2.0f - 1.0f && fabsf(cx - FIG_W / 2.0f) < 1.0f && fabsf(cy - FIG_H / 2.0f) < 1.0f;
    if (gfx_hw_img565 && (full_glass || blank)) {
        int sx0, sy0, sw_c, sh_c;
        if (hw_crop_map(x0, y0, x1, y1, ox, oy, step, w, h, &sx0, &sy0, &sw_c, &sh_c)
            && gfx_hw_img565(gfx_rgb() + (y0 * FIG_W + x0) * 3, x1 - x0, y1 - y0, px + sy0 * w + sx0, w, sw_c, sh_c,
                             alpha >= 256 ? 255 : alpha, alpha < 256, px, version)) {
            clear_outside_round(y0, y1, x0, x1, cx, cy, r, full_glass);
            gfx_touch(x0, y0, x1, y1);
            return;
        }
    }
    uint32_t words4[FIG_W + 4];
    uint8_t *row = (uint8_t *)words4;
    int kept = -1;                                                              // the row pair in `row`, whole (fast)
    const int fx0 = (int)fmaxf(0, cx - r) & ~1, fn = ((int)fminf(FIG_W, cx + r + 1) - fx0 + 1) / 2;
    for (int y = y0; y < y1; y++) {
        float dy = (float)y + 0.5f - cy, in = r * r - dy * dy;
        if (in <= 0) continue;
        int half = (int)sqrtf(in), a0 = (int)cx - half, a1 = (int)cx + half;
        if (a0 < cx0) a0 = cx0;
        if (a1 > cx1) a1 = cx1;
        if (a0 < 0) a0 = 0;
        if (a1 > FIG_W) a1 = FIG_W;
        if (a1 <= a0) continue;
        if (fast) {
            if (kept != y >> 1) {
                kept = y >> 1;
                sample(px, w, h, ox + fx0 * step + step / 2, oy + (y & ~1) * step + step / 2, 2 * step, row, fn, 4);
                for (int i = fn - 1; i >= 0; i--) words4[2 * i] = words4[2 * i + 1] = words4[i];      // (from the end: in place)
            }
            gfx_rgba_row(a0, y, row + (a0 - fx0) * 4, a1 - a0, alpha);
            continue;
        }
        uint8_t *to = alpha >= 256 ? gfx_solid_row(a0, y, a1 - a0) : NULL;     // whole: straight into the frame, nothing to blend
        sample(px, w, h, ox + a0 * step, oy + y * step, step, to ? to : row, a1 - a0, to ? 3 : 4);
        if (!to) gfx_rgba_row(a0, y, row, a1 - a0, alpha > 256 ? 256 : alpha);
    }
    gfx_touch(x0, y0, x1, y1);
}
void fig__phone_backdrop(const fig_xf_t *f, float a, const uint16_t *px, int w, int h, uint32_t version, float dim)
{
    const float cx = gfx_px(FIG_X(f, FIG_REF_C)), cy = gfx_px(FIG_Y(f, FIG_REF_C)), r = gfx_px(FIG_REF_C * f->k);
    const int k = (int)(fminf(a, 1) * dim * 256);
    if (!px || w < 2 || h < 2 || r < 2 || k <= 0) return;
    int y0 = (int)fmaxf(0, cy - r), y1 = (int)fminf(FIG_H, cy + r + 1);
    const int fx0 = (int)fmaxf(0, cx - r) & ~1, x1 = (int)fminf(FIG_W, cx + r + 1), fn = (x1 - fx0 + 1) / 2;
    const float v[7] = { (float)(version & 0xFFFFF), (float)w, (float)h, cx, cy, r, (float)k };
    const bool blank = gfx_blank();
    gfx_op((float)fx0, (float)y0, (float)x1, (float)y1);
    gfx_hash_f(145, v, 7);
    if (gfx_op_skip() || fn < 1) return;
    const int ty0 = y0, ty1 = y1;
    int cx0 = 0, cy0 = 0, cx1 = FIG_W, cy1 = FIG_H;
    if (gfx__frame_clip_px(&cx0, &cy0, &cx1, &cy1)) { if (cy0 > y0) y0 = cy0; if (cy1 < y1) y1 = cy1; }
    const int step = (int)(65536.0f * (float)(w < h ? w : h) / (2 * r));
    const int ox = (int)(w * 32768.0f - cx * step) - 32768, oy = (int)(h * 32768.0f - cy * step) - 32768;
    const bool full_glass = r >= FIG_W / 2.0f - 1.0f && fabsf(cx - FIG_W / 2.0f) < 1.0f && fabsf(cy - FIG_H / 2.0f) < 1.0f;
    if (gfx_hw_img565 && (full_glass || blank)) {
        int bx0 = fx0, bx1 = fx0 + 2 * fn;
        if (bx1 > FIG_W) bx1 = FIG_W;
        if (bx0 < cx0) bx0 = cx0;
        if (bx1 > cx1) bx1 = cx1;
        int sx0, sy0, sw_c, sh_c;
        if (hw_crop_map(bx0, y0, bx1, y1, ox, oy, step, w, h, &sx0, &sy0, &sw_c, &sh_c)
            && gfx_hw_img565(gfx_rgb() + (y0 * FIG_W + bx0) * 3, bx1 - bx0, y1 - y0, px + sy0 * w + sx0, w, sw_c, sh_c,
                             k > 255 ? 255 : k, false, px, version)) {
            clear_outside_round(y0, y1, bx0, bx1, cx, cy, r, full_glass);
            gfx_touch(fx0, ty0, x1, ty1);
            return;
        }
    }
    uint8_t half[(FIG_W / 2 + 2) * 4], row[(FIG_W + 4) * 3];
    int kept = -1;
    for (int y = y0; y < y1; y++) {
        const float dy = (float)y + 0.5f - cy, in = r * r - dy * dy;
        if (in <= 0) continue;
        const int hw = (int)sqrtf(in);
        int a0 = (int)cx - hw, a1 = (int)cx + hw;
        if (a0 < cx0) a0 = cx0;
        if (a1 > cx1) a1 = cx1;
        if (a0 < fx0) a0 = fx0;
        if (a1 > fx0 + 2 * fn) a1 = fx0 + 2 * fn;
        if (a1 > FIG_W) a1 = FIG_W;
        if (a1 <= a0) continue;
        if (kept != y >> 1) {                            // one line of samples makes two of the glass
            kept = y >> 1;
            sample(px, w, h, ox + fx0 * step + step / 2, oy + (y & ~1) * step + step / 2, 2 * step, half, fn, 4);
            uint8_t *o = row;
            for (int i = 0; i < fn; i++, o += 6) {
                uint32_t p;
                memcpy(&p, half + 4 * i, 4);
                const uint32_t rb = ((p & 0xFF00FF) * (uint32_t)k) >> 8, g = ((p >> 8 & 0xFF) * (uint32_t)k) >> 8;
                o[0] = o[3] = (uint8_t)rb; o[1] = o[4] = (uint8_t)g; o[2] = o[5] = (uint8_t)(rb >> 16);
            }
        }
        uint8_t *to = gfx_solid_row(a0, y, a1 - a0);
        if (to) memcpy(to, row + (a0 - fx0) * 3, (size_t)(a1 - a0) * 3);
        else {                                           // (clipped otherwise: through the blend)
            uint8_t one[FIG_W * 4];
            for (int i = 0; i < a1 - a0; i++) { memcpy(one + 4 * i, row + (a0 - fx0 + i) * 3, 3); one[4 * i + 3] = 255; }
            gfx_rgba_row(a0, y, one, a1 - a0, 256);
        }
    }
    gfx_touch(fx0, ty0, x1, ty1);
}
void fig__phone_image(const fig_xf_t *f, float a, const uint16_t *px, int w, int h, uint32_t version, float x, float y, float bw, float bh, float r)
{
    const float X0 = gfx_px(FIG_X(f, x)), Y0 = gfx_px(FIG_Y(f, y)), W = gfx_px(bw * f->k), H = gfx_px(bh * f->k);
    float R = gfx_px(r * f->k);
    const int alpha = (int)(a * 256);
    if (!px || w < 2 || h < 2 || W < 2 || H < 2 || alpha <= 0) return;
    if (R > W / 2) R = W / 2;
    if (R > H / 2) R = H / 2;
    const float X1 = X0 + W, Y1 = Y0 + H;
    int x0 = (int)fmaxf(0, floorf(X0)), y0 = (int)fmaxf(0, floorf(Y0)), x1 = (int)fminf(FIG_W, ceilf(X1)), y1 = (int)fminf(FIG_H, ceilf(Y1));
    if (x1 <= x0 || y1 <= y0) return;
    const float v[9] = { (float)(version & 0xFFFFF), (float)w, (float)h, X0, Y0, W, H, R, (float)alpha };
    gfx_op((float)x0, (float)y0, (float)x1, (float)y1);
    gfx_hash_f(143, v, 9);
    if (gfx_op_skip()) return;
    const int tx0 = x0, ty0 = y0, tx1 = x1, ty1 = y1;
    int cx0 = 0, cy0 = 0, cx1 = FIG_W, cy1 = FIG_H, cov0, cov1;
    gfx__cov_clip_px(&cov0, &cov1);
    if (cov0 > y0) y0 = cov0;
    if (cov1 < y1) y1 = cov1;
    if (gfx__frame_clip_px(&cx0, &cy0, &cx1, &cy1)) {
        if (cy0 > y0) y0 = cy0;
        if (cy1 < y1) y1 = cy1;
        if (cx0 > x0) x0 = cx0;
        if (cx1 < x1) x1 = cx1;
    }
    const float sx = (float)w / W, sy = (float)h / H;
    const int step = (int)(65536.0f * (sx < sy ? sx : sy));      // it covers the box, its middle in the box's
    const int ox = (int)(w * 32768.0f - (X0 + W / 2) * step), oy = (int)(h * 32768.0f - (Y0 + H / 2) * step);
    if (gfx_hw_img565 && x1 - x0 >= 8 && y1 - y0 >= 8) {
        int sx0, sy0, sw_c, sh_c;
        if (hw_crop_map(x0, y0, x1, y1, ox, oy, step, w, h, &sx0, &sy0, &sw_c, &sh_c)) {
            uint8_t *fb = gfx_rgb();
            const bool has_r = R > 0.5f;
            const int dw = x1 - x0;
            size_t need = 0;
            if (has_r) {
                for (int yy = y0; yy < y1; yy++) {
                    const float py = (float)yy + 0.5f;
                    const float dy = py < Y0 + R ? Y0 + R - py : py > Y1 - R ? py - (Y1 - R) : 0.0f;
                    if (dy <= 0.0f) {
                        if (yy == y0 || yy == y1 - 1) need += (size_t)dw * 3;
                        else need += 6;
                    } else if (dy >= R) {
                        need += (size_t)dw * 3;
                    } else {
                        const float dx = sqrtf(R * R - dy * dy);
                        int l0 = (int)floorf(X0 + R - dx), r0 = (int)ceilf(X1 - R + dx);
                        if (l0 < x0) l0 = x0;
                        if (r0 > x1) r0 = x1;
                        need += (size_t)((l0 - x0) + (x1 - r0) + 2) * 3;
                    }
                }
            }
            bool sav_ok = true;
            if (need > corner_cap) {
                uint8_t *nb = heap_caps_malloc(need, MALLOC_CAP_SPIRAM);
                if (nb) { heap_caps_free(corner_sav); corner_sav = nb; corner_cap = need; }
                else sav_ok = false;
            }
            if (has_r && sav_ok && need) {
                size_t o = 0;
                for (int yy = y0; yy < y1; yy++) {
                    const float py = (float)yy + 0.5f;
                    const uint8_t *row = fb + yy * FIG_W * 3;
                    const float dy = py < Y0 + R ? Y0 + R - py : py > Y1 - R ? py - (Y1 - R) : 0.0f;
                    if (dy <= 0.0f) {
                        if (yy == y0 || yy == y1 - 1) { memcpy(corner_sav + o, row + x0 * 3, (size_t)dw * 3); o += (size_t)dw * 3; }
                        else { memcpy(corner_sav + o, row + x0 * 3, 3); memcpy(corner_sav + o + 3, row + (x1 - 1) * 3, 3); o += 6; }
                    } else if (dy >= R) {
                        memcpy(corner_sav + o, row + x0 * 3, (size_t)dw * 3); o += (size_t)dw * 3;
                    } else {
                        const float dx = sqrtf(R * R - dy * dy);
                        int l0 = (int)floorf(X0 + R - dx), r0 = (int)ceilf(X1 - R + dx);
                        if (l0 < x0) l0 = x0;
                        if (r0 > x1) r0 = x1;
                        if (l0 > x0) { memcpy(corner_sav + o, row + x0 * 3, (size_t)(l0 - x0) * 3); o += (size_t)(l0 - x0) * 3; }
                        if (l0 < x1) { memcpy(corner_sav + o, row + l0 * 3, 3); o += 3; }
                        if (r0 > x0 && r0 <= x1) { memcpy(corner_sav + o, row + (r0 - 1) * 3, 3); o += 3; }
                        if (x1 > r0) { memcpy(corner_sav + o, row + r0 * 3, (size_t)(x1 - r0) * 3); o += (size_t)(x1 - r0) * 3; }
                    }
                }
            }
            if (sav_ok && gfx_hw_img565(fb + (y0 * FIG_W + x0) * 3, dw, y1 - y0, px + sy0 * w + sx0, w, sw_c, sh_c,
                                        alpha >= 256 ? 255 : alpha, alpha < 256, px, version)) {
                if (has_r && need) {
                    size_t o = 0;
                    for (int yy = y0; yy < y1; yy++) {
                        const float py = (float)yy + 0.5f;
                        uint8_t *row = fb + yy * FIG_W * 3;
                        const float dy = py < Y0 + R ? Y0 + R - py : py > Y1 - R ? py - (Y1 - R) : 0.0f;
                        if (dy <= 0.0f) {
                            if (yy == y0 || yy == y1 - 1) {
                                int m = corner_cov(x0, yy, X0, Y0, X1, Y1, R), inv = 256 - m;
                                for (int xx = x0; xx < x1; xx++, o += 3) {
                                    uint8_t *q = row + xx * 3; const uint8_t *bg = corner_sav + o;
                                    if (!m) memcpy(q, bg, 3);
                                    else if (m < 256) for (int c0 = 0; c0 < 3; c0++) q[c0] = (uint8_t)((bg[c0] * inv + q[c0] * m) >> 8);
                                }
                            } else {
                                for (int end = 0; end < 2; end++) {
                                    int xx = end ? x1 - 1 : x0;
                                    int m = corner_cov(xx, yy, X0, Y0, X1, Y1, R), inv = 256 - m;
                                    uint8_t *q = row + xx * 3; const uint8_t *bg = corner_sav + o; o += 3;
                                    if (!m) memcpy(q, bg, 3);
                                    else if (m < 256) for (int c0 = 0; c0 < 3; c0++) q[c0] = (uint8_t)((bg[c0] * inv + q[c0] * m) >> 8);
                                }
                            }
                        } else if (dy >= R) {
                            memcpy(row + x0 * 3, corner_sav + o, (size_t)dw * 3); o += (size_t)dw * 3;
                        } else {
                            const float dx = sqrtf(R * R - dy * dy);
                            int l0 = (int)floorf(X0 + R - dx), r0 = (int)ceilf(X1 - R + dx);
                            if (l0 < x0) l0 = x0;
                            if (r0 > x1) r0 = x1;
                            if (l0 > x0) { memcpy(row + x0 * 3, corner_sav + o, (size_t)(l0 - x0) * 3); o += (size_t)(l0 - x0) * 3; }
                            if (l0 < x1) {
                                int m = corner_cov(l0, yy, X0, Y0, X1, Y1, R), inv = 256 - m;
                                uint8_t *q = row + l0 * 3; const uint8_t *bg = corner_sav + o; o += 3;
                                if (!m) memcpy(q, bg, 3);
                                else if (m < 256) for (int c0 = 0; c0 < 3; c0++) q[c0] = (uint8_t)((bg[c0] * inv + q[c0] * m) >> 8);
                            }
                            if (r0 > x0 && r0 <= x1) {
                                int m = corner_cov(r0 - 1, yy, X0, Y0, X1, Y1, R), inv = 256 - m;
                                uint8_t *q = row + (r0 - 1) * 3; const uint8_t *bg = corner_sav + o; o += 3;
                                if (!m) memcpy(q, bg, 3);
                                else if (m < 256) for (int c0 = 0; c0 < 3; c0++) q[c0] = (uint8_t)((bg[c0] * inv + q[c0] * m) >> 8);
                            }
                            if (x1 > r0) { memcpy(row + r0 * 3, corner_sav + o, (size_t)(x1 - r0) * 3); o += (size_t)(x1 - r0) * 3; }
                        }
                    }
                }
                gfx_touch(tx0, ty0, tx1, ty1);
                return;
            }
        }
    }
    uint8_t row[FIG_W * 4];
    for (int yy = y0; yy < y1 && x1 > x0; yy++) {
        const float py = (float)yy + 0.5f, ey = fminf(1, fminf(py + 0.5f - Y0, Y1 - py + 0.5f));
        const float dy = py < Y0 + R ? Y0 + R - py : py > Y1 - R ? py - (Y1 - R) : 0;
        sample(px, w, h, ox + x0 * step + step / 2 - 32768, oy + yy * step + step / 2 - 32768, step, row, x1 - x0, 4);
        for (int side = 0; side < 2; side++)             // its edge, smoothed: from each end in to where it is whole
            for (int k = 0; k < x1 - x0; k++) {
                const int xx = side ? x1 - 1 - k : x0 + k;
                const float qx = (float)xx + 0.5f, dx = qx < X0 + R ? X0 + R - qx : qx > X1 - R ? qx - (X1 - R) : 0;
                float c = fminf(ey, fminf(qx + 0.5f - X0, X1 - qx + 0.5f));
                if (dx > 0 && dy > 0) c = fminf(c, R - sqrtf(dx * dx + dy * dy) + 0.5f);
                if (c >= 1) break;
                uint8_t *q = row + (xx - x0) * 4;            // (premultiplied: gfx.h)
                const int m = c <= 0 ? 0 : (int)(c * 256);
                for (int j = 0; j < 4; j++) q[j] = (uint8_t)(q[j] * m >> 8);
            }
        gfx_rgba_row(x0, yy, row, x1 - x0, alpha > 256 ? 256 : alpha);
    }
    gfx_touch(tx0, ty0, tx1, ty1);
}
