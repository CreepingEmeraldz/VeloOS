// The health settings (fig_health.h, FIG_HEALTH_*): kept in the settings, given to the device's own system at the start and
// when they change, and the limits, goals and times watched here. One pass every five minutes and only while something
// is set: it reads records the system has in memory, no sensor is started for it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "esp_log.h"
#include "fig_clock.h"
#include "esp_heap_caps.h"
#include "fig_store_int.h"
#include "fig_wasm.h"
#include "figos.h"
#include "health_set.h"
#include "settings.h"
#include "store.h"

static const char *TAG = "health";
const char *const FIG_HEALTH_ZONE[5] = { "Resting", "Easy", "Fat burn", "Cardio", "Peak" };

static const struct { const char *key; int16_t def, lo, hi; } K[FIG_HEALTH_SETTINGS] = {
    [FIG_HEALTH_HR_AUTO] = { "h.hr", 1, 0, 1 }, [FIG_HEALTH_HR_HIGH] = { "h.hr.hi", 0, 0, 200 }, [FIG_HEALTH_HR_LOW] = { "h.hr.lo", 0, 0, 80 },
    [FIG_HEALTH_HR_MAX] = { "h.hr.max", 190, 120, 230 }, [FIG_HEALTH_SPO2_AUTO] = { "h.o2", 1, 0, 1 }, [FIG_HEALTH_SPO2_LOW] = { "h.o2.lo", 0, 0, 99 },
    [FIG_HEALTH_STRESS_AUTO] = { "h.st", 1, 0, 1 }, [FIG_HEALTH_STRESS_HIGH] = { "h.st.hi", 0, 0, 99 },
    [FIG_HEALTH_GOAL_STEPS] = { "h.g.steps", 0, 500, 30000 }, [FIG_HEALTH_GOAL_KCAL] = { "h.g.kcal", 0, 50, 3000 },
    [FIG_HEALTH_GOAL_ACTIVE] = { "h.g.min", 0, 5, 300 }, [FIG_HEALTH_GOAL_STAND] = { "h.g.stand", 0, 1, 24 },
    [FIG_HEALTH_MOVE] = { "h.move", 0, 0, 4 }, [FIG_HEALTH_GOAL_SLEEP] = { "h.g.sleep", 480, 180, 720 }, [FIG_HEALTH_BEDTIME] = { "h.bed", 0, 0, 1439 },
    [FIG_HEALTH_WATER] = { "h.water", 0, 30, 240 }, [FIG_HEALTH_REMIND_FROM] = { "h.r.from", 9, 0, 23 }, [FIG_HEALTH_REMIND_UNTIL] = { "h.r.to", 21, 1, 24 },
};
static int16_t val[FIG_HEALTH_SETTINGS];         // −1: never set by the user
static uint8_t broke;                            // a bit an automatic measurement: switching it stopped the watch once
static int trying = -1;
static double tried, next;
static bool started;

__attribute__((weak)) int board_health_auto(int kind, int set) { (void)kind; (void)set; return -1; }
__attribute__((weak)) void board_health_goals(const int goal[4]) { (void)goal; }
__attribute__((weak)) int board_health_age(void) { return 0; }

static int auto_of(fig_health_setting_t w) { return w == FIG_HEALTH_HR_AUTO ? 0 : w == FIG_HEALTH_SPO2_AUTO ? 1 : w == FIG_HEALTH_STRESS_AUTO ? 2 : -1; }

