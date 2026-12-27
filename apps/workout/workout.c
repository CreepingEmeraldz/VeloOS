// Wear OS Workout tracker (10 sport modes, goal picker, live HR zones, FSTORE persistence)
// + real 2-stage Fall Detection (accelerometer via board_accel, OFF by default)
// + mandatory 25s Emergency SOS countdown emitting R1F (PSRAM-only, 4 B .bss on ARM).
#include "workout.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../components/figos/core/board.h"
#include "esp_heap_caps.h"
#include "fig_dialog.h"
#include "fig_hw.h"
#include "fig_list.h"
#include "../../components/figos/sys/fig_notify.h"
#include "fig_store.h"
#include "figos.h"
#include "../../components/figos/ui/widgets.h"

#define NTYPES 10
#define NGOALS 11
#define PICK_ROWS (1 + NTYPES + 4)   // 0:hdr, 1..10:sports, 11:auto-detect, 12:fall-detect, 13:Test SOS, 14:last
#define GOAL_ROWS (1 + NGOALS)       // 0:hdr, 1..11:goals
#define SOS_COUNTDOWN_S 25.0f

typedef struct { const char *name; int icon; float kcal_min; } wtype_t;
static const wtype_t WTYPES[NTYPES] = {
    { "Outdoor Run",    FIG_ICON_EXERCISE, 10.5f },
    { "Treadmill",      FIG_ICON_EXERCISE,  9.5f },
    { "Walk",           FIG_ICON_STEPS,     4.2f },
    { "Outdoor Cycle",  FIG_ICON_FIRE,      8.2f },
    { "Indoor Cycle",   FIG_ICON_FIRE,      7.6f },
    { "Strength / Gym", FIG_ICON_HEART,     5.8f },
    { "HIIT",           FIG_ICON_BOLT,     11.4f },
    { "Football",       FIG_ICON_EXERCISE,  9.2f },
    { "Pool Swim",      FIG_ICON_SPO2,      8.8f },
    { "Free Training",  FIG_ICON_BOLT,      6.5f },
};

enum { G_OPEN = 0, G_TIME = 1, G_KCAL = 2, G_DIST = 3 };
typedef struct { const char *label; uint8_t kind; uint16_t target; } wgoal_t;
static const wgoal_t WGOALS[NGOALS] = {
    { "Open goal", 0,    0 },
    { "15 min",    1,  900 },
    { "30 min",    1, 1800 },
    { "45 min",    1, 2700 },
    { "60 min",    1, 3600 },
    { "200 kcal",  2,  200 },
    { "400 kcal",  2,  400 },
    { "600 kcal",  2,  600 },
    { "2 km",      3, 2000 },
    { "5 km",      3, 5000 },
    { "10 km",     3, 10000 },
};

typedef struct {
    fig_list_t L;
    fig_list_t GL;
    fig_button_t b[PICK_ROWS];
    fig_button_t gb[GOAL_ROWS];
    char last_sub[64];
    bool auto_detect;
    bool fall_detect;
    bool loaded;
    // active session state
    bool active;
    bool paused;
    int type;
    int goal_idx;
    float elapsed;
    int steps_base;
    int steps_now;
    int hr_now;
    int kcal_now;
    int down_btn;
    // auto-detect state
    double next_poll;
    int prev_steps;
    int fast_windows;
    double last_prompt;
    // 2-stage fall detection state (real board_accel)
    double next_imu;
    double impact_t;
    double still_t;
    // SOS countdown state
    bool sos_active;
    uint8_t sos_kind;   // 0x10 = fall, 0x11 = manual
    float sos_rem;
    double sos_vib_at;
    int sos_down;
} workout_ui_t;

static workout_ui_t *W;

