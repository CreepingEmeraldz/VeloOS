// Shapes drawn by the board's GPU (the CMF Watch Pro 2's VG-Lite; boards/wp2/gpudraw.c), as an option that is off until the
// user turns it on: Settings › System, VeloOS Companion, the console's `gpu on|off`.
//
// It may fail, so there is always something under it: GPU, then the Display Engine with the CPU (as without the option),
// then the CPU alone (the board's own guard, board.c de_ready).
// - It refuses, or its check picture is wrong: off, and said.
// - It stops answering: the board gives up waiting, resets it, and figOS starts again with the option off.
// - figOS went down twice within HEALTHY_S of turning it on (a crash no wait could catch): the same at the next start.
// Each of these is a notification and a line in its log, kept over restarts (`gpu log N`): what happened and when, and no
// more than that.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "fig_os.h"
#include "figos.h"
#include "fig_console.h"
#include "fig_store_int.h"
#include "gpu_draw.h"
#include "recovery.h"
#include "settings.h"
#include "shapes.h"
#include "store.h"

#define HEALTHY_S 20
#define START_S 4                        // figOS is up, its first screen drawn, before the GPU is tried
#define LINES 10
#define LINE_B 88
typedef struct { uint8_t n, at, pad[2]; char line[LINES][LINE_B]; } glog_t;
static glog_t *Lg;                       // PSRAM
static bool there = true, want, tried, healthy, said;
static volatile int8_t asked = -1;       // from any task: 0 off, 1 on
static double onAt;
static char bad[48];                     // why it is off though it was asked for

static glog_t *lines(void)
{
    if (Lg) return Lg;
    Lg = heap_caps_calloc(1, sizeof *Lg, MALLOC_CAP_SPIRAM);
    struct fstore *st = fig__store();
    if (Lg && (!st || fstore_get(st, "figos.gpu", "log", Lg, sizeof *Lg) != (int)sizeof *Lg || Lg->n > LINES || Lg->at >= LINES)) memset(Lg, 0, sizeof *Lg);
    for (int i = 0; Lg && i < LINES; i++) Lg->line[i][LINE_B - 1] = 0;
    return Lg;
}
void fig__gpu_note(const char *line, bool say)
{
    glog_t *l = lines();
    ESP_LOGW("gpu", "%s", line);
    if (l) {
        char when[20] = "";
        time_t t = time(NULL);
        struct tm tm;
        if (t > 1700000000 && localtime_r(&t, &tm)) strftime(when, sizeof when, "%d/%m %H:%M ", &tm);
        snprintf(l->line[l->at], LINE_B, "%s%s", when, line);
        l->at = (uint8_t)((l->at + 1) % LINES);
        if (l->n < LINES) l->n++;
        struct fstore *st = fig__store();
        fstore_op_t op = { FSTORE_PUT, "log", l, sizeof *l };
        if (st) fstore_commit(st, "figos.gpu", 4096, &op, 1);
    }
    if (say) settings_set("gpu.say", line);   // (63 bytes of it)
                        // (shown by the next step that can, after a restart too)
}

bool fig__gpu_there(void) { return there; }
bool fig__gpu_on(void) { return want; }
void fig__gpu_want(bool on) { asked = on; }
const char *fig__gpu_state(void)
{
    static char s[64];
    if (!want) snprintf(s, sizeof s, "%s", bad[0] ? bad : "Off");
    else if (!shape_gpu) snprintf(s, sizeof s, "Starting");
    else snprintf(s, sizeof s, "On: %lu shapes, %lu rows%s", (unsigned long)shape_gpu_done, (unsigned long)gfx_gpu_pics_done,
                  !gfx_gpu_pics || (gfx_race.done && !gfx_race.gpu) ? " (not rows)" : "");
    return s;
}

static void off(const char *why)
{
    want = false; tried = true;
    const bool rows = gfx_gpu_pics != NULL;
    board_gpu(false);
    if (rows) gfx_sprites_give();                               // (its pictures have a border the others don't need)
    settings_set("gpu", "0");
    settings_set("gpu.try", "0");
    snprintf(bad, sizeof bad, "%s", why);
}
static void restart_without(const char *why)
{
    char s[LINE_B];
    snprintf(s, sizeof s, "%s. Restarted without it.", why);
    off(why);
    fig__gpu_note(s, true);
    esp_restart();
}
static void turn_on(double now)
{
    tried = true; healthy = false; bad[0] = 0;
    char v[4] = "";
    settings_get("gpu.try", v, sizeof v);
    const int tries = atoi(v);
    if (tries >= 2) {
        off("It went down twice");
        fig__gpu_note("VeloOS went down twice with the GPU on. It is off now.", true);
        return;
    }
    snprintf(v, sizeof v, "%d", tries + 1);
    settings_set("gpu.try", v);                                 // (before it is touched)
    bool hung = false;
    const char *why = board_gpu(true);
    if (why && !why[0]) { there = false; off(""); return; }
    board_gpu_failed(&hung);
    if (why && hung) { restart_without(why); return; }
    if (why) {
        char s[LINE_B];
        snprintf(s, sizeof s, "%s. It is off now.", why);
        off(why);
        fig__gpu_note(s, true);
        return;
    }
    onAt = now;
    gfx_gpu_pics_done = 0;
    gfx_race = (gfx_race_t){ 0 };
    if (gfx_gpu_pics) gfx_sprites_give();                       // (they are made anew, with its border)
    if (board_gpu_rows()[0]) fig__gpu_note(board_gpu_rows(), false);
    fig__gpu_note(shape_gpu_alpha ? "GPU on, its check was right." : "GPU on for solid shapes, its check was right.", false);
}

