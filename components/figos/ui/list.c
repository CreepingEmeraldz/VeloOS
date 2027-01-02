#include "sem.h"
#include "fig_os.h"
#include "fig_list.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "widgets.h"
#include "shapes.h"

#define C 233.0f
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static int height_of(void *ctx, int i) { return ((fig_list_t *)ctx)->h[i]; }
static double now(void) { return esp_timer_get_time() / 1e6; }

fig_list_t *fig_list_alloc(void) { return heap_caps_calloc(1, sizeof(fig_list_t), MALLOC_CAP_SPIRAM); }

#define FOOT_H 112.0f                // EdgeButton Small (56 dp)
#define FOOT_ROOM (8 + FOOT_H + 36)  // under the last item: the spacing, the button, its margin

static void footer_set(fig_list_t *L, int icon, const char *label, bool tonal, bool stacked)
{
    L->footer.on = true; L->footer.icon = icon; L->footer.tonal = tonal; L->footer.stacked = stacked;
    snprintf(L->footer.label, sizeof L->footer.label, "%s", label ? label : "");
}
void fig_list_footer(fig_list_t *L, int icon, const char *label, bool tonal) { footer_set(L, icon, label, tonal, false); }
void fig_list_footer_stacked(fig_list_t *L, int icon, const char *label, bool tonal) { footer_set(L, icon, label, tonal, true); }
void fig_list_footer_off(fig_list_t *L) { L->footer.on = false; L->footer.h = 0; }

/// The footer's height for where the list is: the room under the last item, less 26 px (as ScreenScaffold reveals an
/// EdgeButton), up to Small; 0 while the last item is off the bottom.
static float footer_target(fig_list_t *L)
{
    if (!L->footer.on || L->n <= 0) return 0;
    for (int k = 0; k < L->sl.nvis; k++)
        if (L->sl.vis[k].index == L->n - 1) {
            float t = FIG_REF_H - (L->sl.vis[k].y + L->sl.vis[k].h) - 26;
            return t < 0 ? 0 : t > FOOT_H ? FOOT_H : t;
        }
    return 0;
}
static bool footer_hit(fig_list_t *L, float x, float y) { return L->footer.on && L->footer.h > 40 && fig_edge_button_hit(L->footer.h, x, y); }

void fig_list_reset(fig_list_t *L, float pad_top, float pad_bottom, bool atEnd)
{
    gfx_sprites_drop();                            // (its rows' pictures)
    if (L->footer.on) pad_bottom += FOOT_ROOM;
    if (L->n > FIG_LIST_MAX) { ESP_LOGE("list", "%d items: a list holds %d, the rest are left out", L->n, FIG_LIST_MAX); L->n = FIG_LIST_MAX; }
    if (L->n < 0) L->n = 0;
    sl_init(&L->sl, L->n, height_of, L, 414, L->gap > 0 ? L->gap : 8, pad_top, pad_bottom);
    if (L->view_bottom > 0) L->sl.H = L->view_bottom;
    L->sl.pad_end = pad_bottom <= 0 || L->view_bottom > 0;   // (pad 0: the caller's last row is its own spacer)
    sl_scroll_by(&L->sl, 0);
    if (atEnd) sl_scroll_by(&L->sl, -1e6f);
    L->idle = 0;
    L->pressed = -1;
    fig_spring_init(&L->indA, 1, (fig_spring_spec_t){ 400, 1 }, 0.002f);
    sl_layout(&L->sl);
    L->footer.h = footer_target(L);
}

typedef struct { float x, y, w, h, s, r, a; } geo_t;