static void load_prefs(void)
{
    if (!W || W->loaded) return;
    W->loaded = true;
    char v[4] = "";
    int n = 0;
    if (fig_store_get(&WORKOUT_APP, "autodetect", v, (int)sizeof v - 1, &n) == FIG_OK && n > 0) {
        W->auto_detect = (v[0] == '1');
    } else {
        W->auto_detect = true;
    }
    if (fig_store_get(&WORKOUT_APP, "falldetect", v, (int)sizeof v - 1, &n) == FIG_OK && n > 0) {
        W->fall_detect = (v[0] == '1');
    } else {
        W->fall_detect = false;   // OFF by default until user enables
    }
    char last[64] = "";
    if (fig_store_get(&WORKOUT_APP, "last", last, (int)sizeof last - 1, &n) == FIG_OK && n > 0) {
        last[n] = 0;
        int t = 0, sec = 0, steps = 0, kcal = 0, hr = 0;
        if (sscanf(last, "%d|%d|%d|%d|%d", &t, &sec, &steps, &kcal, &hr) >= 4 && t >= 0 && t < NTYPES) {
            snprintf(W->last_sub, sizeof W->last_sub, "%s \xC2\xB7 %d:%02d \xC2\xB7 %d kcal",
                     WTYPES[t].name, sec / 60, sec % 60, kcal);
        } else {
            snprintf(W->last_sub, sizeof W->last_sub, "No workout yet");
        }
    } else {
        snprintf(W->last_sub, sizeof W->last_sub, "No workout yet");
    }
}

static void workout_ensure(void)
{
    if (!W) {
        W = heap_caps_calloc(1, sizeof *W, MALLOC_CAP_SPIRAM);
        if (W) {
            W->down_btn = -1;
            W->sos_down = -1;
        }
    }
    load_prefs();
}

static int read_steps(void)
{
    fig_health_day_t d;
    memset(&d, 0, sizeof d);
    if (fig_has(FIG_HW_HEALTH) && board_health(&d, NULL) && d.steps >= 0) return d.steps;
    return 0;
}

static int read_hr(void)
{
    bool worn = false;
    if (fig_has(FIG_HW_HEART)) {
        int bpm = board_hr_read(&worn);
        if (bpm > 0) return bpm;
    }
    fig_health_day_t d;
    memset(&d, 0, sizeof d);
    if (fig_has(FIG_HW_HEALTH) && board_health(&d, NULL) && d.hr_last > 0) return d.hr_last;
#ifdef HOST
    return 138;   // Cardio zone preview on simulator
#else
    return 0;
#endif
}

static void draw_centered(const fig_text_style_t *st, const char *s, const fig_xf_t *f,
                          float cx, float cy, float max_w, fig_color_t c, float a)
{
    const fig_text_layer_t *l = fig_text_layer(st, s, max_w, 1, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, cx - l->box_w * 0.5f, cy - l->box_h * 0.5f, c, a);
}

static const char *hr_zone_name(int bpm, uint32_t *color_out)
{
    if (bpm <= 0)    { *color_out = 0x6B7280u; return "HR --"; }
    if (bpm < 115)   { *color_out = 0x4FC3F7u; return "Warmup"; }
    if (bpm < 135)   { *color_out = 0x34A853u; return "Fat Burn"; }
    if (bpm < 160)   { *color_out = 0xFF9F43u; return "Cardio"; }
    *color_out = 0xEA4335u;
    return "Peak";
}

// ----- Emergency SOS / Fall Detection Countdown Screen (25 s) -----
static void sos_fire(void)
{
    if (!W) return;
    uint8_t kind = W->sos_kind ? W->sos_kind : 0x11;
    W->sos_active = false;
    int rc = board_sos_send(kind);
    fig_vibrate(120, 0.85f);
    fig_nav_back();
    if (rc == FIG_OK) fig_confirm_show(true, "SOS sent", NULL);
    else fig_confirm_show(false, "Phone offline", NULL);
}

static void sos_enter(void)
{
    workout_ensure();
    if (!W) return;
    W->sos_active = true;
    W->sos_rem = SOS_COUNTDOWN_S;
    W->sos_vib_at = fig_now();
    W->sos_down = -1;
    fig_vibrate(80, 0.8f);
}

