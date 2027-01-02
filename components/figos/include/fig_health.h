// Heart rate and the day's health records, from a watch's own system (the CMF Watch Pro 2's: its stock firmware
// measures and keeps them). `fig_has(FIG_HW_HEART)` says there's a heart-rate sensor, `fig_has(FIG_HW_HEALTH)` that
// the system keeps the records; a board without them answers FIG_ERR_UNSUPPORTED.
//
// Personal data: an installed app asks once (FIG_PERM_HEALTH, the system's dialog; a built-in one with FIG_HW_HEART or
// FIG_HW_HEALTH in its .needs has it from the start, with its switch in Settings › Apps), never logs it and never sends it off the
// device without the user saying so. fig_hr_start and fig_health_today ask by themselves the first time.
//
//   enter:   fig_hr_start(&APP);                     // FIG_OK: measuring, or asking the user (it starts once allowed)
//   step:    fig_hr_t h; if (fig_hr_get(&APP, &h) && h.bpm) … h.bpm …
//   on_lock / leaving: fig_hr_stop(&APP);             // the sensor's LED costs battery: stop it when unseen
//
// The sensor measures while some app has it started and the screen is on (as the IMU: with the screen off it pauses).
// A reading comes about once a second; bpm 0 means none yet (it takes a few seconds) or the watch is off the wrist.
// Scenarios and the board's console play it: `console watch hr 72`, `console watch hr off-wrist`, `console watch hr off`.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

struct fig_app;

typedef struct {
    int bpm;                             // beats a minute; 0: no reading yet, or off the wrist
    bool worn;                           // on the wrist
    double t;                            // fig_now() of the reading
} fig_hr_t;

/// Starts the heart-rate sensor for app (one hold per app; again does nothing). FIG_OK: measuring, or the user is
/// being asked (FIG_PERM_HEALTH; it starts once they allow it). FIG_ERR_DENIED: they said no (Settings › Apps changes
/// it). FIG_ERR_UNSUPPORTED: no sensor.
int fig_hr_start(const struct fig_app *app);
/// Lets it go; the sensor turns off with the last app that held it.
void fig_hr_stop(const struct fig_app *app);
/// The latest reading for an app that started it; false before the first (or when it isn't allowed).
bool fig_hr_get(const struct fig_app *app, fig_hr_t *out);

#define FIG_HEALTH_HOURS 24
/// Today, from midnight, as the system keeps it; each hour i is i:00…i:59 local time. 0 in an hour: no record.
typedef struct {
    int kcal, kcal_goal;                 // active calories burned today and the daily goal (-1: unknown)
    int hr_min, hr_max;                  // today's heart rate range, bpm (0: none)
    int hr_last;                         // the latest reading, an app's or the system's own, bpm (0: none yet)
    uint8_t hr_lo[FIG_HEALTH_HOURS], hr_hi[FIG_HEALTH_HOURS];         // each hour's lowest and highest bpm
    uint8_t spo2_lo[FIG_HEALTH_HOURS], spo2_hi[FIG_HEALTH_HOURS];     // blood oxygen, %
    int spo2_last;                       // today's latest, % (0: none yet)
    uint8_t stress_lo[FIG_HEALTH_HOURS], stress_hi[FIG_HEALTH_HOURS]; // stress, 1…99: under 30, 60 and 80 the system's levels
    int stress_last;                     // the latest (0: none yet). On the Watch Pro 2 much of it is yesterday's sleep and
                                         // steps (docs/wp2-health.md): a score, not how someone feels now
    int steps, steps_goal, dist_m;       // steps today, the daily goal, metres walked (-1: unknown)
    uint16_t steps_h[FIG_HEALTH_HOURS], kcal_h[FIG_HEALTH_HOURS];     // each hour's steps and active calories
    int active_min, active_goal;         // minutes of exercise today and the daily goal (-1: unknown)
    int stand, stand_goal;               // hours of the day with some standing in them, and the goal (-1: unknown)
    uint8_t active_h[FIG_HEALTH_HOURS], stand_h[FIG_HEALTH_HOURS];    // each hour's minutes of exercise; its stand (0: none)
} fig_health_day_t;

#define FIG_SLEEP_STAGES 50
/// The last night's sleep: from start to end (UTC), as stages in order. A stage's `kind` is the system's own, 0…3,
/// one row each as its sleep chart draws them (top to bottom); which is awake, REM, light and deep isn't known yet
/// (cmf-watch-sdk docs/recon.md, "Watch 3 Pro faces"), so don't name them.
typedef struct {
    bool valid;                          // false: no sleep recorded
    time_t start, end;
    int n;
    struct { uint8_t kind; uint32_t seconds; } stage[FIG_SLEEP_STAGES];
} fig_sleep_t;

/// Today's records. FIG_OK; FIG_ERR_DENIED (not allowed: asked the first time, call again after the answer);
/// FIG_ERR_UNSUPPORTED (the system keeps none). Cheap to call: read again at most every few seconds.
int fig_health_today(const struct fig_app *app, fig_health_day_t *out);
/// The last night's sleep; the same answers.
int fig_health_sleep(const struct fig_app *app, fig_sleep_t *out);

