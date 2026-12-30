// Gemini on the watch: a question said or picked here, answered through IDK Companion (core/companion.h, CP_ASK); the
// asking and the answer are the system's own screen (sys/voice_ui.c, quick settings opens it too). The last answers, asked
// from either place, are kept on the watch and can be read again with the phone away.
// Memory: the list is taken when the app opens and given back when it goes.
#include "gemini.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../../components/figos/core/companion.h"
#include "../../components/figos/sys/fig_clock.h"
#include "../../components/figos/sys/voice_ui.h"
#include "../../components/figos/ui/phone_ui.h"
#include "esp_heap_caps.h"

#define C FIG_REF_C
#define KEPT 6
#define HEARD 256
#define ONE (4 + HEARD + CP_ANSWER_MAX)  // when (u32 UTC), the question, the answer

static const char *const SAY[] = { "Plan my day", "Quick stretch", "Tell a joke", "A fun fact" };
static const char *const ASKS[] = { "Help me plan the rest of my day in three short lines", "Give me a five minute stretch I can do at my desk",
                                    "Tell me a short joke", "Tell me one surprising fact" };
#define NSAY (int)(sizeof SAY / sizeof SAY[0])
#define ROWS (5 + NSAY + KEPT)

enum { K_HEAD, K_ASK, K_TYPE, K_IDEAS, K_SAY, K_KEPT, K_OLD };
typedef struct {
    fig_list_t L;
    uint8_t what[ROWS], arg[ROWS];
    char q[KEPT][72], at[KEPT][16];
    int n;
    uint32_t v;
} ui_t;
static ui_t *U;
static uint32_t keptV = 1, seen;         // the kept answers' version; the answer last kept
static uint8_t next_;                    // the ring's next place (kept as "n")

// ----- the kept answers: "0" … "5", a ring -----

static void keep(const cp_ask_t *a)
{
    char *b = heap_caps_calloc(1, ONE, MALLOC_CAP_SPIRAM);
    if (!b) return;
    uint32_t at = (uint32_t)time(NULL);
    memcpy(b, &at, 4);
    int n = 4 + snprintf(b + 4, HEARD, "%s", a->heard) + 1;
    if (n > 4 + HEARD) n = 4 + HEARD;
    n += snprintf(b + n, (size_t)(ONE - n), "%s", a->answer) + 1;
    char k[4] = { (char)('0' + next_ % KEPT), 0 };
    uint8_t nx = (uint8_t)((next_ + 1) % KEPT);
    fig_store_txn_t *t = fig_store_begin(&GEMINI_APP);
    if (t) {
        fig_store_txn_put(t, k, b, n > ONE ? ONE : n);
        fig_store_txn_put(t, "n", &nx, 1);
        if (fig_store_commit(t) == FIG_OK) { next_ = nx; keptV++; }
    }
    heap_caps_free(b);
}
static char *kept(int slot)              // freed by the caller; NULL: none there
{
    char k[4] = { (char)('0' + slot), 0 }, *b = heap_caps_malloc(ONE + 1, MALLOC_CAP_SPIRAM);
    int n = 0;
    if (b && (fig_store_get(&GEMINI_APP, k, b, ONE, &n) != FIG_OK || n < 6)) { heap_caps_free(b); return NULL; }
    if (b) b[n < ONE ? n : ONE] = 0;
    return b;
}

// ----- the list -----