static geo_t geo(const fig_list_t *L, const sl_frame_t *fr)
{
    int i = fr->index;
    float h0 = L->h[i], w0 = L->w[i], r0 = L->r0[i], s0 = fr->scale, ht = h0 * s0, s2 = s0;
    if (r0 > 0) {
        const float edge = L->sl.spec.edge_scale, Rin = C - 26;
        float t = clamp01((1 - s0) / (1 - edge)), c = 1;
        for (int k = 0; k < 3; k++) {
            float sc = fminf(s0, c), hv = h0 * sc, top2 = fr->y + (ht - hv) / 2, rc = fminf(r0, hv / 2);
            float yc = top2 + hv / 2 < C ? top2 + hv - rc : top2 + rc;
            float q = (Rin - rc) * (Rin - rc) - (yc - C) * (yc - C);
            float half = rc + sqrtf(q > 0 ? q : 0);
            c = fminf(1, 2 * half / w0);
        }
        s2 = s0 + t * (fminf(s0, fmaxf(0.85f * s0, c)) - s0);
        if (L->view_bottom > 0) {                  // a blind's list: never cut by the glass (its top rows, under a short
            float cb = 1;                          // header, the transform leaves wide): each fits the chord at its y,
            for (int k = 0; k < 4; k++) {          // measured at the corner nearer the glass (the top one above the
                float sc = fminf(s2, cb), hv = h0 * sc, top2 = fr->y + (ht - hv) / 2, rc = fminf(r0, hv / 2);   // middle)
                float yc = top2 + hv / 2 < C ? top2 + rc : top2 + hv - rc;
                float q = (Rin - rc) * (Rin - rc) - (yc - C) * (yc - C);
                cb = fminf(1, 2 * (rc + sqrtf(q > 0 ? q : 0)) / w0);
            }
            s2 = fminf(s2, cb);
        }
    }
    geo_t g;
    g.s = s2; g.h = h0 * s2; g.w = w0 * s2; g.y = fr->y + (ht - g.h) / 2; g.x = C - g.w / 2;
    g.r = fminf(r0, g.h / 2);
    // (no fade where the panel's 5 bits a colour are all there is while it moves, gfx_trunc: a dark row faded towards the glass's edge went
    // through violet and grey, a step at a time, and was its own colour again as the list stood still: a flicker)
    g.a = gfx_trunc ? 1 : fr->container_alpha;
    return g;
}

void fig_list_step(fig_list_t *L, float dt)
{
    { extern void fig__rotary_list(fig_list_t *L); fig__rotary_list(L); }   // the knob scrolls it (rotary.c)
    L->t += dt;
    bool moving = sl_step(&L->sl, dt) || L->sl.dragging;
    { extern void fig__touch_list(fig_list_t *L, bool changing); fig__touch_list(L, moving); }   // a finger's scroll: the knob's light (rotary.c)
    L->idle = moving ? 0 : L->idle + dt;
    fig_spring_to(&L->indA, L->idle < 2 ? 1 : 0);
    fig_spring_step(&L->indA, dt);
    { extern void fig__list_moves(bool on); fig__list_moves(moving); }
    if (L->view_bottom <= 0) fig_nav_scroll_away(fig_list_first_offset(L));   // TimeText scrolls away with the first item (nav.h)
    if (L->footer.on) {                            // the footer follows the end while it moves, eases in after
        float t = footer_target(L);
        if (moving) L->footer.h = t;
        else { L->footer.h += (t - L->footer.h) * (1 - expf(-dt * 18)); if (fabsf(t - L->footer.h) < 0.3f) L->footer.h = t; }
    }
}

float fig_list_first_offset(fig_list_t *L)
{
    if (L->n <= 0) return 0;
    sl_layout(&L->sl);
    for (int k = 0; k < L->sl.nvis; k++)
        if (L->sl.vis[k].index == 0) return L->sl.pad_top - L->sl.vis[k].y;   // (y includes the overscroll)
    return NAN;
}

#if defined(HOST) && !defined(FIG_FRAME_HZ)   // (the simulator: the watch is built with HOST too)
#define END_REPORT
#include <stdlib.h>
/// The semantics tree's list end (tools/host): the list scrolled to its end on a copy, its last row's scale and box, and
/// whether a tap on the row's middle hits it there (not the footer)
static void end_report(fig_list_t *L, const fig_xf_t *f, float a)
{
    if (L->n <= 0 || a < 0.5f || gfx_probing()) return;
    fig_list_t *c = malloc(sizeof *c);
    if (!c) return;
    host_sem_time(true);                           // (the harness's time, not the firmware's: out of the cost model)
    memcpy(c, L, sizeof *c);
    sl_scroll_by(&c->sl, -1e6f);
    sl_layout(&c->sl);
    c->footer.h = footer_target(c);
    for (int k = 0; k < c->sl.nvis; k++) {
        if (c->sl.vis[k].index != c->n - 1) continue;
        geo_t g = geo(c, &c->sl.vis[k]);
        bool hits = fig_list_hit(c, g.x + g.w / 2, g.y + g.h / 2) == c->n - 1;
        char nm[40];
        snprintf(nm, sizeof nm, "%slist of %d rows", c->view_bottom > 0 ? "blind's " : "", c->n);
        host_sem_listend(nm, g.s, FIG_X(f, g.x), FIG_Y(f, g.y), FIG_X(f, g.x + g.w), FIG_Y(f, g.y + g.h), hits, c->r0[c->n - 1] * g.s);
    }
    free(c);
    host_sem_time(false);
}
#endif