#define FIG_HEALTH_PAST 7
/// A day the watch kept, in short: what the system itself forgets at midnight. figOS notes it once an hour, on the watch
/// only; a day with nothing kept has day 0.
typedef struct {
    int32_t day;                         // days since 1970 of its local date (0: nothing kept)
    uint8_t hr_lo, hr_hi, hr_rest;       // bpm: the range, and the lowest while still (0: none)
    uint8_t spo2_lo, spo2_hi, stress_lo, stress_hi, stress_mid;
    uint8_t stand, stages;               // hours with some standing; sleep has its stages
    uint16_t steps, kcal, active_min, dist_10m;
    uint16_t sleep_min, deep_min;        // the night that ended that day (0: none)
} fig_health_past_t;
/// The last FIG_HEALTH_PAST days, oldest first, today last ([6], as it stands now). The same answers as fig_health_today.
int fig_health_past(const struct fig_app *app, fig_health_past_t out[FIG_HEALTH_PAST]);
/// The heart rate at rest of a day's records: the lowest of its still hours, averaged (0: not known).
int fig_health_rest(const fig_health_day_t *d);

// ----- measuring now: blood oxygen or stress, as the system's own screens do it -----
// One at a time, for one app; it takes up to a minute (oxygen) or a minute and a half (stress) of a still wrist.
// It stops by itself with an answer, when it can't get one, and when the screen turns off: keep the screen on
// (fig_screen_keep_on) while it runs, and stop it when your screen goes away. The result is also in the day's records.
//
//   tap:   fig_measure_start(&APP, FIG_MEASURE_SPO2);
//   step:  int v; if (fig_measure_get(&APP, &v) == FIG_MEASURE_DONE) … v % …
//
// Scenarios play it: `console watch measure 97` (the answer after 3 s), `fail`, `off-wrist`, `off` (none comes).
typedef enum { FIG_MEASURE_SPO2, FIG_MEASURE_STRESS } fig_measure_t;
typedef enum {
    FIG_MEASURE_IDLE,                    // not started by this app, or stopped
    FIG_MEASURE_RUNNING,
    FIG_MEASURE_DONE,                    // *value
    FIG_MEASURE_FAILED,                  // no answer in time
    FIG_MEASURE_OFF_WRIST,               // the watch isn't on the wrist
} fig_measure_state_t;
/// FIG_OK: measuring. FIG_ERR_DENIED: health data isn't allowed (asked now if it never was). FIG_ERR_BUSY: another app
/// is measuring. FIG_ERR_UNSUPPORTED: no health records on this device.
int fig_measure_start(const struct fig_app *app, fig_measure_t what);
void fig_measure_stop(const struct fig_app *app);
/// How the app's last measurement is going; *value (may be NULL) is written when it is FIG_MEASURE_DONE.
fig_measure_state_t fig_measure_get(const struct fig_app *app, int *value);

// ----- what the watch measures by itself, its limits and goals: the health apps' settings -----
// Kept by the system, one value each for every app (Heart rate sets the high limit; Workout reads the maximum for its
// zones). The system watches the limits and the times itself, screen on or off: every five minutes it reads the records it
// keeps anyway, and says so in the name of the app the setting is about, at most once an hour. While nothing is set it
// wakes for nothing.
typedef enum {
    FIG_HEALTH_HR_AUTO,                  // 1: heart rate measured by itself, every 5 minutes; 0: only when asked
    FIG_HEALTH_HR_HIGH,                  // bpm while still that is told about (0: off)
    FIG_HEALTH_HR_LOW,
    FIG_HEALTH_HR_MAX,                   // the highest heart rate, bpm: the zones are parts of it
    FIG_HEALTH_SPO2_AUTO,                // blood oxygen by itself, every half hour
    FIG_HEALTH_SPO2_LOW,                 // % under which it is told about (0: off)
    FIG_HEALTH_STRESS_AUTO,
    FIG_HEALTH_STRESS_HIGH,
    FIG_HEALTH_GOAL_STEPS,               // the day's goals, as fig_health_today gives them
    FIG_HEALTH_GOAL_KCAL,
    FIG_HEALTH_GOAL_ACTIVE,              // minutes of exercise
    FIG_HEALTH_GOAL_STAND,               // hours with some standing
    FIG_HEALTH_MOVE,                     // hours between two words to stand up, ten minutes before an hour with under 250 steps ends (0: off)
    FIG_HEALTH_GOAL_SLEEP,               // minutes a night
    FIG_HEALTH_BEDTIME,                  // minutes after midnight it reminds of bed (0: off)
    FIG_HEALTH_WATER,                    // minutes between two words to drink (0: off)
    FIG_HEALTH_REMIND_FROM,              // the hours of the day those two are said in: from (0…23) until (1…24)
    FIG_HEALTH_REMIND_UNTIL,
    FIG_HEALTH_SETTINGS
} fig_health_setting_t;
/// Its value; −1: this device can't (it measures by itself whatever is asked, or keeps no records).
int fig_health_setting(fig_health_setting_t what);
/// FIG_OK, FIG_ERR_ARG (no such value), FIG_ERR_DENIED (health data isn't allowed), FIG_ERR_UNSUPPORTED.
int fig_health_set(const struct fig_app *app, fig_health_setting_t what, int v);
/// The watch still counts the night (its record of it comes once it is over), and the user's word that it is: the record is there
/// a few seconds later. The system says it by itself once the user has walked about in the morning.
bool fig_sleep_counting(const struct fig_app *app);
void fig_sleep_end(const struct fig_app *app);
/// The part of its zones a heart rate is in: 0 none (at rest), 1 easy, 2 fat burn, 3 cardio, 4 peak (50, 60, 70 and 85 % of
/// the maximum); and where zone z begins, bpm.
int fig_health_zone(int bpm);
int fig_health_zone_from(int z);
extern const char *const FIG_HEALTH_ZONE[5];
