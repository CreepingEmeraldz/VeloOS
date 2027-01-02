// The OS: boots the board and the services, keeps the apps, and runs the frame loop: input (the notification card,
// then a dialog, then the screens), the buttons (nav-model §1.1: the top one the app's, the bottom one the system's),
// every app's background work, the screens through nav, the dialogs and the TimeText over them. With the screen off the
// loop sleeps (pm.h) until a button, a touch, an event for it or the next thing due.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

#include "usage.h"
#include "gpu_draw.h"
#include "perf_rec.h"
#include "charge.h"
#include "health_set.h"
#include "fig_os.h"
#include "wall.h"
#include "fig_hw.h"
#include "sem.h"
#include "board.h"
#include "companion.h"
#include "fig_link_int.h"
#include "fig_store_int.h"
#include "fig_perm_int.h"
#include "console.h"
#include "fig_dialog.h"
#include "menu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "net.h"
#include "pm.h"
#include "fig_device.h"
#include "fig_store.h"
#include "store.h"
#include "text.h"
#include "logring.h"
#include "recovery.h"
#include "fig_home.h"
#include "fig_notify.h"
#include "figos.h"
#include "fig_link.h"
#include "fig_perm.h"
#include "link_int.h"
#include "widgets.h"

static const char *TAG = "figos";

extern const fig_screen_t FIG_SCREEN_FACE;

// ----- apps -----

#include "fig_wasm.h"
#define MAXAPPS FIG_APPS_MAX             // built-in and installed (fig_wasm.h: 16 + 32; 17 bytes of internal RAM each)
static const fig_app_t *apps[MAXAPPS];
static int napps;
static const fig_app_t *offApps[MAXAPPS];  // registered but not started: quarantined (recovery.h), or all in safe mode
static int noff;
const fig_app_t *fig__app_any(const char *id)
{
    for (int i = 0; i < napps; i++) if (!strcmp(apps[i]->id, id)) return apps[i];
    for (int i = 0; i < noff; i++) if (!strcmp(offApps[i]->id, id)) return offApps[i];
    return NULL;
}
bool fig__app_here(const fig_app_t *app)
{
    for (int i = 0; i < napps; i++) if (apps[i] == app) return true;
    return false;
}
/// The optional apps (fig_app_t.optional) the user has: the setting "apps.on", their ids between commas.
static bool opt_has(const char *list, const char *id)
{
    const size_t n = strlen(id);
    for (const char *p = list; (p = strstr(p, id)); p += n) if ((p == list || p[-1] == ',') && (!p[n] || p[n] == ',')) return true;
    return false;
}
static bool opt_on(const fig_app_t *app) { char l[96] = ""; return settings_get("apps.on", l, sizeof l) && opt_has(l, app->id); }
/// The i-th optional app of this firmware, and whether the user has it. NULL: no more.
const fig_app_t *fig__app_optional(int i, bool *on)
{
    for (int k = 0; k < napps; k++) if (apps[k]->optional && i-- == 0) { *on = true; return apps[k]; }
    for (int k = 0; k < noff; k++) if (offApps[k]->optional && !recovery_quarantined(offApps[k]->id) && i-- == 0) { *on = false; return offApps[k]; }
    return NULL;
}
bool fig__app_optional_set(const fig_app_t *app, bool on)
{
    char l[96] = "", o[96] = "";
    settings_get("apps.on", l, sizeof l);
    for (char *p = strtok(l, ","); p; p = strtok(NULL, ",")) if (strcmp(p, app->id)) { size_t n = strlen(o); snprintf(o + n, sizeof o - n, "%s%s", n ? "," : "", p); }
    if (on) { size_t n = strlen(o); snprintf(o + n, sizeof o - n, "%s%s", n ? "," : "", app->id); }
    if (on) {
        int k = 0;
        while (k < noff && offApps[k] != app) k++;
        if (k == noff || fig_app_register(app) != FIG_OK) return false;
        offApps[k] = offApps[--noff];
        if (app->on_start) app->on_start();
    } else {
        if (noff >= MAXAPPS) return false;
        fig__app_unregister(app);
        offApps[noff++] = app;
    }
    settings_set("apps.on", o);
    return true;
}
/// After recovery_early: quarantined apps (and in safe mode or a reset, every app) leave the list everything else
/// reads (the launcher, tiles, faces, Link, on_frame).
static void apps_filter(void)
{
    int k = 0;
    bool none = fig_safe_mode() || fig_resetting();
    for (int i = 0; i < napps; i++) {
        if (none || recovery_quarantined(apps[i]->id) || (apps[i]->optional && !opt_on(apps[i]))) { offApps[noff++] = apps[i]; continue; }
        apps[k++] = apps[i];
    }
    napps = k;
}

static float wakeAt[MAXAPPS];         // fig_wake_at (−1: none; float seconds: ~8 ms steps after a day up, enough)
static float bgLast[MAXAPPS];        // the last on_frame with the screen off (an ongoing activity's once a second)

static char regError[96];             // the first app that couldn't be registered: said on the screen at boot
static fig_err_t reg_refuse(const char *id, fig_err_t e, const char *why)
{
    ESP_LOGE(TAG, "app \"%s\" not registered: %s", id ? id : "?", why);
    if (!regError[0]) snprintf(regError, sizeof regError, "%s: %s", id ? id : "An app", why);
    return e;
}
static bool id_ok(const char *id)
{
    size_t n = id ? strlen(id) : 0;
    if (!n || n > FIG_APP_ID_MAX || !((id[0] >= 'a' && id[0] <= 'z'))) return false;
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}
fig_err_t fig_app_register(const fig_app_t *app)
{
    if (!app) return reg_refuse(NULL, FIG_ERR_ARG, "no app");
    if (!id_ok(app->id)) return reg_refuse(app->id, FIG_ERR_ARG, "its id must be a-z, 0-9, _ - . (a letter first, at most 23)");
    if (!app->name || !app->name[0]) return reg_refuse(app->id, FIG_ERR_ARG, "it has no name");
    for (int i = 0; i < napps; i++) if (!strcmp(apps[i]->id, app->id)) return reg_refuse(app->id, FIG_ERR_EXISTS, "its id is taken");
    if (napps >= MAXAPPS) return reg_refuse(app->id, FIG_ERR_FULL, "the device holds 48 apps");
    wakeAt[napps] = -1;
    apps[napps++] = app;
    return FIG_OK;
}
void fig_wake_at(const fig_app_t *app, double t) { for (int i = 0; i < napps; i++) if (apps[i] == app) wakeAt[i] = t < 0 ? -1 : (float)t; }
static bool keepOn[MAXAPPS];          // fig_screen_keep_on (API 1.18)
void fig_screen_keep_on(const fig_app_t *app, bool on) { for (int i = 0; i < napps; i++) if (apps[i] == app) keepOn[i] = on; }
static bool fullOn[MAXAPPS];          // fig_screen_full_brightness
void fig_screen_full_brightness(const fig_app_t *app, bool on) { for (int i = 0; i < napps; i++) if (apps[i] == app) fullOn[i] = on; }
void fig__app_unregister(const fig_app_t *app)   // (an installed app removed: fig_wasm.h)
{
    for (int i = 0; i < napps; i++) if (apps[i] == app) {
        for (int k = i; k + 1 < napps; k++) { apps[k] = apps[k + 1]; wakeAt[k] = wakeAt[k + 1]; bgLast[k] = bgLast[k + 1]; keepOn[k] = keepOn[k + 1]; fullOn[k] = fullOn[k + 1]; }
        napps--;
        return;
    }
}
int fig_app_count(void) { return napps; }
const fig_app_t *fig_app_at(int i) { return i >= 0 && i < napps ? apps[i] : NULL; }
const fig_app_t *fig_app_foreground(void) { return fig_nav_depth() ? fig_nav_top()->app : NULL; }
uint32_t fig_app_seed(const fig_app_t *app) { return !app ? fig_system_seed() : app->seed_now ? app->seed_now() : app->seed; }

static uint32_t systemSeed;             // the setting "seed" (0: none, the face's colour)
uint32_t fig_system_seed(void) { return systemSeed ? systemSeed : fig__face_seed(); }

static double t0;
double fig_now(void) { return esp_timer_get_time() / 1e6 - t0; }
static double now(void) { return esp_timer_get_time() / 1e6; }

// ----- the heartbeat: where the frame loop is when it stops -----

static volatile const char *phase_own = "start", **phase_at = &phase_own;
#define phase (*phase_at)
/// What the frame loop is doing, kept at `at` from now on: a place a board's crash dump has (boards/wp2).
void fig__phase_to(volatile const char **at) { *at = phase; phase_at = at; }
static volatile uint32_t loops;
static volatile bool asleep;          // the loop waits on purpose (the screen off: pm_wait)

static void heartbeat(void *arg)
{
    uint32_t seen = 0;
    int still = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(asleep ? 4000 : 1000));
        if (asleep) { still = 0; seen = loops; continue; }
        // before the first frame the loop hasn't started: a boot step (the store's open, Link's keys) taking a few
        // seconds is slow, not stuck, so it is a warning and only from 5 s; once the loop runs, 2 s still is an error
        if (loops == seen) {
            ++still;
            if (loops == 0) { if (still >= 5) ESP_LOGW(TAG, "boot slow: %d s in %s", still, (const char *)phase); }
            else if (still >= 2) ESP_LOGE(TAG, "frame loop stuck %d s in: %s", still, (const char *)phase);
        }
        else still = 0;
        seen = loops;
    }
}

// The board is set up from core 1: the panel's SPI interrupt lands on the core that sets it up, and the task that
// sends frames runs there too. With the interrupt on the other core, a send could wait for ever (Muse SDK's note in
// muse_lcd_bands.c; it froze here after a burst of taps).
static void setup_on_core1(void *done)
{
    ESP_LOGI(TAG, "setting up the board on core %d", xPortGetCoreID());
    board_init();
    gfx_init();
    { extern void fig__app_icon_init(void); fig__app_icon_init(); }
    xSemaphoreGive((SemaphoreHandle_t)done);
    vTaskDelete(NULL);
}

// ----- the lock: the screen off, any button press or a touch turns it back on (on the same screen) -----

static bool locked;
// a glance: the board woke the screen on its own (a watch's raise to wake). The screen stays the board's (no
// board_screen(true): its own sleep, a wrist turned down) and goes off after GLANCE_S as the watch's does, unless it
// is touched or pressed first (then the screen-off timer, as after any input)
#define GLANCE_S 5
static bool glance;
void fig__wake_glance(void) { if (locked) glance = true; }
static double wokeAt = -1;            // a second full repaint 150 ms after waking (the panel's sleep-out settles)
static bool swallowTouch;             // the touch that woke it is used up until the finger lifts

bool fig_locked(void) { return locked; }

static double lockedAt = -10;         // the panel needs ≥ 120 ms between sleep in and sleep out (CO5300)
static bool touchClear;               // locked: a no-touch sample seen (only then can a touch wake it)
static bool touchOn;                  // the last touch sample (locked: the loop polls while a finger is down)
static int64_t wakeEdge;              // the input edge that woke it (µs; pm_woken_at), until its first frame is out
static int64_t edgeAt;                // the latest wait's edge or kick, kept across the 30 ms polls that may follow it
static float wakePanelMs;             // that edge → the panel on

static long ambientMin = -1;
/// What the panel is given as figOS locks, on a board whose panel stays lit for a while after it (boards/wp2: the
/// stock sleeps the panel seconds later): 0 nothing (the panel is off), 1 black, 2 the always-on face at once. Without it
/// the last frame stood there, dimmed.
__attribute__((weak)) int board_lock_look(void) { return 0; }
static int lockLook;
static void lock(double tn)
{
    if (locked) return;
    { extern void fig__nav_leaving(void); fig__nav_leaving(); fig__nav_dark = true; }   // (it wakes on the face: the app is left)
    // whatever a finger was doing is dropped (no tap fires on wake); apps stop what shouldn't go on unseen
    fig_nav_touch_cancel(); fig_dialog_touch_cancel(); fig_notify_touch_cancel();
    for (int i = 0; i < napps; i++) if (apps[i]->on_lock) { const void *b = fig__blame_push(apps[i]); apps[i]->on_lock(); fig__blame_pop(b); }
    { extern void fig__wifi_lock(void); fig__wifi_lock(); }   // the setup hotspot doesn't stay open unseen
    gfx_move_end(false); gfx_live_end();
    gfx_wait_idle(100);                // both frames sent before the panel sleeps
    // no finger on the glass as it locks (the timer's lock, two presses): the next touch wakes it; one still down must
    // lift first
    locked = true; lockedAt = tn; touchClear = !touchOn; ambientMin = -1;
    lockLook = board_lock_look();
    for (int i = 0; i < napps; i++) bgLast[i] = (float)fig_now();
    board_screen(false);
    { extern void fig__leds_lock(bool l); fig__leds_lock(true); }
    fig__wasm_screen_off();
    fig__imu_screen(false);            // the motion sensor off, whoever started it
    { extern void fig__watch_screen(bool on); fig__watch_screen(false); }   // and the heart rate and GPS (core/watch.c)
    pm_screen(false);                  // the CPU free to slow down and sleep, Wi-Fi to modem sleep (pm.h)
    pm_log('l', 0, 0);
    ESP_LOGI(TAG, "locked");
}

