// The phone's keypad and its favourite contacts. The watch calls by itself, through Bluetooth hands-free (board_call); not
// joined to the phone for calls, it has IDK Companion ring from the phone (core/companion.h). The number
// is grouped as it is read out, takes the largest type that fits, and past that shows its end. The favourites are kept
// on the watch, so they are there before the phone is. Memory: taken when a screen opens, given back when the last goes.
#include "dialer.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../components/figos/core/board.h"
#include "../../components/figos/core/companion.h"
#include "../../components/figos/ui/phone_ui.h"
#include "esp_heap_caps.h"
#include "fig_dialog.h"
#include "fig_err.h"
#include "fig_list.h"
#include "fig_store.h"
#include "figos.h"

#define C FIG_REF_C
#define NUM_MAX 20
#define NKEYS 14
#define KEY_W 108.0f
#define KEY_H 58.0f
#define KEY_DX 112.0f
#define KEY_DY 62.0f
#define KEY_Y 126.0f                     // the first row's middle
#define SIDE_W 44.0f                     // + and ⌫, beside the pad
#define SIDE_H 104.0f
#define SIDE_X 194.0f
#define HOLD_S 0.5                       // ⌫ held: all of it

enum { PLUS = 12, BACK = 13 };

typedef struct {
    fig_list_t L;
    cp_contact_t favs[CP_FAVS_MAX];
    int nfavs;
    uint32_t shown;
    char num[NUM_MAX + 1];
    int len, down;
    double downAt;
    bool cleared;
} ui_t;
static ui_t *D;
static bool dialing;                     // a call asked for, the phone's answer still to come
static cp_contact_t *T;                  // the tile's three (PSRAM)
static int nT;
static uint32_t tV = UINT32_MAX;

// ----- the favourites, kept as "name\tnumber\n" -----

static int favs_load(cp_contact_t *out, int max)
{
    int n = cp_favs(out, max), len = 0;
    if (n > 0) return n;
    char *b = heap_caps_malloc(FIG_STORE_VALUE_MAX + 1, MALLOC_CAP_SPIRAM);
    if (!b) return 0;
    if (fig_store_get(&DIALER_APP, "favs", b, FIG_STORE_VALUE_MAX, &len) != FIG_OK) len = 0;
    b[len] = 0;
    for (char *p = b, *nl; *p && n < max; p = nl + 1) {
        nl = strchr(p, '\n');
        char *tab = strchr(p, '\t');
        if (!nl || !tab || tab > nl) break;
        *nl = *tab = 0;
        snprintf(out[n].name, sizeof out[n].name, "%s", p);
        snprintf(out[n].number, sizeof out[n].number, "%s", tab + 1);
        n++;
    }
    heap_caps_free(b);
    return n;
}
static void favs_save(const cp_contact_t *c, int n)
{
    char *b = heap_caps_malloc(FIG_STORE_VALUE_MAX, MALLOC_CAP_SPIRAM);
    if (!b) return;
    int o = 0;
    for (int i = 0; i < n; i++) o += snprintf(b + o, (size_t)(FIG_STORE_VALUE_MAX - o), "%s\t%s\n", c[i].name, c[i].number);
    fig_store_put(&DIALER_APP, "favs", b, o);
    heap_caps_free(b);
}

static bool ui(void)
{
    if (!D) { D = heap_caps_calloc(1, sizeof *D, MALLOC_CAP_SPIRAM); if (D) D->down = -1; }
    return D != NULL;
}

static void call(const char *number, const char *name)
{
    if (!number[0] || dialing) return;
    if (board_call(number, name) == FIG_OK) {            // the watch's own call: its microphone and speaker, its call screen
        fig_sfx(FIG_SFX_START);
        fig_confirm_show(true, "Calling", &DIALER_APP);
        return;
    }                                                    // (it isn't joined to the phone for calls: the phone rings it)
    if (cp_dial(number) != FIG_OK) { fig_sfx(FIG_SFX_FAILURE); fig_confirm_show(false, cp_err_title(CP_ERR_OFFLINE), &DIALER_APP); return; }
    dialing = true;
    fig_sfx(FIG_SFX_START);
}

// ----- favourites -----