int fig_health_setting(fig_health_setting_t w)
{
    if ((unsigned)w >= FIG_HEALTH_SETTINGS || !fig_has(FIG_HW_HEALTH)) return -1;
    int k = auto_of(w);
    if (k >= 0) return broke >> k & 1 ? -1 : board_health_auto(k, -1);
    if (val[w] >= 0) return val[w];
    if (w == FIG_HEALTH_HR_MAX) { int age = board_health_age(); return age >= 10 && age <= 90 ? 220 - age : K[w].def; }
    if (w >= FIG_HEALTH_GOAL_STEPS && w <= FIG_HEALTH_GOAL_STAND) {     // the system's own
        fig_health_day_t d;
        const fig_app_t *a = fig__app_any("activity");
        if (!a || fig_health_today(a, &d) != FIG_OK) return 0;
        return w == FIG_HEALTH_GOAL_STEPS ? d.steps_goal : w == FIG_HEALTH_GOAL_KCAL ? d.kcal_goal : w == FIG_HEALTH_GOAL_ACTIVE ? d.active_goal : d.stand_goal;
    }
    return K[w].def;
}
/// Switches what the system measures by itself. It is the system's own code, called as its phone app would have it called: a mark
/// is kept around the first try of each, so that if one ever stops the watch it is left alone from the next start on.
static void auto_set(int k, int on)
{
    char b[4];
    if (broke >> k & 1 || board_health_auto(k, -1) == on || board_health_auto(k, -1) < 0) return;
    snprintf(b, sizeof b, "%d", k);
    settings_set("h.try", b);
    trying = k; tried = fig_now();
    board_health_auto(k, on);
}
static void goals_set(void)
{
    int g[4];
    for (int i = 0; i < 4; i++) g[i] = val[FIG_HEALTH_GOAL_STEPS + i];
    board_health_goals(g);
}
int fig_health_set(const fig_app_t *app, fig_health_setting_t w, int v)
{
    char b[8];
    if ((unsigned)w >= FIG_HEALTH_SETTINGS || (v && (v < K[w].lo || v > K[w].hi)) || (!v && K[w].lo && w != FIG_HEALTH_WATER)) return FIG_ERR_ARG;
    if (!fig_has(FIG_HW_HEALTH) || fig_health_setting(w) < 0) return FIG_ERR_UNSUPPORTED;
    if (fig_permission(app, FIG_PERM_HEALTH) != FIG_PERM_ALLOWED) return FIG_ERR_DENIED;
    snprintf(b, sizeof b, "%d", v);
    settings_set(K[w].key, b);
    val[w] = (int16_t)v;
    if (auto_of(w) >= 0) auto_set(auto_of(w), v);
    if (w >= FIG_HEALTH_GOAL_STEPS && w <= FIG_HEALTH_GOAL_STAND) goals_set();
    next = 0;
    return FIG_OK;
}
int fig_health_zone_from(int z)
{
    static const uint8_t P[5] = { 0, 50, 60, 70, 85 };
    int max = fig_health_setting(FIG_HEALTH_HR_MAX);
    return z < 1 || z > 4 ? 0 : (max > 0 ? max : 190) * P[z] / 100;
}
int fig_health_zone(int bpm) { int z = 0; while (z < 4 && bpm >= fig_health_zone_from(z + 1)) z++; return z; }

void fig__health_goals(fig_health_day_t *d)
{
    if (val[FIG_HEALTH_GOAL_STEPS] > 0) d->steps_goal = val[FIG_HEALTH_GOAL_STEPS];
    if (val[FIG_HEALTH_GOAL_KCAL] > 0) d->kcal_goal = val[FIG_HEALTH_GOAL_KCAL];
    if (val[FIG_HEALTH_GOAL_ACTIVE] > 0) d->active_goal = val[FIG_HEALTH_GOAL_ACTIVE];
    if (val[FIG_HEALTH_GOAL_STAND] > 0) d->stand_goal = val[FIG_HEALTH_GOAL_STAND];
}

void fig__health_start(void)
{
    char b[12];
    for (int i = 0; i < FIG_HEALTH_SETTINGS; i++) val[i] = settings_get(K[i].key, b, sizeof b) && b[0] ? (int16_t)atoi(b) : -1;
    broke = settings_get("h.broke", b, sizeof b) ? (uint8_t)atoi(b) : 0;
    if (settings_get("h.try", b, sizeof b) && b[0] >= '0' && b[0] <= '2') {
        broke |= (uint8_t)(1 << (b[0] - '0'));
        ESP_LOGW(TAG, "switching automatic measurement %c stopped the watch: left alone from now on", b[0]);
        snprintf(b, sizeof b, "%d", broke);
        settings_set("h.broke", b);
        settings_set("h.try", NULL);
    }
}