/// An app was left, or another opened: the text only it drew goes back to the heap. It stayed before, on top of what the
/// next screen drew, so leaving an app took more memory than staying in it. (Installed apps: IDLE_UNLOAD_S, wasm_apps.c;
/// the transition's picture: nav.c; an app's own buffers: the app, when its screens are gone.)
static bool memAgain;                     // (a layer of the system's went: its text too)
static void memory_step(double fn)
{
    static const void *front;
    static double at;
    static uint8_t stage;                 // 1: what is drawn from here on stays; 2: the rest goes
    static const char system;             // (Settings, the launcher: screens of no app)
    const void *fg = fig_app_foreground();
    if (!fg && fig_nav_depth() > 1) fg = &system;
    if (fg != front || memAgain) { memAgain = false; front = fg; at = fn + 0.3; stage = 1; }
    if (!stage || fig_nav_moving() || fig_dialog_any() || fn < at) return;
    size_t freed = text_trim();
    at = fn + 0.3;
    if (stage++ == 2) { stage = 0; ESP_LOGI(TAG, "%u KB of text let go", (unsigned)(freed / 1024)); }
}

/// The screen off now (quick settings' Lock tile, on a board with no second button).
static volatile bool lockReq;
void fig__lock_now(void) { lockReq = true; }

/// Whether turning the wrist away may turn the screen off: not while something holds the screen on (boards/wp2).
bool fig__may_sleep(void)
{
    extern int link_pair_state_i(void);
    extern bool fig__wifi_keep_on(void);
    if (locked || fig_tour_on() || fig__charge_on() || fig_mic_live() || audio_recording() || audio_speaking() ||
        cp_waiting() || link_pair_state_i() >= 1 || fig__wifi_keep_on()) return false;
    const fig_app_t *fg = fig_app_foreground();
    for (int i = 0; i < napps && fg; i++) if (apps[i] == fg) return !keepOn[i];
    return true;
}

__attribute__((weak)) int board_autobright_get(void) { return -1; }
__attribute__((weak)) void board_brightness_boost(bool on) { (void)on; }    // (a board with automatic brightness of its own)
static int panel_pct(void);
static void wake(double tn)
{
    if (!locked) return;
    pm_screen(true);                   // full speed first: the rest of the wake runs at 240 MHz
    double since = tn - lockedAt;
    if (since < 0.12) vTaskDelay(pdMS_TO_TICKS((int)((0.12 - since) * 1000) + 1));
    locked = false;
    board_screen(!glance);             // a glance leaves the screen to the board (its own sleep, a wrist turned down)
    { extern void fig__leds_lock(bool l); fig__leds_lock(false); }
    fig__imu_screen(true);
    { extern void fig__watch_screen(bool on); fig__watch_screen(true); }
    // it wakes on the watch face (as Wear does after the screen locks; 2026-10-24), with the face's wake motion:
    // dialogs and menus put away, the stack down to its root (the face, or the app made the face) at once, no motion
    fig_dialogs_close_now();
    fig_nav_jump(NULL);
    fig__nav_dark = false;
    fig__home_reset();
    gfx_invalidate();
    wokeAt = tn;
    int64_t tus = esp_timer_get_time();
    wakeEdge = edgeAt && tus - edgeAt < 1000000 ? edgeAt : pm_woken_at();   // (a press played from the console starts 20 ms after its kick)
    edgeAt = 0;
    wakePanelMs = wakeEdge ? (esp_timer_get_time() - wakeEdge) / 1000.0f : 0;
    fig__face_wake();                  // the face's wake motion (when it shows)
    extern void fig__screen_timer_reset(double tn);
    fig__screen_timer_reset(tn);       // full brightness, the screen-off timer from now
    if (!board_ambient() && board_autobright_get() <= 0) board_brightness(panel_pct());
    ESP_LOGI(TAG, "woke");
}

// ----- buttons (nav-model §1.1). Top: the foreground app's while one of its screens is on top; on the system's own
// surfaces it switches between the watch face and the launcher; over quick settings or a dialog it puts them away and
// goes no further. Bottom: the system's (2026-10-24): one press shows the launcher 250 ms after its release
// (unless a second press comes: then the launcher never shows); a second press within those 250 ms locks, as it goes
// down; a 500 ms hold opens the power menu. While locked, any press of either button (or a tap) wakes the screen on the watch face and is
// used up. -----

#define TOP_HOLD 0.36
#define BOTTOM_HOLD 0.5
#define KNOB_POWER_HOLD 0.8
#define DOUBLE_WINDOW 0.25      // from the first release to the second press. Android's multi-press timeout is 300 ms
                                // (ViewConfiguration); a deliberate double press of a device button comes back down
                                // in ~100-200 ms, and the launcher should feel at once: 250 ms

#define TOP_DOUBLE 0.34         // the top button's double-press window from the first release: the recent apps
static struct { bool was, held, taken, used, power; int presses; double t0, up; const fig_screen_t *s; const fig_app_t *app; int by; } top;
/// Two presses of the top button came within TOP_DOUBLE, said once: a board whose button is told as presses, not as being
/// down, where two may come between two frames (boards/wp2 board.c).
__attribute__((weak)) bool board_top_twice(void) { return false; }
static struct { bool was, held, used; int presses; double t0, up; } bot;   // presses: 1 after a first press's release

/// show_face (nav-model §1, §4.7): screens above the face go with the home motion; with none, from another page of the
/// home the face zooms in; on the face, a nudge (a press always does something visible).
static void show_face(void)
{
    fig_sfx(FIG_SFX_CLICK);
    fig_dialogs_close_now();
    fig_nav_home();
    if (fig_nav_root() != &FIG_SCREEN_FACE) return;                 // an app is the face: its screen is home
    if (fig_nav_depth() > 1) fig__home_reset();
    else fig__home_press();
}

/// show_launcher: a shell switch to the app launcher over the face (back from it is the face). From the face's other
/// pages the pager goes to the face first, under it. Already showing: it stays.
static void show_launcher(void)
{
    fig_sfx(FIG_SFX_CLICK);
    fig_dialogs_close_now();
    if (fig_nav_top() == &FIG_SCREEN_LAUNCHER && !fig_nav_moving()) return;
    fig__home_reset();
    fig_nav_launcher();
}

/// The system's own surfaces, where the top button is the OS's: the home (face, notifications, tiles) and the launcher.
static bool system_surface(const fig_screen_t *s) { return s == &FIG_SCREEN_FACE || s == &FIG_SCREEN_LAUNCHER; }
/// The home: the face, or the app the user made the face (its screen is the root; its top hold stays the app's).
static bool is_home(const fig_screen_t *s) { return s == &FIG_SCREEN_FACE || (fig_nav_depth() == 1 && s == fig_nav_root()); }

/// A top press: what covers the screen goes first (the power menu, quick settings, a dialog); then the app's; then the
/// system's switch.
static void top_press(void)
{
    if (fig_nav_moving()) fig_nav_settle();                                  // mid-motion: where it was going decides
    const fig_screen_t *s = fig_nav_top();
    if (fig_power_menu_up()) { fig_power_menu_close(); return; }
    if (s == &FIG_SCREEN_QS) { fig_sfx(FIG_SFX_CLICK); fig_nav_back(); return; }
    if (fig_dialog_any()) {
        fig_sfx(FIG_SFX_CLICK);
        if (fig_alert_up()) fig_alert_put_away(); else fig_dialogs_close_now();
        return;
    }
    if (fig_menu_up()) { fig_sfx(FIG_SFX_CLICK); fig_menu_close(); return; }   // an open menu sheet goes first
    // On a board whose one button is its knob (the CrowPanel), its press is home, as a Wear crown's: apps get its turn
    // (.rotary) and its hold (.on_hold), not its press. The system's own screens still take it (the launcher opens the
    // app in focus; the face's picker puts itself away).
    bool crown = fig_has(FIG_HW_KNOB);
    if (s->top_press && !(crown && s->app)) { const fig_screen_t *was = s; if (was->top_press()) return; }
    const fig_app_t *app = s->app;
    if (app && app->on_top_press && !crown) { const void *b = fig__blame_push(app); bool t = app->on_top_press(); fig__blame_pop(b); if (t) return; }
    if (is_home(s)) { show_launcher(); return; }                                // the face, notifications, tiles
    if (s == &FIG_SCREEN_LAUNCHER) { show_face(); return; }
    show_face();                                                                 // an app's screen, a system setting
}

/// The hold goes to the screen on top, else its app; the release goes to whichever took the hold. Nothing over quick
/// settings or the power menu.
static bool top_hold_to_app(int ev)
{
    if (ev == FIG_HOLD_DOWN) {
        top.s = fig_nav_top(); top.app = top.s->app; top.by = 0;
        if (fig_power_menu_up() || top.s == &FIG_SCREEN_QS || system_surface(top.s) || fig_menu_up()) return false;   // (nor under a blind)
        if (top.s->top_hold && top.s->top_hold(ev)) { top.by = 1; return true; }
        if (top.app && top.app->on_hold) {
            const void *b = fig__blame_push(top.app); bool t = top.app->on_hold(ev); fig__blame_pop(b);
            if (t) { top.by = 2; return true; }
        }
        return false;
    }
    if (top.by == 1) top.s->top_hold(ev);
    else if (top.by == 2) { const void *b = fig__blame_push(top.app); top.app->on_hold(ev); fig__blame_pop(b); }
    return top.by != 0;
}

// ----- the screen-off timer (Settings › Display › Screen off after; API 1.18): after N seconds with no touch or press
// the screen locks as two bottom presses do (the low-power state; it wakes on the face). For its last 3 s it dims to
// 40 % of the brightness (Wear and Android do); a touch or press puts it back. An app keeps it on with
// fig_screen_keep_on while one of its screens is on top, for at most 10 minutes after the last touch or press. Not
// while a finger is down, a button held, the mic recording or the gesture tour showing. -----

#define DIM_S 3.0
#define KEEP_ON_CAP_S 600.0
static double idleFrom, lastInput;    // when the idle time started (input, or a keep-on ending); the last input
static int offAfter = -1;             // seconds; 0: never
static bool dimmed, capSaid;

int fig_screen_off_after(void)
{
    if (offAfter < 0) {
        char v[8] = "";
#ifdef HOST
        extern int host_realtime;                          // the harness's scenarios: off unless they set it
        offAfter = settings_get("scr.off", v, sizeof v) ? atoi(v) : host_realtime ? 15 : 0;
#else
        offAfter = settings_get("scr.off", v, sizeof v) ? atoi(v) : 15;
#endif
        if (offAfter < 0 || offAfter > 3600) offAfter = 15;
    }
    return offAfter;
}
void fig_screen_off_after_set(int sec)
{
    char v[8];
    offAfter = sec;
    snprintf(v, sizeof v, "%d", sec);
    settings_set("scr.off", v);
    idleFrom = now();                                       // a new length counts from now
}

bool fig__screen_dimmed(void) { return dimmed; }
static bool full;                                       // an app on top asks for the panel at full (screen_timer)
static int panel_pct(void) { return full ? 100 : fig_brightness() * 100 / 8; }
static void dim(bool on)
{
    if (on == dimmed) return;
    dimmed = on;
    int full = panel_pct();
    board_brightness(on ? full * 2 / 5 : full);
}

void fig__screen_timer_reset(double tn) { idleFrom = lastInput = tn; capSaid = false; dim(false); }