static void f_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    if (i == 0) { fig_list_header(f, a, "Favorites", w / 2, 32); return; }
    fig__phone_row(f, a, w, h, r, pressed, FIG_ICON_SMARTPHONE, D->favs[i - 1].name, D->favs[i - 1].number);
}
static void f_build(void)
{
    D->shown = cp_favs_version();
    D->nfavs = favs_load(D->favs, CP_FAVS_MAX);
    D->L.n = D->nfavs + 1;
    D->L.draw = f_row;
    D->L.h[0] = FIG_LIST_HEADER_H; D->L.w[0] = FIG_LIST_HEADER_W; D->L.r0[0] = 0;
    for (int i = 1; i < D->L.n; i++) { D->L.h[i] = FIG_PHONE_ROW_H; D->L.w[i] = FIG_ROW_W; D->L.r0[i] = FIG_RADIUS_L; }
    fig_list_reset(&D->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void f_enter(void) { if (ui()) { cp_favs_ask(); f_build(); } }
static void f_step(float dt)
{
    if (!D) return;
    if (D->shown != cp_favs_version()) f_build();
    if (D->nfavs) fig_list_step(&D->L, dt);
}
static void f_draw(const fig_xf_t *f, float a)
{
    if (!D) return;
    if (D->nfavs) fig_list_draw(&D->L, f, a);
    else if (!cp_on()) fig__phone_page(f, a, FIG_ICON_SMARTPHONE, cp_err_title(CP_ERR_OFFLINE), "Your favorites come from VeloOS on the phone");
    else fig__phone_page(f, a, FIG_ICON_GROUPS, "No favorites yet", "Add some on the phone");
}
static void f_press(float x, float y, bool d) { if (D && D->nfavs) fig_list_press(&D->L, x, y, d); }
static bool f_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return D && D->nfavs && fig_list_drag(&D->L, p, axis, dy); }
static void f_tap(float x, float y)
{
    int i = D && D->nfavs ? fig_list_hit(&D->L, x, y) : 0;
    if (i > 0) call(D->favs[i - 1].number, D->favs[i - 1].name);
}
static const fig_screen_t FAVS = { .name = "dialer-favs", .app = &DIALER_APP, .enter = f_enter, .step = f_step, .draw = f_draw,
                                   .press = f_press, .tap = f_tap, .drag = f_drag };

// ----- the keypad -----

static char key_char(int i) { return i == PLUS ? '+' : "123456789*0#"[i]; }
static void key_box(int i, float *cx, float *cy, float *w, float *h)
{
    bool side = i >= PLUS;
    *cx = side ? C + (i == PLUS ? -SIDE_X : SIDE_X) : C + (float)(i % 3 - 1) * KEY_DX;
    *cy = side ? KEY_Y + 1.5f * KEY_DY : KEY_Y + (float)(i / 3) * KEY_DY;
    *w = side ? SIDE_W : KEY_W; *h = side ? SIDE_H : KEY_H;
}
/// The key nearest the finger: there is no dead glass between two keys, nor beside the pad.
static int key_at(float x, float y)
{
    int best = -1; float d0 = 24;
    for (int i = 0; i < NKEYS; i++) {
        float cx, cy, w, h;
        key_box(i, &cx, &cy, &w, &h);
        float d = hypotf(fmaxf(0, fabsf(x - cx) - w / 2), fmaxf(0, fabsf(y - cy) - h / 2));
        if (d < d0) { d0 = d; best = i; }
    }
    return best;
}

/// The number in groups: +20 100 123 4567, 0100 123 4567, 100 123 4567, 19 123. A code (*, #) stays as typed.
static void grouped(const char *s, char *out)
{
    size_t n = strlen(s);
    if (strpbrk(s, "*#") || n < 5) { strcpy(out, s); return; }
    int o = 0;
    size_t i = 0, first = !strncmp(s, "+20", 3) ? 3 : s[0] == '+' ? 4 : s[0] == '0' && s[1] != '0' ? 4 : n == 5 ? 2 : 3;
    while (i < n) {
        size_t left = n - i, k = i ? (left <= 4 ? left : 3) : first < n ? first : n;
        if (i) out[o++] = ' ';
        memcpy(out + o, s + i, k); o += (int)k; i += k;
    }
    out[o] = 0;
}

static void enter(void) { if (ui()) D->down = -1; }
static void step(float dt)
{
    (void)dt;
    if (D && D->down == BACK && D->len && !D->cleared && fig_now() - D->downAt > HOLD_S) {
        D->len = 0; D->num[0] = 0; D->cleared = true;
        fig_sfx(FIG_SFX_CLICK);
        fig_vibrate(20, 0.4f);
    }
}

static void draw_number(const fig_xf_t *f, float a)
{
    static const fig_text_style_t *const ROLES[] = { &FIG_TYPE_DISPLAY_SMALL, &FIG_TYPE_TITLE_LARGE, &FIG_TYPE_TITLE_MEDIUM, &FIG_TYPE_TITLE_SMALL };
    const fig_theme_t *th = fig_theme();
    const float y = 66, w = 292;         // (the chord at the top of the digits)
    if (dialing || !D->len) { fig_text_mid(&FIG_TYPE_BODY_LARGE, dialing ? "Calling" : "Phone number", f, C, y, dialing ? th->primary : th->onSurfaceVariant, a); return; }
    char g[NUM_MAX * 2], s[NUM_MAX * 2 + 4];
    grouped(D->num, g);
    const fig_text_style_t *st = fig_text_fit(ROLES, 4, g, w, 60, 0, 0);
    const char *p = g;
    snprintf(s, sizeof s, "%s", g);
    while (*p && fig_text_width(st, s) > w) snprintf(s, sizeof s, "\xE2\x80\xA6%s", *++p == ' ' ? p + 1 : p);      // what was typed last always shows
    fig_text_mid(st, s, f, C, y, th->onSurface, a);
}

static void draw(const fig_xf_t *f, float a)
{
    if (!D) return;
    const fig_theme_t *th = fig_theme();
    draw_number(f, a);
    for (int i = 0; i < NKEYS; i++) {
        float cx, cy, w, h;
        key_box(i, &cx, &cy, &w, &h);
        float r = FIG_RADIUS_FULL(fminf(w, h));
        fig_rrect(f, cx - w / 2, cy - h / 2, w, h, r, i >= PLUS ? th->surfaceContainerLow : th->surfaceContainer, a);
        if (D->down == i) fig_rrect(f, cx - w / 2, cy - h / 2, w, h, r, th->onSurface, a * 2 * FIG_STATE_PRESSED);
        if (i == BACK) fig_icon(f, FIG_ICON_BACKSPACE, cx, cy, FIG_ICON_SIZE_S, th->onSurface, a * (D->len ? 1 : FIG_STATE_DISABLED));
        else { char c[2] = { key_char(i), 0 }; fig_text_mid(&FIG_TYPE_TITLE_LARGE, c, f, cx, cy, i == PLUS ? th->onSurfaceVariant : th->onSurface, a); }
    }
}
static void press(float x, float y, bool d)
{
    if (!D) return;
    D->down = d ? key_at(x, y) : -1;
    if (d) { D->downAt = fig_now(); D->cleared = false; }
}
static void tap(float x, float y)
{
    int i = D ? key_at(x, y) : -1;
    if (i < 0 || D->cleared) return;
    if (i == BACK) { if (D->len) D->num[--D->len] = 0; }
    else if (D->len < NUM_MAX) { D->num[D->len++] = key_char(i); D->num[D->len] = 0; }
    fig_sfx(FIG_SFX_CLICK);
}
static const char *edge(int *icon, bool *tonal) { (void)icon; bool n = D && D->len; *tonal = !n; return dialing ? NULL : n ? "Call" : "Favorites"; }
static void edge_tap(void)
{
    if (D && D->len) call(D->num, NULL);
    else fig_nav_push(&FAVS, FIG_ENTER_PUSH);
}
static const fig_screen_t MAIN = { .name = "dialer", .app = &DIALER_APP, .enter = enter, .step = step, .draw = draw, .press = press,
                                   .tap = tap, .edge_action = edge, .edge_tap = edge_tap };

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }

