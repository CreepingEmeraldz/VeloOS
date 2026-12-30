// What the battery loses with the screen on, on the always-on face and dark, and the apps that kept the screen on, for
// Settings › Battery: measured, since nothing tells what a part of the device draws. Kept on flash once an hour.
#include "usage.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "esp_heap_caps.h"
#include "fig_store_int.h"
#include "store.h"

#define NS "figos.battery"
static struct { float s[3], lostS[3], lost[3]; time_t at, look, saved; int bat; bool usb; } U;   // s: seconds since the last whole percent
static fig_usage_t *K;                   // PSRAM

static bool load(void)
{
    if (K) return true;
    struct fstore *st = fig__store();
    if (!(K = heap_caps_calloc(1, sizeof *K, MALLOC_CAP_SPIRAM))) return false;
    if (!st || fstore_get(st, NS, "use", K, sizeof *K) != (int)sizeof *K || K->v != 1) memset(K, 0, sizeof *K);
    K->v = 1;
    return true;
}
const fig_usage_t *fig__usage(void) { static const fig_usage_t none; return load() ? K : &none; }
static void save(time_t t)
{
    struct fstore *st = fig__store();
    fstore_op_t op = { FSTORE_PUT, "use", K, sizeof *K };
    U.saved = t;
    if (st) fstore_commit(st, NS, 8192, &op, 1);
}
static void on_screen(const char *app, float dt)
{
    if (!app) app = "";
    int i = 0;
    while (i < FIG_USE_APPS && K->app[i].s > 0 && strcmp(K->app[i].id, app)) i++;
    if (i == FIG_USE_APPS) { i--; K->app[i].s = 0; }           // full: the shortest makes room
    if (!(K->app[i].s > 0)) snprintf(K->app[i].id, sizeof K->app[i].id, "%s", app);
    K->app[i].s += dt;
    for (; i > 0 && K->app[i].s > K->app[i - 1].s; i--) { __typeof__(K->app[0]) x = K->app[i]; K->app[i] = K->app[i - 1]; K->app[i - 1] = x; }
}
void fig__usage_step(int mode, const char *app)
{
    time_t t = time(NULL);
    long dt = (long)(t - U.at);
    if (mode < 0 || mode > 2 || dt == 0) return;
    U.at = t;
    if (dt < 0 || dt > 7200) { memset(U.s, 0, sizeof U.s); U.bat = 0; return; }      // the clock was set
    U.s[mode] += (float)dt;
    if (!load()) return;
    if (!U.usb) { K->secs[mode] += (float)dt; if (mode == FIG_USE_ON) on_screen(app, (float)dt); }
    if (t - U.look < 30 && t >= U.look) return;
    U.look = t;
    bool usb = false, charging = false;
    int b = board_battery(&usb, &charging);
    if (b <= 0) { U.bat = 0; return; }
    struct tm tm;
    localtime_r(&t, &tm);
    if (tm.tm_year >= 120) {
        if (K->day != tm.tm_mday) { memset(K->level, 0, sizeof K->level); K->day = (uint8_t)tm.tm_mday; }
        K->level[tm.tm_hour] = (uint8_t)(b > 100 ? 100 : b);
    }
    usb = usb || charging;
    if ((U.usb && !usb) || !K->since) {                        // off the charger: a new count, when it did charge
        if (!K->since || b > K->from - (int)(K->lost[0] + K->lost[1] + K->lost[2]) + 5) {
            memset(K->secs, 0, sizeof K->secs); memset(K->lost, 0, sizeof K->lost); memset(K->app, 0, sizeof K->app);
            K->from = (int16_t)b; K->since = (int32_t)t;
        }
        U.saved = 0;
    }
    U.usb = usb;
    if (usb || !U.bat || b > U.bat) { memset(U.s, 0, sizeof U.s); U.bat = usb ? 0 : b; }
    else if (b < U.bat) {
        const float drop = (float)(U.bat - b), all = U.s[0] + U.s[1] + U.s[2];
        // a mode's rate is measured where nearly all of a percent's time was spent in it
        for (int k = 0; k < 3; k++) if (U.s[k] > 0.85f * all) { U.lost[k] += drop; U.lostS[k] += all; }
        // the count shares every percent: by time, and by what an hour of it costs (measured, or this until then)
        static const float COST[3] = { 12, 3, 1 };
        float w[3], sum = 0;
        for (int k = 0; k < 3; k++) { float r = fig__usage_rate(k); w[k] = U.s[k] * (r > 0 ? r : COST[k]); sum += w[k]; }
        for (int k = 0; k < 3 && sum > 0; k++) K->lost[k] += drop * w[k] / sum;
        K->all += (uint32_t)drop;
        memset(U.s, 0, sizeof U.s);
        U.bat = b;
    }
    if (t - U.saved >= 3600 || t < U.saved) save(t);
}
float fig__usage_rate(int mode) { return U.lost[mode] >= 2 ? U.lost[mode] * 3600 / U.lostS[mode] : -1; }
long fig__usage_left(int pct)
{
    if (!load() || pct <= 0) return 0;
    const float lost = K->lost[0] + K->lost[1] + K->lost[2], s = K->secs[0] + K->secs[1] + K->secs[2];
    return lost < 3 || s < 1800 ? 0 : (long)(s / lost * (float)pct);
}
