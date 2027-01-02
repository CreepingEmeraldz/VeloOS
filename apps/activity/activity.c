// Activity: the day's rings (calories, exercise, stand, from the outside in), and as it is scrolled steps, calories,
// exercise and stand, a card each (the count, how much of its goal, the day by hour), then the last week. The system
// counts them; this only reads (fig_health.h), so they're right however rarely it is opened.
#include "activity.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"

#include "../../components/figos/sys/fig_clock.h"
#include "../../components/figos/ui/health_menu.h"
#include "../../components/figos/ui/health_page.h"

enum { RINGS, STEPS, KCAL, EXERCISE, STAND };

static const fig_screen_t MAIN;
static fig_health_day_t day;
static fig__hp_t *P;                                        // the page, while it is on the stack
static double builtAt;
static int from, goalsRow;                                  // the card it opens at (a slot of the face); the goals' button

static bool allowed(void) { return fig_permission(&ACTIVITY_APP, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED; }

/// 8432 → "8,432"; "--" for a count the system doesn't know.
static const char *count(char *b, size_t n, int v)
{
    if (v < 0) snprintf(b, n, "--");
    else if (v < 1000) snprintf(b, n, "%d", v);
    else snprintf(b, n, "%d,%03d", v / 1000, v % 1000);
    return b;
}
/// What page p counts: today's, its goal, its icon, unit and colour.
typedef struct { int v, goal, icon; const char *unit; fig_color_t c; } metric_t;
static metric_t metric(int p)
{
    const fig_theme_t *th = fig_theme();
    switch (p) {
    case STEPS: return (metric_t){ day.steps, day.steps_goal, FIG_ICON_STEPS, "steps", th->vivid };
    case KCAL: return (metric_t){ day.kcal, day.kcal_goal, FIG_ICON_FIRE, "kcal", th->ringMove };
    case EXERCISE: return (metric_t){ day.active_min, day.active_goal, FIG_ICON_EXERCISE, "min", th->ringExercise };
    default: return (metric_t){ day.stand, day.stand_goal, FIG_ICON_STAND, "h", th->ringStand };
    }
}
static int hour(int p, int i) { return p == STEPS ? day.steps_h[i] : p == KCAL ? day.kcal_h[i] : p == EXERCISE ? day.active_h[i] : day.stand_h[i]; }
static float part(int p)                                    // of the goal, 0…1; 0 without one
{
    metric_t m = metric(p);
    return m.v <= 0 || m.goal <= 0 ? 0 : m.v >= m.goal ? 1 : (float)m.v / (float)m.goal;
}

// ----- the rings: the stock's three, in its order -----
#define NRINGS 3
static const int RING[NRINGS] = { KCAL, EXERCISE, STAND };
#define RING_R(i) (FIG_REF_C - FIG_SPACE_L - FIG_SPACE_XXS - FIG_STROKE_RING_L / 2 - (i) * (FIG_STROKE_RING_L + FIG_SPACE_XXS))   // (clear of the scroll indicator)
/// v (0…1) of a gauge over its track. The track is only what the value leaves (its ends lie under the value's round ones):
/// a ring drawn whole under another costs a frame as much again
static void gauge(float cx, float cy, float r, float w, float a0, float sweep, float v, fig_color_t track, fig_color_t c, float a)
{
    if (v < 1) fig_gfx_arc(cx, cy, r, w, a0 + sweep * v, a0 + sweep, track, a);
    if (v > 0) fig_gfx_arc(cx, cy, r, w, a0, a0 + sweep * v, c, a);
}
static void draw_rings(const fig_xf_t *f, float a)
{
    float cx = FIG_X(f, FIG_REF_C), cy = FIG_Y(f, FIG_REF_C), w = FIG_STROKE_RING_L * f->k;
    for (int i = 0; i < NRINGS; i++) {
        fig_color_t c = metric(RING[i]).c;
        gauge(cx, cy, RING_R(i) * f->k, w, -FIG_PI / 2, 2 * FIG_PI, part(RING[i]), fig_color_dim(c, FIG_RING_TRACK), c, a);
    }
}
#define LINE_H 52.0f
static void draw_summary(const fig_xf_t *f, float a, float cx)          // inside them: each ring's icon and count (its goal is on its page)
{
    const fig_theme_t *th = fig_theme();
    for (int i = 0; i < NRINGS; i++) {
        metric_t m = metric(RING[i]);
        char n[16];
        count(n, sizeof n, m.v);
        float y = FIG_REF_C + (i - 1) * LINE_H, wn = fig_text_width(&FIG_TYPE_TITLE_MEDIUM, n), wu = fig_text_width(&FIG_TYPE_BODY_MEDIUM, m.unit);
        float x = cx - (FIG_ICON_SIZE_M + FIG_SPACE_S + wn + FIG_SPACE_XS + wu) / 2;
        fig_icon(f, m.icon, x + FIG_ICON_SIZE_M / 2, y, FIG_ICON_SIZE_M, m.c, a);
        x += FIG_ICON_SIZE_M + FIG_SPACE_S;
        fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, n, f, x + wn / 2, y, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, m.unit, f, x + wn + FIG_SPACE_XS + wu / 2, y, th->onSurfaceVariant, a);
    }
}

