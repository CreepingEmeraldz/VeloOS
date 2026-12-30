// What the watch's storage holds, as Wear OS's Storage shows it: how much is used and left, what takes it, and every app with
// its size, biggest first; an app's page clears its data or removes it. Memory: taken when the screen opens, given back
// when it goes. (Settings › System › Memory & storage is the technical view: heap, caches, partitions.)
#include "storage.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../components/figos/core/board.h"
#include "../../components/figos/core/store.h"
#include "../../components/figos/sys/fig_store_int.h"
#include "../../components/figos/sys/fig_wasm.h"
#include "esp_heap_caps.h"
#include "figos.h"

#define C FIG_REF_C
#define APPS_MAX 48
#define KINDS 4                          // the system, the apps, their data, what is left

typedef struct { const fig_app_t *app; uint32_t app_b, data_b; bool installed; } entry_t;
typedef struct {
    fig_list_t L, D;
    entry_t e[APPS_MAX];
    int n;
    fig_wasm_info_t w[FIG_WASM_MAX];
    uint32_t kb[KINDS], total;           // the watch's storage; total 0: it doesn't say
    uint32_t room;                       // bytes left for apps and their data
    uint32_t legacy_kb;
    char id[24];                         // the app whose page it is
    bool pages;                          // … and its page is open
} ui_t;
static ui_t *U;

static const fig_screen_t MAIN, PAGE;

static void size_text(char *b, size_t n, uint32_t bytes)
{
    if (bytes < 1024 * 1000) snprintf(b, n, "%lu KB", (unsigned long)((bytes + 1023) / 1024));
    else if (bytes < 1024u * 1024 * 100) snprintf(b, n, "%.1f MB", (double)((float)bytes / (1024 * 1024)));
    else snprintf(b, n, "%lu MB", (unsigned long)(bytes / (1024 * 1024)));
}
static void kb_text(char *b, size_t n, uint32_t kb)
{
    if (kb < 4 * 1024 * 1024) size_text(b, n, kb * 1024);
    else snprintf(b, n, "%lu MB", (unsigned long)(kb / 1024));
}

static const entry_t *entry(const char *id)
{
    for (int i = 0; i < U->n; i++) if (!strcmp(U->e[i].app->id, id)) return &U->e[i];
    return NULL;
}
static void measure(void)
{
    uint32_t apps = 0, data = 0;
    int nw = fig__wasm_list(U->w, FIG_WASM_MAX);
    U->n = 0;
    for (int i = 0; i < fig_app_count() && U->n < APPS_MAX; i++) {
        const fig_app_t *a = fig_app_at(i);
        entry_t e = { .app = a, .data_b = (uint32_t)(fig_store_used(a) > 0 ? fig_store_used(a) : 0) };
        for (int k = 0; k < nw; k++) if (!strcmp(U->w[k].id, a->id)) { e.app_b = U->w[k].size; e.installed = true; }
        apps += e.app_b; data += e.data_b;
        if (!e.installed && !e.data_b) continue;         // (part of the system, and it keeps nothing)
        int at = U->n++;
        for (; at > 0 && U->e[at - 1].app_b + U->e[at - 1].data_b < e.app_b + e.data_b; at--) U->e[at] = U->e[at - 1];
        U->e[at] = e;
    }
    struct fstore *s = fig__store();
    U->room = s ? fstore_room(s) : 0;
    board_nand_info_t d;
    memset(&d, 0, sizeof d);
    bool ok = board_nand_scan(&d) && d.total_kb;
    U->total = ok ? d.total_kb : 0;
    U->legacy_kb = d.legacy_kb;
    U->kb[1] = (apps + 1023) / 1024; U->kb[2] = (data + 1023) / 1024; U->kb[3] = ok ? d.free_kb : 0;
    U->kb[0] = ok && d.total_kb > d.free_kb + U->kb[1] + U->kb[2] ? d.total_kb - d.free_kb - U->kb[1] - U->kb[2] : 0;
}

// ----- the list -----

enum { I_HERO, I_KINDS, I_ROOM, I_APPS, I_FIRST };