// ----- the last days -----
// The system forgets a day at midnight, so what the apps' weeks show is noted here once an hour (at 55 minutes: the day's
// last note is five minutes short of it). One small record on the watch's flash; it goes with a factory reset.
#define PAST_NS "figos.health"
static struct { uint8_t v, pad[3]; fig_health_past_t d[FIG_HEALTH_PAST]; } *past;    // d[0]: the newest
static double pastNext;
/// The local date of t, as days since 1970 (0: the clock isn't set).
static int32_t date_of(time_t t)
{
    struct tm tm;
    localtime_r(&t, &tm);
    const int y = tm.tm_year + 1899;                           // whole years before this one
    return tm.tm_year < 120 ? 0 : (int32_t)(y * 365 + y / 4 - y / 100 + y / 400 - 719162 + tm.tm_yday);
}
static int32_t today_of(void) { return date_of(time(NULL)); }
int fig_health_rest(const fig_health_day_t *d)
{
    int low[3] = { 0 }, n = 0;
    for (int h = 0; h < FIG_HEALTH_HOURS; h++) {
        int v = d->hr_lo[h];
        if (v < 25 || d->steps_h[h] > 600) continue;
        for (int i = 0; i < 3; i++) if (!low[i] || v < low[i]) { for (int k = 2; k > i; k--) low[k] = low[k - 1]; low[i] = v; if (n < 3) n++; break; }
    }
    return n < 2 ? 0 : (low[0] + low[1] + low[2]) / n;
}
static void short_day(const fig_health_day_t *d, const fig_sleep_t *s, fig_health_past_t *o)
{
    memset(o, 0, sizeof *o);
    o->day = today_of();
    int sum = 0, n = 0;
    #define LO(a, b) if ((b) && (!(a) || (b) < (a))) a = (b)
    #define HI(a, b) if ((b) > (a)) a = (b)
    for (int h = 0; h < FIG_HEALTH_HOURS; h++) {
        LO(o->spo2_lo, d->spo2_lo[h]); HI(o->spo2_hi, d->spo2_hi[h]);
        LO(o->stress_lo, d->stress_lo[h]); HI(o->stress_hi, d->stress_hi[h]);
        if (d->stress_hi[h]) { sum += (d->stress_lo[h] + d->stress_hi[h]) / 2; n++; }
    }
    #undef LO
    #undef HI
    #define U16(v) (uint16_t)((v) < 0 ? 0 : (v) > 65535 ? 65535 : (v))
    o->stress_mid = (uint8_t)(n ? sum / n : 0);
    o->hr_lo = (uint8_t)d->hr_min; o->hr_hi = (uint8_t)d->hr_max; o->hr_rest = (uint8_t)fig_health_rest(d);
    o->steps = U16(d->steps); o->kcal = U16(d->kcal); o->active_min = U16(d->active_min); o->dist_10m = U16(d->dist_m / 10);
    #undef U16
    o->stand = (uint8_t)(d->stand > 0 ? d->stand : 0);
    if (s->valid && date_of(s->end) == o->day) {                 // (last night's, not an older one)
        uint32_t asleep = 0, deep = 0, all = 0;
        for (int i = 0; i < s->n && i < FIG_SLEEP_STAGES; i++) { all += s->stage[i].seconds; if (s->stage[i].kind) asleep += s->stage[i].seconds; if (s->stage[i].kind == 3) deep += s->stage[i].seconds; }
        o->sleep_min = (uint16_t)((all ? asleep : (uint32_t)(s->end - s->start)) / 60); o->deep_min = (uint16_t)(deep / 60); o->stages = all > 0;
    }
}
static bool past_load(void)
{
    if (past) return true;
    struct fstore *st = fig__store();
    if (!st || !(past = heap_caps_calloc(1, sizeof *past, MALLOC_CAP_SPIRAM))) return false;
    if (fstore_get(st, PAST_NS, "days", past, sizeof *past) != (int)sizeof *past || past->v != 1) memset(past, 0, sizeof *past);
    past->v = 1;
    return true;
}
static void past_note(void)
{
    time_t t = time(NULL);
    pastNext = fig_now() + 60 + (double)((3300 + 3600 - t % 3600 - 60) % 3600);
    const fig_app_t *a = fig__app_any("activity");
    fig_health_day_t d;
    fig_sleep_t s;
    if (!a || !today_of() || fig_health_today(a, &d) != FIG_OK || fig_health_sleep(a, &s) != FIG_OK || !past_load()) return;
    fig_health_past_t now;
    short_day(&d, &s, &now);
    if (!now.hr_hi && !now.steps && !now.sleep_min) return;                 // (nothing to note yet)
    if (now.day < past->d[0].day) memset(past->d, 0, sizeof past->d);       // the date was set back: the later days aren't true
    if (now.day != past->d[0].day) memmove(past->d + 1, past->d, sizeof past->d - sizeof past->d[0]);
    else if (!memcmp(&now, &past->d[0], sizeof now)) return;
    past->d[0] = now;
    fstore_op_t op = { FSTORE_PUT, "days", past, sizeof *past };
    fstore_commit(fig__store(), PAST_NS, 8192, &op, 1);
}
int fig_health_past(const fig_app_t *app, fig_health_past_t out[FIG_HEALTH_PAST])
{
    fig_health_day_t d;
    fig_sleep_t s;
    memset(out, 0, FIG_HEALTH_PAST * sizeof *out);
    int r = fig_health_today(app, &d);
    if (r != FIG_OK || (r = fig_health_sleep(app, &s)) != FIG_OK) return r;
    fig_health_past_t *now = &out[FIG_HEALTH_PAST - 1];
    short_day(&d, &s, now);
    past_load();
    for (int ago = 1; ago < FIG_HEALTH_PAST; ago++) {
        fig_health_past_t *o = &out[FIG_HEALTH_PAST - 1 - ago];
        if (fig__health_past_played(ago, o)) continue;
        for (int i = 0; past && i < FIG_HEALTH_PAST; i++) if (now->day && past->d[i].day == now->day - ago) *o = past->d[i];
    }
    return FIG_OK;
}

