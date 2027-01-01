// Stress: the system's latest score, today by hour (each hour's lowest to highest as a bar), and a measurement now.
// The score is the watch's own (fig_health.h): beat-to-beat variation, but also yesterday's sleep and steps, so the app
// says what the number is called and doesn't tell anyone how they feel.
#include "stress.h"

#include <math.h>
#include <stdio.h>

#include "esp_heap_caps.h"

#include "../../components/figos/ui/health_menu.h"
#include "../../components/figos/ui/health_page.h"

static const fig_screen_t MAIN;
static fig_health_day_t day;
static fig_measure_state_t ms;                              // this app's measurement
static bool shown;                                          // MAIN was in front last frame
static int value;                                           // its answer
static fig__hp_t *P;                                        // the page, while it is on the stack
static double builtAt;
static int measureRow;

static bool allowed(void) { return fig_permission(&STRESS_APP, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED; }
static bool showing(void) { return fig_nav_top() == &MAIN && !fig_locked(); }
static bool measuring(void) { return ms == FIG_MEASURE_RUNNING; }

static void on_frame(float dt)
{
    (void)dt;
    bool on = showing();
    if (!on && shown) { fig_measure_stop(&STRESS_APP); ms = FIG_MEASURE_IDLE; fig_comp_changed("stress.app"); }   // (the slot: a new reading)
    shown = on;
    if (P && !fig_nav_moving() && !fig_nav_on_stack(&MAIN)) { heap_caps_free(P); P = NULL; }
    fig_screen_keep_on(&STRESS_APP, measuring());            // (with it off the measurement stops)
}
static void build(bool top);
static void step(float dt)
{
    if (!allowed()) return;
    fig_measure_state_t was = ms;
    ms = fig_measure_get(&STRESS_APP, &value);
    if (was == FIG_MEASURE_RUNNING && ms != was && ms != FIG_MEASURE_IDLE) fig_sfx(ms == FIG_MEASURE_DONE ? FIG_SFX_SUCCESS : FIG_SFX_FAILURE);
    fig_health_today(&STRESS_APP, &day);                     // (the OS reads the records every 5 s)
    if (!P) return;
    if (fig_now() - builtAt >= 5 || was != ms) build(false);
    P->L.live = measuring();                              // (the indicator goes where row 0 is)
    fig_list_step(&P->L, dt);
}
static int latest(void) { return ms == FIG_MEASURE_DONE ? value : day.stress_last; }
static const char *level(int v) { return v < 30 ? "Relaxed" : v < 60 ? "Normal" : v < 80 ? "Medium" : "High"; }   // (the system's bounds)

// ----- the page -----
#define ICON FIG_ICON_SIZE_XL
#define VALUE_Y 56.0f                                        // the value's middle, in the hero
#define HERO_H 164
static void hero(const fig_xf_t *f, float a, float h)
{
    (void)h;
    const fig_theme_t *th = fig_theme();
    int v = measuring() ? 0 : latest();
    char b[8] = "--";
    if (v) snprintf(b, sizeof b, "%d", v);
    const fig_text_style_t *st = &FIG_TYPE_NUMERAL_LARGE;
    float w = fig_text_width(st, b), x = FIG_REF_C - (ICON + FIG_SPACE_S + w) / 2;
    if (!measuring()) fig_icon(f, FIG_ICON_STRESS, x + ICON / 2, VALUE_Y, ICON, v ? th->vivid : th->outline, a);
    fig_text_mid(st, b, f, x + ICON + FIG_SPACE_S + w / 2, VALUE_Y, v ? th->onSurface : th->onSurfaceVariant, a);
    const char *say = measuring() ? "Keep your wrist still" : ms == FIG_MEASURE_FAILED ? "Couldn't measure"
                    : ms == FIG_MEASURE_OFF_WRIST ? "Not on your wrist" : v ? level(v) : "Not measured yet";
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, say, f, FIG_REF_C, 124, th->onSurfaceVariant, a);
}
static void build(bool top)
{
    builtAt = fig_now();
    fig_health_past_t past[FIG_HEALTH_PAST];
    fig_health_past(&STRESS_APP, past);
    int16_t lo[FIG_HEALTH_HOURS], hi[FIG_HEALTH_HOURS];
    char cap[28], v[4][8];
    int least = 0, most = 0, sum = 0, n = 0;
    fig__hp_begin(P, hero, HERO_H);
    measureRow = fig__hp_button(P, measuring() ? FIG_ICON_STOP : FIG_ICON_STRESS, measuring() ? "Stop" : "Measure", measuring());
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
        lo[i] = day.stress_lo[i]; hi[i] = day.stress_hi[i];
        if (!hi[i]) continue;
        if (!least || lo[i] < least) least = lo[i];
        if (hi[i] > most) most = hi[i];
        sum += (lo[i] + hi[i]) / 2; n++;
    }
    if (most) snprintf(cap, sizeof cap, "%d\u2013%d", least, most);
    else snprintf(cap, sizeof cap, "No readings yet");
    fig__hp_hours(P, "Today", cap, lo, hi, 0, 100, FIG_HP_VIVID);
    if (most) {
        snprintf(v[0], sizeof v[0], "%d", least);
        snprintf(v[1], sizeof v[1], "%d", sum / n);
        snprintf(v[2], sizeof v[2], "%d", most);
        fig__hp_figures(P, 3, (const char *const[]){ v[0], v[1], v[2] }, (const char *const[]){ "Lowest", "Average", "Highest" });
        int hours[4] = { 0 };
        for (int i = 0; i < FIG_HEALTH_HOURS; i++) if (hi[i]) { int m = (lo[i] + hi[i]) / 2; hours[m < 30 ? 0 : m < 60 ? 1 : m < 80 ? 2 : 3]++; }
        for (int i = 0; i < 4; i++) snprintf(v[i], sizeof v[i], "%d h", hours[i]);
        fig__hp_table(P, "Hours today", 4, (const char *const[]){ "High", "Medium", "Normal", "Relaxed" }, (const char *const[]){ v[3], v[2], v[1], v[0] });
    }
    int16_t mid[FIG_HEALTH_PAST];
    sum = n = 0;
    for (int i = 0; i < FIG_HEALTH_PAST; i++) { mid[i] = past[i].stress_mid; if (mid[i]) { sum += mid[i]; n++; } }
    if (n) snprintf(cap, sizeof cap, "%d average", sum / n);
    else snprintf(cap, sizeof cap, "No data yet");
    fig__hp_week(P, "Last 7 days", cap, NULL, mid, 0, 100, 0, FIG_HP_VIVID);
    fig__hp_note(P, "A score from your heartbeat, last night's sleep and your steps. Under 30 is relaxed, over 80 high. It isn't a diagnosis");
    fig__hp_end(P, FIG_LIST_PAD_TOP, top);
}
static void enter(void)
{
    ms = FIG_MEASURE_IDLE;
    if (!P) P = heap_caps_calloc(1, sizeof *P, MALLOC_CAP_SPIRAM);
    if (allowed()) fig_health_today(&STRESS_APP, &day);
    if (P) build(true);
}
static void draw(const fig_xf_t *f, float a)
{
    if (!allowed()) fig__hp_off(f, a, FIG_ICON_STRESS);
    else if (P) fig__hp_draw(P, f, a);
}
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return P && allowed() && fig_list_drag(&P->L, p, axis, dy); }
static void press(float x, float y, bool down) { if (P) fig_list_press(&P->L, x, y, down); }
static void tap(float x, float y)
{
    if (!P || !allowed() || fig__hp_hit(P, x, y) != measureRow) return;
    fig_sfx(FIG_SFX_CLICK);
    if (measuring()) fig_measure_stop(&STRESS_APP);
    else fig_measure_start(&STRESS_APP, FIG_MEASURE_STRESS);
}
// while it measures: the loading indicator in the icon's place, wherever the page has been scrolled to
static float load_x(void) { return FIG_REF_C - (ICON + FIG_SPACE_S + fig_text_width(&FIG_TYPE_NUMERAL_LARGE, "--")) / 2 + ICON / 2; }
static bool loading(void) { return measuring() && P && P->hseen; }
static void moving(const fig_xf_t *f, float a) { (void)f; (void)a; if (loading()) fig_loading(&P->hf, P->ha, load_x(), VALUE_Y, FIG_LOADING_S, false); }
static bool box(int b[4]) { return loading() && fig_loading_box(FIG_X(&P->hf, load_x()), FIG_Y(&P->hf, VALUE_Y), FIG_LOADING_S, b); }

