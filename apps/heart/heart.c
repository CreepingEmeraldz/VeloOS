// Heart rate, as the stock's: the live reading, and under it today by hour (each hour's lowest to highest as a bar)
// with the day's range. The sensor is held only while the screen shows: its LED costs battery (fig_health.h).
#include "heart.h"

#include <stdio.h>
#include <string.h>

#include "../../components/figos/ui/health_menu.h"

static const fig_screen_t MAIN;
static bool held;                                           // the sensor, held for MAIN
static bool have;                                           // a reading came (h)
static fig_hr_t h;
static fig_health_day_t day;

static bool allowed(void) { return fig_permission(&HEART_APP, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED; }
static bool measuring(void) { return allowed() && !(have && (h.bpm || !h.worn)); }

static void on_frame(float dt)
{
    (void)dt;
    bool want = fig_nav_top() == &MAIN && !fig_locked();
    if (want && !held) held = fig_hr_start(&HEART_APP) == FIG_OK;
    if (!want && held) { fig_hr_stop(&HEART_APP); held = false; fig_comp_changed("heart.app"); }
    fig_screen_keep_on(&HEART_APP, want && have && h.worn && !h.bpm);       // the first reading takes a few seconds
}

static void step(float dt)
{
    (void)dt;
    have = fig_hr_get(&HEART_APP, &h);
    if (allowed()) fig_health_today(&HEART_APP, &day);                      // (the OS reads the records every 5 s)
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

// ----- today by hour -----
#define PITCH 11.0f
#define BAR 8.0f
#define CH_X (FIG_REF_C - 12 * PITCH)
#define CH_Y 236.0f                                         // the plot's top and height
#define CH_H 92.0f
static void draw_day(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    float lo = day.hr_min - 5, span = day.hr_max + 5 - lo;
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
        float x = CH_X + i * PITCH + (PITCH - BAR) / 2;
        if (!day.hr_hi[i] || !day.hr_max) { fig_rrect(f, x, CH_Y + CH_H - BAR, BAR, BAR, FIG_RADIUS_FULL(BAR), th->surfaceContainerHigh, a); continue; }
        float y0 = CH_Y + CH_H * (1 - (day.hr_hi[i] - lo) / span), y1 = CH_Y + CH_H * (1 - (day.hr_lo[i] - lo) / span);
        if (y1 - y0 < BAR) y0 = y1 - BAR;
        fig_rrect(f, x, y0, BAR, y1 - y0, FIG_RADIUS_FULL(BAR), th->vivid, a);
    }
    for (int i = 0; i <= 18; i += 6) {
        char t[4];
        snprintf(t, sizeof t, "%d", i);
        fig_text_mid(&FIG_TYPE_BODY_EXTRA_SMALL, t, f, CH_X + (i + 0.5f) * PITCH, CH_Y + CH_H + 18, th->onSurfaceVariant, a);
    }
    char r[32] = "No readings today";
    if (day.hr_max) snprintf(r, sizeof r, "%d\u2013%d today", day.hr_min, day.hr_max);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, r, f, FIG_REF_C, CH_Y + CH_H + 52, th->onSurface, a);
}

#define ICON 64.0f
static void draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (!allowed()) {
        fig_icon(f, FIG_ICON_HEART, FIG_REF_C, 160, ICON, th->outline, a);
        fig_text_mid(&FIG_TYPE_TITLE_SMALL, "Health data is off", f, FIG_REF_C, 232, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "Allow it in Settings \u203A Apps", f, FIG_REF_C, 270, th->onSurfaceVariant, a);
        return;
    }
    char b[8] = "--";
    if (have && h.bpm) snprintf(b, sizeof b, "%d", h.bpm);
    bool ok = b[0] != '-';
    char unit[24] = "bpm";
    int z = ok ? fig_health_zone(h.bpm) : 0;
    if (z) snprintf(unit, sizeof unit, "bpm, %s", FIG_HEALTH_ZONE[z]);
    const fig_text_style_t *st = &FIG_TYPE_NUMERAL_LARGE;
    float w = fig_text_width(st, b), x = FIG_REF_C - (ICON + FIG_SPACE_S + w) / 2;
    if (!measuring()) fig_icon(f, FIG_ICON_HEART, x + ICON / 2, 118, ICON, ok ? th->vivid : th->outline, a);
    fig_text_mid(st, b, f, x + ICON + FIG_SPACE_S + w / 2, 118, ok ? th->onSurface : th->onSurfaceVariant, a);
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, ok ? unit : measuring() ? "Measuring" : "Not on your wrist", f, FIG_REF_C, 188, th->onSurfaceVariant, a);
    draw_day(f, a);
}
// while it measures: the loading indicator in the heart's place
static float load_x(void) { return FIG_REF_C - (ICON + FIG_SPACE_S + fig_text_width(&FIG_TYPE_NUMERAL_LARGE, "--")) / 2 + ICON / 2; }
static void moving(const fig_xf_t *f, float a) { if (measuring()) fig_loading(f, a, load_x(), 118, FIG_LOADING_S, false); }
static bool box(int b[4]) { return measuring() && fig_loading_box(load_x(), 118, FIG_LOADING_S, b); }

static const fig_screen_t MAIN = { .name = "heart", .app = &HEART_APP, .step = step, .draw = draw, .draw_moving = moving,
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