// ----- the watching -----

static bool watching(void)
{
    static const uint8_t W[] = { FIG_HEALTH_HR_HIGH, FIG_HEALTH_HR_LOW, FIG_HEALTH_SPO2_LOW, FIG_HEALTH_STRESS_HIGH, FIG_HEALTH_MOVE, FIG_HEALTH_BEDTIME, FIG_HEALTH_WATER };
    for (unsigned i = 0; i < sizeof W; i++) if (val[W[i]] > 0) return true;
    return false;
}
double fig__health_due(void)
{
    if (trying >= 0) return tried + 10;
    if (!started) return 20;
    return watching() && next < pastNext ? next : pastNext;
}

static void tell(const char *id, const char *title, const char *text)
{
    const fig_app_t *a = fig__app_any(id);
    if (!a || fig_permission(a, FIG_PERM_HEALTH) != FIG_PERM_ALLOWED) return;
    extern void fig__wake_now(void);
    extern bool fig__dnd_now(void);
    if (!fig__dnd_now()) fig__wake_now();
    fig_notify(a, title, text, NULL, NULL);
}
/// Once an hour each: the hour it was last said in (a bit of the day's), by what.
static bool once(int k, int hour)
{
    static int said[6] = { -1, -1, -1, -1, -1, -1 };
    if (said[k] == hour) return false;
    said[k] = hour;
    return true;
}
static void look(void)
{
    char t[64];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    next = fig_now() + 300 - (double)(now % 300) + 2;          // the next five minutes of the clock
    if (tm.tm_year < 120) return;                              // (the time isn't set)
    const int h = tm.tm_hour, at = tm.tm_yday * 24 + h, bed = val[FIG_HEALTH_BEDTIME], m = h * 60 + tm.tm_min;
    if (bed > 0 && m >= bed && m < bed + 10 && once(5, at)) {
        char s[32];
        int g = fig_health_setting(FIG_HEALTH_GOAL_SLEEP);
        snprintf(s, sizeof s, g % 60 ? "%d h %d min" : "%d hours", g / 60, g % 60);
        snprintf(t, sizeof t, "Your goal is %s of sleep", s);
        tell("sleep", "Time for bed", t);
    }
    const int every = val[FIG_HEALTH_WATER];
    const int from = fig_health_setting(FIG_HEALTH_REMIND_FROM), until = fig_health_setting(FIG_HEALTH_REMIND_UNTIL), m0 = from * 60;
    const bool day = until > from ? h >= from && h < until : h >= from || h < until;       // (over midnight too)
    const int since = (m - m0 + 1440) % 1440;
    if (every > 0 && day && since > 0 && since % every < 5) {
        static int said = -1;
        const int mark = tm.tm_yday * 1440 + since / every;
        if (said != mark) { said = mark; tell("activity", "Time to drink", "A glass of water"); }
    }
    fig_health_day_t d;
    const fig_app_t *a = fig__app_any("heart");
    if (!a || fig_health_today(a, &d) != FIG_OK) return;
    const bool still = d.steps_h[h] < 500 && d.active_h[h] < 5;
    if (val[FIG_HEALTH_HR_HIGH] > 0 && still && d.hr_hi[h] > val[FIG_HEALTH_HR_HIGH] && once(0, at)) {
        snprintf(t, sizeof t, "%d bpm while you were still", d.hr_hi[h]);
        tell("heart", "High heart rate", t);
    }
    if (val[FIG_HEALTH_HR_LOW] > 0 && d.hr_lo[h] >= 25 && d.hr_lo[h] < val[FIG_HEALTH_HR_LOW] && once(1, at)) {
        snprintf(t, sizeof t, "It went down to %d bpm", d.hr_lo[h]);
        tell("heart", "Low heart rate", t);
    }
    if (val[FIG_HEALTH_SPO2_LOW] > 0 && d.spo2_lo[h] >= 50 && d.spo2_lo[h] < val[FIG_HEALTH_SPO2_LOW] && once(2, at)) {
        snprintf(t, sizeof t, "%d%%. Keep still and measure again", d.spo2_lo[h]);
        tell("oxygen", "Low blood oxygen", t);
    }
    if (val[FIG_HEALTH_STRESS_HIGH] > 0 && still && d.stress_hi[h] > val[FIG_HEALTH_STRESS_HIGH] && once(3, at))
        tell("stress", "High stress", "Take a minute to breathe slowly");
    if (val[FIG_HEALTH_MOVE] > 0 && day && (since / 60 + 1) % val[FIG_HEALTH_MOVE] == 0 && tm.tm_min >= 50 && d.steps_h[h] < 250 && (d.hr_hi[h] || d.steps_h[h]) && once(4, at)) {
        snprintf(t, sizeof t, "%d steps to go this hour", 250 - d.steps_h[h]);
        tell("activity", "Time to stand up", t);
    }
}
// ----- the night's end -----
// The stock counts the night as over only when its sleep hours are (an hour's task asks), or when the watch is taken off: the record of a
// night wasn't there till then. Said here once the user is up: a hundred steps in the last hour or two of a morning, or "I'm up" in Sleep.
__attribute__((weak)) bool board_sleep_counting(void) { return false; }
__attribute__((weak)) void board_sleep_end(void) {}
extern int fig__night_played(bool end);
static void night_end(void) { if (fig__night_played(true) < 0) board_sleep_end(); }
bool fig_sleep_counting(const fig_app_t *app)
{
    if (fig_permission(app, FIG_PERM_HEALTH) != FIG_PERM_ALLOWED) return false;
    const int played = fig__night_played(false);
    return played < 0 ? board_sleep_counting() : played > 0;
}
void fig_sleep_end(const fig_app_t *app) { if (fig_sleep_counting(app)) night_end(); }
static void up_look(double now)
{
    static double at;
    if (now < at) return;
    at = now + 30;
    const fig_app_t *a = fig__app_any("sleep");
    const time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    const int h = tm.tm_hour;
    fig_health_day_t d;
    if (!a || tm.tm_year < 120 || h < 5 || h > 12 || !fig_sleep_counting(a) || fig_health_today(a, &d) != FIG_OK) return;
    if (d.steps_h[h] + (h > 5 ? d.steps_h[h - 1] : 0) < 100) return;     // (a few steps in the dark aren't getting up)
    night_end();
    at = now + 600;
}

void fig__health_frame(double now)
{
    if (trying >= 0 && now - tried > 10) { settings_set("h.try", NULL); trying = -1; }       // it went well
    if (!started) {                                            // the user's choices, once the system is up
        if (now < 20 || !fig_has(FIG_HW_HEALTH)) return;
        static const uint8_t A[] = { FIG_HEALTH_HR_AUTO, FIG_HEALTH_SPO2_AUTO, FIG_HEALTH_STRESS_AUTO };
        if (trying >= 0) return;
        for (int k = 0; k < 3; k++) if (val[A[k]] >= 0 && !(broke >> k & 1) && board_health_auto(k, -1) == !val[A[k]]) { auto_set(k, val[A[k]]); return; }
        goals_set();
        started = true;
        pastNext = now + 60;
    }
    up_look(now);
    if (now >= next && watching()) look();
    if (now >= pastNext) past_note();
}
