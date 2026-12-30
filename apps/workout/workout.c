// Workouts: ten kinds, a goal, the time, heart rate, steps and calories. A workout is state, not a screen: it goes on
// with the screen off and behind other apps, shows as the face's ongoing chip, and is ended only by Finish. The fall
// watch and the emergency call are sos.c's. The lists' memory goes with their screens.
#include "workout.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../components/figos/core/companion.h"
#include "../../components/figos/ui/phone_ui.h"
#include "esp_heap_caps.h"
#include "fig_dialog.h"
#include "fig_err.h"
#include "fig_health.h"
#include "fig_hw.h"
#include "fig_list.h"
#include "fig_store.h"
#include "figos.h"
#include "sos.h"

#define C FIG_REF_C
#define NTYPES 10
#define NGOALS 11
enum { R_AUTO = 1 + NTYPES, R_FALL, R_SOS, R_LAST, PICK_ROWS };
#define GOAL_ROWS (1 + NGOALS)
#define STEP_M 0.75f

static const struct { const char *name; int icon; float kcal_min; } TYPES[NTYPES] = {
    { "Outdoor run", FIG_ICON_EXERCISE, 10.5f }, { "Treadmill", FIG_ICON_EXERCISE, 9.5f }, { "Walk", FIG_ICON_STEPS, 4.2f },
    { "Outdoor cycle", FIG_ICON_FIRE, 8.2f }, { "Indoor cycle", FIG_ICON_FIRE, 7.6f }, { "Strength", FIG_ICON_HEART, 5.8f },
    { "HIIT", FIG_ICON_BOLT, 11.4f }, { "Football", FIG_ICON_EXERCISE, 9.2f }, { "Pool swim", FIG_ICON_SPO2, 8.8f },
    { "Free training", FIG_ICON_BOLT, 6.5f },
};
enum { G_OPEN, G_TIME, G_KCAL, G_DIST };
static const struct { const char *label; uint8_t kind; uint16_t target; } GOALS[NGOALS] = {
    { "Open goal", G_OPEN, 0 }, { "15 min", G_TIME, 900 }, { "30 min", G_TIME, 1800 }, { "45 min", G_TIME, 2700 },
    { "60 min", G_TIME, 3600 }, { "200 kcal", G_KCAL, 200 }, { "400 kcal", G_KCAL, 400 }, { "600 kcal", G_KCAL, 600 },
    { "2 km", G_DIST, 2000 }, { "5 km", G_DIST, 5000 }, { "10 km", G_DIST, 10000 },
};

typedef struct {
    fig_list_t L, GL;
    fig_button_t b[PICK_ROWS];
    char last[64];
    bool down;
} ui_t;
static ui_t *W;

static struct {                          // the workout that runs
    bool active, paused;
    uint8_t type, goal;
    int chip, base, before;              // steps: the day's when it (re)started, and those of the stretches before a pause
    double t0, ran;                      // seconds: when this stretch began, the stretches before it
} R = { .chip = -1 };
static struct { bool on; double next; int steps, fast; double said; } A;      // the workout that starts itself

static int day_steps(void)
{
    fig_health_day_t d;
    return fig_health_today(&WORKOUT_APP, &d) == FIG_OK && d.steps > 0 ? d.steps : 0;
}
static double elapsed(void) { return R.ran + (R.active && !R.paused ? fig_now() - R.t0 : 0); }
static int steps(void) { int s = R.before + (R.paused ? 0 : day_steps() - R.base); return s > 0 ? s : 0; }
static int kcal(void) { return (int)((float)steps() * 0.045f + (float)elapsed() / 60 * TYPES[R.type].kcal_min); }
static int bpm(void) { fig_hr_t h; return fig_hr_get(&WORKOUT_APP, &h) && h.worn ? h.bpm : 0; }

static float progress(void)              // of the goal, < 0: none
{
    float t = GOALS[R.goal].target;
    switch (GOALS[R.goal].kind) {
    case G_TIME: return (float)elapsed() / t;
    case G_KCAL: return (float)kcal() / t;
    case G_DIST: return (float)steps() * STEP_M / t;
    default: return -1;
    }
}

static bool ui(void) { if (!W) W = heap_caps_calloc(1, sizeof *W, MALLOC_CAP_SPIRAM); return W != NULL; }

