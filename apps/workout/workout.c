// Wear OS Workout tracker with Walk / Run / Cycle / Strength, live HR/Steps/kcal,
// FSTORE persistence for last workout, and Auto-detect workout toggle (PSRAM-only, 4 B .bss on ARM).
#include "workout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../components/figos/core/board.h"
#include "esp_heap_caps.h"
#include "fig_dialog.h"
#include "fig_list.h"
#include "../../components/figos/sys/fig_notify.h"
#include "fig_store.h"
#include "figos.h"
#include "../../components/figos/ui/widgets.h"

#define NTYPES 4
#define PICK_ROWS (1 + NTYPES + 2)   // 0:hdr, 1..4:types, 5:auto-detect, 6:last summary

static const struct { const char *name; int icon; float kcal_min; } WTYPES[NTYPES] = {
    { "Walk",     FIG_ICON_STEPS,    4.2f },
    { "Run",      FIG_ICON_EXERCISE, 9.8f },
    { "Cycle",    FIG_ICON_FIRE,     7.5f },
    { "Strength", FIG_ICON_HEART,    5.8f },
};

typedef struct {
    fig_list_t L;
    fig_button_t b[PICK_ROWS];
    char last_sub[64];
    bool auto_detect;
    bool loaded;
    // active session state
    bool active;
    bool paused;
    int type;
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
        if (W) W->down_btn = -1;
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
    return 118;   // realistic active workout HR preview on simulator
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
    draw_centered(&FIG_TYPE_TITLE_SMALL, WTYPES[W->type].name, f, 233.0f, 80.0f, 220.0f, th->primary, a);

    int sec = (int)W->elapsed;
    char tbuf[16], hrb[20], stb[20], kcb[20];
    snprintf(tbuf, sizeof tbuf, "%d:%02d", sec / 60, sec % 60);
    draw_centered(&FIG_TYPE_NUMERAL_LARGE, tbuf, f, 233.0f, 148.0f, 300.0f,
                  W->paused ? th->onSurfaceVariant : th->onSurface, a);

    // 3 metric pills (y=206..278)
    snprintf(hrb, sizeof hrb, "%d", W->hr_now);
    snprintf(stb, sizeof stb, "%d", W->steps_now);
    snprintf(kcb, sizeof kcb, "%d", W->kcal_now);
    const char *lbl[3] = { "BPM", "Steps", "kcal" };
    const char *val[3] = { W->hr_now > 0 ? hrb : "--", stb, kcb };
    const uint32_t acc[3] = { 0xFF6B6Bu, 0x34A853u, 0xFF9F43u };
    for (int i = 0; i < 3; i++) {
        float px = 64.0f + i * 116.0f;
        fig_rrect(f, px, 206.0f, 106.0f, 74.0f, 22.0f, th->surfaceContainer, a);
        draw_centered(&FIG_TYPE_TITLE_SMALL, val[i], f, px + 53.0f, 232.0f, 96.0f, fig_hex(acc[i]), a);
        draw_centered(&FIG_TYPE_LABEL_SMALL, lbl[i], f, px + 53.0f, 260.0f, 96.0f, th->onSurfaceVariant, a);
    }

    // Pause/Resume + Finish pills (y=302..354, safely above bottom edge band)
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
    W->b[5] = (fig_button_t){
        .icon = FIG_ICON_BOLT,
        .label = "Auto-detect",
        .sub = W->auto_detect ? "Prompt on activity" : "Off",
        .kind = W->auto_detect ? FIG_BTN_TONAL : FIG_BTN_CONTAINER,
        .trailing = W->auto_detect ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF,
    };
    W->b[6] = (fig_button_t){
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
        fig_nav_push(&WORKOUT_RUN, FIG_ENTER_PUSH);
    } else if (i == 5) {
        W->auto_detect = !W->auto_detect;
        const char *flag = W->auto_detect ? "1" : "0";
        fig_store_put(&WORKOUT_APP, "autodetect", flag, 1);
        fig_sfx(FIG_SFX_CLICK);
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
    if (!W || !W->auto_detect || W->active) return;
    double now = fig_now();
    if (now < W->next_poll) return;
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