static fig_color_t tone(int k)
{
    const fig_theme_t *th = fig_theme();
    return k == 0 ? th->secondaryDim : k == 1 ? th->primary : k == 2 ? th->info : th->surfaceContainerHigh;
}
static void draw_hero(const fig_xf_t *f, float a, float w)
{
    const fig_theme_t *th = fig_theme();
    char u[16], t[16], b[48];
    if (!U->total) {
        size_text(u, sizeof u, U->room);
        fig_text_mid(&FIG_TYPE_NUMERAL_SMALL, u, f, w / 2, 40, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "left for apps", f, w / 2, 92, th->onSurfaceVariant, a);
        return;
    }
    uint32_t used = U->total - U->kb[3];
    kb_text(u, sizeof u, U->kb[3]);
    kb_text(t, sizeof t, U->total);
    fig_text_mid(&FIG_TYPE_NUMERAL_SMALL, u, f, w / 2, 40, th->onSurface, a);
    snprintf(b, sizeof b, "left of %s", t);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, b, f, w / 2, 90, th->onSurfaceVariant, a);
    // the bar: each kind at its share, the small ones as a sliver one can see
    const float x0 = 26, bw = w - 52, y = 122, h = 20, least = 10;
    fig_rrect(f, x0, y, bw, h, FIG_RADIUS_FULL(h), tone(3), a);
    float x = x0 + bw * (float)used / U->total, part[3];
    x = fminf(x, x0 + bw);
    for (int k = 2; k > 0; k--) part[k] = U->kb[k] ? fmaxf(least, bw * (float)U->kb[k] / U->total) : 0;
    if (x < x0 + part[1] + part[2] + h) x = x0 + part[1] + part[2] + h;
    if (part[2] > 0) { fig_rrect(f, x0, y, x - x0, h, FIG_RADIUS_FULL(h), tone(2), a); x -= part[2]; }
    if (part[1] > 0) { fig_rrect(f, x0, y, x - x0, h, FIG_RADIUS_FULL(h), tone(1), a); x -= part[1]; }
    fig_rrect(f, x0, y, x - x0, h, FIG_RADIUS_FULL(h), tone(0), a);
}
static void draw_kinds(const fig_xf_t *f, float a, float w, float h)
{
    static const char *const NAME[KINDS] = { "System", "Apps", "App data", "Free" };
    const fig_theme_t *th = fig_theme();
    for (int k = 0; k < KINDS; k++) {
        float y = h * (k + 0.5f) / KINDS;
        char b[16];
        kb_text(b, sizeof b, U->kb[k]);
        fig_circle(f, 40, y, 9, k == 3 ? th->outline : tone(k), a);
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, NAME[k], 200, 1, FIG_TEXT_LEFT);
        if (l) fig_layer(l, f, 66, y - l->box_h / 2, th->onSurface, a);
        l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, b, 160, 1, FIG_TEXT_RIGHT);
        if (l) fig_layer(l, f, w - 34 - l->box_w, y - l->box_h / 2, th->onSurfaceVariant, a);
    }
}
static void draw_app(const fig_xf_t *f, float a, float w, float h, const entry_t *e)
{
    const fig_theme_t *th = fig_theme();
    char b[32], s[16];
    size_text(s, sizeof s, e->app_b + e->data_b);
    snprintf(b, sizeof b, e->installed ? "%s" : "%s of data", s);
    fig_app_icon(f, a, e->app, 52, h / 2, 56);
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, e->app->name, w - 120, 1, FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, 96, h / 2 - 18 - l->box_h / 2, th->onSurface, a);
    l = fig_text_layer(&FIG_TYPE_LABEL_SMALL, b, w - 120, 1, FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, 96, h / 2 + 18 - l->box_h / 2, th->onSurfaceVariant, a);
}
static void row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    const fig_theme_t *th = fig_theme();
    if (i == I_HERO) { draw_hero(f, a, w); return; }
    if (i == I_APPS) { fig_list_subheader(f, a, U->n ? "By app" : "No app keeps anything yet", 28, h / 2); return; }
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    if (i == I_KINDS) { draw_kinds(f, a, w, h); return; }
    if (i == I_ROOM) {
        char b[16];
        size_text(b, sizeof b, U->room);
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, "App space", 240, 1, FIG_TEXT_LEFT);
        if (l) fig_layer(l, f, 30, h / 2 - l->box_h / 2, th->onSurface, a);
        l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, b, 140, 1, FIG_TEXT_RIGHT);
        if (l) fig_layer(l, f, w - 34 - l->box_w, h / 2 - l->box_h / 2, th->primary, a);
        return;
    }
    if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
    if (i - I_FIRST < U->n) draw_app(f, a, w, h, &U->e[i - I_FIRST]);
}
static void build(void)
{
    measure();
    fig_list_t *L = &U->L;
    L->n = I_FIRST + U->n;
    L->draw = row;
    for (int i = 0; i < L->n; i++) {
        L->w[i] = FIG_ROW_W;
        L->h[i] = i == I_HERO ? (U->total ? 160 : 124) : i == I_KINDS ? (U->total ? 210 : 0) : i == I_ROOM ? 84 : i == I_APPS ? 64 : FIG_LIST_HEADER_H;
        L->r0[i] = i == I_HERO || i == I_APPS ? 0 : i == I_KINDS ? FIG_RADIUS_L : FIG_RADIUS_M;
    }
    fig_list_footer(L, -1, "Free up", true);
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void enter(void) { if (!U) U = heap_caps_calloc(1, sizeof *U, MALLOC_CAP_SPIRAM); if (U) build(); }
static void step(float dt)
{
    if (!U) return;
    if (U->pages && !fig_nav_on_stack(&PAGE)) { U->pages = false; build(); }      // (what its page changed)
    fig_list_step(&U->L, dt);
}
static void draw(const fig_xf_t *f, float a) { if (U) fig_list_draw(&U->L, f, a); }
static void press(float x, float y, bool d) { if (U) fig_list_press(&U->L, x, y, d); }
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && fig_list_drag(&U->L, p, axis, dy); }

