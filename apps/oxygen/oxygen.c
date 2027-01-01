// Blood oxygen: the system's latest reading, today by hour (each hour's lowest to highest as a bar), and a measurement
// now. The watch measures and keeps them (fig_health.h).
#include "oxygen.h"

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

static bool allowed(void) { return fig_permission(&OXYGEN_APP, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED; }
static bool showing(void) { return fig_nav_top() == &MAIN && !fig_locked(); }
static bool measuring(void) { return ms == FIG_MEASURE_RUNNING; }

static void on_frame(float dt)
{
    (void)dt;
    bool on = showing();
    if (!on && shown) { fig_measure_stop(&OXYGEN_APP); ms = FIG_MEASURE_IDLE; fig_comp_changed("oxygen.app"); }   // (the slot: a new reading)
    shown = on;
    if (P && !fig_nav_moving() && !fig_nav_on_stack(&MAIN)) { heap_caps_free(P); P = NULL; }
    fig_screen_keep_on(&OXYGEN_APP, measuring());            // (with it off the measurement stops)
}
static void build(bool top);
static void step(float dt)
{
    if (!allowed()) return;
    fig_measure_state_t was = ms;
    ms = fig_measure_get(&OXYGEN_APP, &value);
    if (was == FIG_MEASURE_RUNNING && ms != was && ms != FIG_MEASURE_IDLE) fig_sfx(ms == FIG_MEASURE_DONE ? FIG_SFX_SUCCESS : FIG_SFX_FAILURE);
    fig_health_today(&OXYGEN_APP, &day);                     // (the OS reads the records every 5 s)
    if (!P) return;
    if (fig_now() - builtAt >= 5 || was != ms) build(false);
    P->L.live = measuring();                              // (the indicator goes where row 0 is)
    fig_list_step(&P->L, dt);
}
static int latest(void) { return ms == FIG_MEASURE_DONE ? value : day.spo2_last; }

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
    if (v) snprintf(b, sizeof b, "%d%%", v);
    const fig_text_style_t *st = &FIG_TYPE_NUMERAL_LARGE;
    float w = fig_text_width(st, b), x = FIG_REF_C - (ICON + FIG_SPACE_S + w) / 2;
    if (!measuring()) fig_icon(f, FIG_ICON_SPO2, x + ICON / 2, VALUE_Y, ICON, v ? th->vivid : th->outline, a);
    fig_text_mid(st, b, f, x + ICON + FIG_SPACE_S + w / 2, VALUE_Y, v ? th->onSurface : th->onSurfaceVariant, a);
    const char *say = measuring() ? "Keep your wrist still" : ms == FIG_MEASURE_FAILED ? "Couldn't measure"
                    : ms == FIG_MEASURE_OFF_WRIST ? "Not on your wrist" : v ? "Latest reading" : "Not measured yet";
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, say, f, FIG_REF_C, 124, th->onSurfaceVariant, a);
}
static void build(bool top)
{
    builtAt = fig_now();
    fig_health_past_t past[FIG_HEALTH_PAST];
    fig_health_past(&OXYGEN_APP, past);
    int16_t lo[FIG_HEALTH_HOURS], hi[FIG_HEALTH_HOURS];
    char cap[28], v[4][8];
    int least = 0, most = 0, sum = 0, n = 0;
    fig__hp_begin(P, hero, HERO_H);
    measureRow = fig__hp_button(P, measuring() ? FIG_ICON_STOP : FIG_ICON_SPO2, measuring() ? "Stop" : "Measure", measuring());
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
        lo[i] = day.spo2_lo[i]; hi[i] = day.spo2_hi[i];
        if (!hi[i]) continue;
        if (!least || lo[i] < least) least = lo[i];
        if (hi[i] > most) most = hi[i];
        sum += (lo[i] + hi[i]) / 2; n++;
    }
    const int base = least && least < 90 ? least - 5 : 85;
    if (most) snprintf(cap, sizeof cap, "%d\u2013%d%%", least, most);
    else snprintf(cap, sizeof cap, "No readings yet");
    fig__hp_hours(P, "Today", cap, lo, hi, base, 100, FIG_HP_VIVID);
    if (most) {
        snprintf(v[0], sizeof v[0], "%d%%", least);
        snprintf(v[1], sizeof v[1], "%d%%", sum / n);
        snprintf(v[2], sizeof v[2], "%d%%", most);
        fig__hp_figures(P, 3, (const char *const[]){ v[0], v[1], v[2] }, (const char *const[]){ "Lowest", "Average", "Highest" });
        int hours[3] = { 0 };
        for (int i = 0; i < FIG_HEALTH_HOURS; i++) if (hi[i]) hours[lo[i] >= 95 ? 0 : lo[i] >= 90 ? 1 : 2]++;
        for (int i = 0; i < 3; i++) snprintf(v[i], sizeof v[i], "%d h", hours[i]);
        fig__hp_table(P, "Hours at their lowest", 3, (const char *const[]){ "95\u2013100%", "90\u201394%", "Under 90%" }, (const char *const[]){ v[0], v[1], v[2] });
    }
    least = most = 0;
    for (int i = 0; i < FIG_HEALTH_PAST; i++) {
        lo[i] = past[i].spo2_lo; hi[i] = past[i].spo2_hi;
        if (lo[i] && (!least || lo[i] < least)) least = lo[i];
        if (hi[i] > most) most = hi[i];
    }
    if (most) snprintf(cap, sizeof cap, "%d\u2013%d%%", least, most);
    else snprintf(cap, sizeof cap, "No data yet");
    fig__hp_week(P, "Last 7 days", cap, lo, hi, least && least < 90 ? least - 5 : 85, 100, 0, FIG_HP_VIVID);
    fig__hp_note(P, "95% and up is usual. A loose strap, cold hands or moving give low readings. This isn't a medical device");
    fig__hp_end(P, FIG_LIST_PAD_TOP, top);
}
static void enter(void)
{
    ms = FIG_MEASURE_IDLE;
    if (!P) P = heap_caps_calloc(1, sizeof *P, MALLOC_CAP_SPIRAM);
    if (allowed()) fig_health_today(&OXYGEN_APP, &day);
    if (P) build(true);
}
static void draw(const fig_xf_t *f, float a)
{
    if (!allowed()) fig__hp_off(f, a, FIG_ICON_SPO2);
    else if (P) fig__hp_draw(P, f, a);
}
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return P && allowed() && fig_list_drag(&P->L, p, axis, dy); }
static void press(float x, float y, bool down) { if (P) fig_list_press(&P->L, x, y, down); }
static void tap(float x, float y)
{
    if (!P || !allowed() || fig__hp_hit(P, x, y) != measureRow) return;
    fig_sfx(FIG_SFX_CLICK);
    if (measuring()) fig_measure_stop(&OXYGEN_APP);
    else fig_measure_start(&OXYGEN_APP, FIG_MEASURE_SPO2);
}
// while it measures: the loading indicator in the icon's place, wherever the page has been scrolled to
static float load_x(void) { return FIG_REF_C - (ICON + FIG_SPACE_S + fig_text_width(&FIG_TYPE_NUMERAL_LARGE, "--")) / 2 + ICON / 2; }
static bool loading(void) { return measuring() && P && P->hseen; }
static void moving(const fig_xf_t *f, float a) { (void)f; (void)a; if (loading()) fig_loading(&P->hf, P->ha, load_x(), VALUE_Y, FIG_LOADING_S, false); }
static bool box(int b[4]) { return loading() && fig_loading_box(FIG_X(&P->hf, load_x()), FIG_Y(&P->hf, VALUE_Y), FIG_LOADING_S, b); }

