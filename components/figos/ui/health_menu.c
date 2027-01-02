#include <stdio.h>

#include "esp_heap_caps.h"
#include "fig_clock.h"
#include "health_menu.h"

char *fig__health_room(void)
{
    static char (*b)[FIG_HEALTH_ROOM], none[FIG_HEALTH_ROOM];
    static uint8_t at;
    if (!b) b = heap_caps_calloc(24, sizeof *b, MALLOC_CAP_SPIRAM);   // (more than the longest menu and its submenu have)
    if (!b) return none;
    at = (uint8_t)((at + 1) % 24);
    return b[at];
}
const char *fig__health_words(fig_health_setting_t what, int v, char *b, size_t n)
{
    switch (what) {
    case FIG_HEALTH_HR_HIGH: snprintf(b, n, v ? "Above %d bpm" : "Off", v); break;
    case FIG_HEALTH_HR_LOW: snprintf(b, n, v ? "Below %d bpm" : "Off", v); break;
    case FIG_HEALTH_HR_MAX: snprintf(b, n, "%d bpm", v); break;
    case FIG_HEALTH_SPO2_LOW: snprintf(b, n, v ? "Below %d%%" : "Off", v); break;
    case FIG_HEALTH_STRESS_HIGH: snprintf(b, n, v ? "Above %d" : "Off", v); break;
    case FIG_HEALTH_GOAL_STEPS: if (v < 1000) snprintf(b, n, "%d steps", v); else snprintf(b, n, "%d,%03d steps", v / 1000, v % 1000); break;
    case FIG_HEALTH_GOAL_KCAL: snprintf(b, n, "%d kcal", v); break;
    case FIG_HEALTH_WATER: if (!v) snprintf(b, n, "Off"); else if (v % 60) snprintf(b, n, v < 60 ? "Every %d min" : "Every %d h 30 min", v < 60 ? v : v / 60); else snprintf(b, n, v == 60 ? "Every hour" : "Every %d hours", v / 60); break;
    case FIG_HEALTH_GOAL_ACTIVE: snprintf(b, n, "%d min", v); break;
    case FIG_HEALTH_GOAL_STAND: snprintf(b, n, "%d hours", v); break;
    case FIG_HEALTH_GOAL_SLEEP: if (v % 60) snprintf(b, n, "%d h %d min", v / 60, v % 60); else snprintf(b, n, "%d hours", v / 60); break;
    case FIG_HEALTH_BEDTIME: {
        int h = v / 60 % 24;
        if (!v) snprintf(b, n, "Off");
        else if (fig__clock_24h()) snprintf(b, n, "%d:%02d", h, v % 60);
        else snprintf(b, n, "%d:%02d %s", h % 12 ? h % 12 : 12, v % 60, h < 12 ? "AM" : "PM");
        break;
    }
    case FIG_HEALTH_MOVE: snprintf(b, n, !v ? "Off" : v == 1 ? "Every hour" : "Every %d hours", v); break;
    case FIG_HEALTH_REMIND_FROM: case FIG_HEALTH_REMIND_UNTIL:
        if (fig__clock_24h()) snprintf(b, n, "%d:00", v % 24); else snprintf(b, n, "%d %s", v % 12 ? v % 12 : 12, v % 24 < 12 ? "AM" : "PM");
        break;
    default: snprintf(b, n, v > 0 ? "On" : "Off"); break;
    }
    return b;
}
void fig__health_switch(fig_menu_item_t *o, const char *label, const char *sub, fig_health_setting_t what)
{
    int v = fig_health_setting(what);
    o->label = label;
    o->kind = v < 0 ? FIG_MENU_INFO : FIG_MENU_SWITCH;
    o->sub = v < 0 ? "Not on this watch" : sub;
    o->on = v > 0;
}
void fig__health_pick(fig_menu_item_t *o, const char *label, fig_health_setting_t what, const fig_menu_t *values)
{
    o->label = label;
    o->sub = fig__health_words(what, fig_health_setting(what), fig__health_room(), FIG_HEALTH_ROOM);
    o->kind = FIG_MENU_SUBMENU;
    o->submenu = values;
}
void fig__health_value(fig_menu_item_t *o, fig_health_setting_t what, int v)
{
    o->label = fig__health_words(what, v, fig__health_room(), FIG_HEALTH_ROOM);
    o->checked = fig_health_setting(what) == v;
}
void fig__health_flip(const fig_app_t *app, fig_health_setting_t what) { fig_health_set(app, what, fig_health_setting(what) <= 0); }
