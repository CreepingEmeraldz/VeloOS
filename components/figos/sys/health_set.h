// (the OS's) The health settings' service (sys/health_set.c; the API is in fig_health.h)
#pragma once
#include "fig_health.h"
void fig__health_start(void);                    // the settings read (after settings_init)
void fig__health_frame(double now);              // every pass of the frame loop
double fig__health_due(void);                    // when it next has something to do, fig_now seconds
bool fig__health_past_played(int ago, fig_health_past_t *out);   // `console watch health`: a past day of a week it plays
void fig__health_goals(fig_health_day_t *d);     // the user's goals over the system's
// The board's: what its system measures by itself (0 heart rate, 1 blood oxygen, 2 stress): set 1, 0, or −1 to ask; −1: it can't.
int board_health_auto(int kind, int set);
void board_health_goals(const int goal[4]);      // steps, kcal, minutes, stand hours; < 1: leave the system's
int board_health_age(void);                      // 0: not known
