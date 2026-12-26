// Wear OS-style Recent Apps switcher: MRU ring of opened built-in & WASM apps, live RAM summary,
// jump back into an app, close/unload individual idle WASM runtimes, and a confirmed "Close all & free RAM" pill.
// Static RAM rule: one file-scope pointer only (all state lives in PSRAM/heap allocated lazily).
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "esp_heap_caps.h"
#include "fig_dialog.h"
#include "fig_list.h"
#include "fig_os.h"
#include "fig_wasm.h"
#include "figos.h"
#include "text.h"
#include "widgets.h"

#define REC_MAX 8
#define MAXROWS 16

enum { K_BUTTON, K_SUB, K_NOTE };
enum { A_NONE, A_FREE_ALL, A_OPEN_APP };

typedef struct {
    const fig_app_t *ring[REC_MAX];
    int ring_n;
    fig_list_t L;
    fig_button_t b[MAXROWS];
    int kind[MAXROWS], act[MAXROWS];
    char text[MAXROWS][64];
    char sub[MAXROWS][64];
    const fig_app_t *row_app[MAXROWS];
    int n;
} recents_t;

static recents_t *R;

static bool ensure_alloc(void)
{
    if (!R) R = heap_caps_calloc(1, sizeof *R, MALLOC_CAP_SPIRAM);
    return R != NULL;
}

void fig__recent_note(const fig_app_t *app)
{
    if (!app || !app->id || !app->on_open || !ensure_alloc()) return;
    int pos = -1;
    for (int i = 0; i < R->ring_n; i++) {
        if (R->ring[i] == app || (R->ring[i] && R->ring[i]->id && !strcmp(R->ring[i]->id, app->id))) {
            pos = i;
            break;
        }
    }
    if (pos == 0) return;
    if (pos > 0) {
        memmove(&R->ring[1], &R->ring[0], (size_t)pos * sizeof(R->ring[0]));
    } else {
        int move = R->ring_n < REC_MAX ? R->ring_n : REC_MAX - 1;
        if (move > 0) memmove(&R->ring[1], &R->ring[0], (size_t)move * sizeof(R->ring[0]));
        if (R->ring_n < REC_MAX) R->ring_n++;
    }
    R->ring[0] = app;
}

static void recent_avatar(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx)
{
    const fig_app_t *app = ctx;
    if (!app) return;
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    const fig_theme_t *th = fig_theme();
    if (app->icon_image || app->draw_icon) fig_app_icon(f, a, app, cx, cy, size);
    else {
        fig_circle(f, cx, cy, size / 2, th->onPrimaryContainer, a);
        fig_icon(f, app->icon, cx, cy, size * 0.55f, th->primaryContainer, a);
    }
    fig__set_theme(NULL);
}

static void row_draw(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    recents_t *st = L->ctx;
    if (i == 0) { fig_list_header(f, a, "Recent apps", w / 2, 32); return; }
    if (st->kind[i] == K_SUB) { fig_list_subheader(f, a, st->text[i], 28, 32); return; }
    if (st->kind[i] == K_NOTE) {
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_SMALL, st->text[i], w - 48, 4, FIG_TEXT_CENTER),
                  f, 24, 10, fig_theme()->onSurfaceVariant, a);
        return;
    }
    fig_button_draw(f, a, &st->b[i], 0, 0, w, h, r, 1, pressed);
}

static int add_row(int kind, const char *label, const char *sub, int icon, int act, const fig_app_t *app)
{
    if (!R || R->n >= MAXROWS) return -1;
    int i = R->n++;
    R->kind[i] = kind;
    R->act[i] = act;
    R->row_app[i] = app;
    snprintf(R->text[i], sizeof R->text[i], "%s", label ? label : "");
    snprintf(R->sub[i], sizeof R->sub[i], "%s", sub ? sub : "");
    if (kind == K_BUTTON) {
        R->b[i] = (fig_button_t){
            .icon = app ? -1 : icon,
            .draw_avatar = app ? recent_avatar : NULL,
            .ctx = (void *)app,
            .label = R->text[i],
            .sub = R->sub[i][0] ? R->sub[i] : NULL,
            .trailing = FIG_TRAIL_NONE,
        };
    }
    return i;
}

static int16_t note_h(const char *text)
{
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_BODY_SMALL, text, 340 - 48, 4, FIG_TEXT_CENTER);
    int h = l ? (int)ceilf(l->box_h) + 20 : 88;
    return (int16_t)(h > 88 ? h : 88);
}