static void hero(const fig_xf_t *f, float a, float h) { (void)h; draw_rings(f, a); draw_summary(f, a, FIG_REF_C); }

/// Metric p's card: the count and its goal, the day by hour; its row.
static int card(int p, const char *title)
{
    metric_t m = metric(p);
    int16_t v[FIG_HEALTH_HOURS];
    char n[16], g[16], cap[28];
    int top = 1;
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) { v[i] = (int16_t)(hour(p, i) < 32000 ? hour(p, i) : 32000); if (v[i] > top) top = v[i]; }
    count(n, sizeof n, m.v);
    if (m.goal > 0) snprintf(cap, sizeof cap, "%s of %s", n, count(g, sizeof g, m.goal));
    else snprintf(cap, sizeof cap, "%s", n);
    return fig__hp_hours(P, title, cap, NULL, v, 0, top, p == STEPS ? FIG_HP_VIVID : p == KCAL ? FIG_HP_MOVE : p == EXERCISE ? FIG_HP_EXERCISE : FIG_HP_STAND);
}
static void week(const char *title, const fig_health_past_t *past, int p, int goal, fig__hp_color_t c)
{
    int16_t v[FIG_HEALTH_PAST];
    int top = goal, sum = 0, n = 0;
    for (int i = 0; i < FIG_HEALTH_PAST; i++) {
        int x = p == STEPS ? past[i].steps : p == KCAL ? past[i].kcal : past[i].active_min;
        v[i] = (int16_t)(x < 32000 ? x : 32000);
        if (v[i] > top) top = v[i];
        if (past[i].day) { sum += x; n++; }
    }
    char cap[28], b[16];
    snprintf(cap, sizeof cap, "%s avg", count(b, sizeof b, n ? sum / n : 0));
    fig__hp_week(P, title, cap, NULL, v, 0, top, goal > 0 ? goal : 0, c);
}
static void build(bool top)
{
    builtAt = fig_now();
    fig_health_past_t past[FIG_HEALTH_PAST];
    fig_health_past(&ACTIVITY_APP, past);
    int at[STAND + 1] = { 0 };
    fig__hp_begin(P, hero, FIG_REF_H - (int)FIG_SPACE_L);
    at[STEPS] = card(STEPS, "Steps");
    char a[3][16];
    if (day.dist_m >= 0) snprintf(a[0], sizeof a[0], "%d.%d", day.dist_m / 1000, day.dist_m % 1000 / 100); else snprintf(a[0], sizeof a[0], "--");
    int pct = day.steps_goal > 0 && day.steps > 0 ? (int)(100LL * day.steps / day.steps_goal) : 0, busiest = -1;
    snprintf(a[1], sizeof a[1], "%d%%", pct < 999 ? pct : 999);
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) if (day.steps_h[i] && (busiest < 0 || day.steps_h[i] > day.steps_h[busiest])) busiest = i;
    if (busiest < 0) snprintf(a[2], sizeof a[2], "--");
    else if (fig__clock_24h()) snprintf(a[2], sizeof a[2], "%d:00", busiest);
    else snprintf(a[2], sizeof a[2], "%d %s", busiest % 12 ? busiest % 12 : 12, busiest < 12 ? "AM" : "PM");
    fig__hp_figures(P, 3, (const char *const[]){ a[0], a[1], a[2] }, (const char *const[]){ "km", "of goal", "Busiest" });
    at[KCAL] = card(KCAL, "Calories");
    at[EXERCISE] = card(EXERCISE, "Exercise");
    at[STAND] = card(STAND, "Stand");
    week("Steps a day", past, STEPS, day.steps_goal, FIG_HP_VIVID);
    week("Calories a day", past, KCAL, day.kcal_goal, FIG_HP_MOVE);
    week("Exercise a day", past, EXERCISE, day.active_goal, FIG_HP_EXERCISE);
    goalsRow = fig__hp_button(P, FIG_ICON_TARGET, "Goals", true);
    fig__hp_end(P, 0, top);
    if (top && from > RINGS && from <= STAND) {              // opened from a slot: at its card
        P->L.sl.anchor = at[from]; P->L.sl.anchor_up = false; P->L.sl.anchor_edge = 130;
    }
}
static void enter(void)
{
    if (!P) P = heap_caps_calloc(1, sizeof *P, MALLOC_CAP_SPIRAM);
    if (allowed()) fig_health_today(&ACTIVITY_APP, &day);
    if (P) build(true);
    from = RINGS;
}
static void step(float dt)
{
    if (!allowed()) return;
    fig_health_today(&ACTIVITY_APP, &day);                                  // (the OS reads the records every 5 s)
    if (!P) return;
    if (fig_now() - builtAt >= 5) build(false);
    fig_list_step(&P->L, dt);
}
static void on_frame(float dt)                              // its memory given back once its screen went
{
    (void)dt;
    if (P && !fig_nav_moving() && !fig_nav_on_stack(&MAIN)) { heap_caps_free(P); P = NULL; }
}
static void draw(const fig_xf_t *f, float a)
{
    if (!allowed()) fig__hp_off(f, a, FIG_ICON_STEPS);
    else if (P) fig__hp_draw(P, f, a);
}