/// What can go without anyone missing it: deleted records' space, and old files the watch no longer uses.
static void free_up(void *ctx)
{
    (void)ctx;
    if (!U) return;
    uint32_t was = U->room, files = 0;
    struct fstore *s = fig__store();
    if (s) fstore_gc_idle(s, 64);
    if (U->legacy_kb && board_nand_clean_legacy(&files) < 0) files = 0;
    build();
    uint32_t got = files + (U->room > was ? (U->room - was) / 1024 : 0);
    char b[40], t[16];
    kb_text(t, sizeof t, got);
    snprintf(b, sizeof b, "Freed %s", t);
    fig_confirm_show(true, got ? b : "Nothing to clear", &STORAGE_APP);
}
static void tap(float x, float y)
{
    int i = U ? fig_list_hit(&U->L, x, y) : -1;
    if (i == FIG_LIST_FOOTER) {
        fig_alert_open(&(fig_alert_t){ .app = &STORAGE_APP, .icon = FIG_ICON_REFRESH, .title = "Free up space?",
                                       .text = "Clears leftovers. Your apps and their data stay.", .on_confirm = free_up });
        return;
    }
    if (i < I_FIRST || i - I_FIRST >= U->n) return;
    fig_sfx(FIG_SFX_CLICK);
    snprintf(U->id, sizeof U->id, "%s", U->e[i - I_FIRST].app->id);
    U->pages = true;
    fig_nav_push(&PAGE, FIG_ENTER_PUSH);
}
static const fig_screen_t MAIN = { .name = "storage-app", .app = &STORAGE_APP, .time = true, .enter = enter, .step = step, .draw = draw, .press = press, .tap = tap, .drag = drag };

// ----- an app's page -----

enum { P_HERO, P_SIZES, P_CLEAR, P_REMOVE };

