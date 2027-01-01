// Settings › Battery: how much is left and for how long; scrolled, the day, where it went, what an hour costs, the apps
// that kept the screen on, what is on now, and the battery's own age. Everything is measured by sys/usage.c.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "esp_heap_caps.h"
#include "fig_os.h"
#include "fig_wasm.h"
#include "figos.h"
#include "../ui/health_page.h"
#include "usage.h"

extern const fig_screen_t FIG_SCREEN_BATTERY, FIG_SCREEN_DISPLAY;
extern bool fig__screen_mem(void *pp, size_t n, const fig_screen_t *s);
extern int board_aod_get(void), board_autobright_get(void), fig_brightness(void);

static struct { fig__hp_t p; fig_spring_t lvl; double builtAt; int displayRow, bat; bool usb, charging; char left[40]; } *B;

static const char *span(char *b, size_t n, long s)
{
    long m = (s + 30) / 60;
    if (m < 60) snprintf(b, n, "%ld min", m);
    else if (m < 24 * 60) snprintf(b, n, m % 60 ? "%ld h %ld min" : "%ld h", m / 60, m % 60);
    else snprintf(b, n, m / 60 % 24 ? "%ld d %ld h" : "%ld d", m / 1440, m / 60 % 24);
    return b;
}
static const char *brief(char *b, size_t n, long s)            // in a figure's tile
{
    if (s < 3600) snprintf(b, n, "%ld m", s / 60);
    else if (s < 86400) snprintf(b, n, "%ld h", (s + 1800) / 3600);
    else snprintf(b, n, "%ld d", (s + 43200) / 86400);
    return b;
}
#define HERO_R 138.0f
#define HERO_CY 218.0f
#define HERO_H 390                         // what is after it begins on the first screen: there is more
static void hero(const fig_xf_t *f, float a, float h)
{
    (void)h;
    const fig_theme_t *th = fig_theme();
    // the ring: open at the bottom, clear of the scroll indicator at the glass's edge and of the figures under it
    const float cy = HERO_CY, r = HERO_R * f->k, a0 = FIG_PI / 2 + FIG_PI / 5, sweep = 2 * FIG_PI * (1 - 72.0f / 360);
    const fig_color_t c = B->charging ? th->success : B->bat <= 15 ? th->error : th->primary;
    float p = B->lvl.value < 0 ? 0 : B->lvl.value > 1 ? 1 : B->lvl.value;
    fig_gfx_arc(FIG_X(f, FIG_REF_C), FIG_Y(f, cy), r, FIG_STROKE_RING * f->k, a0, a0 + sweep, th->surfaceContainerHigh, a);
    if (p > 0.002f) fig_gfx_arc(FIG_X(f, FIG_REF_C), FIG_Y(f, cy), r, FIG_STROKE_RING * f->k, a0, a0 + sweep * p, c, a);
    fig_icon(f, B->charging ? FIG_ICON_BOLT : FIG_ICON_BATTERY, FIG_REF_C, cy - 78, FIG_ICON_SIZE_M, B->charging ? c : th->onSurfaceVariant, a);
    char b[16];
    snprintf(b, sizeof b, "%d%%", B->bat < 0 ? 0 : B->bat);
    fig_text_mid(&FIG_TYPE_NUMERAL_MEDIUM, b, f, FIG_REF_C, cy - 10, th->onSurface, a);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, B->charging ? "Charging" : B->usb ? "On USB power" : "On battery", f, FIG_REF_C, cy + 58, th->onSurfaceVariant, a);
    if (B->left[0]) fig_text_mid(&FIG_TYPE_BODY_SMALL, B->left, f, FIG_REF_C, cy + HERO_R + 12, th->onSurface, a);
}
static void build(bool top)
{
    B->builtAt = fig_now();
    B->bat = board_battery(&B->usb, &B->charging);
    const fig_usage_t *u = fig__usage();
    const float lost = u->lost[0] + u->lost[1] + u->lost[2], secs = u->secs[0] + u->secs[1] + u->secs[2];
    const long left = B->usb || B->charging ? 0 : fig__usage_left(B->bat);
    char t[24], v[4][18];
    fig__hp_t *p = &B->p;
    B->left[0] = 0;
    if (left) snprintf(B->left, sizeof B->left, "About %s left", span(t, sizeof t, left));

    fig__hp_begin(p, hero, HERO_H);
    char f0[14], f1[14], f2[14];
    brief(f0, sizeof f0, (long)secs);
    snprintf(f1, sizeof f1, "%d%%", (int)(lost + 0.5f));
    if (secs >= 1800 && lost >= 3) snprintf(f2, sizeof f2, "%d%%", (int)(lost / secs * 86400 + 0.5f)); else snprintf(f2, sizeof f2, "--");
    fig__hp_figures(p, 3, (const char *const[]){ f0, f1, f2 }, (const char *const[]){ "Lasted", "Used", "A day" });
    int16_t lv[FIG_HEALTH_HOURS];
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) lv[i] = u->level[i];
    fig__hp_hours(p, "Today", "Level by hour", NULL, lv, 0, 100, FIG_HP_PRIMARY);

    static const char *const WAY[3] = { "Screen on", "Always-on", "Screen off" };
    for (int k = 0; k < 3; k++) snprintf(v[k], sizeof v[k], "%d%%", (int)(u->lost[k] + 0.5f));
    fig__hp_table(p, "Where it went", 3, WAY, (const char *const[]){ v[0], v[1], v[2] });
    for (int k = 0; k < 3; k++) { float r = fig__usage_rate(k); if (r < 0) snprintf(v[k], sizeof v[k], "--"); else snprintf(v[k], sizeof v[k], "%.*f%%", r < 10 ? 1 : 0, (double)r); }
    fig__hp_table(p, "An hour costs", 3, WAY, (const char *const[]){ v[0], v[1], v[2] });

    const char *a[4], *b[4];
    int n = 0;
    for (int i = 0; i < FIG_USE_APPS && n < 4 && u->app[i].s >= 60; i++) {
        const fig_app_t *ap = u->app[i].id[0] ? fig__app_any(u->app[i].id) : NULL;
        if (u->app[i].id[0] && !ap && strcmp(u->app[i].id, "settings")) continue;
        a[n] = ap ? ap->name : u->app[i].id[0] ? "Settings" : "Watch face";
        span(v[n], sizeof v[n], (long)u->app[i].s); b[n] = v[n]; n++;
    }
    if (n) fig__hp_table(p, "Kept the screen on", n, a, b);

    static const char *const AOD[3] = { "Off", "All day", "Smart" };
    n = 0;
    int aod = board_aod_get(), k;
    if (aod >= 0) { a[n] = "Always-on"; b[n++] = AOD[aod % 3]; }
    if (board_autobright_get() > 0) snprintf(v[0], sizeof v[0], "Automatic"); else snprintf(v[0], sizeof v[0], "%d of 8", fig_brightness());
    a[n] = "Brightness"; b[n++] = v[0];
    if ((k = fig_health_setting(FIG_HEALTH_HR_AUTO)) >= 0) { a[n] = "Heart rate"; b[n++] = k ? "5 min" : "Off"; }
    if ((k = fig_health_setting(FIG_HEALTH_SPO2_AUTO)) >= 0) { a[n] = "Blood oxygen"; b[n++] = k ? "30 min" : "Off"; }
    fig__hp_table(p, "On now", n, a, b);
    B->displayRow = fig__hp_button(p, FIG_ICON_LIGHT_MODE, "Display settings", true);

    // a lithium cell keeps about 80 % after 500 full cycles: all that can be said without a meter
    const int cycles = (int)(u->all / 100), health = cycles >= 1000 ? 60 : 100 - cycles * 20 / 500;
    snprintf(v[0], sizeof v[0], "About %d%%", health);
    snprintf(v[1], sizeof v[1], "%d", cycles);
    snprintf(v[2], sizeof v[2], "%s", health >= 90 ? "Good" : health >= 80 ? "Fair" : "Worn");
    fig__hp_table(p, "Battery health", 3, (const char *const[]){ "Condition", "Capacity", "Full cycles" }, (const char *const[]){ v[2], v[0], v[1] });
    fig__hp_note(p, "Worked out from the cycles counted since VeloOS came to this watch: it has no meter of its own for it");
    fig__hp_end(p, 0, top);
}
static void enter(void)
{
    if (!fig__screen_mem(&B, sizeof *B, &FIG_SCREEN_BATTERY)) return;
    fig_spring_init(&B->lvl, 0, FIG_SPRING_WEAR_EXPRESSIVE_SLOW_SPATIAL, 0.001f);
    build(true);
    fig_spring_to(&B->lvl, B->bat / 100.0f);
}
static void step(float dt)
{
    if (!B) return;
    if (fig_now() - B->builtAt >= 5 && B->p.L.idle > 0.3f) {   // (not under a scroll)
        build(false); fig_spring_to(&B->lvl, B->bat / 100.0f); }
    fig_spring_step(&B->lvl, dt);
    fig_list_step(&B->p.L, dt);
}
static void draw(const fig_xf_t *f, float a) { if (B) fig__hp_draw(&B->p, f, a); }
static void press(float x, float y, bool d) { if (B) fig_list_press(&B->p.L, x, y, d); }
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return B && fig_list_drag(&B->p.L, p, axis, dy); }
static void tap(float x, float y)
{
    if (!B || fig__hp_hit(&B->p, x, y) != B->displayRow) return;
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_push(&FIG_SCREEN_DISPLAY, FIG_ENTER_PUSH);
}
const fig_screen_t FIG_SCREEN_BATTERY = { .name = "battery", .time = true, .enter = enter, .step = step, .draw = draw, .press = press, .tap = tap, .drag = drag };