static void layout(void)
{
    R->L.n = R->n;
    R->L.draw = row_draw;
    R->L.ctx = R;
    R->L.h[0] = FIG_LIST_HEADER_H;
    R->L.w[0] = FIG_LIST_HEADER_W;
    R->L.r0[0] = 0;
    for (int i = 1; i < R->n; i++) {
        R->L.w[i] = R->kind[i] == K_NOTE ? 340 : FIG_ROW_W;
        R->L.r0[i] = R->kind[i] == K_BUTTON ? FIG_RADIUS_L : 0;
        R->L.h[i] = R->kind[i] == K_SUB ? 80
                  : R->kind[i] == K_NOTE ? note_h(R->text[i])
                  : (int16_t)fig_button_height(&R->b[i], FIG_ROW_W);
    }
    fig_list_reset(&R->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}

static void rebuild(void)
{
    if (!R) return;
    R->n = 1;

    board_mem_stats_t ms = { 0 };
    board_mem_stats(&ms);
    int wloaded = fig__wasm_loaded_count();
    char lbl[64], sub[64];
    if (ms.total_kb > 0) snprintf(lbl, sizeof lbl, "RAM: %lu / %lu KB free", (unsigned long)ms.free_kb, (unsigned long)ms.total_kb);
    else snprintf(lbl, sizeof lbl, "RAM: %lu KB free", (unsigned long)ms.free_kb);
    snprintf(sub, sizeof sub, "Used %lu KB \xC2\xB7 %d WASM loaded", (unsigned long)ms.used_kb, wloaded);
    add_row(K_BUTTON, lbl, sub, FIG_ICON_INFO, A_NONE, NULL);

    add_row(K_BUTTON, "Close all & free RAM", "Unloads idle WASM & flushes cache", FIG_ICON_REFRESH, A_FREE_ALL, NULL);

    add_row(K_SUB, "Recent", NULL, 0, A_NONE, NULL);
    int shown = 0;
    for (int i = 0; i < R->ring_n; i++) {
        const fig_app_t *a = R->ring[i];
        if (!a || !a->id || !fig__app_any(a->id)) continue;   // skip uninstalled apps safely
        const char *asub = fig__wasm_is(a) ? "WASM app \xC2\xB7 Tap to open" : "Tap to open";
        add_row(K_BUTTON, a->name ? a->name : a->id, asub, -1, A_OPEN_APP, a);
        shown++;
    }
    if (shown == 0) add_row(K_NOTE, "No recent apps", NULL, 0, A_NONE, NULL);
}

static void do_free_all(void *ctx)
{
    (void)ctx;
    if (!R) return;
    fig__wasm_unload_all_idle();
    text_flush();
    R->ring_n = 0;
    rebuild();
    layout();
}

static void recents_enter(void)
{
    if (!ensure_alloc()) return;
    rebuild();
    layout();
}

static void recents_step(float dt) { if (R) fig_list_step(&R->L, dt); }
static void recents_draw(const fig_xf_t *f, float a) { if (R) fig_list_draw(&R->L, f, a); }
static void recents_press(float x, float y, bool d) { if (R) fig_list_press(&R->L, x, y, d); }

static void recents_tap(float x, float y)
{
    if (!R) return;
    int i = fig_list_hit(&R->L, x, y);
    if (i < 1 || i >= R->n) return;
    int act = R->act[i];
    if (act == A_NONE) return;
    fig_sfx(FIG_SFX_CLICK);
    if (act == A_FREE_ALL) {
        fig_alert_open(&(fig_alert_t){
            .icon = FIG_ICON_REFRESH,
            .title = "Free RAM & clear recents?",
            .text = "Unloads idle WASM runtimes, flushes text cache, and clears this list.",
            .on_confirm = do_free_all,
        });
    } else if (act == A_OPEN_APP) {
        const fig_app_t *a = R->row_app[i];
        if (!a || !a->id || !fig__app_any(a->id)) return;
        fig_nav_jump(NULL);
        if (a->on_open) a->on_open();
    }
}

static bool recents_drag(int p, int axis, float dx, float dy, float v)
{
    (void)dx; (void)v;
    return R && fig_list_drag(&R->L, p, axis, dy);
}

const fig_screen_t FIG_SCREEN_RECENTS = {
    .name = "recents",
    .time = true,
    .enter = recents_enter,
    .step = recents_step,
    .draw = recents_draw,
    .press = recents_press,
    .tap = recents_tap,
    .drag = recents_drag,
};

void fig__recent_open(void)
{
    if (fig_nav_top() == &FIG_SCREEN_RECENTS) return;
    fig_nav_jump(NULL);
    fig_nav_push(&FIG_SCREEN_RECENTS, FIG_ENTER_PUSH);
}