static void last_read(void)
{
    char v[64] = "";
    int n = 0, t, s, st, k;
    snprintf(W->last, sizeof W->last, "None yet");
    if (fig_store_get(&WORKOUT_APP, "last", v, sizeof v - 1, &n) != FIG_OK || sscanf(v, "%d|%d|%d|%d", &t, &s, &st, &k) != 4 || t < 0 || t >= NTYPES) return;
    snprintf(W->last, sizeof W->last, "%s \xC2\xB7 %d:%02d", TYPES[t].name, s / 60, s % 60);
}

// ----- the workout -----

static void run_begin(int goal)
{
    R.active = true; R.paused = false; R.goal = (uint8_t)goal;
    R.ran = 0; R.before = 0; R.t0 = fig_now(); R.base = day_steps();
    fig_hr_start(&WORKOUT_APP);
    R.chip = fig_ongoing_start(&WORKOUT_APP, &(fig_ongoing_t){ .icon = TYPES[R.type].icon, .progress = progress(), .status = TYPES[R.type].name });
}
static void run_pause(void)
{
    if (R.paused) { R.t0 = fig_now(); R.base = day_steps(); R.paused = false; }
    else { R.ran = elapsed(); R.before = steps(); R.paused = true; }
}
static void run_finish(void)
{
    char v[64];
    int n = snprintf(v, sizeof v, "%d|%d|%d|%d|%d", R.type, (int)elapsed(), steps(), kcal(), bpm());
    fig_store_put(&WORKOUT_APP, "last", v, n);
    R.active = false;
    fig_hr_stop(&WORKOUT_APP);
    fig_ongoing_end(R.chip);
    R.chip = -1;
}

static void run_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    int s = (int)elapsed(), hr = bpm(), st = steps();
    float p = progress();
    if (p >= 0) {
        fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), 220 * f->k, FIG_STROKE_TRACK * f->k, 0, 2 * FIG_PI, th->surfaceContainerHigh, a);
        p = p > 1 ? 1 : p;
        if (p > 0) fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), 220 * f->k, FIG_STROKE_TRACK * f->k, -FIG_PI / 2, -FIG_PI / 2 + 2 * FIG_PI * p, th->primary, a);
    }
    fig__phone_line(&FIG_TYPE_TITLE_SMALL, R.paused ? "Paused" : TYPES[R.type].name, f, C, 76, 280, th->primary, a);
    char v[3][16];
    if (s < 3600) snprintf(v[0], sizeof v[0], "%d:%02d", s / 60, s % 60);
    else snprintf(v[0], sizeof v[0], "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    fig_text_mid(s < 3600 ? &FIG_TYPE_NUMERAL_LARGE : &FIG_TYPE_NUMERAL_MEDIUM, v[0], f, C, 162, R.paused ? th->onSurfaceVariant : th->onSurface, a);
    if (R.paused) {
        fig__phone_action(f, a, "Finish", W && W->down);
        return;
    }
    bool far = GOALS[R.goal].kind == G_DIST;
    if (hr) snprintf(v[0], sizeof v[0], "%d", hr); else strcpy(v[0], "--");
    if (far) snprintf(v[1], sizeof v[1], "%.2f", (double)((float)st * STEP_M / 1000)); else snprintf(v[1], sizeof v[1], "%d", st);
    snprintf(v[2], sizeof v[2], "%d", kcal());
    static const char *const ZONE[5] = { "Easy", "Easy", "Burn", "Cardio", "Peak" };
    const char *u[3] = { hr ? ZONE[fig_health_zone(hr)] : "bpm", far ? "km" : "Steps", "kcal" };
    const fig_color_t c[3] = { th->ringMove, th->ringExercise, th->ringStand };
    for (int i = 0; i < 3; i++) {
        float x = C + (float)(i - 1) * 128;
        fig__phone_line(&FIG_TYPE_TITLE_LARGE, v[i], f, x, 262, 124, i ? th->onSurface : hr ? c[0] : th->onSurfaceVariant, a);
        fig__phone_line(&FIG_TYPE_LABEL_SMALL, u[i], f, x, 304, 120, th->onSurfaceVariant, a);
    }
}
static bool on_finish(float x, float y) { return R.paused && fig__phone_action_hit(x, y); }
static void run_press(float x, float y, bool d) { if (W) W->down = d && on_finish(x, y); }
static void run_tap(float x, float y)
{
    if (!on_finish(x, y)) return;
    run_finish();
    fig_nav_jump(NULL);
    fig_confirm_show(true, "Saved", &WORKOUT_APP);
}
static const char *run_edge(int *icon, bool *tonal) { (void)icon; *tonal = !R.paused; return R.paused ? "Resume" : "Pause"; }
static const fig_screen_t RUN = { .name = "workout-run", .app = &WORKOUT_APP, .draw = run_draw, .press = run_press, .tap = run_tap,
                                  .edge_action = run_edge, .edge_tap = run_pause };