static void row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    int k = U->what[i], g = U->arg[i];
    if (k == K_HEAD) fig_list_header(f, a, "Gemini", w / 2, 32);
    else if (k == K_IDEAS) fig_list_subheader(f, a, "Try", 28, h / 2);
    else if (k == K_KEPT) fig_list_subheader(f, a, "Earlier", 28, h / 2);
    else if (k == K_ASK) {
        const fig_button_t b = { .icon = FIG_ICON_MIC, .label = "Ask Gemini", .kind = FIG_BTN_FILLED };
        fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
    } else if (k == K_TYPE) fig__phone_row(f, a, w, h, r, pressed, FIG_ICON_KEYBOARD, "Type it", NULL);
    else if (k == K_SAY) fig__phone_row(f, a, w, h, r, pressed, FIG_ICON_LIGHTBULB, SAY[g], NULL);
    else fig__phone_row(f, a, w, h, r, pressed, FIG_ICON_RESTART, U->q[g], U->at[g]);
}
static void add(int what, int arg)
{
    fig_list_t *L = &U->L;
    int i = L->n++;
    U->what[i] = (uint8_t)what; U->arg[i] = (uint8_t)arg;
    bool head = what == K_HEAD, sub = what == K_IDEAS || what == K_KEPT;
    L->h[i] = head ? FIG_LIST_HEADER_H : sub ? 64 : what == K_OLD ? FIG_PHONE_ROW_H : 96;
    L->w[i] = head ? FIG_LIST_HEADER_W : FIG_ROW_W;
    L->r0[i] = head || sub ? 0 : FIG_RADIUS_L;
}
static void build(void)
{
    U->v = keptV;
    U->L.n = 0; U->L.draw = row;
    add(K_HEAD, 0); add(K_ASK, 0); add(K_TYPE, 0);
    int first = U->L.n;
    for (int i = 0; i < KEPT; i++) {     // the newest first
        int s = (next_ + KEPT - 1 - i) % KEPT;
        char *b = kept(s);
        if (!b) continue;
        uint32_t at;
        memcpy(&at, b, 4);
        time_t t = at, now = time(NULL);
        struct tm x, y;
        localtime_r(&t, &x); localtime_r(&now, &y);
        if (x.tm_year == y.tm_year && x.tm_yday == y.tm_yday) fig__clock_hm(&x, U->at[s], sizeof U->at[s], true);
        else strftime(U->at[s], sizeof U->at[s], "%d %b", &x);
        snprintf(U->q[s], sizeof U->q[s], "%s", b + 4);
        heap_caps_free(b);
        if (U->L.n == first) add(K_KEPT, 0);
        add(K_OLD, s);
    }
    add(K_IDEAS, 0);
    for (int i = 0; i < NSAY; i++) add(K_SAY, i);
    fig_list_reset(&U->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void enter(void)
{
    if (!U) U = heap_caps_calloc(1, sizeof *U, MALLOC_CAP_SPIRAM);
    if (U) build();
}
static void step(float dt)
{
    if (!U) return;
    if (U->v != keptV) build();
    fig_list_step(&U->L, dt);
}
static void draw(const fig_xf_t *f, float a) { if (U) fig_list_draw(&U->L, f, a); }
static void press(float x, float y, bool d) { if (U) fig_list_press(&U->L, x, y, d); }
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && fig_list_drag(&U->L, p, axis, dy); }
static void tap(float x, float y)
{
    int i = U ? fig_list_hit(&U->L, x, y) : -1;
    if (i < 0) return;
    int k = U->what[i];
    if (k != K_ASK && k != K_TYPE && k != K_SAY && k != K_OLD) return;
    fig_sfx(FIG_SFX_CLICK);
    if (k == K_ASK) fig__assistant_open();
    else if (k == K_TYPE) fig__type_words("Ask Gemini", "Ask", fig__assistant_ask);
    else if (k == K_SAY) fig__assistant_ask(ASKS[U->arg[i]]);
    else {
        char *b = kept(U->arg[i]);
        if (b) fig__assistant_show(b + 4, b + 4 + strlen(b + 4) + 1);
        heap_caps_free(b);
    }
}
static const fig_screen_t MAIN = { .name = "gemini", .app = &GEMINI_APP, .enter = enter, .step = step, .draw = draw, .press = press, .tap = tap,
                                   .drag = drag };

// ----- the app -----

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static void on_start(void) { int n; fig_store_get(&GEMINI_APP, "n", &next_, 1, &n); next_ %= KEPT; }
static void on_frame(float dt)
{
    (void)dt;
    cp_ask_t a;
    cp_ask(&a);
    if (a.version != seen && a.state == CP_DONE) { seen = a.version; if (a.heard[0] && a.answer[0]) keep(&a); }      // (Notes' words have no question)
    if (!U || fig_nav_on_stack(&MAIN) || fig_nav_moving()) return;
    heap_caps_free(U);
    U = NULL;
}

// ----- the tile: what it was asked last, and the button to ask -----

static void tile_draw(const fig_xf_t *f, float a)
{
    static char last[80];
    static int v = -1;
    const fig_theme_t *th = fig_theme();
    if (v != (int)keptV) {
        v = (int)keptV; last[0] = 0;
        char *b = kept((next_ + KEPT - 1) % KEPT);
        if (b) snprintf(last, sizeof last, "%s", b + 4);
        heap_caps_free(b);
    }
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, last[0] ? "You asked" : "Try", f, C, 134, th->primary, a);
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_TITLE_LARGE, last[0] ? last : SAY[0], 380, 3, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, C - l->box_w / 2, 226 - l->box_h / 2, th->onSurface, a);
}
static const char *tile_button(int *icon) { (void)icon; return "Ask"; }
static void tile_ask(void) { fig_sfx(FIG_SFX_CLICK); fig__assistant_open(); }
static const fig_tile_t TILE = { .draw = tile_draw, .button = tile_button, .on_button = tile_ask, .extra = true };

// a star of four points, its sides drawn in
static void draw_icon(const fig_xf_t *f, float a, float cx, float cy, float d)
{
    const fig_theme_t *th = fig_theme_for_seed(GEMINI_APP.seed);
    const float r = d / 2, R = 0.66f * r;
    fig_circle(f, cx, cy, r, th->primaryContainer, a);
    float p[2 * 48];
    for (int i = 0; i < 48; i++) {
        float t = 2 * FIG_PI * (float)i / 48, c = cosf(t), s = sinf(t);
        p[2 * i] = FIG_X(f, cx + R * c * c * c); p[2 * i + 1] = FIG_Y(f, cy + R * s * s * s);
    }
    fig_gfx_fill_poly(p, 48, th->primary, a);
}

const fig_app_t GEMINI_APP = { .id = "gemini", .name = "Gemini", .icon = FIG_ICON_MIC, .draw_icon = draw_icon, .seed = 0x9BC2E5,
                               .on_start = on_start, .on_open = on_open, .on_frame = on_frame, .tile = &TILE };