static void sos_step(float dt)
{
    if (!W || !W->sos_active) return;
    W->sos_rem -= dt;
    double now = fig_now();
    if (now - W->sos_vib_at >= 2.0) {
        W->sos_vib_at = now;
        fig_vibrate(60, 0.7f);
    }
    if (W->sos_rem <= 0.0f) {
        W->sos_rem = 0.0f;
        sos_fire();
    }
}

static void sos_draw(const fig_xf_t *f, float a)
{
    if (!W) return;
    fig_color_t red = fig_hex(0xEA4335u);
    fig_rrect(f, 0, 0, FIG_REF_W, FIG_REF_H, 0, fig_hex(0x000000u), a);
    fig_gfx_arc(FIG_X(f, 233.0f), FIG_Y(f, 233.0f), 220.0f * f->k, 8.0f * f->k, 0, 2 * FIG_PI, red, a * 0.85f);

    draw_centered(&FIG_TYPE_TITLE_SMALL, W->sos_kind == 0x10 ? "FALL DETECTED" : "EMERGENCY SOS",
                  f, 233.0f, 88.0f, 290.0f, red, a);

    char num[16];
    int sec = (int)ceilf(W->sos_rem);
    if (sec < 0) sec = 0;
    snprintf(num, sizeof num, "%d", sec);
    draw_centered(&FIG_TYPE_NUMERAL_LARGE, num, f, 233.0f, 168.0f, 220.0f, fig_hex(0xFFFFFFu), a);
    draw_centered(&FIG_TYPE_BODY_SMALL, "Sending SOS in seconds", f, 233.0f, 228.0f, 280.0f, fig_hex(0xD0D7DEu), a);

    // Large I'm OK (Cancel) button
    fig_color_t ok_bg = W->sos_down == 0 ? fig_hex(0x2E7D32u) : fig_hex(0x34A853u);
    fig_rrect(f, 78.0f, 264.0f, 310.0f, 64.0f, 32.0f, ok_bg, a);
    draw_centered(&FIG_TYPE_TITLE_SMALL, "I'm OK (Cancel)", f, 233.0f, 296.0f, 280.0f, fig_hex(0xFFFFFFu), a);

    // Secondary Call Now button
    fig_color_t call_bg = W->sos_down == 1 ? fig_hex(0xB71C1Cu) : fig_hex(0xEA4335u);
    fig_rrect(f, 128.0f, 342.0f, 210.0f, 52.0f, 26.0f, call_bg, a);
    draw_centered(&FIG_TYPE_LABEL_LARGE, "Call Now", f, 233.0f, 368.0f, 190.0f, fig_hex(0xFFFFFFu), a);
}

static int sos_hit(float x, float y)
{
    if (x >= 78 && x <= 388 && y >= 264 && y <= 328) return 0;
    if (x >= 128 && x <= 338 && y >= 342 && y <= 394) return 1;
    return -1;
}
static void sos_press(float x, float y, bool d) { if (W) W->sos_down = d ? sos_hit(x, y) : -1; }
static void sos_tap(float x, float y)
{
    if (!W) return;
    int h = sos_hit(x, y);
    if (h == 0) {
        W->sos_active = false;
        fig_sfx(FIG_SFX_CLICK);
        fig_nav_back();
    } else if (h == 1) {
        sos_fire();
    }
}
static bool sos_top_press(void)
{
    if (W) W->sos_active = false;
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_back();
    return true;
}
static const fig_screen_t FIG_SCREEN_SOS = {
    .name = "sos",
    .app = &WORKOUT_APP,
    .time = true,
    .enter = sos_enter,
    .step = sos_step,
    .draw = sos_draw,
    .press = sos_press,
    .tap = sos_tap,
    .top_press = sos_top_press,
};

// ----- Live Workout Session Screen -----
static void run_enter(void)
{
    workout_ensure();
    if (!W) return;
    W->active = true;
    W->paused = false;
    W->elapsed = 0;
    W->steps_base = read_steps();
    W->steps_now = 0;
    W->kcal_now = 0;
    W->hr_now = read_hr();
    W->down_btn = -1;
    if (fig_has(FIG_HW_HEART)) board_hr_power(true);
}