// ----- the goal -----

static void lay(fig_list_t *L, int n, fig_item_fn draw)
{
    L->n = n;
    L->draw = draw;
    L->h[0] = FIG_LIST_HEADER_H; L->w[0] = FIG_LIST_HEADER_W; L->r0[0] = 0;
    for (int i = 1; i < n; i++) { L->h[i] = FIG_PHONE_ROW_H; L->w[i] = FIG_ROW_W; L->r0[i] = FIG_RADIUS_L; }
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void goal_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    static const int IC[] = { FIG_ICON_BOLT, FIG_ICON_SCHEDULE, FIG_ICON_FIRE, FIG_ICON_STRAIGHTEN };
    (void)L;
    if (i == 0) { fig_list_header(f, a, "Goal", w / 2, 32); return; }
    fig_button_t b = { .icon = IC[GOALS[i - 1].kind], .label = GOALS[i - 1].label, .kind = i == 1 ? FIG_BTN_TONAL : FIG_BTN_CONTAINER };
    fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
}
static void goal_enter(void) { if (ui()) lay(&W->GL, GOAL_ROWS, goal_row); }
static void goal_step(float dt) { if (W) fig_list_step(&W->GL, dt); }
static void goal_draw(const fig_xf_t *f, float a) { if (W) fig_list_draw(&W->GL, f, a); }
static void goal_press(float x, float y, bool d) { if (W) fig_list_press(&W->GL, x, y, d); }
static bool goal_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return W && fig_list_drag(&W->GL, p, axis, dy); }
static void goal_tap(float x, float y)
{
    int i = W ? fig_list_hit(&W->GL, x, y) : 0;
    if (i < 1) return;
    fig_sfx(FIG_SFX_START);
    run_begin(i - 1);
    fig_nav_push(&RUN, FIG_ENTER_PUSH);
}
static const fig_screen_t GOAL = { .name = "workout-goal", .app = &WORKOUT_APP, .enter = goal_enter, .step = goal_step, .draw = goal_draw,
                                   .press = goal_press, .tap = goal_tap, .drag = goal_drag };

// ----- what to do -----

static void pick_fill(void)
{
    for (int i = 0; i < NTYPES; i++) W->b[1 + i] = (fig_button_t){ .icon = TYPES[i].icon, .label = TYPES[i].name, .kind = FIG_BTN_CONTAINER };
    W->b[R_AUTO] = (fig_button_t){ .icon = FIG_ICON_BOLT, .label = "Auto-detect", .sub = "Ask when I'm moving", .kind = FIG_BTN_CONTAINER,
                                   .trailing = A.on ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    W->b[R_FALL] = (fig_button_t){ .icon = FIG_ICON_WATCH, .label = "Fall detection", .sub = "Calls for help", .kind = FIG_BTN_CONTAINER,
                                   .trailing = sos_watching() ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    W->b[R_SOS] = (fig_button_t){ .icon = FIG_ICON_SMARTPHONE, .label = "Emergency call", .sub = "Your phone calls", .kind = FIG_BTN_CONTAINER };
    W->b[R_LAST] = (fig_button_t){ .icon = FIG_ICON_SCHEDULE, .label = "Last workout", .sub = W->last, .kind = FIG_BTN_CONTAINER };
}
static void pick_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    if (i == 0) { fig_list_header(f, a, "Workout", w / 2, 32); return; }
    fig_button_draw(f, a, &W->b[i], 0, 0, w, h, r, 1, pressed);
}
static void pick_enter(void)
{
    if (!ui()) return;
    last_read();
    pick_fill();
    lay(&W->L, PICK_ROWS, pick_row);
}
static void pick_step(float dt) { if (W) fig_list_step(&W->L, dt); }
static void pick_draw(const fig_xf_t *f, float a) { if (W) fig_list_draw(&W->L, f, a); }
static void pick_press(float x, float y, bool d) { if (W) fig_list_press(&W->L, x, y, d); }
static bool pick_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return W && fig_list_drag(&W->L, p, axis, dy); }
static void pick_tap(float x, float y)
{
    int i = W ? fig_list_hit(&W->L, x, y) : 0;
    if (i < 1 || i == R_LAST) return;
    fig_sfx(FIG_SFX_CLICK);
    if (i <= NTYPES) { R.type = (uint8_t)(i - 1); fig_nav_push(&GOAL, FIG_ENTER_PUSH); return; }
    if (i == R_AUTO) { A.on = !A.on; fig_store_put(&WORKOUT_APP, "autodetect", A.on ? "1" : "0", 1); }
    else if (i == R_FALL) sos_watch(!sos_watching());
    else sos_call();
    pick_fill();
}
static const fig_screen_t PICK = { .name = "workout", .app = &WORKOUT_APP, .enter = pick_enter, .step = pick_step, .draw = pick_draw,
                                   .press = pick_press, .tap = pick_tap, .drag = pick_drag };