static void on_frame(float dt)
{
    (void)dt;
    static uint32_t saved;               // the phone's favourites, kept as they change
    uint32_t v = cp_favs_version();
    if (v != saved) {
        saved = v;
        cp_contact_t *c = heap_caps_malloc(sizeof *c * CP_FAVS_MAX, MALLOC_CAP_SPIRAM);
        int n = c ? cp_favs(c, CP_FAVS_MAX) : 0;
        if (n) favs_save(c, n);
        heap_caps_free(c);
    }
    if (dialing) {                       // what the phone made of the call
        cp_err_t e;
        cp_state_t s = cp_dial_state(&e);
        if (s != CP_SENDING && s != CP_WORKING) {
            dialing = false;
            if (s == CP_DONE) fig_confirm_show(true, "On your phone", &DIALER_APP);
            else if (s == CP_FAILED) fig_confirm_show(false, e == CP_ERR_PERMISSION ? "Finish it on the phone" : cp_err_title(e), &DIALER_APP);
        }
    }
    if (!D || fig_nav_on_stack(&MAIN) || fig_nav_on_stack(&FAVS) || fig_nav_moving()) return;
    heap_caps_free(D);
    D = NULL;
}

// ----- the tile: three favourites, a tap away -----

#define TILE_Y 116.0f
#define TILE_DY 76.0f
static int tile_favs(void)
{
    if (!T) T = heap_caps_calloc(3, sizeof *T, MALLOC_CAP_SPIRAM);
    if (T && tV != cp_favs_version()) { tV = cp_favs_version(); nT = favs_load(T, 3); }
    return T ? nT : 0;
}
static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    int n = tile_favs();
    if (!n) {
        fig__phone_line(&FIG_TYPE_TITLE_MEDIUM, "No favorites yet", f, C, 200, 370, th->onSurface, a);
        fig__phone_line(&FIG_TYPE_BODY_MEDIUM, cp_on() ? "Add some on the phone" : "Open VeloOS on the phone", f, C, 242, 390, th->onSurfaceVariant, a);
        return;
    }
    for (int i = 0; i < n; i++) {
        float y = TILE_Y + (float)i * TILE_DY, w = i == 1 ? 400 : 370;
        fig_rrect(f, C - w / 2, y, w, 70, FIG_RADIUS_FULL(70), th->surfaceContainer, a);
        fig__phone_line(&FIG_TYPE_LABEL_MEDIUM, T[i].name, f, C, y + 35, w - 2 * FIG_PAD_SCREEN, th->onSurface, a);
    }
}
static void tile_tap(float x, float y)
{
    (void)x;
    int i = y >= TILE_Y ? (int)((y - TILE_Y) / TILE_DY) : -1;
    if (i >= 0 && i < tile_favs()) { call(T[i].number, T[i].name); return; }
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_open_from(C, C, 120);
    on_open();
}
static const char *tile_button(int *icon) { (void)icon; return "Keypad"; }
static const fig_tile_t TILE = { .title = "Phone", .draw = tile_draw, .tap = tile_tap, .button = tile_button };