static void screen_timer(double tn, bool input)
{
    if (locked) { glance = false; return; }
    if (input) {
        idleFrom = lastInput = tn; capSaid = false;
        if (glance) { glance = false; board_screen(true); }   // touched: the screen is figOS's to keep on
    }
    int after = fig_screen_off_after();
    if (glance && after > GLANCE_S) after = GLANCE_S;
    extern int link_pair_state_i(void);
    extern bool fig__wifi_keep_on(void);
    bool exempt = after <= 0 || fig_tour_on() || fig__charge_on() || fig_mic_live() || audio_recording() || audio_speaking()   // (speaking: a spoken reply playing)
                  || cp_waiting()                   // a clip on its way to the phone, Gemini's answer, an SOS
                  || link_pair_state_i() >= 1       // a pairing window open (a code to compare, a choice): locking would cancel it
                  || fig__wifi_keep_on();           // the hotspot's screen (its password on it; sys/wifi_ui.c)
    const fig_app_t *fg = fig_app_foreground();
    bool keep = false, f = false;
    for (int i = 0; i < napps && fg; i++) if (apps[i] == fg) { keep = keepOn[i]; f = fullOn[i]; }
    if (f != full) { full = f; board_brightness_boost(f); board_brightness(dimmed ? panel_pct() * 2 / 5 : panel_pct()); }
    if (keep && tn - lastInput >= KEEP_ON_CAP_S) {
        if (!capSaid) { capSaid = true; ESP_LOGW(TAG, "%s kept the screen on 10 min after the last touch: the timer runs again", fg->id); }
        keep = false;
    }
    if (exempt || keep) { idleFrom = tn; dim(fig__charge_dim(fig_now())); return; }
    double idle = tn - idleFrom;
    if (idle >= after && fig__charge_docked(fig_now()) && !fig_dialog_any() && !fig_notify_showing()) {        // (sys/charge.c)
        if (glance) { glance = false; board_screen(true); }
        fig__charge_start(fig_now(), true);
        return;
    }     // (sys/charge.c)
    if (idle >= after) { ESP_LOGI(TAG, "screen off after %d s", after); lock(tn); return; }
    dim(!glance && idle >= after - DIM_S);           // (a glance's five seconds at full: dimmed for three of them it looked like a fault)
}

static void buttons(double tn)
{
    if (fig_resetting()) {                            // a reset runs: a press only turns the screen on
        bool t = board_top(), b = board_bottom();
        if (((t && !top.was) || (b && !bot.was)) && locked) wake(tn);
        top.was = t; bot.was = b;
        return;
    }
    if (fig_safe_mode()) {
        // no launcher, face or apps. A press turns the screen on; the top button puts a dialog away; the bottom
        // button's press too, and its hold is the power menu, as everywhere (Leave safe mode, Restart, Turn off)
        bool t = board_top(), b = board_bottom();
        if (t && !top.was) { if (locked) wake(tn); else if (fig_dialog_any()) fig_dialogs_close_now(); }
        if (b && !bot.was) {
            recovery_press(esp_timer_get_time() / 1e6);
            bot.t0 = tn; bot.held = false; bot.used = locked;
            if (locked) wake(tn); else if (fig_dialog_any() && !fig_power_menu_up()) { fig_dialogs_close_now(); bot.used = true; }
        }
        if (b && !bot.used && !bot.held && tn - bot.t0 >= BOTTOM_HOLD) { bot.held = true; fig_sfx(FIG_SFX_CLICK); fig_power_menu(); }
        if (!b && bot.was) bot.used = false;
        top.was = t; bot.was = b;
        return;
    }
    // (the charging motion goes with any press, which is used up, as the lock does)
    const bool cover = locked || fig__charge_on();
    if (((board_top() && !top.was) || (board_bottom() && !bot.was)) && fig__charge_on()) fig__charge_end();
    // top
    // One press acts on release straight away; if a second press comes within TOP_DOUBLE (or board_top_twice), finish
    // any running transition from the first press and open the recent apps
    bool on = board_top(), twice = board_top_twice();
    if (on && !top.was) {
        if (cover) top.presses = 0;
        else if (top.presses == 1 && tn - top.up <= TOP_DOUBLE) twice = true;
        top.t0 = tn; top.held = top.taken = top.power = false; top.used = cover;
        if (locked) wake(tn);
    }
    if (twice && !top.used && !top.held && !locked) {
        extern void fig__recent_open(void);
        top.presses = 0; top.used = on;
        fig_sfx(FIG_SFX_CLICK);
        if (fig_nav_moving()) fig_nav_settle();
        fig__recent_open();
    }
    if (on && !top.used && !top.held && tn - top.t0 >= TOP_HOLD) { top.held = true; top.taken = top_hold_to_app(FIG_HOLD_DOWN); }
    // a knob's long press (its board has no reachable bottom button: the CrowPanel's BOOT is on its back): the power
    // menu, when the app in front didn't take the hold
    if (on && top.held && !top.taken && !top.power && fig_has(FIG_HW_KNOB) && tn - top.t0 >= KNOB_POWER_HOLD) {
        top.power = true; fig_sfx(FIG_SFX_CLICK); fig_power_menu();
    }
    if (!on && top.was && !top.used) {
        if (top.held) { if (top.taken) top_hold_to_app(FIG_HOLD_UP); top.presses = 0; }
        else { top.presses = 1; top.up = tn; top_press(); }
    }
    if (locked || (!on && top.presses == 1 && tn - top.up > TOP_DOUBLE)) top.presses = 0;
    if (!on) top.used = false;
    top.was = on;

    // bottom
    on = board_bottom();
    if (on && !bot.was) {
        recovery_press(esp_timer_get_time() / 1e6);    // five presses in the first 10 s after boot: safe mode (recovery.h)
        bot.t0 = tn; bot.held = false; bot.used = cover;
        if (locked) { wake(tn); bot.presses = 0; }
        else if (cover) bot.presses = 0;
        else if (bot.presses == 1 && tn - bot.up <= DOUBLE_WINDOW) {           // the second press: the screen off now
            bot.presses = 0; bot.used = true;
            lock(tn);
        } else bot.presses = 0;
    }
    if (on && !bot.used && !bot.held && tn - bot.t0 >= BOTTOM_HOLD) {
        bot.held = true; bot.presses = 0;
        fig_sfx(FIG_SFX_CLICK);
        fig_power_menu();
    }
    if (!on && bot.was && !bot.used && !bot.held) { bot.presses = 1; bot.up = tn; }   // one press: a second may still come
    if (!on && bot.presses == 1 && tn - bot.up > DOUBLE_WINDOW) { bot.presses = 0; show_launcher(); }   // it didn't
    if (!on && bot.was) bot.used = false;
    bot.was = on;
}

// ----- the developer kit's board commands (the simulator's words): info, open APP, home -----
// They run on the console's task; open and home are handed to the frame loop.

static volatile int devReq;                      // 1 open (devApp), 2 home, 3 tour, 4 notify, 5 face, 6 lock, 7 wake, 8 faces, 11 and 12 a wrist gesture
static const fig_app_t *volatile devApp;