// ----- its settings: the blind of its top bar -----
FIG_HEALTH_VALUES(LIMIT, STRESS_APP, "High alert", FIG_HEALTH_STRESS_HIGH, 0, 60, 70, 80, 90);
static int set_n(void) { return 2; }
static void set_i(int i, fig_menu_item_t *o)
{
    if (i == 0) fig__health_switch(o, "Automatic", "Every 30 minutes", FIG_HEALTH_STRESS_AUTO);
    else fig__health_pick(o, "High alert", FIG_HEALTH_STRESS_HIGH, &LIMIT);
}
static void set_p(int i) { if (i == 0) fig__health_flip(&STRESS_APP, FIG_HEALTH_STRESS_AUTO); }
static const fig_menu_t SETTINGS = { .app = &STRESS_APP, .title = "Stress", .count = set_n, .item = set_i, .pick = set_p };
static const fig_top_bar_t *bar(void)
{
    static fig_top_bar_t b;
    b = (fig_top_bar_t){ .n = 1, .slot = { { .kind = FIG_SLOT_BLIND, .icon = FIG_ICON_SETTINGS,
        .label = fig_health_setting(FIG_HEALTH_STRESS_AUTO) > 0 ? "Automatic" : "Manual", .menu = &SETTINGS } } };
    return allowed() ? &b : NULL;
}

