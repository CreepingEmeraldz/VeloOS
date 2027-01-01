// A hard fall, and the emergency call. A fall is a drop, a hit and then no movement; the watch then counts down with the
// screen on and the motor going, and unless the user says "I'm OK" IDK Companion on the phone calls the emergency
// number (core/companion.h: sent again until the phone answers). The countdown is the state's, not the screen's: the
// screen going off, or something else opening, doesn't end it.
#include "sos.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../components/figos/core/companion.h"
#include "../../components/figos/ui/phone_ui.h"
#include "fig_err.h"
#include "fig_hw.h"
#include "fig_loading.h"
#include "fig_store.h"
#include "figos.h"
#include "fig_widgets.h"
#include "workout.h"

#define C FIG_REF_C
#define FALL_S 25                        // time to say "I'm OK"
#define ASKED_S 10                       // … when the user asked for the call themselves
#define HZ BOARD_SHOCK_HZ
#define DROP_G 0.7f                      // on the way down the arm weighs less
#define HIT_G 2.8f                       // the ground, after a drop
#define HARD_G 4.5f                      // … and without one
#define STILL_S 3                        // lying there: this long without the arm moving
#define STILL_G 0.25f
#define GIVE_UP_S 12                     // moving this long after the hit: nothing happened

enum { NONE, COUNT, CALLING };
static struct {
    uint8_t stage, kind;
    bool on, down;
    double until, buzzAt;
    int n, dropAt, hitAt, still;         // samples (HZ a second)
    float lo, hi;
} F;

extern void fig__wake_now(void);
static const fig_screen_t SOS;

/// One sample's size in g; true: that was a fall.
static bool feed(float g)
{
    F.n++;
    if (g < DROP_G) F.dropAt = F.n;
    if (g > HARD_G || (g > HIT_G && F.dropAt && F.n - F.dropAt < HZ)) { F.hitAt = F.n; F.still = 0; return false; }
    if (!F.hitAt || F.n - F.hitAt < HZ) return false;                       // (a second to come to rest)
    if (F.n - F.hitAt > GIVE_UP_S * HZ) { F.hitAt = 0; return false; }
    if (!F.still++) F.lo = F.hi = g;
    F.lo = fminf(F.lo, g); F.hi = fmaxf(F.hi, g);
    if (F.hi - F.lo > STILL_G) F.still = 0;
    if (F.still < STILL_S * HZ) return false;
    F.hitAt = F.still = 0;
    return true;
}

static void begin(uint8_t kind)
{
    F.stage = COUNT; F.kind = kind;
    F.until = fig_now() + (kind == CP_SOS_FALL ? FALL_S : ASKED_S);
    F.buzzAt = 0;
}
static void fire(void) { F.stage = CALLING; cp_sos(F.kind); fig_vibrate(200, 1); }
static void end(void) { F.stage = NONE; cp_sos_end(); fig_wake_at(&WORKOUT_APP, F.on ? fig_now() + 1 : -1); }

void sos_call(void) { if (F.stage == NONE) begin(CP_SOS_ASKED); }
bool sos_watching(void) { return F.on; }
void sos_watch(bool on)
{
    F.on = on;
    F.hitAt = F.dropAt = F.still = 0;
    board_shock_watch(on);
    fig_store_put(&WORKOUT_APP, "falldetect", on ? "1" : "0", 1);
}
// `workout fall on|off`: the switch (a scenario's, a board's on a desk)
static volatile int8_t said = -1;
static void cmd(const char *a, const char *b)        // (the simulator's console hands all of it over in a)
{
    if (!strncmp(a, "fall", 4)) said = !strcmp(a, "fall on") || (b && !strcmp(b, "on"));
}
void sos_start(void)
{
    fig_console_add("workout", cmd);
    char v = '0';
    int n = 0;
    if (fig_store_get(&WORKOUT_APP, "falldetect", &v, 1, &n) == FIG_OK && n == 1 && v == '1') { F.on = true; board_shock_watch(true); }
}

void sos_frame(void)
{
    double t = fig_now();
    if (said >= 0) { sos_watch(said); said = -1; }
    if (F.on) {
        float g[32];
        for (int n; (n = board_shock_read(g, 32)) > 0; )
            for (int i = 0; i < n; i++) if (feed(g[i]) && F.stage == NONE) begin(CP_SOS_FALL);
    }
    if (F.stage == NONE) { if (F.on) fig_wake_at(&WORKOUT_APP, t + 1); return; }
    fig_wake_at(&WORKOUT_APP, t + 0.2);
    if (F.stage == COUNT && t >= F.until) fire();
    if (F.stage == COUNT && t >= F.buzzAt) { F.buzzAt = t + 1.5; fig_vibrate(400, 1); fig_sfx(FIG_SFX_ALARM); }
    if (fig_locked()) { fig__wake_now(); return; }
    if (!fig_nav_on_stack(&SOS) && !fig_nav_moving()) { fig_dialogs_close_now(); fig_nav_push(&SOS, FIG_ENTER_PUSH); }
    fig_screen_keep_on(&WORKOUT_APP, F.stage != NONE);
}