// A moving list's rows as pictures (gfx.h gfx_sprite), as the watch's own firmware moves its lists: a row's look doesn't
// change on the way but for its size and its fade. At rest they are drawn as ever.
// ponytail: what a row shows stands still while the list moves (a running time in it, a spinner): a picture that keeps up
// would need the row's hash a frame
typedef struct { fig_list_t *L; int i, m; bool down; int top; } row_t;   // m: px beside it, for a header's title wider than its row; down: pressed; top: a tall one's piece starts there
// A tall row (a page's words, a card) is pictures one under the other: one of it all was a block the watch has no room for, and a row
// taller than the glass had none and was drawn whole in every frame
#define PIECE 128
#define TALL 160
static int pieces(const fig_list_t *L, int i) { const int h = (int)L->h[i]; return h <= TALL ? 1 : (h - (TALL - PIECE)) / PIECE + 1; }
static int piece_h(const fig_list_t *L, int i, int p) { return p < pieces(L, i) - 1 ? PIECE : (int)L->h[i] - p * PIECE; }
static uint32_t piece_id(int i, int p, bool down) { return (uint32_t)i << 1 | down | (uint32_t)p << 8; }
static void row_draw(void *ctx, int x, int y)
{
    const row_t *r = ctx; fig_list_t *L = r->L;
    const fig_xf_t f = { 1, x + r->m, y - r->top };
#ifdef FIG_FRAME_HZ
    extern bool fig__fast_scroll;
    extern void fig__app_icon_fast(int how);
    if (fig__fast_scroll) fig__app_icon_fast(0);   // (once for the whole motion: drawn well)
#endif
    fig__in_list = true;                           // (rows scroll through the bottom band: not the pill check's)
    L->draw(L, r->i, &f, 1, L->w[r->i], L->h[r->i], fminf(L->r0[r->i], L->h[r->i] / 2.0f), r->down);
    fig__in_list = false;
#ifdef FIG_FRAME_HZ
    if (fig__fast_scroll) fig__app_icon_fast(2);
#endif
}
/// Where row i is on the screen now (false: nowhere): the launcher's focus ring.
bool fig__list_row(fig_list_t *L, int i, float box[4])
{
    sl_layout(&L->sl);
    for (int k = 0; k < L->sl.nvis; k++) if (L->sl.vis[k].index == i) { const geo_t g = geo(L, &L->sl.vis[k]); box[0] = g.x; box[1] = g.y; box[2] = g.w; box[3] = g.h; return true; }
    return false;
}
static row_t row_of(fig_list_t *L, int i, bool down) { return (row_t){ L, i, L->r0[i] > 0 || L->w[i] > FIG_ROW_W ? 0 : (int)(FIG_ROW_W - L->w[i]) / 2, down, 0 }; }
/// The pictures a motion needs next, a step at a time: under a resting finger the rows in sight (so the first frames of a
/// scroll have none to draw) and on a still screen, in a motion the row about to come in. Drawn as it came in, each row cost the list a frame.
static bool live(const fig_list_t *L, int i) { return L->live >> i & 1; }
static bool ahead_piece(fig_list_t *L, int i, int p)
{
    if (i < 0 || i >= L->n || p < 0 || p >= pieces(L, i) || live(L, i)) return false;
    row_t r = row_of(L, i, false);
    r.top = p * PIECE;
    return gfx_sprite_ahead(L, piece_id(i, p, false), (int)L->w[i] + 2 * r.m, piece_h(L, i, p), row_draw, &r);
}
/// The n pieces that come in next, the way the list goes: what is out of sight of its last row, then of the rows after that.
static bool ahead_next(fig_list_t *L, int way, int n)
{
    const sl_frame_t *e = &L->sl.vis[way > 0 ? L->sl.nvis - 1 : 0];
    const geo_t g = geo(L, e);
    int i = e->index, p = way > 0 ? (int)floorf((FIG_REF_H - g.y) / g.s / PIECE) + 1 : (int)floorf(-g.y / g.s / PIECE) - 1;
    const int last = pieces(L, i) - 1;
    if (way < 0 && p > last) p = last;
    for (; n > 0; n--, p += way) {
        if (p < 0 || p >= pieces(L, i)) {
            i += way;
            if (i < 0 || i >= L->n) return false;
            p = way > 0 ? 0 : pieces(L, i) - 1;
        }
        if (ahead_piece(L, i, p)) return true;
    }
    return false;
}
static void ahead(fig_list_t *L)
{
    static const fig_list_t *of;
    static float was;
    static int way;                                  // +1: down the list
    const int n = L->sl.nvis;
    if (n <= 0 || !gfx_ahead_ok()) return;
    const float at = L->sl.vis[0].index * 1e4f - L->sl.vis[0].y;
    if (of != L) { of = L; way = 1; } else if (at != was) way = at > was ? 1 : -1;
    was = at;
    if (!gfx_probing()) {
        while (gfx_ahead_ok() && ahead_next(L, way, 2)) {}
        return;
    }
    int left = 6;                                    // (at most: gfx_sprite_ahead stops when the round has had enough)
    for (int k = 0; k < n && left; k++) {
        const geo_t g = geo(L, &L->sl.vis[k]);
        const int i = L->sl.vis[k].index;
        for (int p = 0; p < pieces(L, i) && left; p++)
            if (g.y + p * PIECE * g.s < FIG_REF_H && g.y + (p * PIECE + piece_h(L, i, p)) * g.s > 0) while (left && ahead_piece(L, i, p)) left--;
    }
    for (int k = 0; k < 2 && left; k++) while (left && ahead_next(L, k ? -way : way, k ? 1 : 3)) left--;
    if (left < 6 || !gfx_sprites_keep()) return;
    for (int k = 0; k < 2; k++)                      // every other row, packed: the way it goes first
        for (int i = L->sl.vis[way > 0 ? 0 : n - 1].index - (k ? way : 0); i >= 0 && i < L->n; i += k ? -way : way) {
            if (live(L, i)) continue;
            row_t r = row_of(L, i, false);
            for (int p = 0; p < pieces(L, i); p++) {
                r.top = p * PIECE;
                int did;
                while ((did = gfx_sprite_keep(L, piece_id(i, p, false), (int)L->w[i] + 2 * r.m, piece_h(L, i, p), row_draw, &r)) == 1) {}
                if (did == 2) return;
            }
        }
    gfx_sprites_kept();
}