static void run_finish(void)
{
    if (!W) return;
    if (fig_has(FIG_HW_HEART)) board_hr_power(false);
    int sec = (int)W->elapsed;
    char rec[64];
    int n = snprintf(rec, sizeof rec, "%d|%d|%d|%d|%d", W->type, sec, W->steps_now, W->kcal_now, W->hr_now);
    if (n > 0) fig_store_put(&WORKOUT_APP, "last", rec, n);
    snprintf(W->last_sub, sizeof W->last_sub, "%s \xC2\xB7 %d:%02d \xC2\xB7 %d kcal",
             WTYPES[W->type].name, sec / 60, sec % 60, W->kcal_now);
    W->active = false;
    W->paused = false;
    fig_sfx(FIG_SFX_SUCCESS);
    fig_nav_back();
    fig_confirm_show(true, "Workout saved", NULL);
}

static void run_step(float dt)
{
    if (!W || !W->active || W->paused) return;
    W->elapsed += dt;
    int s = read_steps() - W->steps_base;
    if (s > 0) W->steps_now = s;
    W->hr_now = read_hr();
    W->kcal_now = (int)(W->steps_now * 0.045f + (W->elapsed / 60.0f) * WTYPES[W->type].kcal_min);
}

static void run_draw(const fig_xf_t *f, float a)
{
    if (!W) return;
    const fig_theme_t *th = fig_theme();
    draw_centered(&FIG_TYPE_TITLE_SMALL, WTYPES[W->type].name, f, 233.0f, 70.0f, 260.0f, th->primary, a);

    // HR Zone pill
    uint32_t zcol = 0x6B7280u;
    const char *zname = hr_zone_name(W->hr_now, &zcol);
    fig_rrect(f, 153.0f, 92.0f, 160.0f, 30.0f, 15.0f, fig_color_dim(fig_hex(zcol), 0.25f), a);
    draw_centered(&FIG_TYPE_LABEL_SMALL, zname, f, 233.0f, 107.0f, 148.0f, fig_hex(zcol), a);

    int sec = (int)W->elapsed;
    char tbuf[16], hrb[20], midb[20], kcb[20];
    snprintf(tbuf, sizeof tbuf, "%d:%02d", sec / 60, sec % 60);
    draw_centered(&FIG_TYPE_NUMERAL_LARGE, tbuf, f, 233.0f, 162.0f, 300.0f,
                  W->paused ? th->onSurfaceVariant : th->onSurface, a);

    // Optional goal progress bar (y=192..200)
    const wgoal_t *g = &WGOALS[W->goal_idx >= 0 && W->goal_idx < NGOALS ? W->goal_idx : 0];
    if (g->kind != G_OPEN && g->target > 0) {
        float val = g->kind == G_TIME ? W->elapsed
                  : g->kind == G_KCAL ? (float)W->kcal_now
                  : (float)W->steps_now * 0.75f;
        float frac = val / (float)g->target;
        if (frac > 1.0f) frac = 1.0f;
        fig_rrect(f, 98.0f, 194.0f, 270.0f, 8.0f, 4.0f, th->surfaceContainerHigh, a);
        if (frac > 0.0f) fig_rrect(f, 98.0f, 194.0f, 270.0f * frac, 8.0f, 4.0f, th->primary, a);
    }

    // 3 metric pills (y=212..284)
    int dist_m = (int)(W->steps_now * 0.75f);
    snprintf(hrb, sizeof hrb, "%d", W->hr_now);
    if (g->kind == G_DIST) snprintf(midb, sizeof midb, "%d.%d", dist_m / 1000, (dist_m % 1000) / 100);
    else snprintf(midb, sizeof midb, "%d", W->steps_now);
    snprintf(kcb, sizeof kcb, "%d", W->kcal_now);

    const char *lbl[3] = { "BPM", g->kind == G_DIST ? "km" : "Steps", "kcal" };
    const char *val[3] = { W->hr_now > 0 ? hrb : "--", midb, kcb };
    const uint32_t acc[3] = { 0xFF6B6Bu, 0x34A853u, 0xFF9F43u };
    for (int i = 0; i < 3; i++) {
        float px = 64.0f + i * 116.0f;
        fig_rrect(f, px, 212.0f, 106.0f, 72.0f, 22.0f, th->surfaceContainer, a);
        draw_centered(&FIG_TYPE_TITLE_SMALL, val[i], f, px + 53.0f, 236.0f, 96.0f, fig_hex(acc[i]), a);
        draw_centered(&FIG_TYPE_LABEL_SMALL, lbl[i], f, px + 53.0f, 264.0f, 96.0f, th->onSurfaceVariant, a);
    }

    // Pause/Resume + Finish pills (y=302..354)
    fig_color_t pbg = W->down_btn == 0 ? th->surfaceContainerHigh : th->primaryContainer;
    fig_color_t fbg = W->down_btn == 1 ? th->surfaceContainerHigh : th->surfaceContainer;
    fig_rrect(f, 82.0f, 302.0f, 144.0f, 52.0f, 26.0f, pbg, a);
    draw_centered(&FIG_TYPE_BODY_SMALL, W->paused ? "Resume" : "Pause", f, 154.0f, 328.0f, 130.0f, th->onPrimaryContainer, a);
    fig_rrect(f, 240.0f, 302.0f, 144.0f, 52.0f, 26.0f, fbg, a);
    draw_centered(&FIG_TYPE_BODY_SMALL, "Finish", f, 312.0f, 328.0f, 130.0f, th->onSurface, a);
}