// ----- the app -----

static void open_run(void *ctx) { (void)ctx; if (R.active) fig_nav_push(&RUN, FIG_ENTER_PUSH); else fig_nav_push(&PICK, FIG_ENTER_PUSH); }
static void on_open(void) { open_run(NULL); }

static void auto_detect(double t)
{
    if (!A.on || R.active || t < A.next || !fig_has(FIG_HW_HEALTH)) return;
    bool late = t - A.next > 20;         // (the screen was off: what came meanwhile isn't one stretch)
    A.next = t + 10;
    int n = day_steps(), d = n - A.steps;
    A.steps = n;
    if (late || d == n) { A.fast = 0; return; }
    A.fast = d >= 18 ? A.fast + 1 : 0;
    if (A.fast < 2 || (A.said > 0 && t - A.said < 900)) return;
    A.fast = 0; A.said = t;
    fig_notify(&WORKOUT_APP, "Working out?", "Tap to track it", open_run, NULL);
}

static void on_frame(float dt)
{
    (void)dt;
    double t = fig_now();
    static int shown;                    // the chip's ring: once a second at most
    if (R.active && (int)t != shown) { shown = (int)t; fig_ongoing_update(R.chip, progress(), NULL); }
    auto_detect(t);
    sos_frame();
    if (!W || fig_nav_moving() || fig_nav_on_stack(&PICK) || fig_nav_on_stack(&GOAL) || fig_nav_on_stack(&RUN)) return;
    heap_caps_free(W);
    W = NULL;
}
static void on_start(void)
{
    char v = '1';
    int n = 0;
    A.on = fig_store_get(&WORKOUT_APP, "autodetect", &v, 1, &n) != FIG_OK || v != '0';
    sos_start();
}

// ----- the tile: three workouts a tap away; while one runs, its time -----

static const uint8_t QUICK[3] = { 0, 2, 9 };       // a run, a walk, free training
static const char *const QUICK_NAME[3] = { "Run", "Walk", "Free" };
#define TILE_X(i) (C + ((i) - 1) * 124.0f)
static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (R.active) {
        char b[24];
        const int s = (int)elapsed();
        if (s >= 3600) snprintf(b, sizeof b, "%d:%02d", s / 3600, s / 60 % 60); else snprintf(b, sizeof b, "%d min", s / 60);
        fig_text_mid(&FIG_TYPE_NUMERAL_MEDIUM, b, f, C, 178, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_BODY_LARGE, R.paused ? "Paused" : TYPES[R.type].name, f, C, 244, th->onSurfaceVariant, a);
        return;
    }
    for (int i = 0; i < 3; i++) {
        fig_circle(f, TILE_X(i), 190, 52, i ? th->surfaceContainerHigh : th->primaryContainer, a);
        fig_icon(f, TYPES[QUICK[i]].icon, TILE_X(i), 190, FIG_ICON_SIZE_L, i ? th->primary : th->onPrimaryContainer, a);
        fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, QUICK_NAME[i], f, TILE_X(i), 272, th->onSurface, a);
    }
}
static void tile_tap(float x, float y)
{
    const int i = !R.active && y > 130 && y < 300 ? (int)floorf((x - C) / 124.0f + 1.5f) : -1;
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_open_from(i >= 0 && i < 3 ? TILE_X(i) : C, 190, 52);
    if (i < 0 || i > 2) { open_run(NULL); return; }
    R.type = QUICK[i];
    if (ui()) fig_nav_push(&GOAL, FIG_ENTER_PUSH);
}
static const char *tile_button(int *icon) { (void)icon; return R.active ? "Open" : "All"; }
static const fig_tile_t TILE = { .draw = tile_draw, .tap = tile_tap, .button = tile_button, .extra = true };

const fig_app_t WORKOUT_APP = { .id = "workout", .name = "Workout", .icon = FIG_ICON_EXERCISE, .seed = 0xFA674F, .needs = FIG_HW_HEART | FIG_HW_HEALTH,
                                .on_start = on_start, .on_open = on_open, .on_frame = on_frame, .tile = &TILE };