/// The scroll indicator in a moving frame, where it really is in each: fig_scroll_indicator's three arcs of round ends, from a table of how far
/// along the rim and from its middle line each pixel lies (as three arcs they were 2 ms of a frame). Elsewhere those arcs themselves.
#define IND_X 444                                  // its box at rest: from here to the glass's edge, this high about the middle
#define IND_Y 168
#define IND_H 130
#define IND_W (FIG_REF_W - IND_X)
#define IND_R (FIG_REF_C - 10)
typedef struct { int16_t s; int8_t t; uint8_t in; } ind_px_t;      // 1/16 px along, 1/8 px out; inside an arc: how much of it is covered
static ind_px_t *ind_px;                           // [IND_H][IND_W], PSRAM
static bool ind_table(void)
{
    if (ind_px) return true;
    if (!(ind_px = heap_caps_malloc(IND_H * IND_W * sizeof *ind_px, MALLOC_CAP_SPIRAM))) return false;
    for (int y = 0; y < IND_H; y++) for (int x = 0; x < IND_W; x++) {
        const float dx = IND_X + x + 0.5f - FIG_REF_C, dy = IND_Y + y + 0.5f - FIG_REF_C;
        float t = sqrtf(dx * dx + dy * dy) - IND_R, c = 6.5f - fabsf(t);
        t = t > 15 ? 15 : t < -15 ? -15 : t;
        ind_px[y * IND_W + x] = (ind_px_t){ (int16_t)lroundf(atan2f(dy, dx) * IND_R * 16), (int8_t)lroundf(t * 8), (uint8_t)(255 * clamp01(c)) };
    }
    return true;
}
static void ind_arc(float s0, float s1, fig_color_t c, int alpha)  // from s0 to s1 px along, round ends past them
{
    const uint32_t rgb = (uint32_t)(c.r * 255 + 0.5f) << 16 | (uint32_t)(c.g * 255 + 0.5f) << 8 | (uint32_t)(c.b * 255 + 0.5f);
    const int a = (int)(s0 * 16), b = (int)(s1 * 16);
    int y0 = (int)(FIG_REF_C + s0) - 8 - IND_Y, y1 = (int)(FIG_REF_C + s1) + 9 - IND_Y;      // (along the rim is down, near 3 o'clock)
    if (y0 < 0) y0 = 0;
    if (y1 > IND_H) y1 = IND_H;
    for (int y = y0; y < y1; y++) {
        const ind_px_t *p = ind_px + y * IND_W;
        uint8_t cov[IND_W];
        int x0 = IND_W, x1 = 0;
        for (int x = 0; x < IND_W; x++) {
            const int over = p[x].s < a ? a - p[x].s : p[x].s > b ? p[x].s - b : 0;
            int v = over >= 7 * 16 ? 0 : p[x].in;
            if (v && over) { const float ds = over / 16.0f, t = p[x].t / 8.0f; v = (int)(255 * clamp01(6.5f - sqrtf(ds * ds + t * t))); }
            cov[x] = (uint8_t)v;
            if (v) { if (x < x0) x0 = x; x1 = x + 1; }
        }
        if (x0 < x1) gfx_cov_row(IND_X + x0, IND_Y + y, cov + x0, x1 - x0, rgb, alpha);
    }
}
void fig__ind_draw(const fig_xf_t *f, float a, float pos, float size)
{
    if (a <= 0.004f) return;
    if (GFX_SCALED || !gfx_live_now() || f->k != 1 || f->tx || f->ty || !ind_table()) { fig_scroll_indicator(f, a, pos, size); return; }
    const float v[3] = { a, pos, size };
    gfx_op(IND_X, IND_Y, FIG_REF_W, IND_Y + IND_H); gfx_hash_f(202, v, 3);
    if (gfx_op_skip()) return;
    const fig_theme_t *th = fig_theme();
    const float half = 50, gap = 18, len = 100 * size, s0 = -half + (100 - len) * pos, s1 = s0 + len;
    const int al = (int)(a * 256 + 0.5f);
    if (s0 - gap > -half) ind_arc(-half, s0 - gap, th->track, al);
    if (s1 + gap < half) ind_arc(s1 + gap, half, th->track, al);
    ind_arc(s0, s1, th->timeText, al);
    gfx_touch(IND_X, IND_Y, FIG_REF_W, IND_Y + IND_H);
}

