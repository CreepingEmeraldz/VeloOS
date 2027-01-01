// (the OS's own) the launcher's groups, and the menu a long press on an app opens (sys/groups.c)
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "fig_nav.h"

struct fig_app;

#define FIG_GROUPS 8                       // at most
#define FIG_HOLD_S 0.5                     // a long press on an app

extern uint32_t fig__groups_version;       // bumps when what the launcher shows changed
int fig__group_count(void);
const char *fig__group_name(int g);
/// The group an app is in, −1: none.
int fig__group_of(const struct fig_app *app);
/// Its k-th app that is on the watch now (NULL: no more), and how many.
const struct fig_app *fig__group_app(int g, int k);
int fig__group_apps(int g);
void fig__group_icon(const fig_xf_t *f, float a, int g, float cx, float cy, float d, float dim);
/// Its page, grown out of the circle it was tapped in.
void fig__group_open(int g, float cx, float cy, float r);
/// What can be done with an app (NULL: Settings) whose icon, that circle, was held.
void fig__app_menu(const struct fig_app *app, float cx, float cy, float r);