// ----- the screen -----

static cp_state_t phone(cp_sos_how_t *how) { return cp_sos_state(NULL, how); }

static void ring(const fig_xf_t *f, float a, float v, fig_color_t c)
{
    fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), 220 * f->k, FIG_STROKE_TRACK * f->k, -FIG_PI / 2, -FIG_PI / 2 + 2 * FIG_PI * v, c, a);
}
static void draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (F.stage == COUNT) {
        int left = (int)ceilf((float)(F.until - fig_now())), all = F.kind == CP_SOS_FALL ? FALL_S : ASKED_S;
        left = left < 0 ? 0 : left > all ? all : left;
        ring(f, a, 1, th->errorContainer);
        if (left) ring(f, a, (float)left / (float)all, th->error);
        fig__phone_line(&FIG_TYPE_TITLE_MEDIUM, F.kind == CP_SOS_FALL ? "Fall detected" : "Emergency call", f, C, 84, 320, th->onSurface, a);
        char s[8];
        snprintf(s, sizeof s, "%d", left);
        fig_text_mid(&FIG_TYPE_NUMERAL_LARGE, s, f, C, 166, th->error, a);
        fig__phone_action(f, a, "Call now", F.down);
        return;
    }
    if (F.stage != CALLING) return;
    cp_sos_how_t how = CP_SOS_ALARM;
    cp_state_t s = phone(&how);
    if (s == CP_DONE) {
        static const char *const T[] = { "Your phone is calling", "Your phone's alarm is on", "Press Call on your phone" };
        static const char *const D[] = { "Speak to your phone when they answer", "Add a number to call in VeloOS on the phone",
                                         "The emergency number is ready on its screen" };
        fig__phone_page(f, a, FIG_ICON_SMARTPHONE, T[how - 1], D[how - 1]);
    }
    else if (s == CP_FAILED) fig__phone_page(f, a, FIG_ICON_SMARTPHONE, "The call didn't start", "Your phone didn't answer. Call from it, or from one near you");
    else {
        ring(f, a, 1, th->errorContainer);
        fig__phone_line(&FIG_TYPE_TITLE_MEDIUM, "Calling for help", f, C, 276, 340, th->onSurface, a);
        fig__phone_line(&FIG_TYPE_BODY_MEDIUM, cp_on() ? "Asking your phone" : "Finding your phone", f, C, 314, 320, th->onSurfaceVariant, a);
    }
}
static bool waits(void) { cp_sos_how_t c; cp_state_t s = phone(&c); return F.stage == CALLING && s != CP_DONE && s != CP_FAILED; }
static void moving(const fig_xf_t *f, float a) { if (waits()) fig_loading(f, a, C, 190, FIG_LOADING_M, false); }
static bool box(int b[4]) { return waits() && fig_loading_box(C, 190, FIG_LOADING_M, b); }

static bool on_call(float x, float y) { return F.stage == COUNT && fig__phone_action_hit(x, y); }
static void press(float x, float y, bool d) { F.down = d && on_call(x, y); }
static void tap(float x, float y) { if (on_call(x, y)) fire(); }
static const char *edge(int *icon, bool *tonal)
{
    (void)icon; (void)tonal;
    cp_sos_how_t c;
    return F.stage == COUNT ? F.kind == CP_SOS_FALL ? "I'm OK" : "Cancel" : F.stage != CALLING ? NULL : waits() ? "Stop" : phone(&c) == CP_FAILED ? "Try again" : "Done";
}
static void edge_tap(void)
{
    cp_sos_how_t c;
    if (F.stage == CALLING && phone(&c) == CP_FAILED) { cp_sos(F.kind); return; }
    end();
    fig_nav_back();
}
static bool swallow(void) { return true; }       // the button may be pressed by the fall itself: only "I'm OK" says so
static const fig_screen_t SOS = { .name = "sos", .app = &WORKOUT_APP, .draw = draw, .draw_moving = moving, .moving_box = box, .press = press,
                                  .tap = tap, .top_press = swallow, .edge_action = edge, .edge_tap = edge_tap };