static int run_hit(float x, float y)
{
    if (y >= 302.0f && y <= 354.0f) {
        if (x >= 82.0f && x <= 226.0f) return 0;
        if (x >= 240.0f && x <= 384.0f) return 1;
    }
    return -1;
}
static void run_press(float x, float y, bool d) { if (W) W->down_btn = d ? run_hit(x, y) : -1; }
static void run_tap(float x, float y)
{
    if (!W) return;
    int h = run_hit(x, y);
    if (h == 0) {
        W->paused = !W->paused;
        fig_sfx(FIG_SFX_CLICK);
    } else if (h == 1) {
        run_finish();
    }
}
static const fig_screen_t WORKOUT_RUN = {
    .name = "workout-run",
    .app = &WORKOUT_APP,
    .time = true,
    .enter = run_enter,
    .step = run_step,
    .draw = run_draw,
    .press = run_press,
    .tap = run_tap,
};

// ----- Pre-Workout Goal Picker Screen -----
static void goal_draw_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    workout_ui_t *u = L->ctx;
    if (i == 0) { fig_list_header(f, a, "Goal", w * 0.5f, 32.0f); return; }
    fig_button_draw(f, a, &u->gb[i], 0, 0, w, h, r, 1, pressed);
}
static void goal_enter(void)
{
    workout_ensure();
    if (!W) return;
    for (int i = 0; i < NGOALS; i++) {
        W->gb[1 + i] = (fig_button_t){
            .icon = WGOALS[i].kind == G_TIME ? FIG_ICON_SCHEDULE
                  : WGOALS[i].kind == G_KCAL ? FIG_ICON_FIRE
                  : WGOALS[i].kind == G_DIST ? FIG_ICON_STRAIGHTEN
                  : FIG_ICON_BOLT,
            .label = WGOALS[i].label,
            .kind = (i == 0) ? FIG_BTN_TONAL : FIG_BTN_CONTAINER,
            .trailing = FIG_TRAIL_NONE,
        };
    }
    W->GL.n = GOAL_ROWS;
    W->GL.draw = goal_draw_item;
    W->GL.ctx = W;
    W->GL.h[0] = FIG_LIST_HEADER_H;
    W->GL.w[0] = FIG_LIST_HEADER_W;
    W->GL.r0[0] = 0;
    for (int i = 1; i < GOAL_ROWS; i++) {
        W->GL.w[i] = FIG_ROW_W;
        W->GL.r0[i] = FIG_RADIUS_L;
        W->GL.h[i] = (int16_t)fig_button_height(&W->gb[i], FIG_ROW_W);
    }
    fig_list_reset(&W->GL, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void goal_step(float dt) { if (W) fig_list_step(&W->GL, dt); }
static void goal_draw(const fig_xf_t *f, float a) { if (W) fig_list_draw(&W->GL, f, a); }
static void goal_press(float x, float y, bool d) { if (W) fig_list_press(&W->GL, x, y, d); }
static bool goal_drag(int p, int axis, float dx, float dy, float v)
{
    (void)dx; (void)v;
    return W && fig_list_drag(&W->GL, p, axis, dy);
}
static void goal_tap(float x, float y)
{
    if (!W) return;
    int i = fig_list_hit(&W->GL, x, y);
    if (i >= 1 && i <= NGOALS) {
        W->goal_idx = i - 1;
        fig_sfx(FIG_SFX_CLICK);
        fig_nav_push(&WORKOUT_RUN, FIG_ENTER_PUSH);
    }
}
static const fig_screen_t WORKOUT_GOAL = {
    .name = "workout-goal",
    .app = &WORKOUT_APP,
    .time = true,
    .enter = goal_enter,
    .step = goal_step,
    .draw = goal_draw,
    .press = goal_press,
    .tap = goal_tap,
    .drag = goal_drag,
};

// ----- Workout Picker Screen -----
static void pick_fill(void)
{
    if (!W) return;
    for (int i = 0; i < NTYPES; i++) {
        W->b[1 + i] = (fig_button_t){
            .icon = WTYPES[i].icon,
            .label = WTYPES[i].name,
            .trailing = FIG_TRAIL_NONE,
        };
    }
    W->b[1 + NTYPES] = (fig_button_t){
        .icon = FIG_ICON_BOLT,
        .label = "Auto-detect",
        .sub = W->auto_detect ? "Prompt on activity" : "Off",
        .kind = W->auto_detect ? FIG_BTN_TONAL : FIG_BTN_CONTAINER,
        .trailing = W->auto_detect ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF,
    };
    W->b[2 + NTYPES] = (fig_button_t){
        .icon = FIG_ICON_LOCK,
        .label = "Fall detection",
        .sub = W->fall_detect ? "25s SOS countdown" : "Off",
        .kind = W->fall_detect ? FIG_BTN_TONAL : FIG_BTN_CONTAINER,
        .trailing = W->fall_detect ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF,
    };
    W->b[3 + NTYPES] = (fig_button_t){
        .icon = FIG_ICON_INFO,
        .label = "Test SOS",
        .sub = "25s countdown",
        .trailing = FIG_TRAIL_NONE,
    };
    W->b[4 + NTYPES] = (fig_button_t){
        .icon = FIG_ICON_SCHEDULE,
        .label = "Last workout",
        .sub = W->last_sub,
        .trailing = FIG_TRAIL_NONE,
    };
}

static void pick_draw(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    workout_ui_t *u = L->ctx;
    if (i == 0) { fig_list_header(f, a, "Workout", w * 0.5f, 32.0f); return; }
    fig_button_draw(f, a, &u->b[i], 0, 0, w, h, r, 1, pressed);
}

static void pick_enter(void)
{
    workout_ensure();
    if (!W) return;
    pick_fill();
    W->L.n = PICK_ROWS;
    W->L.draw = pick_draw;
    W->L.ctx = W;
    W->L.h[0] = FIG_LIST_HEADER_H;
    W->L.w[0] = FIG_LIST_HEADER_W;
    W->L.r0[0] = 0;
    for (int i = 1; i < PICK_ROWS; i++) {
        W->L.w[i] = FIG_ROW_W;
        W->L.r0[i] = FIG_RADIUS_L;
        W->L.h[i] = (int16_t)fig_button_height(&W->b[i], FIG_ROW_W);
    }
    fig_list_reset(&W->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}

static void pick_step(float dt) { if (W) { pick_fill(); fig_list_step(&W->L, dt); } }
static void pick_screen_draw(const fig_xf_t *f, float a) { if (W) fig_list_draw(&W->L, f, a); }
static void pick_press(float x, float y, bool d) { if (W) fig_list_press(&W->L, x, y, d); }
static bool pick_drag(int p, int axis, float dx, float dy, float v)
{
    (void)dx; (void)v;
    return W && fig_list_drag(&W->L, p, axis, dy);
}
static void pick_tap(float x, float y)
{
    if (!W) return;
    int i = fig_list_hit(&W->L, x, y);
    if (i >= 1 && i <= NTYPES) {
        W->type = i - 1;
        fig_sfx(FIG_SFX_CLICK);
        fig_nav_push(&WORKOUT_GOAL, FIG_ENTER_PUSH);
    } else if (i == 1 + NTYPES) {
        W->auto_detect = !W->auto_detect;
        fig_store_put(&WORKOUT_APP, "autodetect", W->auto_detect ? "1" : "0", 1);
        fig_sfx(FIG_SFX_CLICK);
    } else if (i == 2 + NTYPES) {
        W->fall_detect = !W->fall_detect;
        fig_store_put(&WORKOUT_APP, "falldetect", W->fall_detect ? "1" : "0", 1);
        fig_sfx(FIG_SFX_CLICK);
    } else if (i == 3 + NTYPES) {
        W->sos_kind = 0x11;
        fig_sfx(FIG_SFX_CLICK);
        fig_nav_push(&FIG_SCREEN_SOS, FIG_ENTER_PUSH);
    }
}

static const fig_screen_t WORKOUT_PICK = {
    .name = "workout",
    .app = &WORKOUT_APP,
    .time = true,
    .enter = pick_enter,
    .step = pick_step,
    .draw = pick_screen_draw,
    .press = pick_press,
    .tap = pick_tap,
    .drag = pick_drag,
};

static void on_frame(float dt)
{
    (void)dt;
    if (!W) return;
    double now = fig_now();

    // 1. Real 2-stage Fall Detection (OFF by default; uses board_accel 12-bit 4096=1g)
    if (W->fall_detect && !W->sos_active && fig_has(FIG_HW_IMU) && now >= W->next_imu) {
        W->next_imu = now + 0.1;   // ~10 Hz
        float ax = 0, ay = 0, az = 1;
        if (board_accel(&ax, &ay, &az)) {
            float mag = sqrtf(ax * ax + ay * ay + az * az);
            if (mag > 2.8f) {
                W->impact_t = now;
                W->still_t = 0;
            } else if (W->impact_t > 0 && now - W->impact_t <= 6.0) {
                if (mag >= 0.75f && mag <= 1.30f) {
                    if (W->still_t == 0) W->still_t = now;
                    else if (now - W->still_t >= 2.5) {
                        W->impact_t = 0;
                        W->still_t = 0;
                        W->sos_kind = 0x10;
                        fig_nav_push(&FIG_SCREEN_SOS, FIG_ENTER_PUSH);
                    }
                } else {
                    W->still_t = 0;
                }
            } else {
                W->impact_t = 0;
                W->still_t = 0;
            }
        }
    }

    // 2. Auto-detect workout monitor
    if (!W->auto_detect || W->active || now < W->next_poll) return;
    W->next_poll = now + 10.0;
    int cur = read_steps();
    if (W->prev_steps > 0 && cur > W->prev_steps) {
        int delta = cur - W->prev_steps;
        if (delta >= 18) W->fast_windows++;
        else W->fast_windows = 0;
        if (W->fast_windows >= 2 && (W->last_prompt == 0 || now - W->last_prompt > 900.0)) {
            W->fast_windows = 0;
            W->last_prompt = now;
            fig_notify(&WORKOUT_APP, "Workout detected", "Tap to start tracking", NULL, NULL);
        }
    }
    W->prev_steps = cur;
}

static void on_open(void)
{
    workout_ensure();
    if (W && W->active) fig_nav_push(&WORKOUT_RUN, FIG_ENTER_PUSH);
    else fig_nav_push(&WORKOUT_PICK, FIG_ENTER_PUSH);
}

const fig_app_t WORKOUT_APP = {
    .id = "workout",
    .name = "Workout",
    .icon = FIG_ICON_EXERCISE,
    .seed = 0xFF6D3A,
    .on_open = on_open,
    .on_frame = on_frame,
};
