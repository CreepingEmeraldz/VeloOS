// The health apps' settings as rows of their top bar's blind (fig_menu.h over fig_health_setting): a switch, or a value picked
// from a submenu. An app writes what its settings are and their values; the words are here, the same in every app.
#pragma once
#include "figos.h"

/// v of setting `what` in words ("Above 120 bpm", "8,000 steps", "7 h 30 min", "22:30", "Off"); b back.
const char *fig__health_words(fig_health_setting_t what, int v, char *b, size_t n);
/// Room for a row's words, FIG_HEALTH_ROOM bytes: a list keeps the pointers it is given, so each row gets its own.
#define FIG_HEALTH_ROOM 28
char *fig__health_room(void);
/// A switch row for an on/off setting; `sub`: what it does.
void fig__health_switch(fig_menu_item_t *o, const char *label, const char *sub, fig_health_setting_t what);
/// A row that opens `values`, its value under it.
void fig__health_pick(fig_menu_item_t *o, const char *label, fig_health_setting_t what, const fig_menu_t *values);
void fig__health_value(fig_menu_item_t *o, fig_health_setting_t what, int v);
void fig__health_flip(const fig_app_t *app, fig_health_setting_t what);

/// The submenu NAME: setting WHAT's values to pick from.
#define FIG_HEALTH_VALUES(NAME, APP, TITLE, WHAT, ...)                                                                    \
    static const int16_t NAME##_v[] = { __VA_ARGS__ };                                                                    \
    static int NAME##_n(void) { return (int)(sizeof NAME##_v / sizeof *NAME##_v); }                                       \
    static void NAME##_i(int i, fig_menu_item_t *o) { fig__health_value(o, WHAT, NAME##_v[i]); }                          \
    static void NAME##_p(int i) { fig_health_set(&APP, WHAT, NAME##_v[i]); }                                              \
    static const fig_menu_t NAME = { .app = &APP, .title = TITLE, .count = NAME##_n, .item = NAME##_i, .pick = NAME##_p }
