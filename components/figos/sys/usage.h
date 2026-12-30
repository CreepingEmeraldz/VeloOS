// (the OS's) What the battery loses an hour, measured (sys/usage.c)
#pragma once
enum { FIG_USE_ON, FIG_USE_AOD, FIG_USE_DARK };
/// Every pass of the frame loop, with what the panel shows now.
void fig__usage_step(int mode);
/// Percent an hour in that mode; < 0: not known yet (it takes two percents lost there).
float fig__usage_rate(int mode);