// ----- the goals: a blind that a tap on the page brings down (the rings and the gauge have the rim, so its button is hidden) -----
FIG_HEALTH_VALUES(G_STEPS, ACTIVITY_APP, "Steps", FIG_HEALTH_GOAL_STEPS, 3000, 4000, 5000, 6000, 7000, 8000, 10000, 12000, 15000, 20000);
FIG_HEALTH_VALUES(G_KCAL, ACTIVITY_APP, "Calories", FIG_HEALTH_GOAL_KCAL, 200, 300, 400, 500, 600, 700, 800, 1000);
FIG_HEALTH_VALUES(G_MIN, ACTIVITY_APP, "Exercise", FIG_HEALTH_GOAL_ACTIVE, 15, 20, 30, 45, 60, 90, 120);
FIG_HEALTH_VALUES(G_STAND, ACTIVITY_APP, "Stand", FIG_HEALTH_GOAL_STAND, 6, 8, 10, 12, 14);
FIG_HEALTH_VALUES(WATER, ACTIVITY_APP, "Water reminders", FIG_HEALTH_WATER, 0, 30, 60, 90, 120, 180, 240);
FIG_HEALTH_VALUES(STANDUP, ACTIVITY_APP, "Stand reminders", FIG_HEALTH_MOVE, 0, 1, 2, 3, 4);
FIG_HEALTH_VALUES(FROM, ACTIVITY_APP, "From", FIG_HEALTH_REMIND_FROM, 6, 7, 8, 9, 10, 11, 12);
FIG_HEALTH_VALUES(UNTIL, ACTIVITY_APP, "Until", FIG_HEALTH_REMIND_UNTIL, 17, 18, 19, 20, 21, 22, 23, 24);
static int set_n(void) { return 8; }
static void set_i(int i, fig_menu_item_t *o)
{
    if (i == 0) fig__health_pick(o, "Steps", FIG_HEALTH_GOAL_STEPS, &G_STEPS);
    else if (i == 1) fig__health_pick(o, "Calories", FIG_HEALTH_GOAL_KCAL, &G_KCAL);
    else if (i == 2) fig__health_pick(o, "Exercise", FIG_HEALTH_GOAL_ACTIVE, &G_MIN);
    else if (i == 3) fig__health_pick(o, "Stand", FIG_HEALTH_GOAL_STAND, &G_STAND);
    else if (i == 5) fig__health_pick(o, "Water reminders", FIG_HEALTH_WATER, &WATER);
    else if (i == 6) fig__health_pick(o, "From", FIG_HEALTH_REMIND_FROM, &FROM);
    else if (i == 7) fig__health_pick(o, "Until", FIG_HEALTH_REMIND_UNTIL, &UNTIL);
    else { fig__health_pick(o, "Stand reminders", FIG_HEALTH_MOVE, &STANDUP); o->apart = true; }
}
static const fig_menu_t SETTINGS = { .app = &ACTIVITY_APP, .title = "Goals", .count = set_n, .item = set_i };
static const fig_top_bar_t *bar(void)
{
    static const fig_top_bar_t B = { .n = 1, .slot = { { .kind = FIG_SLOT_BLIND, .icon = FIG_ICON_TARGET, .label = "Goals", .menu = &SETTINGS } }, .hidden = 1 };
    return allowed() ? &B : NULL;
}
static void tap(float x, float y)
{
    if (!P || !allowed()) return;
    int i = fig__hp_hit(P, x, y);
    if (i != 0 && i != goalsRow) return;
    fig_sfx(FIG_SFX_CLICK);
    fig_top_bar_open(bar(), 0);
}
static void press(float x, float y, bool down) { if (P) fig_list_press(&P->L, x, y, down); }
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return P && allowed() && fig_list_drag(&P->L, p, axis, dy); }

