// (the OS's) What the battery loses and to what, measured (sys/usage.c); Settings › Battery shows it (sys/battery_ui.c)
#pragma once
#include <stdbool.h>
#include <stdint.h>
enum { FIG_USE_ON, FIG_USE_AOD, FIG_USE_DARK };
/// Every pass of the frame loop, with what the panel shows now and the app in front (NULL: the watch face).
void fig__usage_step(int mode, const char *app);
/// Percent an hour in that mode; < 0: not known yet (it takes two percents lost there).
float fig__usage_rate(int mode);
#define FIG_USE_APPS 8
typedef struct {
    uint8_t v, day;                      // day: of the month, for `level`
    int16_t from;                        // percent when it was last taken off the charger
    int32_t since;                       // and when (time(); 0: not seen yet)
    float secs[3], lost[3];              // since then in each mode; a percent is shared by how long each took and what it costs
    uint32_t all;                        // percent lost since figOS counts: 100 is a cycle
    uint8_t level[24];                   // today, at each hour (0: none)
    struct { char id[16]; float s; } app[FIG_USE_APPS];     // time on screen since then, the longest first
} fig_usage_t;
/// The counts so far (never NULL).
const fig_usage_t *fig__usage(void);
/// Seconds it still lasts at the pace since the charger; 0: too early to say.
long fig__usage_left(int pct);