static void p_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    const fig_theme_t *th = fig_theme();
    const entry_t *e = entry(U->id);
    if (!e) return;
    if (i == P_HERO) {
        fig_app_icon(f, a, e->app, w / 2, 40, 76);
        fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, e->app->name, f, w / 2, 106, th->onSurface, a);
        return;
    }
    if (i == P_SIZES) {
        static const char *const NAME[2] = { "App", "Data" };
        fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
        for (int k = 0; k < 2; k++) {
            char b[24];
            if (k == 0 && !e->installed) snprintf(b, sizeof b, "Built in");
            else size_text(b, sizeof b, k ? e->data_b : e->app_b);
            fig_text_mid(&FIG_TYPE_BODY_SMALL, NAME[k], f, w * (k ? 0.72f : 0.28f), h / 2 - 18, th->onSurfaceVariant, a);
            fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, b, f, w * (k ? 0.72f : 0.28f), h / 2 + 16, th->onSurface, a);
        }
        return;
    }
    fig_button_t b = { .icon = i == P_CLEAR ? FIG_ICON_BACKSPACE : FIG_ICON_CLOSE, .label = i == P_CLEAR ? "Clear data" : "Uninstall" };
    fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
}
static void p_build(void)
{
    const entry_t *e = entry(U->id);
    fig_list_t *L = &U->D;
    L->draw = p_row;
    L->n = e && e->installed ? 4 : e ? 3 : 1;
    fig_button_t b = { .icon = FIG_ICON_CLOSE, .label = "Uninstall" };
    for (int i = 0; i < L->n; i++) {
        L->w[i] = FIG_ROW_W;
        L->h[i] = i == P_HERO ? 136 : i == P_SIZES ? 104 : (int16_t)fig_button_height(&b, FIG_ROW_W);
        L->r0[i] = i == P_HERO ? 0 : FIG_RADIUS_L;
    }
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void p_enter(void) { if (U) p_build(); }
static void p_step(float dt) { if (U) fig_list_step(&U->D, dt); }
static void p_draw(const fig_xf_t *f, float a) { if (U) fig_list_draw(&U->D, f, a); }
static void p_press(float x, float y, bool d) { if (U) fig_list_press(&U->D, x, y, d); }
static bool p_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && fig_list_drag(&U->D, p, axis, dy); }

static void clear_yes(void *ctx)
{
    (void)ctx;
    const entry_t *e = U ? entry(U->id) : NULL;
    bool ok = e && fig_store_clear(e->app) == FIG_OK;
    if (U) { measure(); if (entry(U->id)) p_build(); else fig_nav_back(); }
    fig_confirm_show(ok, ok ? "Data cleared" : "It couldn't be cleared", &STORAGE_APP);
}
static void remove_yes(void *ctx)
{
    (void)ctx;
    if (!U) return;
    const char *why = fig__wasm_uninstall(U->id);
    if (!why) { fig_nav_back(); measure(); U->pages = false; build(); }
    fig_confirm_show(!why, why ? "It couldn't be removed" : "Removed", &STORAGE_APP);
}
static void p_tap(float x, float y)
{
    int i = U ? fig_list_hit(&U->D, x, y) : -1;
    const entry_t *e = i >= P_CLEAR ? entry(U->id) : NULL;
    if (!e) return;
    fig_sfx(FIG_SFX_CLICK);
    char t[64];
    snprintf(t, sizeof t, i == P_CLEAR ? "Clear %s's data?" : "Remove %s?", e->app->name);
    fig_alert_open(&(fig_alert_t){ .app = &STORAGE_APP, .icon = i == P_CLEAR ? FIG_ICON_BACKSPACE : FIG_ICON_CLOSE, .title = t,
        .text = i == P_CLEAR ? "What it saved is deleted for good." : "The app and what it saved go. The Store can bring the app back.",
        .on_confirm = i == P_CLEAR ? clear_yes : remove_yes });
}
static const fig_screen_t PAGE = { .name = "storage-page", .app = &STORAGE_APP, .enter = p_enter, .step = p_step, .draw = p_draw, .press = p_press, .tap = p_tap, .drag = p_drag };

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static void on_frame(float dt)
{
    (void)dt;
    if (!U || fig_nav_on_stack(&MAIN) || fig_nav_moving()) return;
    heap_caps_free(U);
    U = NULL;
}

// a ring part full
static void draw_icon(const fig_xf_t *f, float a, float cx, float cy, float d)
{
    const fig_theme_t *th = fig_theme_for_seed(STORAGE_APP.seed);
    const float r = d / 2;
    fig_circle(f, cx, cy, r, th->primary, a);
    fig_gfx_arc(FIG_X(f, cx), FIG_Y(f, cy), 0.46f * r * f->k, 0.22f * r * f->k, 0, 2 * FIG_PI, fig_color_mix(th->primary, th->onPrimary, 0.3f), a);
    fig_gfx_arc(FIG_X(f, cx), FIG_Y(f, cy), 0.46f * r * f->k, 0.22f * r * f->k, -FIG_PI / 2, 0.62f * FIG_PI, th->onPrimary, a);
}

const fig_app_t STORAGE_APP = { .id = "storage", .name = "Storage", .icon = FIG_ICON_TIMELAPSE, .draw_icon = draw_icon, .seed = 0xF3AE07,
                                .on_open = on_open, .on_frame = on_frame };
