#include "health_page.h"

#include "../sys/fig_clock.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

enum { HERO, BUTTON, HOURS, WEEK, FIGURES, TABLE, NOTE, CUSTOM };
#define PLOT_TOP 64.0f
#define PLOT_H 100.0f
#define TABLE_LINE 52
#define TABLE_TOP 64                       // its title's

static fig_color_t color_of(int c)
{
    const fig_theme_t *th = fig_theme();
    return c == FIG_HP_MOVE ? th->ringMove : c == FIG_HP_EXERCISE ? th->ringExercise : c == FIG_HP_STAND ? th->ringStand
         : c == FIG_HP_PRIMARY ? th->primary : th->vivid;
}

void fig__hp_begin(fig__hp_t *p, void (*hero)(const fig_xf_t *f, float a, float h), int hero_h)
{
    p->n = 1; p->hero = hero; p->hero_h = hero_h;
    p->row[0].kind = HERO;
}
static fig__hp_row_t *add(fig__hp_t *p, int kind, const char *title, const char *cap)
{
    fig__hp_row_t *r = &p->row[p->n < FIG_HP_ROWS ? p->n++ : FIG_HP_ROWS - 1];
    memset(r, 0, sizeof *r);
    r->kind = (uint8_t)kind;
    snprintf(r->title, sizeof r->title, "%s", title ? title : "");
    snprintf(r->cap, sizeof r->cap, "%s", cap ? cap : "");
    return r;
}
static int height(const fig__hp_t *p, int i)
{
    const fig__hp_row_t *r = &p->row[i];
    switch (r->kind) {
    case HERO: return p->hero_h;
    case BUTTON: return 96;
    case HOURS: case WEEK: return FIG_HP_WEEK_H;
    case FIGURES: return 112;
    case CUSTOM: return r->base;
    case TABLE: return TABLE_TOP + r->n * TABLE_LINE + (int)FIG_SPACE_M;
    default: {
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, r->note, FIG_ROW_W - 2 * FIG_SPACE_XL, 6, FIG_TEXT_CENTER);
        return (l ? (int)l->box_h : 120) + 2 * (int)FIG_SPACE_M;
    }
    }
}
int fig__hp_button(fig__hp_t *p, int icon, const char *label, bool tonal)
{
    fig__hp_row_t *r = add(p, BUTTON, label, NULL);
    r->base = (int16_t)icon; r->color = tonal;
    return p->n - 1;
}
static void bars(fig__hp_row_t *r, int n, const int16_t *lo, const int16_t *hi, int base, int top, int goal, fig__hp_color_t c)
{
    r->n = (uint8_t)n; r->base = (int16_t)base; r->top = (int16_t)(top > base ? top : base + 1); r->goal = (int16_t)goal; r->color = (uint8_t)c;
    memcpy(r->hi, hi, (size_t)n * sizeof *hi);
    if (lo) memcpy(r->lo, lo, (size_t)n * sizeof *lo);
}
int fig__hp_hours(fig__hp_t *p, const char *title, const char *cap, const int16_t *lo, const int16_t *hi, int base, int top, fig__hp_color_t c)
{
    bars(add(p, HOURS, title, cap), FIG_HEALTH_HOURS, lo, hi, base, top, 0, c);
    return p->n - 1;
}
void fig__hp_week_fill(fig__hp_row_t *r, const char *title, const char *cap, const int16_t *lo, const int16_t *hi, int base, int top, int goal, fig__hp_color_t c)
{
    memset(r, 0, sizeof *r);
    r->kind = WEEK;
    snprintf(r->title, sizeof r->title, "%s", title);
    snprintf(r->cap, sizeof r->cap, "%s", cap ? cap : "");
    bars(r, FIG_HEALTH_PAST, lo, hi, base, top, goal, c);
}
int fig__hp_week(fig__hp_t *p, const char *title, const char *cap, const int16_t *lo, const int16_t *hi, int base, int top, int goal, fig__hp_color_t c)
{
    fig__hp_week_fill(add(p, WEEK, NULL, NULL), title, cap, lo, hi, base, top, goal, c);
    return p->n - 1;
}
static int words(fig__hp_t *p, int kind, const char *title, int n, const char *const a[], const char *const b[])
{
    fig__hp_row_t *r = add(p, kind, title, NULL);
    r->n = (uint8_t)(n > 4 ? 4 : n);
    for (int i = 0; i < r->n; i++) { snprintf(r->a[i], sizeof r->a[i], "%s", a[i]); snprintf(r->b[i], sizeof r->b[i], "%s", b[i]); }
    return p->n - 1;
}
int fig__hp_figures(fig__hp_t *p, int n, const char *const a[], const char *const b[]) { return words(p, FIGURES, NULL, n > 3 ? 3 : n, a, b); }
int fig__hp_table(fig__hp_t *p, const char *title, int n, const char *const a[], const char *const b[]) { return words(p, TABLE, title, n, a, b); }
int fig__hp_custom(fig__hp_t *p, int h, void (*draw)(const fig_xf_t *f, float a, float w, float h, float r))
{
    fig__hp_row_t *r = add(p, CUSTOM, NULL, NULL);
    r->base = (int16_t)h; r->custom = draw;
    return p->n - 1;
}
int fig__hp_note(fig__hp_t *p, const char *text)
{
    add(p, NOTE, NULL, NULL)->note = text;
    return p->n - 1;
}