// a handset on the app's green
static void draw_icon(const fig_xf_t *f, float a, float cx, float cy, float d)
{
    const fig_theme_t *th = fig_theme_for_seed(DIALER_APP.seed);
    const float r = d / 2, ox = cx + 0.30f * r, oy = cy - 0.30f * r, R = 0.72f * r;
    fig_circle(f, cx, cy, r, th->primary, a);
    fig_gfx_arc(FIG_X(f, ox), FIG_Y(f, oy), R * f->k, 0.17f * r * f->k, 0.52f * FIG_PI, 0.98f * FIG_PI, th->onPrimary, a);
    fig_gfx_arc(FIG_X(f, ox), FIG_Y(f, oy), (R - 0.07f * r) * f->k, 0.30f * r * f->k, 0.50f * FIG_PI, 0.56f * FIG_PI, th->onPrimary, a);
    fig_gfx_arc(FIG_X(f, ox), FIG_Y(f, oy), (R - 0.07f * r) * f->k, 0.30f * r * f->k, 0.94f * FIG_PI, FIG_PI, th->onPrimary, a);
}

const fig_app_t DIALER_APP = { .id = "dialer", .name = "Phone", .icon = FIG_ICON_SMARTPHONE, .draw_icon = draw_icon, .seed = 0x8AD7A7,
                               .on_open = on_open, .on_frame = on_frame, .tile = &TILE };