static void cmd_gpu(const char *a, const char *rest)
{
    if (a && (!strcmp(a, "on") || !strcmp(a, "off"))) {
        if (!there) { printf("@ERR gpu: this board has none\n"); return; }
        fig__gpu_want(a[1] == 'n');
        printf("@OK gpu %s\n", a);
        return;
    }
    if (a && !strncmp(a, "log", 3)) {
        const glog_t *l = lines();
        const int n = l ? l->n : 0, i = atoi(rest ? rest : a[3] ? a + 4 : "0");    // the newest is 0
        if (i < 0 || i >= n) { printf("@OK gpu log %d/%d\n", i, n); return; }
        printf("@OK gpu log %d/%d %s\n", i, n, l->line[(l->at + LINES - 1 - i) % LINES]);
        return;
    }
    char rows[40];
    snprintf(rows, sizeof rows, "rows=%lu us=%lu", (unsigned long)gfx_gpu_pics_done, (unsigned long)board_gpu_pics_us());
    printf("@OK gpu %s by=%s done=%lu cpu=%lu %s\n", !there ? "none" : want ? "on" : "off", shape_gpu ? "vglite" : "engine",
           (unsigned long)shape_gpu_done, (unsigned long)shape_gpu_missed, want ? rows : bad);
}
void fig__gpu_start(void)
{
    char v[4] = "";
    want = !fig_safe_mode() && !(settings_get("gpu", v, sizeof v) && v[0] == '0');   // (on unless turned off: by the user, or for going wrong)
    const char *no = board_gpu(false);
    there = !(no && !no[0]);
    if (!there) want = false;
    fig_console_add("gpu", cmd_gpu);
}
void fig__gpu_step(double now)
{
    extern bool fig__fast_scroll, fig__finger(void);
    if (now < START_S || fig_nav_moving() || fig__fast_scroll || fig__finger()) return;    // (its check stands the screen still a moment)
    if (!said) {                                                 // what happened before this start, or just now
        said = true;
        char s[64] = "";
        if (settings_get("gpu.say", s, sizeof s) && s[0]) {
            settings_set("gpu.say", "");
            fig_notify(NULL, "Drawing", s, NULL, NULL);
        }
    }
    const int ask = asked;
    if (ask >= 0) {
        asked = -1;
        if (ask && !want && there) { want = true; tried = false; settings_set("gpu", "1"); settings_set("gpu.try", "0"); }
        else if (!ask && want) { off(""); fig__gpu_note("GPU turned off.", false); }
    }
    if (!there) return;
    if (want && !tried && !fig_locked()) { turn_on(now); said = false; }
    if (!want) return;
    bool hung;
    static bool slow;
    if (board_gpu_slow() != slow) {
        slow = !slow;
        if (slow) { fig__gpu_note("Rows were slow on the GPU: the Display Engine has them.", false); gfx_sprites_give(); }
    }
    static bool raced;
    if (gfx_race.done != raced) {
        raced = gfx_race.done;
        if (raced) {
            char s[LINE_B];
            snprintf(s, sizeof s, "Rows: GPU %.1f ms a frame, Display Engine %.1f. Kept the %s.", (double)(gfx_race.us[1] / gfx_race.n[1] / 1000),
                     (double)(gfx_race.us[0] / gfx_race.n[0] / 1000), gfx_race.gpu ? "GPU" : "Display Engine");
            fig__gpu_note(s, false);
        }
    }
    const char *why = board_gpu_failed(&hung);
    if (why && hung) { restart_without(why); return; }
    if (why) {
        char s[LINE_B], w[40];
        snprintf(w, sizeof w, "%s", why);
        snprintf(s, sizeof s, "%s. It is off now.", w);
        off(w);
        fig__gpu_note(s, true);
        said = false;
        return;
    }
    if (!healthy && now - onAt > HEALTHY_S) { healthy = true; settings_set("gpu.try", "0"); }
}