void fig_list_draw(fig_list_t *L, const fig_xf_t *f, float a)
{
    // (its rows' pictures are opaque: on black, or on a blind's colour, which says so; not on an app's drawing. One list at a
    // time has them: not one under a blind)
    const bool blank = gfx_sprites_backed() || (gfx_blank() && !fig_menu_up());
    const bool held = shape_gpu_hold;
    shape_gpu_hold = true;                             // (still or moving, the same hand draws its rows)
    sl_layout(&L->sl);
    if (blank && a >= 1 && gfx_probing()) ahead(L);   // (before the rows: one that remembers where it was drawn ends with its place)
    const bool first = blank && !gfx_probing() && gfx_live_now() && gfx_blank();
    if (first) {                                       // (the late ones first, then the next ones' share, while the frame is black)
        for (int k = 0; k < L->sl.nvis; k++) {
            const int i = L->sl.vis[k].index;
            const geo_t g = geo(L, &L->sl.vis[k]);
            if (live(L, i) || (L->clip_top > 0 && g.y + g.h < L->clip_top) || (L->clip_bottom > 0 && g.y > L->clip_bottom)) continue;
            row_t r = row_of(L, i, L->pressed == i);
            for (int p = 0; p < pieces(L, i); p++) {
                r.top = p * PIECE;
                if (g.y + r.top * g.s >= FIG_REF_H || g.y + (r.top + piece_h(L, i, p)) * g.s <= 0) continue;
                gfx_sprite_ready(L, piece_id(i, p, r.down), (int)L->w[i] + 2 * r.m, piece_h(L, i, p), row_draw, &r);
            }
        }
        if (a >= 1 && !gfx_sprites_apart()) ahead(L);
    }
    // clip_top: the rows are cut (hard, no fade) above it, through f (a sheet's top band)
    // clip_bottom: below it (a layer's own edge)
    int cy0 = 0, cy1 = FIG_REF_H;
    bool clip = L->clip_top > 0 || L->clip_bottom > 0;
    int ct = 0, cb = FIG_REF_H;
    if (clip) {
        gfx_cov_clip_get(&cy0, &cy1);
        if (L->clip_top > 0) ct = (int)ceilf(FIG_Y(f, L->clip_top));
        if (L->clip_bottom > 0) cb = (int)floorf(FIG_Y(f, L->clip_bottom));
        if (ct < cy0) ct = cy0;
        if (cb > cy1) cb = cy1;
        gfx_cov_clip(ct, cb);
    }
#ifdef FIG_FRAME_HZ
    extern bool fig__fast_scroll;
    extern void fig__app_icon_fast(int how);
    if (fig__fast_scroll) fig__app_icon_fast(2);
#endif
    for (int k = 0; k < L->sl.nvis; k++) {
        geo_t g = geo(L, &L->sl.vis[k]);
        if (L->clip_top > 0 && g.y + g.h < L->clip_top) continue;
        if (L->clip_bottom > 0 && g.y > L->clip_bottom) continue;
        if (L->place) {
            float mx = 0, mk = 1, ma = 1;
            L->place(L, L->sl.vis[k].index, &mx, &mk, &ma);
            if (ma <= 0.01f || g.h <= 0 || g.x + mx >= FIG_REF_W || g.x + g.w + mx <= 0) continue;
            g.x += g.w * (1 - mk) / 2 + mx; g.y += g.h * (1 - mk) / 2;
            g.w *= mk; g.h *= mk; g.s *= mk; g.r *= mk; g.a *= ma;
        }
        if (clip) shape_clip(0, ct, FIG_REF_W, cb);    // (each item: one that clips itself, an avatar, resets it)
        // the item's own coordinates: (0, 0) at its top-left, scaled by g.s
        fig_xf_t ci = { f->k * g.s, 0, 0 };
        ci.tx = FIG_X(f, g.x) - C + C * ci.k;
        ci.ty = FIG_Y(f, g.y) - C + C * ci.k;
        int i = L->sl.vis[k].index;
        FIG_SEM({ char nm[24]; snprintf(nm, sizeof nm, "row %d", i);
                  if (a * g.a > 0.5f) host_sem_target(nm, FIG_X(f, g.x), FIG_Y(f, g.y), FIG_X(f, g.x + g.w), FIG_Y(f, g.y + g.h));
                  host_sem_box_push(nm, FIG_X(f, g.x), FIG_Y(f, g.y), FIG_X(f, g.x + g.w), FIG_Y(f, g.y + g.h)); });
        row_t r = row_of(L, i, L->pressed == i);
        const float px = FIG_X(f, g.x - r.m * g.s), pw = (g.w + 2 * r.m * g.s) * f->k;
        const int np = pieces(L, i);
        if (blank && !live(L, i) && np == 1 && gfx_sprite(L, piece_id(i, 0, r.down), (int)L->w[i] + 2 * r.m, (int)L->h[i], row_draw, &r, px, FIG_Y(f, g.y), pw, g.h * f->k, ct, cb, a * g.a)) { FIG_SEM(host_sem_box_pop()); continue; }
        if (blank && !live(L, i) && np > 1 && gfx_live_now()) {      // (its pieces end on whole rows, so they meet)
            int c0 = ct > 0 ? ct : 0, c1 = cb < FIG_REF_H ? cb : FIG_REF_H;
            bool some = false;
            for (int p = 0; p < np; p++) {
                r.top = p * PIECE;
                const int ph = piece_h(L, i, p), y0 = (int)lroundf(FIG_Y(f, g.y + r.top * g.s)), y1 = (int)lroundf(FIG_Y(f, g.y + (r.top + ph) * g.s));
                if (y0 >= c1 || y1 <= c0) continue;
                if (gfx_sprite(L, piece_id(i, p, r.down), (int)L->w[i] + 2 * r.m, ph, row_draw, &r, px, y0, pw, y1 - y0, ct, cb, a * g.a)) { some = true; continue; }
                if (!some && p == 0 && y1 >= c1) break;              // (all that shows of it)
                int was0, was1;                                      // no room for this one: the row, seen here alone
                gfx_cov_clip_get(&was0, &was1);
                const int s0 = y0 > c0 ? y0 : c0, s1 = y1 < c1 ? y1 : c1;
                gfx_cov_clip(s0, s1); shape_clip(0, s0, FIG_REF_W, s1);
                fig__in_list = true;
                L->draw(L, i, &ci, a * g.a, L->w[i], L->h[i], g.s > 0 ? g.r / g.s : 0, r.down);
                fig__in_list = false;
                gfx_cov_clip(was0, was1);
                if (clip) shape_clip(0, ct, FIG_REF_W, cb); else shape_clip_reset();
                some = true;
            }
            if (some) { FIG_SEM(host_sem_box_pop()); continue; }
        }
        fig__in_list = true;                       // (rows scroll through the bottom band: not the pill check's)
        const int64_t st = esp_timer_get_time();
        L->draw(L, i, &ci, a * g.a, L->w[i], L->h[i], g.s > 0 ? g.r / g.s : 0, L->pressed == i);
        if (gfx_live_now()) gfx_live_part(GFX_PART_SHAPES, st);
        fig__in_list = false;
        FIG_SEM(host_sem_box_pop());
    }
#ifdef FIG_FRAME_HZ
    if (fig__fast_scroll) fig__app_icon_fast(0);
#endif
    gfx_sprites_go();                                  // (the board puts them while the next ones are drawn)
    if (blank && a >= 1 && !gfx_probing() && (!first || gfx_sprites_apart())) ahead(L);
    if (clip) { shape_clip_reset(); gfx_cov_clip(cy0, cy1); }
    const int64_t bar0 = esp_timer_get_time();
    float pos, size;
    sl_indicator(&L->sl, &pos, &size);
    float total = L->sl.pad_top + L->sl.pad_bottom;
    for (int i = 0; i < L->n; i++) total += L->h[i] + (i ? L->sl.spacing : 0);
    const float ia = a * clamp01(L->indA.value);
    const bool bar = total > L->sl.H && ia > 0.004f;
    if (gfx_live_now()) gfx_live_part(GFX_PART_BARS, bar0);
#ifdef END_REPORT
    end_report(L, f, a);
#endif
    if (bar) fig__ind_draw(f, ia, pos, size);
    if (L->footer.on) {
        const char *lb = L->footer.label[0] ? L->footer.label : NULL;
        if (L->footer.stacked) fig_edge_button_stacked(f, a, L->footer.h, L->footer.icon, lb, L->footer.tonal, L->pressed == FIG_LIST_FOOTER);
        else fig_edge_button(f, a, L->footer.h, L->footer.icon, lb, L->footer.tonal, L->pressed == FIG_LIST_FOOTER);
    }
    shape_gpu_hold = held;
}