// ----- drawing -----

static void draw_bars(const fig__hp_row_t *r, const fig_xf_t *f, float a, float w)
{
    const fig_theme_t *th = fig_theme();
    const fig_color_t c = color_of(r->color);
    const bool week = r->kind == WEEK;
    const float left = FIG_SPACE_XL, pitch = (w - 2 * left) / r->n, bar = week ? 20 : pitch * 0.68f;
    const float span = (float)(r->top - r->base);
    if (r->goal > r->base && r->goal <= r->top) {
        float y = PLOT_TOP + PLOT_H * (1 - (r->goal - r->base) / span);
        fig_rrect(f, left, y - FIG_STROKE_HAIRLINE / 2, w - 2 * left, FIG_STROKE_HAIRLINE, 0, th->outline, a);
    }
    for (int i = 0; i < r->n; i++) {
        const float x = left + (i + 0.5f) * pitch - bar / 2, bottom = PLOT_TOP + PLOT_H;
        if (!r->hi[i]) { fig_rrect(f, x + (week ? 5 : 0), bottom - (week ? 10 : bar), week ? 10 : bar, week ? 10 : bar, FIG_RADIUS_FULL(week ? 10 : bar), th->surfaceContainerHigh, a); continue; }
        float hi = (r->hi[i] - r->base) / span, lo = r->lo[i] ? (r->lo[i] - r->base) / span : 0;
        if (hi > 1) hi = 1;
        if (lo < 0) lo = 0;
        float y0 = bottom - PLOT_H * hi, y1 = bottom - PLOT_H * lo;
        if (y1 - y0 < bar) { y0 = y1 - bar; if (y0 < PLOT_TOP) { y0 = PLOT_TOP; y1 = y0 + bar; } }
        fig_rrect(f, x, y0, bar, y1 - y0, FIG_RADIUS_FULL(bar), week && i < r->n - 1 ? fig_color_mix(th->surfaceContainer, c, 0.62f) : c, a);
    }
    const float ty = PLOT_TOP + PLOT_H + 24;
    if (week) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        for (int i = 0; i < r->n; i++) {
            char d[2] = { "SMTWTFS"[(tm.tm_wday + i + 8 - r->n) % 7], 0 };
            fig_text_mid(&FIG_TYPE_BODY_EXTRA_SMALL, d, f, left + (i + 0.5f) * pitch, ty, i == r->n - 1 ? th->onSurface : th->onSurfaceVariant, a);
        }
        return;
    }
    const bool h24 = fig__clock_24h();
    for (int i = h24 ? 0 : 6; i <= 18; i += 6) {        // (12 AM would touch 6 AM)
        char t[8];
        if (h24) snprintf(t, sizeof t, "%d", i);
        else snprintf(t, sizeof t, "%d %s", i % 12 ? i % 12 : 12, i < 12 ? "AM" : "PM");
        fig_text_mid(&FIG_TYPE_BODY_EXTRA_SMALL, t, f, left + (i + 0.5f) * pitch, ty, th->onSurfaceVariant, a);
    }
}
void fig__hp_row_draw(const fig__hp_row_t *r, const fig_xf_t *f, float a, float w, float h, float rad, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    if (r->kind == BUTTON) {
        fig_button_t b = { .icon = r->base, .label = r->title, .kind = r->color ? FIG_BTN_TONAL : FIG_BTN_FILLED };
        fig_button_draw(f, a, &b, 0, 0, w, h, rad, 1, pressed);
        return;
    }
    if (r->kind == NOTE) {
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, r->note, w - 2 * FIG_SPACE_XL, 6, FIG_TEXT_CENTER),
                  f, FIG_SPACE_XL, FIG_SPACE_M, th->onSurfaceVariant, a);
        return;
    }
    if (r->kind == CUSTOM) { r->custom(f, a, w, h, rad); return; }
    if (r->kind == FIGURES) {                                // tiles of their own, a gap between
        const float gap = FIG_SPACE_S, tw = (w - gap * (r->n - 1)) / r->n;
        for (int i = 0; i < r->n; i++) {
            const float x = i * (tw + gap);
            fig_rrect(f, x, 0, tw, h, rad, th->surfaceContainer, a);
            fig_text_mid(&FIG_TYPE_TITLE_LARGE, r->a[i], f, x + tw / 2, h * 0.38f, th->onSurface, a);
            fig_text_mid(&FIG_TYPE_BODY_SMALL, r->b[i], f, x + tw / 2, h * 0.72f, th->onSurfaceVariant, a);
        }
        return;
    }
    fig_rrect(f, 0, 0, w, h, rad, th->surfaceContainer, a);
    if (r->kind == TABLE) {
        fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, r->title, f, w / 2, 36, th->onSurface, a);
        for (int i = 0; i < r->n; i++) {
            const float y = TABLE_TOP + (i + 0.5f) * TABLE_LINE, wv = fig_text_width(&FIG_TYPE_LABEL_MEDIUM, r->b[i]), wl = fig_text_width(&FIG_TYPE_BODY_MEDIUM, r->a[i]);
            fig_text_mid(&FIG_TYPE_BODY_MEDIUM, r->a[i], f, FIG_SPACE_XL + wl / 2, y, th->onSurfaceVariant, a);
            fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, r->b[i], f, w - FIG_SPACE_XL - wv / 2, y, th->onSurface, a);
        }
        return;
    }
    const float wt = fig_text_width(&FIG_TYPE_LABEL_MEDIUM, r->title), wc = fig_text_width(&FIG_TYPE_BODY_SMALL, r->cap);
    fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, r->title, f, FIG_SPACE_XL + wt / 2, 34, th->onSurface, a);
    fig_text_mid(&FIG_TYPE_BODY_SMALL, r->cap, f, w - FIG_SPACE_XL - wc / 2, 35, th->onSurfaceVariant, a);
    draw_bars(r, f, a, w);
}
static void item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    fig__hp_t *p = L->ctx;
    if (i == 0) { p->hf = *f; p->ha = a; p->hseen = true; p->hero(f, a, h); return; }
    fig__hp_row_draw(&p->row[i], f, a, w, h, r, pressed && p->row[i].kind == BUTTON);
}
void fig__hp_end(fig__hp_t *p, float pad_top, bool top)
{
    bool same = p->L.n == p->n;
    for (int i = 0; i < p->n; i++) {
        const int h = height(p, i), k = p->row[i].kind;
        same = same && p->L.h[i] == h;
        p->L.h[i] = (int16_t)h;
        p->L.w[i] = k == HERO ? FIG_REF_W : FIG_ROW_W;
        p->L.r0[i] = k == HERO || k == NOTE ? 0 : k == HOURS || k == WEEK || k == TABLE || k == CUSTOM ? FIG_RADIUS_M : FIG_RADIUS_L;
    }
    p->L.n = p->n; p->L.draw = item; p->L.ctx = p; p->L.gap = FIG_SPACE_M;
    if (top || !same) fig_list_reset(&p->L, pad_top, FIG_LIST_PAD_BOTTOM, false);
}
void fig__hp_draw(fig__hp_t *p, const fig_xf_t *f, float a) { p->hseen = false; fig_list_draw(&p->L, f, a); }
int fig__hp_hit(fig__hp_t *p, float x, float y) { return fig_list_hit(&p->L, x, y); }

void fig__hp_off(const fig_xf_t *f, float a, int icon)
{
    const fig_theme_t *th = fig_theme();
    fig_icon(f, icon, FIG_REF_C, 160, FIG_ICON_SIZE_XL, th->outline, a);
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, "Health data is off", f, FIG_REF_C, 232, th->onSurface, a);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "Allow it in Settings \u203A Apps", f, FIG_REF_C, 270, th->onSurfaceVariant, a);
}
