// Heart rate: the live reading, and as it is scrolled today by hour (each hour's lowest to highest as a bar), the day's
// figures, the zones reached, the last week and what the numbers mean. The sensor is held only while the screen shows: its LED costs battery (fig_health.h).
#include "heart.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"

#include "../../components/figos/ui/health_menu.h"
#include "../../components/figos/ui/health_page.h"

static const fig_screen_t MAIN;
static bool held;                                           // the sensor, held for MAIN
static bool have;                                           // a reading came (h)
static fig_hr_t h;
static fig_health_day_t day;
static fig__hp_t *P;                                        // the page, while it is on the stack
static double builtAt;

static bool allowed(void) { return fig_permission(&HEART_APP, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED; }
static bool measuring(void) { return allowed() && !(have && (h.bpm || !h.worn)); }

static void on_frame(float dt)
{
    (void)dt;
    bool want = fig_nav_top() == &MAIN && !fig_locked();
    if (want && !held) held = fig_hr_start(&HEART_APP) == FIG_OK;
    if (!want && held) { fig_hr_stop(&HEART_APP); held = false; fig_comp_changed("heart.app"); }
    if (P && !fig_nav_moving() && !fig_nav_on_stack(&MAIN)) { heap_caps_free(P); P = NULL; }
    fig_screen_keep_on(&HEART_APP, want && have && h.worn && !h.bpm);       // the first reading takes a few seconds
}

static void build(bool top);
static void step(float dt)
{
    have = fig_hr_get(&HEART_APP, &h);
    if (allowed()) fig_health_today(&HEART_APP, &day);                      // (the OS reads the records every 5 s)
    if (P && allowed()) {
        if (fig_now() - builtAt >= 5) build(false);
        P->L.live = measuring();                              // (the indicator goes where row 0 is)
        fig_list_step(&P->L, dt);
    }
}

// ----- its settings: the blind of its top bar -----
FIG_HEALTH_VALUES(HIGH, HEART_APP, "High heart rate", FIG_HEALTH_HR_HIGH, 0, 100, 110, 120, 130, 140, 150);
FIG_HEALTH_VALUES(LOW, HEART_APP, "Low heart rate", FIG_HEALTH_HR_LOW, 0, 40, 45, 50);
FIG_HEALTH_VALUES(TOP, HEART_APP, "Maximum", FIG_HEALTH_HR_MAX, 160, 165, 170, 175, 180, 185, 190, 195, 200, 205, 210);
static int zone_n(void) { return 5; }
static void zone_i(int i, fig_menu_item_t *o)
{
    if (i == 4) { fig__health_pick(o, "Maximum", FIG_HEALTH_HR_MAX, &TOP); o->apart = true; return; }
    int z = 4 - i;
    char *b = fig__health_room();
    if (z == 4) snprintf(b, FIG_HEALTH_ROOM, "%d bpm and up", fig_health_zone_from(z));
    else snprintf(b, FIG_HEALTH_ROOM, "%d\u2013%d bpm", fig_health_zone_from(z), fig_health_zone_from(z + 1) - 1);
    *o = (fig_menu_item_t){ .label = FIG_HEALTH_ZONE[z], .sub = b, .icon = -1, .kind = FIG_MENU_INFO };
}
static const fig_menu_t ZONES = { .app = &HEART_APP, .title = "Zones", .count = zone_n, .item = zone_i };
static int set_n(void) { return 4; }
static void set_i(int i, fig_menu_item_t *o)
{
    if (i == 0) fig__health_switch(o, "Automatic", "Every 5 minutes", FIG_HEALTH_HR_AUTO);
    else if (i == 1) fig__health_pick(o, "High alert", FIG_HEALTH_HR_HIGH, &HIGH);
    else if (i == 2) fig__health_pick(o, "Low alert", FIG_HEALTH_HR_LOW, &LOW);
    else { o->label = "Zones"; o->sub = "Workout uses them too"; o->kind = FIG_MENU_SUBMENU; o->submenu = &ZONES; }
}
static void set_p(int i) { if (i == 0) fig__health_flip(&HEART_APP, FIG_HEALTH_HR_AUTO); }
static const fig_menu_t SETTINGS = { .app = &HEART_APP, .title = "Heart rate", .count = set_n, .item = set_i, .pick = set_p };
static const fig_top_bar_t *bar(void)
{
    static fig_top_bar_t b;
    b = (fig_top_bar_t){ .n = 1, .slot = { { .kind = FIG_SLOT_BLIND, .icon = FIG_ICON_SETTINGS,
        .label = fig_health_setting(FIG_HEALTH_HR_AUTO) > 0 ? "Automatic" : "Manual", .menu = &SETTINGS } } };
    return allowed() ? &b : NULL;
}

// ----- the page -----
#define ICON FIG_ICON_SIZE_XL
#define VALUE_Y 62.0f                                       // the reading's middle, in the hero
#define HERO_H 196
static void hero(const fig_xf_t *f, float a, float h0)
{
    (void)h0;
    const fig_theme_t *th = fig_theme();
    char b[8] = "--";
    if (have && h.bpm) snprintf(b, sizeof b, "%d", h.bpm);
    bool ok = b[0] != '-';
    char unit[24] = "bpm";
    int z = ok ? fig_health_zone(h.bpm) : 0;
    if (z) snprintf(unit, sizeof unit, "bpm, %s", FIG_HEALTH_ZONE[z]);
    const fig_text_style_t *st = &FIG_TYPE_NUMERAL_LARGE;
    float w = fig_text_width(st, b), x = FIG_REF_C - (ICON + FIG_SPACE_S + w) / 2;
    if (!measuring()) fig_icon(f, FIG_ICON_HEART, x + ICON / 2, VALUE_Y, ICON, ok ? th->vivid : th->outline, a);
    fig_text_mid(st, b, f, x + ICON + FIG_SPACE_S + w / 2, VALUE_Y, ok ? th->onSurface : th->onSurfaceVariant, a);
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, ok ? unit : measuring() ? "Measuring" : "Not on your wrist", f, FIG_REF_C, 132, th->onSurfaceVariant, a);
}
static void build(bool top)
{
    builtAt = fig_now();
    fig_health_past_t past[FIG_HEALTH_PAST];
    fig_health_past(&HEART_APP, past);
    int16_t lo[FIG_HEALTH_HOURS], hi[FIG_HEALTH_HOURS];
    char cap[28], v[4][8];
    fig__hp_begin(P, hero, HERO_H);
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) { lo[i] = day.hr_lo[i]; hi[i] = day.hr_hi[i]; }
    if (day.hr_max) snprintf(cap, sizeof cap, "%d\u2013%d bpm", day.hr_min, day.hr_max);
    else snprintf(cap, sizeof cap, "No readings yet");
    fig__hp_hours(P, "Today", cap, lo, hi, day.hr_max ? day.hr_min - 5 : 0, day.hr_max ? day.hr_max + 5 : 100, FIG_HP_VIVID);
    if (day.hr_max) {
        int rest = fig_health_rest(&day);
        snprintf(v[0], sizeof v[0], "%d", day.hr_min);
        snprintf(v[1], sizeof v[1], rest ? "%d" : "--", rest);
        snprintf(v[2], sizeof v[2], "%d", day.hr_max);
        fig__hp_figures(P, 3, (const char *const[]){ v[0], v[1], v[2] }, (const char *const[]){ "Lowest", "At rest", "Highest" });
        int hours[5] = { 0 };
        for (int i = 0; i < FIG_HEALTH_HOURS; i++) if (day.hr_hi[i]) hours[fig_health_zone(day.hr_hi[i])]++;
        for (int z = 1; z < 5; z++) snprintf(v[z - 1], sizeof v[z - 1], "%d h", hours[z]);
        fig__hp_table(P, "Hours that reached", 4, (const char *const[]){ FIG_HEALTH_ZONE[4], FIG_HEALTH_ZONE[3], FIG_HEALTH_ZONE[2], FIG_HEALTH_ZONE[1] },
                      (const char *const[]){ v[3], v[2], v[1], v[0] });
    }
    int least = 0, most = 0, rests = 0, sum = 0;
    int16_t rest[FIG_HEALTH_PAST];
    for (int i = 0; i < FIG_HEALTH_PAST; i++) {
        lo[i] = past[i].hr_lo; hi[i] = past[i].hr_hi; rest[i] = past[i].hr_rest;
        if (lo[i] && (!least || lo[i] < least)) least = lo[i];
        if (hi[i] > most) most = hi[i];
        if (rest[i]) { sum += rest[i]; rests++; }
    }
    if (most) snprintf(cap, sizeof cap, "%d\u2013%d bpm", least, most);
    else snprintf(cap, sizeof cap, "No data yet");
    fig__hp_week(P, "Last 7 days", cap, lo, hi, most ? least - 5 : 0, most ? most + 5 : 100, 0, FIG_HP_VIVID);
    if (rests) {
        snprintf(cap, sizeof cap, "%d bpm average", sum / rests);
        fig__hp_week(P, "At rest", cap, NULL, rest, sum / rests - 20, sum / rests + 15, 0, FIG_HP_PRIMARY);
    }
    fig__hp_note(P, "At rest is the lowest of your still hours. A lower one usually means a fitter heart. This isn't a medical device");
    fig__hp_end(P, FIG_LIST_PAD_TOP, top);
}
static void enter(void)
{
    if (!P) P = heap_caps_calloc(1, sizeof *P, MALLOC_CAP_SPIRAM);
    if (allowed()) fig_health_today(&HEART_APP, &day);
    if (P) build(true);
}
static void draw(const fig_xf_t *f, float a)
{
    if (!allowed()) fig__hp_off(f, a, FIG_ICON_HEART);
    else if (P) fig__hp_draw(P, f, a);
}
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return P && allowed() && fig_list_drag(&P->L, p, axis, dy); }
static void press(float x, float y, bool down) { if (P) fig_list_press(&P->L, x, y, down); }
// while it measures: the loading indicator in the heart's place, wherever the page has been scrolled to
static float load_x(void) { return FIG_REF_C - (ICON + FIG_SPACE_S + fig_text_width(&FIG_TYPE_NUMERAL_LARGE, "--")) / 2 + ICON / 2; }
static bool loading(void) { return measuring() && P && P->hseen; }
static void moving(const fig_xf_t *f, float a) { (void)f; (void)a; if (loading()) fig_loading(&P->hf, P->ha, load_x(), VALUE_Y, FIG_LOADING_S, false); }
static bool box(int b[4]) { return loading() && fig_loading_box(FIG_X(&P->hf, load_x()), FIG_Y(&P->hf, VALUE_Y), FIG_LOADING_S, b); }