int fig_list_hit(fig_list_t *L, float x, float y)
{
    if (footer_hit(L, x, y)) return FIG_LIST_FOOTER;
    for (int k = 0; k < L->sl.nvis; k++) {
        geo_t g = geo(L, &L->sl.vis[k]);
        if (L->clip_top > 0 && y < L->clip_top) continue;
        if (L->clip_bottom > 0 && y > L->clip_bottom) continue;
        if (x >= g.x && x < g.x + g.w && y >= g.y && y < g.y + g.h) return L->sl.vis[k].index;
    }
    return -1;
}

bool fig_list_drag(fig_list_t *L, int phase, int axis, float dy)
{
    if (axis != 1) return false;
    double t = now();
    if (phase == FIG_DRAG_BEGIN) { extern void fig__touch_begin(void *ctl); fig__touch_begin(L); L->pressed = -1; sl_touch_down(&L->sl, 0, t); return true; }
    sl_touch_move(&L->sl, dy, t);
    if (phase == FIG_DRAG_END) sl_touch_up(&L->sl, t);
    return true;
}

void fig_list_press(fig_list_t *L, float x, float y, bool down)
{
    if (down && L->sl.fling.on) {                  // a finger stops the glide; a fast one's lift is no tap
        extern void fig__nav_tap_off(void);
        float v = fling_velocity(&L->sl.fling);
        L->sl.fling.on = false;
        if (fabsf(v) > FIG_GLIDE_TAP) { L->pressed = -1; fig__nav_tap_off(); return; }
    }
    L->pressed = down ? fig_list_hit(L, x, y) : -1;
}

bool fig_list_at_top(const fig_list_t *L) { return L->sl.at_top && L->sl.over.value <= 0.5f; }