// ----- its settings: the blind of its top bar -----
FIG_HEALTH_VALUES(LIMIT, OXYGEN_APP, "Low alert", FIG_HEALTH_SPO2_LOW, 0, 95, 92, 90, 88, 85);
static int set_n(void) { return 2; }
static void set_i(int i, fig_menu_item_t *o)
{
    if (i == 0) fig__health_switch(o, "Automatic", "Every 30 minutes", FIG_HEALTH_SPO2_AUTO);
    else fig__health_pick(o, "Low alert", FIG_HEALTH_SPO2_LOW, &LIMIT);
}
static void set_p(int i) { if (i == 0) fig__health_flip(&OXYGEN_APP, FIG_HEALTH_SPO2_AUTO); }
static const fig_menu_t SETTINGS = { .app = &OXYGEN_APP, .title = "Blood oxygen", .count = set_n, .item = set_i, .pick = set_p };
static const fig_top_bar_t *bar(void)
{
    static fig_top_bar_t b;
    b = (fig_top_bar_t){ .n = 1, .slot = { { .kind = FIG_SLOT_BLIND, .icon = FIG_ICON_SETTINGS,
        .label = fig_health_setting(FIG_HEALTH_SPO2_AUTO) > 0 ? "Automatic" : "Manual", .menu = &SETTINGS } } };
    return allowed() ? &b : NULL;
}