static const fig_screen_t MAIN = { .name = "heart", .app = &HEART_APP, .enter = enter, .step = step, .draw = draw, .drag = drag, .press = press, .draw_moving = moving,
                                   .moving_box = box, .top_bar = bar };

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

// ----- the face: the last reading (the sensor stays off: the system's own, or this app's) -----
static bool last_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    d->icon = FIG_ICON_HEART;
    fig_health_day_t t;
    if (!allowed() || fig_health_today(&HEART_APP, &t) != FIG_OK || !t.hr_last) return false;   // "--"; a tap opens the app
    snprintf(d->text, sizeof d->text, "%d", t.hr_last);
    snprintf(d->title, sizeof d->title, "bpm");
    snprintf(d->desc, sizeof d->desc, "Heart rate %d", t.hr_last);
    return true;
}
// (its id is the app shortcut's: it takes its place, in slots already set to it too)
static const fig_comp_provider_t HEART_LAST = { .id = "heart.app", .name = "Heart rate",
    .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = last_get };
static const fig_comp_provider_t *const HEART_COMPS[] = { &HEART_LAST, NULL };

// ----- Wear OS Heart Rate Live Tile (stack only, 0 B .bss) -----
static void heart_tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_health_day_t t;
    memset(&t, 0, sizeof t);
    bool ok = allowed() && fig_health_today(&HEART_APP, &t) == FIG_OK;
    int bpm = ok && t.hr_last > 0 ? t.hr_last : 0;

    fig_icon(f, FIG_ICON_HEART, FIG_REF_C, 134.0f, 38.0f, th->vivid, a);

    char num[12];
    if (bpm > 0) snprintf(num, sizeof num, "%d", bpm);
    else snprintf(num, sizeof num, "--");
    fig_text_mid(&FIG_TYPE_NUMERAL_LARGE, num, f, FIG_REF_C, 194.0f,
                 bpm > 0 ? th->onSurface : th->onSurfaceVariant, a);
    fig_text_mid(&FIG_TYPE_BODY_SMALL, bpm > 0 ? "BPM" : (allowed() ? "No reading" : "Health off"),
                 f, FIG_REF_C, 248.0f, th->onSurfaceVariant, a);

    // Status + today range pill
    char pill[40];
    if (!allowed()) {
        snprintf(pill, sizeof pill, "Allow in Settings");
    } else if (bpm > 0) {
        const char *st = bpm < 55 ? "Low" : bpm > 105 ? "Elevated" : "Normal";
        if (t.hr_max > 0 && t.hr_min > 0) snprintf(pill, sizeof pill, "%s \xC2\xB7 %d\u2013%d", st, t.hr_min, t.hr_max);
        else snprintf(pill, sizeof pill, "%s \xC2\xB7 Last reading", st);
    } else {
        snprintf(pill, sizeof pill, "Tap Measure to read");
    }
    fig_rrect(f, 88.0f, 276.0f, 290.0f, 44.0f, 22.0f, th->surfaceContainer, a);
    fig_text_mid(&FIG_TYPE_BODY_SMALL, pill, f, FIG_REF_C, 298.0f, th->onSurface, a);
}
static const char *heart_tile_button(int *icon) { *icon = FIG_ICON_HEART; return "Measure"; }
static const fig_tile_t HEART_TILE = {
    .title = "Heart rate",
    .draw = heart_tile_draw,
    .button = heart_tile_button,
};

extern const fig_app_icon_t HEART_ICON;        // heart_icon.c (tools/gen-app-icons.py, design/round-shell/icons/heart.svg)
const fig_app_t HEART_APP = {
    .id = "heart", .name = "Heart rate", .icon = FIG_ICON_HEART, .icon_image = &HEART_ICON, .seed = 0xE52B3F,
    .needs = FIG_HW_HEART | FIG_HW_HEALTH, .on_frame = on_frame, .on_open = on_open, .tile = &HEART_TILE,
    .complications = HEART_COMPS,
};