static const fig_screen_t MAIN = { .name = "stress", .app = &STRESS_APP, .enter = enter, .step = step, .draw = draw,
                                   .draw_moving = moving, .moving_box = box, .drag = drag, .press = press, .tap = tap, .top_bar = bar };

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

// ----- the face: the latest reading (nothing is measured for it) -----
static bool last_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    d->icon = FIG_ICON_STRESS;
    fig_health_day_t t;
    if (!allowed() || fig_health_today(&STRESS_APP, &t) != FIG_OK || !t.stress_last) return false;   // "--"; a tap opens the app
    snprintf(d->text, sizeof d->text, "%d", t.stress_last);
    snprintf(d->desc, sizeof d->desc, "Stress %d", t.stress_last);
    d->max = 100; d->value = t.stress_last;
    return true;
}
// (its id is the app shortcut's: it takes its place)
static const fig_comp_provider_t LAST = { .id = "stress.app", .name = "Stress", .types = FIG_COMP_T(FIG_COMP_RANGED_VALUE) | FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = last_get };
static const fig_comp_provider_t *const COMPS[] = { &LAST, NULL };

// ----- the tile: the latest reading on its scale; its button opens the app, measuring -----
static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_health_day_t t;
    const bool ok = allowed() && fig_health_today(&STRESS_APP, &t) == FIG_OK && t.stress_last;
    char b[12] = "--";
    if (ok) snprintf(b, sizeof b, "%d", t.stress_last);
    fig_text_mid(&FIG_TYPE_NUMERAL_LARGE, b, f, FIG_REF_C, 164, ok ? th->onSurface : th->outline, a);
    fig_text_mid(&FIG_TYPE_BODY_LARGE, ok ? level(t.stress_last) : "Not measured today", f, FIG_REF_C, 234, th->onSurfaceVariant, a);
    const float x = 83, w = 300, y = 284, h = FIG_STROKE_RING;
    fig_rrect(f, x, y, w, h, FIG_RADIUS_FULL(h), th->surfaceContainerHigh, a);
    if (ok) fig_rrect(f, x, y, fmaxf(h, w * (float)t.stress_last / 100), h, FIG_RADIUS_FULL(h), t.stress_last < 60 ? th->primary : th->warning, a);
}
static const char *tile_button(int *icon) { (void)icon; return "Measure"; }
static void tile_go(void)
{
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_open_from(FIG_REF_C, FIG_REF_H - 56, 56);
    on_open();
    if (allowed()) fig_measure_start(&STRESS_APP, FIG_MEASURE_STRESS);
}
static const fig_tile_t TILE = { .draw = tile_draw, .button = tile_button, .on_button = tile_go, .extra = true };

extern const fig_app_icon_t STRESS_ICON;       // stress_icon.c (tools/gen-app-icons.py, design/round-shell/icons/stress.svg)
const fig_app_t STRESS_APP = {
    .id = "stress", .name = "Stress", .icon = FIG_ICON_STRESS, .icon_image = &STRESS_ICON, .seed = 0xD97757,
    .needs = FIG_HW_HEALTH, .on_frame = on_frame, .on_open = on_open, .complications = COMPS, .tile = &TILE,
};