static const fig_screen_t MAIN = { .name = "oxygen", .app = &OXYGEN_APP, .enter = enter, .step = step, .draw = draw,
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
    d->icon = FIG_ICON_SPO2;
    fig_health_day_t t;
    if (!allowed() || fig_health_today(&OXYGEN_APP, &t) != FIG_OK || !t.spo2_last) return false;   // "--"; a tap opens the app
    snprintf(d->text, sizeof d->text, "%d%%", t.spo2_last);
    snprintf(d->desc, sizeof d->desc, "Blood oxygen %d%%", t.spo2_last);
    return true;
}
// (its id is the app shortcut's: it takes its place)
static const fig_comp_provider_t LAST = { .id = "oxygen.app", .name = "Blood oxygen", .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = last_get };
static const fig_comp_provider_t *const COMPS[] = { &LAST, NULL };

// ----- the tile: the latest reading; its button opens the app, measuring -----
static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_health_day_t t;
    const bool ok = allowed() && fig_health_today(&OXYGEN_APP, &t) == FIG_OK && t.spo2_last;
    char b[12] = "--";
    if (ok) snprintf(b, sizeof b, "%d%%", t.spo2_last);
    fig_text_mid(&FIG_TYPE_NUMERAL_LARGE, b, f, FIG_REF_C, 182, ok ? th->onSurface : th->outline, a);
    fig_text_mid(&FIG_TYPE_BODY_LARGE, !ok ? "Not measured today" : t.spo2_last >= 95 ? "Normal" : "Lower than usual", f, FIG_REF_C, 258, th->onSurfaceVariant, a);
}
static const char *tile_button(int *icon) { (void)icon; return "Measure"; }
static void tile_go(void)
{
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_open_from(FIG_REF_C, FIG_REF_H - 56, 56);
    on_open();
    if (allowed()) fig_measure_start(&OXYGEN_APP, FIG_MEASURE_SPO2);
}
static const fig_tile_t TILE = { .draw = tile_draw, .button = tile_button, .on_button = tile_go, .extra = true };

extern const fig_app_icon_t OXYGEN_ICON;       // oxygen_icon.c (tools/gen-app-icons.py, design/round-shell/icons/oxygen.svg)
const fig_app_t OXYGEN_APP = {
    .id = "oxygen", .name = "Blood oxygen", .icon = FIG_ICON_SPO2, .icon_image = &OXYGEN_ICON, .seed = 0x9BC2E5,
    .needs = FIG_HW_HEALTH, .on_frame = on_frame, .on_open = on_open, .complications = COMPS, .tile = &TILE,
};