static void cmd_info(const char *a, const char *b)
{
    const fig_app_t *fg = fig_app_foreground();
    printf("@OK info {\"screen\": \"%s\", \"page\": %d, \"notifications\": %d, \"tour\": %s, \"app\": \"%s\", \"depth\": %d, \"moving\": %s, \"dialog\": %s, \"locked\": %s, "
           "\"t\": %.3f, \"internal_free\": %u, \"internal_lowest\": %u}\n",
           fig_nav_top()->name, fig__home_page(), fig_notes_count(), fig_tour_on() ? "true" : "false", fg ? fg->id : "system", fig_nav_depth(), fig_nav_moving() ? "true" : "false", fig_dialog_any() ? "true" : "false",
           locked ? "true" : "false", fig_now(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
}
// the lowest free internal RAM the board should see in use (Wi-Fi reconnects and a TLS handshake need what is left)
#define FIG_INTERNAL_FLOOR (30 * 1024)

#ifndef HOST
// heap: internal RAM now, its lowest and largest free block, DMA's, and the largest blocks in use (a 4–16 KB one is
// usually a task's stack; `info` and the 5 s stat line give the frame loop's). Internal RAM is the network's (Wi-Fi,
// TLS) and the panel's DMA bands; the frame loop warns when its lowest falls under FIG_INTERNAL_FLOOR.
#define HEAP_TOP 16
typedef struct { size_t n[HEAP_TOP]; int used, free; size_t usedBytes; } heap_top_t;
static bool heap_walk(walker_heap_into_t h, walker_block_info_t b, void *u)
{
    heap_top_t *t = u;
    if (!b.used) { t->free++; return true; }
    t->used++; t->usedBytes += b.size;
    if (b.size <= t->n[HEAP_TOP - 1]) return true;
    int i = HEAP_TOP - 1;
    while (i > 0 && t->n[i - 1] < b.size) { t->n[i] = t->n[i - 1]; i--; }
    t->n[i] = b.size;
    return true;
}
static void cmd_heap(const char *a, const char *b)
{
    heap_top_t t = { 0 };
    heap_caps_walk(MALLOC_CAP_INTERNAL, heap_walk, &t);      // (no printing inside: the walk holds the heap's lock)
    printf("@OK heap internal free %u lowest %u largest %u; DMA free %u largest %u; %d blocks in use (%u bytes), %d free;"
           " largest in use:", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL), t.used, (unsigned)t.usedBytes, t.free);
    for (int i = 0; i < HEAP_TOP && t.n[i]; i++) printf(" %u", (unsigned)t.n[i]);
    printf("\n");
}
#endif
static void cmd_open(const char *a, const char *b)
{
    for (int i = 0; a && i < napps; i++)
        if (!strcmp(apps[i]->id, a) && apps[i]->on_open) { devApp = apps[i]; devReq = 1; printf("@OK open %s\n", a); return; }
    printf("@ERR open: no app %s\n", a ? a : "");
}
// have ID on|off: an optional app got or removed, as the Store does it
static bool devHave;
static void cmd_have(const char *a, const char *b)
{
    char id[24] = "";
    if (!a || !a[0]) {                                   // which there are, and which the user has (IDK Companion's Store)
        bool on;
        const fig_app_t *o;
        for (int i = 0; (o = fig__app_optional(i, &on)); i++) printf("@HAVE %s %s\n", o->id, on ? "on" : "off");
        printf("@OK have\n");
        return;
    }
    sscanf(a, "%23s", id);
    if (!b) b = strchr(a, ' ');
    devApp = id[0] ? fig__app_any(id) : NULL;
    if (!devApp || !devApp->optional) { printf("@ERR have: no optional app %s\n", id); return; }
    devHave = !(b && strstr(b, "off"));
    devReq = 9; printf("@OK have %s\n", id);
}
static void cmd_home(const char *a, const char *b) { devReq = 2; printf("@OK home\n"); }
static void cmd_tour(const char *a, const char *b) { devReq = 3; printf("@OK tour\n"); }
// lock: the screen off at once, from the console (tests and measuring)
static void cmd_lock(const char *a, const char *b) { devReq = 6; printf("@OK lock\n"); }
// trace on|off: every touch sample, its owner and the progress, as "@T" lines (nav.h)
static void cmd_trace(const char *a, const char *b) { nav_trace = a && !strcmp(a, "on"); printf("@OK trace %s\n", nav_trace ? "on" : "off"); }
// notify APP TITLE|TEXT (a test notification from that app; spaces as '_' since the console splits on them)
static char devNote[96];
static void cmd_notify(const char *a, const char *b)
{
    for (int i = 0; a && i < napps; i++)
        if (!strcmp(apps[i]->id, a)) {
            snprintf(devNote, sizeof devNote, "%s", b ? b : "Test");
            for (char *c = devNote; *c; c++) if (*c == '_') *c = ' ';
            devApp = apps[i]; devReq = 4; printf("@OK notify %s\n", a); return;
        }
    printf("@ERR notify: no app %s\n", a ? a : "");
}

// face md|bd|co|cd (that face, at once) | picker | edit | leave | reload | app ID (that app as the face) | off (a face again)
static char devFace[32];
static void cmd_face(const char *a, const char *b)
{
    snprintf(devFace, sizeof devFace, "%s%s%s", a ? a : "", b ? " " : "", b ? b : "");
    devReq = 5; printf("@OK face %s\n", devFace);
}
static void cmd_wrist(const char *a, const char *b)     // wrist turn|shake
{
    (void)b;
    if (!a || (strcmp(a, "turn") && strcmp(a, "shake"))) { printf("@ERR wrist turn|shake\n"); return; }
    devReq = a[0] == 't' ? 11 : 12; printf("@OK wrist %s\n", a);
}
static void cmd_faces(const char *a, const char *b) { (void)a; (void)b; devReq = 8; }
void fig__face_command(const char *s)
{
    extern void fig__face_set(const char *code);
    char w[16] = "", arg[24] = "";
    sscanf(s, "%15s %23s", w, arg);
    if (!strcmp(w, "picker")) fig__face_change();
    else if (!strcmp(w, "edit")) { fig_nav_jump(NULL); fig__home_reset(); fig__face_picker(); fig__face_edge_tap(); }
    else if (!strcmp(w, "leave")) fig__face_leave();
    else if (!strcmp(w, "reload")) fig__face_reload();          // after a "set fc.…" from the console
    else if (!strcmp(w, "app")) { for (int i = 0; i < napps; i++) if (!strcmp(apps[i]->id, arg)) fig_face_app_set(apps[i], true); }
    else if (!strcmp(w, "off")) { const fig_app_t *fa = fig_face_app(); if (fa) fig_face_app_set(fa, false); }
    else fig__face_set(w);
}

/// The screen on now, as a press turns it on (a board's notification from the phone: boards/wp2)
void fig__wake_now(void) { devReq = 7; }
/// The power menu (a board that is told of its button's hold, not of its being down: boards/wp2)
void fig__power_now(void) { devReq = 10; }
/// A turn (0) or a shake (1) of the wrist the board read (sys/settings_app.c, Wrist gestures).
void fig__wrist_now(int which) { if (!devReq) devReq = 11 + (which == 1); }

static void dev_requests(double tn)
{
    int r = devReq;
    if (!r) return;
    devReq = 0;
    if (r == 6) { lock(tn); return; }
    if (r == 9) { bool on; for (int i = 0; fig__app_optional(i, &on); i++) if (fig__app_optional(i, &on) == devApp) { if (on != devHave) fig__app_optional_set(devApp, devHave); break; } return; }
    if (r >= 11) { extern void fig__wrist(int which); if (!locked && !fig__charge_on()) fig__wrist(r - 11); return; }
    if (r == 8) { extern void fig__face_list(void); fig__face_list(); return; }     // (the screen stays as it is)
    wake(tn);
    if (r == 7) return;
    if (r == 10) { if (!fig_power_menu_up()) { fig_sfx(FIG_SFX_CLICK); fig_power_menu(); } return; }
    if (r == 5) { fig__face_command(devFace); return; }
    if (r == 4) {
        char *bar = strchr(devNote, '|');
        if (bar) *bar = 0;
        fig_notify(devApp, devNote, bar ? bar + 1 : "", NULL, NULL);
        return;
    }
    fig_dialogs_close_now();
    fig_nav_jump(NULL);
    fig__home_reset();
    if (r == 1 && devApp && devApp->on_open && fig_nav_root() != devApp->face_screen) { const void *b = fig__blame_push(devApp); devApp->on_open(); fig__blame_pop(b); }
    if (r == 3) fig_tour_start();
}

// ----- the frame -----

static void draw_all(void)
{
    if (fig__charge_on()) { if (!fig__nav_still_only) fig__charge_draw(); return; }     // (nothing else is under it)
    fig_xf_t pf;
    float pa, pt;
    fig_dialog_parent(&pf, &pa, &pt);
    const char *lead = NULL;
    const int64_t ts = esp_timer_get_time();
    float tta = nav_draw(&pf, pa * fig__menu_parent_alpha(), &lead);
    extern void nav_prof_add(const char *what, int64_t t0);
    int64_t tc = esp_timer_get_time();
    if (gfx_live_now()) gfx_live_part(GFX_PART_SCREEN, ts);
    fig__menu_draw();                            // an app menu's sheet, over its screen
    fig_dialog_draw();
    fig_xf_t tf;
    tta *= nav_time_xf(&tf);                     // ScrollAway: it rises, shrinks and fades as the content scrolls
    tta *= fig__menu_time_alpha();               // a menu's sheet coming down over it
    if (tta * pt > 0.004f) {
        const fig_screen_t *top = fig_nav_top();
        fig__set_theme(nav_theme_of(top));
        float beside, from = nav_time_from(&beside);              // beside the top bar's button (no lead there), or centred
        fig_time_text_at(&tf, tta * pt, beside > 0.5f ? NULL : lead, from, beside);
        fig__set_theme(NULL);
    }
    if (fig_notify_showing()) fig_notify_draw();
    if (fig_tour_on()) fig_tour_draw();
    fig__mic_draw();                             // the live-mic indicator, over everything (fig_perm.h)
    if (gfx_live_now()) gfx_live_part(GFX_PART_OVER, tc);
    nav_prof_add("over", tc);                    // (the slow-frame log: menus, dialogs, TimeText, the card, the mic)
}

static bool skippedLast;              // the last frame drew nothing (the pacing waits one refresh, not k)
int fig__retained_frames;             // frames that redrew only a screen's moving part (the frame log)

/// The top screen's moving part, when only it may be drawn: the screen on top and still, nothing over it (a dialog, a
/// menu or its sheet, a notification card, the tour), drawn at rest (no dialog's transform).
static bool moving_part_now(int box[4]);
/// Nothing is drawn over the screens, and no dialog moves them.
static bool screens_alone(void)
{
    if (fig_notify_showing() || fig_tour_on() || fig_menu_up() || fig_dialog_any() || fig__menu_parent_alpha() < 1) return false;
    fig_xf_t pf; float pa, pt;
    fig_dialog_parent(&pf, &pa, &pt);
    return pf.k == 1 && pf.tx == 0 && pf.ty == 0 && pa >= 1 && pt >= 1;
}
/// The same, but for a top bar's blind.
static bool blind_alone(void)
{
    if (fig_notify_showing() || fig_tour_on() || fig_dialog_any()) return false;
    fig_xf_t pf; float pa, pt;
    fig_dialog_parent(&pf, &pa, &pt);
    return pf.k == 1 && pf.tx == 0 && pf.ty == 0 && pa >= 1 && pt >= 1;
}
/// The same, as the screen's boxes (.moving_boxes; a tool blind's and .moving_box's: one): how many (0: not now).
static int moving_parts_now(int b[][4], int max)
{
    extern int fig__nav_moving_boxes(int b[][4], int max);
    int one[4];
    if (fig__charge_on()) return fig__charge_boxes(b, max);
    if (fig_menu_up() || !fig_nav_top()->moving_boxes) return moving_part_now(one) ? (memcpy(b[0], one, sizeof one), 1) : 0;
    if (fig_notify_showing() || fig_tour_on() || fig__menu_parent_alpha() < 1) return 0;
    fig_xf_t pf; float pa, pt;
    fig_dialog_parent(&pf, &pa, &pt);
    if (pf.k != 1 || pf.tx != 0 || pf.ty != 0 || pa < 1 || pt < 1) return 0;
    int n = fig__nav_moving_boxes(b, max), k = 0;
    for (int i = 0; i < n; i++) if (b[i][0] < b[i][2] && b[i][1] < b[i][3]) { if (k != i) memcpy(b[k], b[i], sizeof b[i]); k++; }
    return k;
}

static bool moving_part_now(int box[4])
{
    if (fig_menu_up()) {                                    // a tool blind open and still: its moving part (API 1.14)
        if (!fig__menu_moving_box(box) || fig_notify_showing() || fig_tour_on() || fig_dialog_any()) return false;
        return box[0] < box[2] && box[1] < box[3];
    }
    if (!fig__nav_moving_box(box)) return false;
    if (fig_notify_showing() || fig_tour_on() || fig_menu_up() || fig__menu_parent_alpha() < 1) return false;   // (the mic's indicator is still: it doesn't stop it)
    fig_xf_t pf; float pa, pt;
    fig_dialog_parent(&pf, &pa, &pt);
    if (pf.k != 1 || pf.tx != 0 || pf.ty != 0 || pa < 1 || pt < 1) return false;
    return box[0] < box[2] && box[1] < box[3];
}

static void join_regions(int r[][4], int i, int j, int *nr)
{
    if (r[j][0] < r[i][0]) r[i][0] = r[j][0];
    if (r[j][1] < r[i][1]) r[i][1] = r[j][1];
    if (r[j][2] > r[i][2]) r[i][2] = r[j][2];
    if (r[j][3] > r[i][3]) r[i][3] = r[j][3];
    memmove(r[j], r[--*nr], sizeof r[j]);
}
/// Regions to redraw (reference px), any that touch merged (a pixel is drawn once a frame), to 3 at most (each costs a
/// pass of the drawing): then the pair whose union adds the least area merges too. How many are left.
static int merge_regions(int r[][4], int nr)
{
    for (;;) {
        int bi = -1, bj = 0; long best = -1;
        for (int i = 0; i < nr; i++) for (int j = i + 1; j < nr; j++) {
            if (r[i][0] <= r[j][2] + 24 && r[j][0] <= r[i][2] + 24 && r[i][1] <= r[j][3] + 24 && r[j][1] <= r[i][3] + 24) { bi = i; bj = j; best = 0; i = nr; break; }
            if (nr <= 3) continue;
            int x0 = r[i][0] < r[j][0] ? r[i][0] : r[j][0], y0 = r[i][1] < r[j][1] ? r[i][1] : r[j][1];
            int x1 = r[i][2] > r[j][2] ? r[i][2] : r[j][2], y1 = r[i][3] > r[j][3] ? r[i][3] : r[j][3];
            long add = (long)(x1 - x0) * (y1 - y0) - (long)(r[i][2] - r[i][0]) * (r[i][3] - r[i][1]) - (long)(r[j][2] - r[j][0]) * (r[j][3] - r[j][1]);
            if (best < 0 || add < best) { best = add; bi = i; bj = j; }
        }
        if (bi < 0) return nr;
        join_regions(r, bi, bj, &nr);
    }
}
/// One frame: each region drawn under its own clip, then sent region by region (the panel keeps the rest).
static void draw_regions(int r[][4], int nr)
{
    phase = "begin (waiting for the frame to be sent)";
    gfx_retain_next();
    gfx_begin();
    phase = "draw";
    for (int i = 0; i < nr; i++) {
        gfx_frame_clip(r[i][0], r[i][1], r[i][2], r[i][3]);
        gfx_frame_region();
        FIG_SEM(host_sem_frame_begin());         // (each pass draws all of it: the simulator's tree is the last one's)
        draw_all();
    }
    gfx_retain(); fig__retained_frames++;
    phase = "end (queueing the frame)";
    gfx_end();
}

/// What changed since the panel's frame, wherever it is, drawn and sent alone (gfx.h, gfx_damage): a probe of the whole
/// frame says where. False: draw all of it. probed: the pass just made was that probe.
static bool draw_damage(bool probed)
{
    if (!gfx_damage_worth()) return false;
    if (!probed) {
        phase = "probe (what changed)";
        gfx_probe_begin();
        draw_all();
    }
    int r[GFX_DAMAGE_MAX][4], n = gfx_damage(r);
    if (n == 0) { gfx_skip(); skippedLast = true; return true; }
    if (n > 0) n = merge_regions(r, n);
    long area = 0;
    for (int i = 0; i < n; i++) area += (long)(r[i][2] - r[i][0]) * (r[i][3] - r[i][1]);
    if (n < 0 || area > (long)FIG_REF_W * FIG_REF_H * 6 / 10) return false;
    gfx_damage_commit();
    draw_regions(r, n);
    return true;
}

/// With the screen off: whether an app's on_frame runs now (it has an ongoing activity, once a second; or the time it
/// asked for with fig_wake_at has come).
static bool background_due(int i, double fn)
{
    if (wakeAt[i] >= 0 && fn >= wakeAt[i]) return true;
    bool has = false;
    fig_ongoing_progress(apps[i], &has);
    return has && fn - bgLast[i] >= 0.98;
}



__attribute__((weak)) bool board_ambient(void) { return false; }
__attribute__((weak)) float board_touch_age(void) { return 0; }

// A list or the launcher's grid moves on its own or under the finger; said in its step.
static bool listMoves;
bool fig__finger(void) { return touchOn; }
bool fig__fast_scroll;
void fig__list_moves(bool on) { listMoves |= on; }

uint32_t fig__frame_no;                 // (wasm_apps.c: an app's drawing is kept for one)
static int64_t frameStartUs, perfStepEndUs;
static uint32_t perfProbeUs;
static int perfMv;
/// The clock a probe is timed by: the pictures drawn in it are their own phase.
static int64_t probe_clock(void) { extern volatile int64_t gfx__perf_pic_us; return esp_timer_get_time() - gfx__perf_pic_us; }

// A still screen gets the next scroll's pictures ready (gfx.h gfx_sprites_rest), once it has stood a moment.
#define REST_S 0.03
static double drawnAt;                   // something was last drawn, or moved
static bool restAlone;                   // nothing over the screen, nothing on the glass
/// (boards/wp2, whose loop sleeps while the screen is still) ms till there is some of that to do, at most cap.
int fig__rest_ms(int cap)
{
    if (locked || !restAlone || !gfx_sprites_due()) return cap;
    const int ms = (int)((REST_S - (fig_now() - drawnAt)) * 1000) + 1;
    return ms < 1 ? 1 : ms > cap ? cap : ms;
}

int fig__apps_list(const char **ids, bool *wasm, int cap)
{
    int m = napps < cap ? napps : cap;
    for (int i = 0; i < m; i++) {
        ids[i] = apps[i]->id;
        wasm[i] = fig__wasm_is(apps[i]);
    }
    return m;
}

/// A motion the board may show by itself (board.h board_move): mv says so and moves it (1: what it goes to is to be drawn
/// first, rest does; 2: it is on its way; 0: not one). True: this frame is done.
static bool board_shows(int (*mv)(bool), void (*rest)(void (*)(void)), bool alone, const char *what)
{
    int m = mv(alone);
    if (m == 1) {
        phase = what;
        gfx_move_next();
        gfx_begin();
        rest(draw_all);
        gfx_end();
        m = mv(true);
    }
    if (!m) return false;
    perfMv = m; gfx_skip(); skippedLast = false;
    return true;
}

static void frame_inner(float dt, double tn)
{
    fig__frame_no++;
    fig__wall_step();                 // the face's picture, given back when it isn't drawn (sys/wall.c)
    cp_step();                        // the phone's companion: what waits is sent, what got no answer ends (core/companion.c)
    { extern void fig__nav_deferred(void); fig__nav_deferred(); }   // screen changes other tasks asked for (nav.c: logged)
    {   // the board's always-on display (board_ambient): locked while it holds, awake when it ends
        static bool amb;
        bool a = board_ambient();
        if (a != amb) {
            amb = a;
            if (a) { ambientMin = -1; lock(tn); }     // (locked already: drawn again, the panel just changed its mode)
            else { lockLook = 0; wake(tn); gfx_invalidate(); }
        }
    }
    int tpx = 0, tpy = 0;
    bool on = board_touch(&tpx, &tpy);  // (locked: each time the loop runs, which is only when something woke it)
#if GFX_SCALED
    // the panel's pixel to the 466 reference space every screen reads touches in (fig_gfx.h): its centre, mapped
    float px = gfx_ref(tpx + 0.5f) - 0.5f, py = gfx_ref(tpy + 0.5f) - 0.5f;
#else
    int px = tpx, py = tpy;
#endif
    touchOn = on;
    static double touched;                         // when the finger did that: its speed is by these times
    touched = fmax(tn - board_touch_age(), touched);
    if (locked) {                     // a touch turns it on and is used up (after a no-touch sample since locking)
        if (!on) touchClear = true;
        else if (touchClear && !swallowTouch) { wake(tn); swallowTouch = true; }
    }
    if (swallowTouch) { if (!on) swallowTouch = false; on = false; }
    static bool was_on, was_on_led;
    bool edge = on != was_on || board_top() != top.was || board_bottom() != bot.was;   // input changed: draw for real
    if (fig__perf_on) fig__perf_input((board_top() && !top.was) || (board_bottom() && !bot.was), on && !was_on,
                                      frameStartUs - (int64_t)(board_touch_age() * 1e6));
    if (on && !was_on) { extern volatile int64_t gfx_mark_t0; gfx_mark_t0 = esp_timer_get_time(); }   // touch-to-photon: this frame's send is timed
    was_on = on;
    phase = "input";
    bool taken = locked || fig__charge_touch(on) || fig_tour_touch(on, px, py) || fig_notify_touch(on, px, py) || fig_dialog_touch(on, px, py, touched) ||
                 fig__menu_touch(on, px, py, touched);
    if (taken && !locked) fig_nav_touch_cancel();                       // a layer over the screens took the finger: its gesture ends
    if (!taken) {
        float hx, hy;
        if (fig_tour_handover(&hx, &hy)) nav_touch(true, hx, hy, tn - 1.0 / 30);   // where the finger went down
        nav_touch(on, px, py, touched);
    }
    buttons(tn);
    // the knob (fig_hw.h): a turn with the screen off turns it on and is used up; else to whoever takes it (rotary.c)
    int detents = board_knob_take();
    if (detents && locked) { wake(tn); detents = 0; }
    { extern void fig__rotary_input(int d); if (!locked) fig__rotary_input(detents); }
    if ((on && !was_on_led) || (board_top() && !top.was) || detents) { extern void fig__leds_input(void); fig__leds_input(); }
    { extern void fig__touch_finger(bool on); fig__touch_finger(on && !taken); }   // (a pager's light: rotary.c)
    was_on_led = on;
    screen_timer(tn, on || board_top() || board_bottom() || detents);
    dev_requests(tn);
    if (lockReq) { lockReq = false; lock(tn); }
    fig_power_step();
    phase = "services";
    {   // the launcher's kept icons go with it (ui/app_icon.c)
        extern void fig__app_icon_drop(void);
        if (!fig_nav_moving() && !fig_nav_on_stack(&FIG_SCREEN_LAUNCHER)) fig__app_icon_drop();
        extern void fig__recents_idle(void);
        if (!on && !listMoves && !fig_nav_moving()) fig__recents_idle();       // (sys/recents_ui.c)
    }
    { extern void fig__clock_step(void); fig__clock_step(); }   // SNTP's word, the last known time (sys/clock.c)
    fig__imu_frame(fig_now());                     // the IMU's readings for the apps that started it (imu.h)
    { extern void fig__watch_frame(double now); fig__watch_frame(fig_now()); fig__health_frame(fig_now()); }
    { extern void fig__storage_tidy(double now); fig__storage_tidy(fig_now()); }   // another firmware's old files (sys/storage_ui.c)   // heart rate, GPS (core/watch.c)
    {   // on the charger: the screen comes on, the charging motion plays and stays (sys/charge.c)
        const bool plays = fig__charge_on();
        const int news = fig__charge_step(fig_now(), locked);
        if (news && !fig_dialog_any() && !fig_notify_showing() && !fig_tour_on() && !fig_mic_live() && !cp_waiting() && !fig_safe_mode()) {
            if (locked) wake(tn);
            fig__charge_start(fig_now(), news == 2);
        }
        if (plays && !fig__charge_on()) memAgain = true;
    }
    fig__http_frame();                             // finished HTTPS requests: their callbacks, here on the frame loop (http.h)
    fig__link_frame();                             // figOS Link: its events, the apps' callbacks, which sessions to hold (fig_link.h)
    { extern void fig__wifi_frame(void); fig__wifi_frame(); }   // Wi-Fi: a joined network saved, the hotspot (sys/wifi_ui.c)
    { extern int board_find_phone(int set); board_find_phone(-1); }   // a ringing phone stopped at its time (qs.c)
    fig__wasm_frame();                             // installs and removals asked for on the console (sys/wasm_apps.c)
    { extern void fig__voice_frame(void); fig__voice_frame(); }   // Gemini, voice replies (sys/voice_ui.c)
    fig__mic_frame();                              // the mic only for the app in front (fig_perm.h)
    phase = "apps";
    double fn = fig_now();
    bool poked = console_poked;                          // (a console command: every app once, also with the screen off)
    console_poked = false;
    for (int i = 0; i < napps; i++) {
        extern void recovery_crash_hook(const fig_app_t *app, bool in_start);
        if (!apps[i]->on_frame) { if (!locked) { const void *b = fig__blame_push(apps[i]); recovery_crash_hook(apps[i], false); fig__blame_pop(b); } continue; }
        if (locked && !poked && !background_due(i, fn)) continue;   // the screen off: only what's due (API 1.17)
        if (locked) bgLast[i] = (float)fn;
        if (wakeAt[i] >= 0 && fn >= wakeAt[i]) wakeAt[i] = -1;   // used up
        const void *b = fig__blame_push(apps[i]);       // a crash in here is the app's (recovery.h)
        recovery_crash_hook(apps[i], false);            // (the console's `crash app ID` test)
        apps[i]->on_frame(locked && dt > 0.1f ? 0.1f : dt);
        fig__blame_pop(b);
    }
    phase = "step";
    { extern void fig__rotary_step_begin(void); fig__rotary_step_begin(); }   // what steps now offers itself to the knob
    listMoves = false;
    nav_step(dt);
    fig__menu_step(dt);
    fig_dialog_step(dt);
    fig_notify_step(dt);
    fig_tour_step(dt);
    if (!locked) memory_step(fn);
    if (wokeAt >= 0 && tn - wokeAt > 0.15) {
        gfx_invalidate();
        wokeAt = -1;
        if (!locked && !dimmed && !board_ambient() && board_autobright_get() <= 0) board_brightness(panel_pct());
    }
    skippedLast = false;
    { extern void fig__leds_step(float dt); fig__leds_step(locked && dt > 0.1f ? 0.1f : dt); }   // the lights (leds.c)
    fig__usage_step(!locked ? FIG_USE_ON : lockLook == 2 || board_ambient() ? FIG_USE_AOD : FIG_USE_DARK,
                    fig_app_foreground() ? fig_app_foreground()->id : NULL);
    // an always-on display: the ambient face (the time and date, dim) once a minute
    if (locked && (lockLook == 2 || board_ambient())) {
        long m = (long)(time(NULL) / 60);
        if (m != ambientMin) {
            ambientMin = m;
            extern void fig__face_ambient_draw(void);
            gfx_invalidate();
            gfx_begin(); fig__face_ambient_draw(); gfx_end();
            return;
        }
    } else ambientMin = -1;
    if (locked && lockLook == 1) {    // black, once
        lockLook = 0;
        const fig_xf_t id = { 1, 0, 0 };
        gfx_invalidate();
        gfx_begin(); fig_rrect(&id, 0, 0, FIG_REF_W, FIG_REF_H, 0, (fig_color_t){ 0, 0, 0 }, 1); gfx_end();
        return;
    }
    if (locked) { gfx_skip(); skippedLast = true; return; }   // nothing drawn or sent while the screen is off
    fig__gpu_step(tn);
    if (fig__perf_on) perfStepEndUs = esp_timer_get_time();
#ifdef FIG_FRAME_HZ
    static bool wasMoving, settleDraw;
    static double lastTouch = -1;
    if (on) lastTouch = tn;
    const bool inMotion = listMoves || fig_nav_moving();
    fig__fast_scroll = listMoves && !fig_nav_moving();
    if (inMotion) { gfx_coarse(); settleDraw = true; }
    else if (wasMoving || settleDraw) {
        if (on || (lastTouch >= 0 && tn - lastTouch < 0.25)) settleDraw = true;
        else { gfx_invalidate(); settleDraw = false; }
    }
    wasMoving = inMotion;
#endif
    // the pictures of what moved stay while the screen does: the next flick has them (a transition or another screen has
    // better use for the memory). What they show is looked at again as a finger comes down, or as something moves with none
    static double movedAt;
    static bool heldOn, moved, arriving;             // (arriving: what is there is the next screen's, below)
    if (!fig_nav_moving()) arriving = false;
    if (listMoves ? !moved && !on : on && !heldOn) gfx_sprites_recheck();
    if (listMoves) movedAt = fn;
    else if ((fig_nav_moving() && !arriving) || fig_dialog_any()) gfx_sprites_drop();
    else if (movedAt > 0 && fn - movedAt > 1.2 && !on) { movedAt = 0; gfx_sprites_spare(); }
    if (moved != listMoves) {
        extern uint32_t gfx_sprites_late;
        extern uint32_t gfx_sprites_missed;
        extern uint32_t gfx_sprites_unpacked;
        static uint32_t late, missed, packed;
        if (moved) ESP_LOGI(TAG, "scrolled %s: %lu pictures drawn on the way, %lu had no memory, %lu were packed", fig_nav_top()->name, (unsigned long)(gfx_sprites_late - late), (unsigned long)(gfx_sprites_missed - missed), (unsigned long)(gfx_sprites_unpacked - packed));
        late = gfx_sprites_late; missed = gfx_sprites_missed; packed = gfx_sprites_unpacked;
#if defined(GFX_HW_COV_SELFTEST)                    // (the simulator of the watch alone)
        static gfx_live_cost_t was;
        const gfx_live_cost_t c = gfx_live_cost;
        if (moved) {
            #define D(k) (unsigned)(c.part[k].us - was.part[k].us)
            const unsigned n = c.part[GFX_PART_SCREEN].n - was.part[GFX_PART_SCREEN].n;
            ESP_LOGI(TAG, "cost %s: %u frames, us: screen %u = wait %u late %u packed %u ahead %u shapes %u (%u) looks %u bars %u clears %u; end %u over %u. By the display %u, by the CPU %u; let go %u; %d KB of pictures, %u free", fig_nav_top()->name, n,
                D(GFX_PART_SCREEN), D(GFX_PART_WAIT), D(GFX_PART_LATE), D(GFX_PART_PACKED), D(GFX_PART_AHEAD), D(GFX_PART_SHAPES), (unsigned)(c.part[GFX_PART_SHAPES].n - was.part[GFX_PART_SHAPES].n),
                D(GFX_PART_LOOKS), D(GFX_PART_BARS), (unsigned)(c.clears_us - was.clears_us), D(GFX_PART_END), D(GFX_PART_OVER),
                (unsigned)(c.pics - was.pics), (unsigned)(c.part[GFX_PART_PACKED].n - was.part[GFX_PART_PACKED].n), (unsigned)(c.released - was.released), gfx_sprites_kb(), (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
            #undef D
        }
        was = c;
#endif
    }
    heldOn = on; moved = listMoves;
    // a transition the board shows itself (board.h board_move): the screen it goes to drawn once, then only moved. A top
    // bar's blind on its way down or up is one too
    const bool plain = blind_alone() && !fig__charge_on() && !fig_mic_live();
    const bool clear = !fig_notify_showing() && !fig_tour_on() && !fig_nav_moving() && !fig__menu_settling() && !fig__charge_on() && !fig_mic_live();
    if (board_shows(fig__dialog_move, fig__dialog_at_rest, clear, "draw (a dialog's end)")) return;
    if (board_shows(fig__menu_move, fig__menu_at_rest, plain && !fig_nav_moving(), "draw (a blind's end)")) return;
    if (board_shows(fig__home_move, fig__home_at_rest, plain && screens_alone(), "draw (a page)")) return;
    int mv = fig__nav_move(plain && screens_alone());
    perfMv = mv;
    if (mv == 1) {
        phase = "draw (a transition's end)";
        gfx_move_next();
        gfx_begin();
        fig__nav_rest(true);
        draw_all();
        fig__nav_rest(false);
        gfx_end();
        mv = fig__nav_move(true);
    }
    if (mv == 2 && !on && !listMoves && !fig__menu_settling()) {
        // the display moves it, and this thread has nothing to do till it is there: the pictures of the next screen's first scroll. (They were begun
        // once it stood still, and who scrolled at once had every row drawn on the way.) A step of them is shorter than a refresh's wait
        phase = "pictures (a transition)";
        const int64_t pt0 = fig__perf_on ? probe_clock() : 0;
        arriving = true;
        fig__nav_rest(true);
        gfx_sprites_away(true); gfx_sprites_rest(true);
        gfx_probe_begin();
        draw_all();
        gfx_probe_hash(NULL);
        gfx_sprites_rest(false); gfx_sprites_away(false);
        fig__nav_rest(false);
        if (pt0) perfProbeUs += (uint32_t)(probe_clock() - pt0);
    }
    if (mv) { gfx_skip(); skippedLast = false; return; }
    if (listMoves && board_moves()) {                // its frames one after another, no part of them kept
        gfx_live_next(true);
        if (gfx_probe_worth()) {                     // (a finger holding it still)
            phase = "probe (a list)";
            int64_t pt0 = fig__perf_on ? probe_clock() : 0;
            gfx_probe_begin();
            draw_all();
            bool same = gfx_probe_end();
            if (pt0) perfProbeUs += (uint32_t)(probe_clock() - pt0);
            if (same) { gfx_live_next(false); gfx_skip(); skippedLast = false; return; }
        }
        phase = "draw (a list)";
        gfx_begin();
        draw_all();
        const int64_t te = esp_timer_get_time();
        gfx_end();
        gfx_live_part(GFX_PART_END, te);
        return;
    }
    if (gfx_live()) {
#ifdef FIG_FRAME_HZ
        if (on || (lastTouch >= 0 && tn - lastTouch < 0.25)) settleDraw = true;
        else gfx_invalidate();
#else
        gfx_invalidate();
#endif
    }                // it stopped: whole, with its dither
    // unchanged frames: when the last frame drawn was the one before it again, draw this one as a probe first (only the
    // hash of what it would draw); the same as the panel shows: nothing is drawn or sent (gfx.h)
    bool probed = false;
    if (!edge && gfx_probe_worth()) {
        phase = "probe";
        int64_t pt0 = fig__perf_on ? probe_clock() : 0;
        restAlone = !on && board_moves() && (fig_menu_up() ? fig__menu_still() && plain : screens_alone() && plain);
        gfx_sprites_rest(restAlone && fn - drawnAt >= REST_S);
        gfx_probe_begin();
        draw_all();
        bool same = gfx_probe_end();
        gfx_sprites_rest(false);
        if (pt0) perfProbeUs += (uint32_t)(probe_clock() - pt0);
        if (same) { gfx_skip(); skippedLast = true; return; }
        probed = true;
    }
    // a screen's moving part (API 1.9, nav.h draw_moving): when nothing but it changed since the last frame (the frame
    // without it hashes the same), only its box now and last frame's are drawn and sent; the panel keeps the rest
    // (several boxes, .moving_boxes: each redrawn and sent as its own small frame, the last frame's boxes with them)
    int mb[FIG_MOVING_MAX][4];
    static int (*lastBox)[4], nLast;                 // [FIG_MOVING_MAX] (PSRAM: statics are internal RAM)
    if (!lastBox) lastBox = heap_caps_calloc(FIG_MOVING_MAX, sizeof *lastBox, MALLOC_CAP_SPIRAM);
    static uint32_t stillHash;
    static bool stillValid;
    int nb = lastBox ? moving_parts_now(mb, FIG_MOVING_MAX) : 0;   // (no room for the table: whole frames)
    bool part = nb > 0;
    bool retained = false;
    if (part) {
        phase = "probe (still part)";
        int64_t pt0 = fig__perf_on ? probe_clock() : 0;
        gfx_probe_begin();
        fig__nav_still_only = true;
        draw_all();
        fig__nav_still_only = false;
        bool dirty;
        uint32_t h = gfx_probe_hash(&dirty);
        if (pt0) perfProbeUs += (uint32_t)(probe_clock() - pt0);
        retained = stillValid && !dirty && h == stillHash && gfx_retain_ok();
        stillHash = h; stillValid = !dirty;
    } else stillValid = false;
    int rr, rb[4];
    static uint32_t ringHash;
    static bool ringShown;                           // the last frame was the ring's, and this is its hash
    const bool ringWas = ringShown;
    ringShown = false;
    if (retained && !fig__charge_on() && fig__face_ring(&rr, rb) && !fig_mic_live()) {   // a face's ring: drawn alone over the rest (face.c; the charging screen has parts of its own)
        // (standing between two steps: nothing is drawn or sent, as for any other face)
        phase = "probe (the face's ring)";
        int64_t pt0 = fig__perf_on ? probe_clock() : 0;
        gfx_probe_begin();
        fig__face_ring_only = true;
        draw_all();
        fig__face_ring_only = false;
        bool dirty;
        const uint32_t h = gfx_probe_hash(&dirty);
        if (pt0) perfProbeUs += (uint32_t)(probe_clock() - pt0);
        ringShown = !dirty;
        if (ringWas && !dirty && h == ringHash) { gfx_skip(); skippedLast = true; return; }
        ringHash = h;
        phase = "begin (waiting for the frame to be sent)";
        gfx_ring_next(rr, rb);
        gfx_begin();
        phase = "draw";
        gfx_frame_clip(0, 0, FIG_REF_W, FIG_REF_H);
        FIG_SEM(host_sem_frame_keep());
        fig__face_ring_only = true;
        draw_all();
        fig__face_ring_only = false;
        gfx_retain(); fig__retained_frames++;
        phase = "end (queueing the frame)";
        gfx_end();
        return;
    }
    if (retained) {
        // the regions to send: each box now, each box last frame (where a part was), padded for antialiasing, and
        // any that touch merged (a pixel is drawn once a frame)
        int r[2 * FIG_MOVING_MAX][4], nr = 0, pad = 2;
        for (int i = 0; i < nb; i++) { r[nr][0] = mb[i][0] - pad; r[nr][1] = mb[i][1] - pad; r[nr][2] = mb[i][2] + pad; r[nr][3] = mb[i][3] + pad; nr++; }
        for (int i = 0; i < nLast; i++) { r[nr][0] = lastBox[i][0] - pad; r[nr][1] = lastBox[i][1] - pad; r[nr][2] = lastBox[i][2] + pad; r[nr][3] = lastBox[i][3] + pad; nr++; }
        nr = merge_regions(r, nr);
        memcpy(lastBox, mb, sizeof mb[0] * nb); nLast = nb;
        draw_regions(r, nr);
        return;
    }
    if (part) { memcpy(lastBox, mb, sizeof mb[0] * nb); nLast = nb; }
    if (!(listMoves || fig_nav_moving()) && draw_damage(probed && !part)) return;
    phase = "begin (waiting for the frame to be sent)";
    gfx_begin();
    phase = "draw";
    draw_all();
    phase = "end (queueing the frame)";
    gfx_end();
}

static void frame(float dt, double tn, bool gap_exempt)
{
    extern volatile int64_t gfx_begin_wait_us, gfx__perf_dither_us, gfx__perf_pic_us, gfx__perf_send_us;
    const bool was_locked = locked;
    frameStartUs = esp_timer_get_time();
    perfStepEndUs = 0;
    perfProbeUs = 0;
    perfMv = 0;
    if (fig__perf_on) { gfx_begin_wait_us = 0; gfx__perf_dither_us = 0; gfx__perf_pic_us = 0; }
    frame_inner(dt, tn);
    if (!skippedLast) {
        drawnAt = fig_now();
        // (something else shows, a cover that came from the phone: the pictures are looked at again now, not as the next scroll begins)
        static uint32_t looked;
        if (!listMoves && !gfx_moving() && !touchOn && drawnAt * 2 - looked >= 1) { looked = (uint32_t)(drawnAt * 2); gfx_sprites_recheck(); }
    }
    if (fig__perf_on) {
        int64_t endUs = esp_timer_get_time();
        bool drawn = !skippedLast && !locked;
        fig_perf_kind_t kind = (fig_nav_moving() || perfMv) ? FIG_PERF_TRANS
                             : (listMoves || gfx_live()) ? FIG_PERF_LIST : FIG_PERF_REST;
        // (0: it never got to drawing. The watch's clock turns once a ms: a step under one ends as it began)
        uint32_t step_us = (uint32_t)((perfStepEndUs ? perfStepEndUs : endUs) - frameStartUs);
        uint32_t wait_us = drawn && gfx_begin_wait_us > 0 ? (uint32_t)gfx_begin_wait_us : 0;
        uint32_t pic_us = drawn && gfx__perf_pic_us > 0 ? (uint32_t)gfx__perf_pic_us : 0;
        uint32_t dit_us = drawn && gfx__perf_dither_us > 0 ? (uint32_t)gfx__perf_dither_us : 0;
        uint32_t send_us = drawn && gfx__perf_send_us > 0 ? (uint32_t)gfx__perf_send_us : 0;
        uint32_t tot_draw = perfStepEndUs ? (uint32_t)(endUs - perfStepEndUs) : 0;
        uint32_t ov = perfProbeUs + pic_us + dit_us + wait_us;
        uint32_t draw_us = tot_draw > ov ? tot_draw - ov : 0;
        const char *scr = fig_nav_depth() ? fig_nav_top()->name : "-";
        fig__perf_record(kind, drawn, scr, frameStartUs, endUs, step_us, perfProbeUs, draw_us, pic_us, dit_us, wait_us, send_us,
                         gap_exempt || was_locked || locked);
    }
}

/// A board that sets its own rate (FIG_FRAME_HZ, boards/wp2): this frame's period in seconds. Twice the rate while the
/// frames are small: this thread's work leaves the stock firmware's two fifths of the short period (a bare 60 on the watch
/// starved them: boards/wp2/Makefile, FRAME_HZ), and the display can send it inside one (send: what its pixels take, not
/// the wait for the refresh before them, which is anything up to a period and flipped the rate at random). Two such frames
/// in a row before the rate doubles; two in a row that aren't end it, and then it takes twelve: a rate that comes and goes
/// reads as frames shown twice, worse than the slower one.
uint32_t fig__fast_frames;              // frames paced at the short period (the watch's console: fps)
uint32_t fig__work_ms;                  // ms of work in those loops, the waits for a buffer left out (the watch's console: fps)
double fig__frame_period(int hz, double work, double send, fig__pace_t *p)
{
    const double fast = 0.5 / hz;
    const bool fits = work < fast * 0.6 && send < fast * 0.85;
    if (fits == p->fast) p->n = 0;
    else if (++p->n >= (p->fast ? 2 : p->slowed ? 12 : 2)) { p->slowed = p->fast; p->fast = fits; p->n = 0; }
    return p->fast ? fast : 1.0 / hz;
}

double fig__live_period(int hz, double mine, double whole, fig__live_pace_t *p)
{
    const double fast = 0.5 / hz, k = p->n < 4 ? 1.0 / (p->n + 1) : 0.15;
    p->n++;
    p->mine += (mine - p->mine) * k; p->whole += (whole - p->whole) * k;
    // (the stock firmware's threads have what is left of the period: a third of it at least, over any dozen frames)
    // (a frame that runs over waits for no edge, so a few of them in a fast run cost a refresh each; the slow rate costs one every frame.
    // 0x10041's lists took 15.8 ms on the whole and 10.2 of this thread: at the limits of before, half of them went at 30)
    if (p->fast) p->fast = p->mine < fast * 0.72 && p->whole < fast * 1.06;
    else p->fast = p->n >= 2 && p->mine < fast * 0.63 && p->whole < fast * 0.96;
    return p->fast ? fast : 1.0 / hz;
}

#ifndef HOST
// Frame pacing: the loop starts on the panel's refresh edges (board_te_*), every k-th one, so frames come at an even
// 59.4, 29.7 or 19.8 a second rather than whenever they're ready (an uneven cadence reads as judder even when the
// average is higher). k is the fewest periods that hold both this frame's own work and the sender's last send (they
// overlap: frame n+1 is drawn while n is sent). k goes up after two frames in a row overrun, and down after ten in a
// row would have fitted one period fewer (three since 2026-11-05); a single slow frame just starts on the next edge. Setting "fps" 30 caps it.
// Motion after a rest (frames skipped as unchanged) starts again from k = 2: the rate a heavy motion before the rest
// settled on (a screen transition's 3) is not this one's, and a short motion (a fling of the launcher's grid: 6–10
// frames) ends before ten fitting frames could bring it down (2026-10-17: 19.8 → 29.7 fps on a 24-entry grid fling).
static int pace_k = 2, pace_over, pace_fit, pace_kmin = 1;
static int pace_rest;                 // frames skipped in a row
static double pace_work_sum, pace_occ_sum; static int pace_frames, pace_khist[4];   // for the frame log
static uint32_t pace_n;
static bool pace(double t_start)
{
    extern volatile int64_t gfx_send_occ_us, gfx_begin_wait_us;
    extern volatile int gfx_te_mode;
    int P = board_te_period_us();
    if (!gfx_te_mode || P <= 0) return false;
    if (skippedLast) {                // nothing was drawn: the next refresh edge (input stays at 59.4 Hz), k untouched
        uint32_t n = board_te_count(NULL) + 1;
        if (!board_te_wait(1, n, 40)) return false;
        pace_n = n;
        if (++pace_rest == 6) { pace_k = pace_kmin > 2 ? pace_kmin : 2; pace_over = pace_fit = 0; }   // a rest (0.1 s)
        return true;
    }
    bool first = pace_rest > 0;       // the first frame of a motion (a layer's picture is taken there: heavy once)
    pace_rest = 0;
    double work = now() - t_start - gfx_begin_wait_us / 1e6;
    double need = fmax(work, gfx_send_occ_us / 1e6) + 0.0015;
    pace_work_sum += work; pace_occ_sum += gfx_send_occ_us / 1e6; pace_frames++;
    int k = (int)ceil(need / (P / 1e6));
    if (k < pace_kmin) k = pace_kmin;
    if (k > 3) k = 3;
    // down again after 3 frames that fit (it was 10: a 300 ms transition whose first two frames ran over stayed at 19.8 fps
    // to its end, the "sluggish" opening on the board, 2026-11-05)
    if (first) { }
    else if (k > pace_k) { pace_fit = 0; if (++pace_over >= 2) { pace_k = k; pace_over = 0; } }
    else if (k < pace_k) { pace_over = 0; if (++pace_fit >= 3) { pace_k--; pace_fit = 0; } }
    else pace_over = pace_fit = 0;
    uint32_t n = board_te_count(NULL), target = pace_n + pace_k;
    if ((int32_t)(target - n) <= 0) target = n + 1;   // late: the next edge
    if (!board_te_wait(1, target, 60)) return false;
    pace_n = target;
    pace_khist[pace_k]++;
    return true;
}
#endif

// ----- the screen off: the loop sleeps until something wakes it -----

/// Link has work for the frame loop: a session up or being made, or durable messages waiting (it dials for them).
/// (Used only while link.c doesn't say when it's due: fig__link_due.)
static bool fig__link_busy(void)
{
    for (int k = 0; k < link_host_count(); k++) if (link_host_up(k) || link_host_connecting(k)) return true;
    for (int i = 0; i < napps; i++) if (fig_link_outbox(apps[i], NULL, 0)) return true;
    return false;
}


/// The link's next due time (fig_now seconds; INFINITY: none), when Link says (link.c sets it); without it, a second
/// while a session is up or being made.
double (*fig__link_due)(void);

/// When the loop has to run next with the screen off (fig_now seconds; INFINITY: only on an event).
static double next_due(double fn)
{
    double due = INFINITY;
    for (int i = 0; i < napps; i++) {
        if (!apps[i]->on_frame) continue;
        if (wakeAt[i] >= 0 && wakeAt[i] < due) due = wakeAt[i];
        bool has = false;
        fig_ongoing_progress(apps[i], &has);
        if (has && bgLast[i] + 1.0 < due) due = bgLast[i] + 1.0;
    }
    if (fig__link_due) { double d = fig__link_due(); if (d < due) due = d; }
    else if (fig__link_busy()) due = fmin(due, fn + 1.0);
    double log = pm_log_due() / 1e6 - t0;                      // the power log's minute (µs since boot → fig_now)
    if (log < due) due = log;
    if (fig_tour_on()) due = fmin(due, fn + 0.05);
    if (fig__health_due() < due) due = fig__health_due();      // limits and times it watches
    if (cp_waiting()) due = fmin(due, fn + 0.25);              // an answer from the phone: its messages and its time limit
    if (locked && (lockLook == 2 || board_ambient())) due = fmin(due, fn + 60 - (double)(time(NULL) % 60) + 0.05);   // the ambient minute
    { extern bool fig__leds_busy(void); if (fig__leds_busy()) due = fmin(due, fn + 0.05); }   // the lights breathing or ringing              // the tour's lock step counts the time it's been off
    return due;
}

/// For a board that waits elsewhere with its panel off (boards/wp2): the earliest fig_wake_at (fig_now seconds, INFINITY:
/// none), and whether the loop has anything to run now.
double fig__next_wake(void)
{
    double at = INFINITY;
    for (int i = 0; i < napps; i++) if (apps[i]->on_frame && wakeAt[i] >= 0 && wakeAt[i] < at) at = wakeAt[i];
    return at;
}
bool fig__due(void)
{
    static double sec;                                   // unlocked with the panel off: an ongoing activity's last second
    double fn = fig_now();
    if (locked) return next_due(fn) <= fn;
    if (fig__next_wake() <= fn) return true;
    if (fn - sec < 1) return false;
    bool has = false;
    for (int i = 0; i < napps && !has; i++) if (apps[i]->on_frame) fig_ongoing_progress(apps[i], &has);
    if (has) sec = fn;
    return has;
}

/// (boards/wp2, whose loop waits in host_pace) ms till the next thing due with the screen off, at most cap.
int fig__due_ms(int cap)
{
    double fn = fig_now(), d = next_due(fn) - fn;
    return d * 1000 < 20 ? 20 : d * 1000 > cap ? cap : (int)(d * 1000) + 1;
}

/// Wait with the screen off: until a button or a touch (GPIO wake sources), an event for the loop (pm_kick: Link, the
/// HTTPS client, the console) or the next thing due. While something is held (a finger, a button) it polls every 30 ms.
static void sleep_locked(void)
{
    if (!pm_enabled()) { vTaskDelay(pdMS_TO_TICKS(30)); return; }   // "pm" "off": the buttons polled, as before
    double fn = fig_now(), due = next_due(fn);
    bool held = touchOn || swallowTouch || top.was || bot.was;
    // at least 20 ms: a due time that stays in the past (a bug somewhere) can't turn the loop into a spin
    int ms = isinf(due) ? -1 : (int)fmax(20, (due - fn) * 1000 + 1);
    if (held && (ms < 0 || ms > 30)) ms = 30;
    bool longWait = ms < 0 || ms > 2000;           // the task watchdog (3 s) is for a loop that's stuck, not asleep
    phase = "asleep (the screen off)";
    asleep = true;
    if (longWait) esp_task_wdt_delete(NULL);
    if (pm_wait(ms) && pm_woken_at()) edgeAt = pm_woken_at();
    if (longWait) esp_task_wdt_add(NULL);
    asleep = false;
}

// ----- the boot's own watch: the bottom button before the frame loop reads it (recovery_window) -----

static volatile bool bootPoll;
static double uptime_now(void) { return esp_timer_get_time() / 1e6; }
/// Its stack in PSRAM: it only reads a GPIO and counts (recovery_press asks; the boot's task restarts, never this one).
static void boot_poll(void *arg)
{
    bool was = board_bottom();
    while (bootPoll) {
        bool on = board_bottom();
        if (on && !was) recovery_press(uptime_now());
        was = on;
        vTaskDelay(pdMS_TO_TICKS(15));
    }
    vTaskDelete(NULL);
}

static void wdt_feed(void) { esp_task_wdt_reset(); }

#ifdef HOST
// where the frame loop is, for the host's watchdog (tools/host/src/rtos.c): the phase, the app whose callback runs, the screen
static const char *loop_where(void)
{
    static char w[160];
    extern const char *fig__blamed_id(void);
    const char *app = fig__blamed_id();
    snprintf(w, sizeof w, "%s%s%s, screen %s", (const char *)phase, app ? ", app " : "", app ? app : "",
             fig_nav_depth() ? fig_nav_top()->name : "-");
    return w;
}
#endif

void fig_run(void)
{
    { extern void fig__loop_task_set(void); fig__loop_task_set(); }   // screens change only on this task (nav.c)
#ifdef HOST
    { extern void host_wdt_where(const char *(*)(void)); host_wdt_where(loop_where); }
#endif
    board_pmu_guard();                               // first of all: holding the top button 10 s turns it off, whatever hangs next
    { extern void recovery_freeze_test(void); recovery_freeze_test(); }   // (the console's `crash freeze`)
    vTaskPrioritySet(NULL, 3);                       // the frame loop: under the network's short bursts (4), over idle work
    // watched from here (3 s): the boot's stages, then every app's on_start, then the frame loop. A hang anywhere is a
    // task-watchdog reset, blamed on the app whose callback it was in (recovery.h)
    esp_task_wdt_add(NULL);
    logring_init();                                  // every log line, redacted, in a ring (`logs`, Link's sys/logs)
    console_start();
    phase = "boot: recovery";
    recovery_early();                                // why it restarted, the fault streak, quarantine, safe mode (recovery.h)
    esp_task_wdt_reset();
#ifndef HOST
    bootPoll = true;
    xTaskCreatePinnedToCoreWithCaps(boot_poll, "bootbtn", 2048, NULL, 6, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
#endif
    phase = "boot: settings";
    if (!settings_init()) recovery_settings_failed(settings_failure());   // never erased: safe mode, defaults (recovery.h)
    apps_filter();
    bool minimal = fig_safe_mode() || fig_resetting();
    // its stack in PSRAM (it only sleeps and logs; it never runs while the cache is off): 3 KB of internal RAM back
    xTaskCreatePinnedToCoreWithCaps(heartbeat, "beat", 3072, NULL, 10, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    char b[16];
    if (settings_get("seed", b, sizeof b)) { unsigned v; if (sscanf(b, "%x", &v) == 1) systemSeed = v; }
    SemaphoreHandle_t up = xSemaphoreCreateBinary();
    ESP_LOGI(TAG, "internal RAM free %u, largest block %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    BaseType_t ok = xTaskCreatePinnedToCore(setup_on_core1, "setup", 8192, up, 5, NULL, 1);
    if (ok != pdPASS) ESP_LOGE(TAG, "no setup task (%d)", (int)ok);
    // the board's set-up on core 1: waited for in steps, the watchdog fed for up to 10 s (then let to fire: stuck)
    phase = "boot: the board";
    bool boardUp = false;
    for (int i = 0; i < 40 && !boardUp; i++) {
        boardUp = xSemaphoreTake(up, pdMS_TO_TICKS(250)) == pdTRUE;
        esp_task_wdt_reset();
        recovery_poll();
    }
    if (!boardUp) xSemaphoreTake(up, portMAX_DELAY);   // (unfed from here: stuck past 10 s, the watchdog restarts it)
    vSemaphoreDelete(up);
    esp_task_wdt_reset();
    recovery_poll();
    // Wi-Fi first: it needs internal RAM, and the renderer's strips take a lot of what's left
    ESP_LOGI(TAG, "internal RAM before Wi-Fi %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    phase = "boot: Wi-Fi";
    if (!minimal) net_start();                       // (safe mode and a reset: no Wi-Fi)
    esp_task_wdt_reset();
    ESP_LOGI(TAG, "internal RAM after Wi-Fi %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    phase = "boot: power and sound";
    pm_init();                                       // the power service: held awake while the screen is on (pm.h)
    audio_init();
    esp_task_wdt_reset();
    fig_device_apply();
    { extern void fig__wrist_first(void); fig__wrist_first(); }
    audio_tone();                                    // a chime at start: the speaker works
    esp_task_wdt_reset();
    extern const fig_screen_t FIG_SCREEN_SAFE, FIG_SCREEN_RESETTING;
    nav_init(fig_resetting() ? &FIG_SCREEN_RESETTING : fig_safe_mode() ? &FIG_SCREEN_SAFE : &FIG_SCREEN_FACE);
    { extern void hwinfo_init(void); hwinfo_init(); }   // flash, i2c, rtc, flashbench (design/os/foundation.md)
    fig__perf_init();
    fig__gpu_start();
    fig_console_add("info", cmd_info);
    fig_console_add("open", cmd_open);
    fig_console_add("home", cmd_home);
    fig_console_add("have", cmd_have);
    fig_console_add("tour", cmd_tour);
    fig_console_add("lock", cmd_lock);
    fig_console_add("trace", cmd_trace);
    fig_console_add("notify", cmd_notify);
    fig_console_add("face", cmd_face);
    fig_console_add("faces", cmd_faces);
    fig_console_add("wrist", cmd_wrist);
    { extern void fig__clock_init(void); fig__clock_init(); }   // the time: its zone, a restart's, `clock` and `time` (sys/clock.c)
#ifndef HOST
    fig_console_add("heap", cmd_heap);
#endif
    fig__imu_init();
    { extern void fig__watch_init(void); fig__watch_init(); }
    esp_task_wdt_reset();
    // the manual recovery window: the boot's presses so far, and (after a fault) 2 s for them before any app runs
    recovery_window(uptime_now, NULL);               // (the boot's poll task counts the presses; it runs until the loop)
    if (!minimal) {
        phase = "boot: the store";
        fstore_set_tick(wdt_feed);                   // (a full store's open: a second or so, fed as it goes)
        fig__store();                                // the apps' store opened now, before the apps run
        esp_task_wdt_reset();
        phase = "boot: Link";
        fig__link_init();                            // before the apps' on_start: they register for Link there
        esp_task_wdt_reset();
        // apps that need a part this board hasn't (fig_app_t.needs: Level and Tilt Maze need the motion sensor) are
        // left out here, before anything of theirs runs
        for (int i = 0; i < napps;) {
            if (!apps[i]->needs || fig_has(apps[i]->needs)) { i++; continue; }
            ESP_LOGI(TAG, "%s needs a part this board hasn't (0x%lx): left out", apps[i]->id, (unsigned long)apps[i]->needs);
            for (int k = i; k + 1 < napps; k++) { apps[k] = apps[k + 1]; wakeAt[k] = wakeAt[k + 1]; }
            napps--;
        }
        phase = "boot: installed apps";
        fig__wasm_boot();                            // the installed apps join the list (sys/wasm_apps.c)
        esp_task_wdt_reset();
        phase = "boot: the apps' on_start";
        extern void recovery_crash_hook(const fig_app_t *app, bool in_start);
        for (int i = 0; i < napps; i++) {            // each watched on its own: 3 s, blamed on it
            esp_task_wdt_reset();
            const void *b = fig__blame_push(apps[i]);
            recovery_crash_hook(apps[i], true);      // (the console's `crash app ID [hang] start`)
            if (apps[i]->on_start) apps[i]->on_start();
            fig__blame_pop(b);
        }
        esp_task_wdt_reset();
        { extern void fig__face_boot(void); fig__face_boot(); }   // an app the user made the face: the root
        // the gesture tour, once, on the first start (Settings › Gestures starts it again)
        { char tv[4]; if (!settings_get("tour.done", tv, sizeof tv)) fig_tour_start(); }
        if (regError[0]) fig_notify(NULL, "An app wasn't added", regError, NULL, NULL);
    }
    ESP_LOGI(TAG, "internal RAM left %u, largest block %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    ESP_LOGI(TAG, "up: %u KB PSRAM free, %d apps", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), napps);

#ifndef HOST
    { char fv[8] = ""; if (settings_get("fps", fv, sizeof fv) && atoi(fv) > 0 && atoi(fv) <= 30) pace_kmin = 2; }
#endif
#ifndef HOST
    bootPoll = false;                                // the frame loop reads the button from here
    vTaskDelay(pdMS_TO_TICKS(20));
#endif
    recovery_poll();
    esp_task_wdt_reset();                            // the frame loop is watched (since fig_run's start): stuck 3 s, a restart
    phase = "start";
    double last = now(), statT = last, drawSum = 0;
    t0 = last;
    int frames = 0;
    bool slept = false;
    fig__perf_loop_active(true);
    for (;;) {
        fig__perf_poll();
        double t = now();
        float dt = t - last;
        if (slept && dt > 1.0f / 30) dt = 1.0f / 30;   // after a sleep with the screen off: one frame's step, not the sleep's
        last = t;
        frame(dt, t, slept);
        loops++;
        {   // a reset under way: a block of flash a frame (then a restart); 60 s healthy: the fault streak cleared
            extern void fig__reset_progress(float p);
            float rp = recovery_frame(t - t0);
            if (rp >= 0) { fig__reset_progress(rp); fig__screen_timer_reset(t); }   // (the screen stays on)
            else { fig__store_console(); if (locked) fig__store_idle(); }             // the store's garbage, while the screen is off (no recording then)
        }
        if (wakeEdge && !locked && !skippedLast) {      // the first frame after a wake is out: its latency, logged
            float ms = (esp_timer_get_time() - wakeEdge) / 1000.0f;
            ESP_LOGI(TAG, "wake: %.1f ms from the press or touch to the panel on, %.1f ms to the first frame queued", wakePanelMs, ms);
            pm_log('w', wakePanelMs, ms);
            wakeEdge = 0;
        }
        if (!locked && esp_timer_get_time() >= pm_log_due()) pm_log('m', 0, 0);
        drawSum += now() - t;
        frames++;
        if (console_want_shot && locked) wake(now());     // a screenshot turns the screen on (it can't come from a dark panel)
        if (console_want_shot) { console_want_shot = false; gfx_want_snap = true; }
        gfx_dump();                                  // sends the copy taken at the last gfx_end, if one was asked for
        if (console_want_rows[1] > 0) { gfx_dump_rows(console_want_rows[0], console_want_rows[1]); console_want_rows[1] = 0; }
        if (console_want_tone) { console_want_tone = false; audio_tone(); }
        esp_task_wdt_reset();
        if (t - statT > 5 && !locked) {                 // (the screen off: the power log's minutes instead, `power log`)
            ESP_LOGI(TAG, "%.1f loops/s, %.1f frames drawn/s (%d unchanged, skipped; %d only a moving part), loop %.1f ms, screen %s, depth %d%s",
                     frames / (t - statT), (frames - gfx_skipped) / (t - statT), gfx_skipped, fig__retained_frames, drawSum / frames * 1000,
                     fig_nav_top()->name, fig_nav_depth(), locked ? ", locked" : "");
            gfx_skipped = 0; fig__retained_frames = 0;
            extern volatile int64_t gfx_send_us, gfx_send_px; extern volatile int gfx_sends;
            if (gfx_sends) ESP_LOGI(TAG, "panel %d MHz: %d sends, %.1f ms each, %.0fk px each, %.1f ns/px", board_pclk_mhz, gfx_sends,
                                    gfx_send_us / 1000.0 / gfx_sends, gfx_send_px / 1000.0 / gfx_sends, gfx_send_px ? gfx_send_us * 1000.0 / gfx_send_px : 0);
            gfx_send_us = gfx_send_px = 0; gfx_sends = 0;
#ifndef HOST
            if (pace_frames) ESP_LOGI(TAG, "pacing: frames every 1/2/3 refreshes %d/%d/%d; work %.1f ms, send from its edge %.1f ms",
                                      pace_khist[1], pace_khist[2], pace_khist[3], pace_work_sum / pace_frames * 1000, pace_occ_sum / pace_frames * 1000);
            pace_work_sum = pace_occ_sum = 0; pace_frames = 0; memset(pace_khist, 0, sizeof pace_khist);
#endif
            gfx_log_stats();
            static size_t minInt = SIZE_MAX;
            size_t fi = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), mi = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
            if (mi < minInt) {
                // each new low under the floor, once (`heap` on the console: who holds it)
                if (mi < FIG_INTERNAL_FLOOR)
                    ESP_LOGW(TAG, "internal RAM lowest %u: under the %u KB floor (Wi-Fi and TLS need it; `heap` lists the largest blocks)",
                             (unsigned)mi, FIG_INTERNAL_FLOOR / 1024);
                minInt = mi;
            }
            ESP_LOGI(TAG, "internal RAM free %u (lowest %u), DMA largest %u, PSRAM free %u KB, loop stack left %u", (unsigned)fi,
                     (unsigned)minInt, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), (unsigned)uxTaskGetStackHighWaterMark(NULL));
            statT = t; frames = 0; drawSum = 0;
        }
        slept = false;
        if (locked) {                                   // the screen off: asleep until something wakes the loop
            if (esp_timer_get_time() >= pm_log_due()) pm_log('m', 0, 0);
            sleep_locked();
            slept = true;
            continue;
        }
#ifndef HOST
        if (pace(t)) continue;
#else
        { extern bool host_pace(double t_start); if (host_pace(t)) continue; }   // (tools/host --pace: the board's refresh edges, modelled)
#endif
        // about 30 frames a second (the host harness's clock, and the board when the panel gives no refresh edges)
        double spent = now() - t;
#ifdef FIG_BOARD_CROWPANEL
        int wait = (int)((1.0 / 50 - spent) * 1000);   // (no refresh edges: 50 a second, the GC9A01's frame is 11.5 ms on the wire)
#elif defined(FIG_FRAME_HZ)
        // a board with no refresh edges of its own sets its rate (boards/wp2), doubled while frames are small
        extern volatile int64_t gfx_begin_wait_us;
        extern volatile int gfx_sent_px;
        static fig__pace_t pc;
        static fig__live_pace_t pl;                    // a moving list's apart: what draws it is mostly the display's engine
        static int rests;                              // rounds that drew nothing, in a row
        double period = 0.5 / FIG_FRAME_HZ;            // (nothing drawn, a transition the board shows: as the panel goes)
        rests = skippedLast ? rests + 1 : 0;
        if (rests == 30) { pc = (fig__pace_t){ 0 }; pl = (fig__live_pace_t){ 0 }; } // settled: next flick starts fresh without flapping mid-scroll
        if (!skippedLast && gfx_live()) {
            // while the board puts the pictures this thread stands still and starves nobody
            extern volatile int64_t gfx_pic_wait_us;
            const double whole = spent - gfx_begin_wait_us / 1e6, mine = whole - gfx_pic_wait_us / 1e6;
            gfx_race_frame((float)(whole * 1e6));
            period = fig__live_period(FIG_FRAME_HZ, mine, whole, &pl);
            gfx_sprites_quick(period < 1.0 / FIG_FRAME_HZ);
        }
        else if (!skippedLast && !gfx_moving()) period = fig__frame_period(FIG_FRAME_HZ, spent - gfx_begin_wait_us / 1e6, 0.001 + gfx_sent_px * 83e-9, &pc);
        if (period < 1.0 / FIG_FRAME_HZ) fig__fast_frames++;
        fig__work_ms += (uint32_t)((spent - gfx_begin_wait_us / 1e6) * 1000 + 0.5);
        int wait = (int)((period - spent) * 1000);
        // on the panel's refreshes when the board can tell: one a round or two, so what moves is as far on in each. A round
        // that ran over goes on at once, the display takes its frame at its next refresh as it is
        static uint32_t edge;
        const uint32_t seen = board_te_count(NULL), to = edge + (period < 1.0 / FIG_FRAME_HZ ? 1 : 2);
        edge = seen;
        if ((int32_t)(to - seen) > 2) {}               // (the count began again)
        else if ((int32_t)(to - seen) <= 0) wait = board_te_period_us() ? 1 : wait;
        else if (board_te_wait(1, to, 40)) { edge = to; continue; }
#else
        int wait = (int)((1.0 / 30 - spent) * 1000);
#endif
#ifdef HOST
        { extern int host_frame_ms; if (host_frame_ms) wait = host_frame_ms; }   // (a scenario's `frame-ms N`: a loop as slow as the board's)
#endif
        vTaskDelay(pdMS_TO_TICKS(wait > 1 ? wait : 1));
    }
}