static const fig_screen_t MAIN = { .name = "activity", .app = &ACTIVITY_APP, .enter = enter, .step = step, .draw = draw,
                                   .press = press, .tap = tap, .top_bar = bar, .drag = drag };

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

// ----- the face: steps and calories (toward their goals where the slot has a ring), distance -----
static bool today(fig_comp_data_t *d, int icon, fig_health_day_t *t)
{
    d->icon = icon;
    return allowed() && fig_health_today(&ACTIVITY_APP, t) == FIG_OK;       // (false: "--"; a tap opens the app)
}
static bool amount(fig_comp_data_t *d, int v, int goal, const char *unit)      // (no unit drawn: the icon says it, and five digits fill a slot)
{
    if (v < 0) return false;
    if (v < 10000) count(d->text, sizeof d->text, v);
    else snprintf(d->text, sizeof d->text, "%d.%dk", v / 1000, v % 1000 / 100);
    d->max = goal > 0 ? goal : 1;
    d->value = goal > 0 ? v : 0;
    snprintf(d->desc, sizeof d->desc, "%d %s", v, unit);
    return true;
}
static bool steps_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    fig_health_day_t t;
    return today(d, FIG_ICON_STEPS, &t) && amount(d, t.steps, t.steps_goal, "steps");
}
static bool kcal_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    fig_health_day_t t;
    return today(d, FIG_ICON_FIRE, &t) && amount(d, t.kcal, t.kcal_goal, "kcal");
}
static bool dist_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    fig_health_day_t t;
    if (!today(d, FIG_ICON_STRAIGHTEN, &t) || t.dist_m < 0) return false;
    snprintf(d->text, sizeof d->text, "%d.%d", t.dist_m / 1000, t.dist_m % 1000 / 100);
    snprintf(d->title, sizeof d->title, "km");
    snprintf(d->desc, sizeof d->desc, "%s km", d->text);
    return true;
}
static void open_steps(void) { from = STEPS; on_open(); }                   // (the distance is on its page)
static void open_kcal(void) { from = KCAL; on_open(); }

// ----- Wear OS Activity Live Tile (stack only, 0 B .bss) -----
static void activity_tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_health_day_t t;
    memset(&t, 0, sizeof t);
    bool ok = allowed() && fig_health_today(&ACTIVITY_APP, &t) == FIG_OK;
    int steps = ok && t.steps >= 0 ? t.steps : -1;
    int goal = ok && t.steps_goal > 0 ? t.steps_goal : 8000;
    float frac = steps > 0 ? (float)steps / (float)goal : 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    int pct = steps > 0 ? (int)(frac * 100.0f + 0.5f) : 0;

    float cx = FIG_X(f, FIG_REF_C), cy = FIG_Y(f, 200.0f);
    float r = 82.0f * f->k, w = 11.0f * f->k;
    gauge(cx, cy, r, w, -FIG_PI / 2, 2 * FIG_PI, frac, fig_color_dim(th->vivid, FIG_RING_TRACK), th->vivid, a);

    char num[16], goal_s[16], sub[40], p1[24], p2[24];
    fig_icon(f, FIG_ICON_STEPS, FIG_REF_C, 156.0f, 30.0f, th->vivid, a);
    fig_text_mid(&FIG_TYPE_TITLE_LARGE, count(num, sizeof num, steps), f, FIG_REF_C, 198.0f, th->onSurface, a);
    if (!allowed()) {
        snprintf(sub, sizeof sub, "Health off");
    } else if (steps >= 0) {
        snprintf(sub, sizeof sub, "%d%%", pct);
    } else {
        snprintf(sub, sizeof sub, "of %s", count(goal_s, sizeof goal_s, goal));
    }
    fig_text_mid(&FIG_TYPE_BODY_SMALL, sub, f, FIG_REF_C, 232.0f, th->onSurfaceVariant, a);

    // Compact dark pills below the ring: Calories & Distance/Active min
    if (ok && t.kcal >= 0) snprintf(p1, sizeof p1, "%d kcal", t.kcal);
    else snprintf(p1, sizeof p1, "-- kcal");
    if (ok && t.dist_m > 0) snprintf(p2, sizeof p2, "%d.%d km", t.dist_m / 1000, (t.dist_m % 1000) / 100);
    else if (ok && t.active_min >= 0) snprintf(p2, sizeof p2, "%d min", t.active_min);
    else snprintf(p2, sizeof p2, "-- min");

    fig_rrect(f, 70.0f, 298.0f, 156.0f, 40.0f, 20.0f, th->surfaceContainer, a);
    fig_icon(f, FIG_ICON_FIRE, 92.0f, 318.0f, 20.0f, th->ringMove, a);
    fig_text_mid(&FIG_TYPE_BODY_SMALL, p1, f, 160.0f, 318.0f, th->onSurface, a);

    fig_rrect(f, 240.0f, 298.0f, 156.0f, 40.0f, 20.0f, th->surfaceContainer, a);
    fig_icon(f, FIG_ICON_EXERCISE, 262.0f, 318.0f, 20.0f, th->ringExercise, a);
    fig_text_mid(&FIG_TYPE_BODY_SMALL, p2, f, 330.0f, 318.0f, th->onSurface, a);
}
static const char *activity_tile_button(int *icon) { *icon = FIG_ICON_STEPS; return "Open"; }
static const fig_tile_t ACTIVITY_TILE = { .title = "Activity", .draw = activity_tile_draw, .button = activity_tile_button };

#define COUNTED (FIG_COMP_T(FIG_COMP_RANGED_VALUE) | FIG_COMP_T(FIG_COMP_SHORT_TEXT))
static const fig_comp_provider_t C_STEPS = { .id = "activity.steps", .name = "Steps", .types = COUNTED, .get = steps_get, .on_tap = open_steps };
static const fig_comp_provider_t C_DIST = { .id = "activity.dist", .name = "Distance", .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = dist_get, .on_tap = open_steps };
static const fig_comp_provider_t C_KCAL = { .id = "activity.kcal", .name = "Calories", .types = COUNTED, .get = kcal_get, .on_tap = open_kcal };
static const fig_comp_provider_t *const ACTIVITY_COMPS[] = { &C_STEPS, &C_DIST, &C_KCAL, NULL };

extern const fig_app_icon_t ACTIVITY_ICON;     // activity_icon.c (tools/gen-app-icons.py, design/round-shell/icons/activity.svg)
const fig_app_t ACTIVITY_APP = {
    .id = "activity", .name = "Activity", .icon = FIG_ICON_STEPS, .icon_image = &ACTIVITY_ICON, .seed = 0xF3AE07,
    .needs = FIG_HW_HEALTH, .on_frame = on_frame, .on_open = on_open, .tile = &ACTIVITY_TILE, .complications = ACTIVITY_COMPS,
};
