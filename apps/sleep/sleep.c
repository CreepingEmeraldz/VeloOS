// Sleep: last night as the watch recorded it (fig_health_sleep): how long, from when to when, the night's stages as a
// timeline and as amounts, how it was slept, the goal, and the last seven nights.
// Only what the watch recorded: with no record it says so, in the simulator too (`console watch sleep` plays a night there).
#include "sleep.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "figos.h"
#include "../../components/figos/sys/fig_clock.h"
#include "../../components/figos/ui/health_menu.h"
#include "../../components/figos/ui/health_page.h"

enum { AWAKE, REM, LIGHT, DEEP, STAGES };
static const char *const STAGE[STAGES] = { "Awake", "REM", "Light", "Deep" };

/// A stage's colour (deeper is stronger).
static fig_color_t stage_color(int kind)
{
    const fig_theme_t *th = fig_theme();
    return kind == AWAKE ? th->warning : kind == REM ? th->info : kind == LIGHT ? th->primary : th->vivid;
}

/// A night in figures, seconds.
typedef struct {
    bool valid;
    uint32_t bed, asleep, by[STAGES], all, longest;           // all: the stages together (0: none kept)
    int woke;
} night_t;
static night_t night_of(const fig_sleep_t *s)
{
    night_t n = { .valid = s->valid && s->end > s->start };
    if (!n.valid) return n;
    n.bed = (uint32_t)(s->end - s->start);
    if (n.bed > 86400) n.bed = 86400;
    uint32_t deep = 0;
    int was = AWAKE;                                          // (lying awake first isn't waking up)
    for (int i = 0; i < s->n && i < FIG_SLEEP_STAGES; i++) {
        const int k = s->stage[i].kind & 3;
        const uint32_t sec = s->stage[i].seconds <= 86400 ? s->stage[i].seconds : 0;
        if (!sec) continue;
        n.by[k] += sec; n.all += sec;
        if (k == AWAKE && was != AWAKE) n.woke++;
        was = k;
        deep = k == DEEP ? deep + sec : 0;
        if (deep > n.longest) n.longest = deep;
    }
    n.asleep = n.all ? n.all - n.by[AWAKE] : n.bed;
    return n;
}

static struct { fig__hp_t p; fig_sleep_t s; night_t n; double readAt; bool counting; } *S;

static const char *dur(char *out, size_t cap, uint32_t sec)
{
    const unsigned m = (unsigned)((sec + 30) / 60);
    if (m >= 60) snprintf(out, cap, m % 60 ? "%uh %um" : "%uh", m / 60, m % 60);
    else snprintf(out, cap, "%um", m);
    return out;
}
static const char *hm(char *out, size_t cap, time_t t)
{
    struct tm tm;
    localtime_r(&t, &tm);
    if (fig__clock_24h()) snprintf(out, cap, "%d:%02d", tm.tm_hour, tm.tm_min);
    else snprintf(out, cap, "%d:%02d %s", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12, tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
    return out;
}

// ----- the page -----

static void hero(const fig_xf_t *f, float a, float h)
{
    (void)h;
    const fig_theme_t *th = fig_theme();
    fig_icon(f, FIG_ICON_CLEAR_NIGHT, FIG_REF_C, 40, FIG_ICON_SIZE_L, S->n.valid ? th->vivid : th->outline, a);
    char b[40], t0[12], t1[12];
    if (!S->n.valid) {
        fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, S->counting ? "Still counting" : "No sleep yet", f, FIG_REF_C, 104, th->onSurface, a);
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, S->counting ? "The night shows here once you are up" : "Wear the watch overnight and it shows here in the morning", 330, 3, FIG_TEXT_CENTER),
                  f, FIG_REF_C - 165, 136, th->onSurfaceVariant, a);
        return;
    }
    fig_text_mid(&FIG_TYPE_NUMERAL_MEDIUM, dur(b, sizeof b, S->n.asleep), f, FIG_REF_C, 108, th->onSurface, a);
    snprintf(b, sizeof b, "%s \u2013 %s", hm(t0, sizeof t0, S->s.start), hm(t1, sizeof t1, S->s.end));
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, b, f, FIG_REF_C, 168, th->onSurfaceVariant, a);
}
#define LANE 38.0f
#define GRAPH_H 236
static void graph(const fig_xf_t *f, float a, float w, float h, float r)
{
    const fig_theme_t *th = fig_theme();
    const float gx = 108, gw = w - gx - FIG_SPACE_XL, top = FIG_SPACE_L, bar = 20;
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    for (int k = 0; k < STAGES; k++) {
        const float y = top + (k + 0.5f) * LANE;
        fig_text_mid(&FIG_TYPE_BODY_SMALL, STAGE[k], f, FIG_SPACE_L + fig_text_width(&FIG_TYPE_BODY_SMALL, STAGE[k]) / 2, y, th->onSurfaceVariant, a);
        fig_rrect(f, gx, y - FIG_STROKE_HAIRLINE / 2, gw, FIG_STROKE_HAIRLINE, 0, th->outlineVariant, a);
    }
    uint32_t at = 0;
    for (int i = 0; i < S->s.n && i < FIG_SLEEP_STAGES && S->n.all; i++) {
        const uint32_t sec = S->s.stage[i].seconds <= 86400 ? S->s.stage[i].seconds : 0;
        const int k = S->s.stage[i].kind & 3;
        float x = gx + gw * (float)at / (float)S->n.all, bw = gw * (float)sec / (float)S->n.all;
        at += sec;
        if (!sec) continue;
        if (bw < 6) bw = 6;
        if (x + bw > gx + gw) x = gx + gw - bw;
        fig_rrect(f, x, top + (k + 0.5f) * LANE - bar / 2, bw, bar, FIG_RADIUS_FULL(bw < bar ? bw : bar), stage_color(k), a);
    }
    char t[12];
    const float y = top + STAGES * LANE + 22;
    hm(t, sizeof t, S->s.start);
    fig_text_mid(&FIG_TYPE_BODY_EXTRA_SMALL, t, f, gx + fig_text_width(&FIG_TYPE_BODY_EXTRA_SMALL, t) / 2, y, th->onSurfaceVariant, a);
    hm(t, sizeof t, S->s.end);
    fig_text_mid(&FIG_TYPE_BODY_EXTRA_SMALL, t, f, gx + gw - fig_text_width(&FIG_TYPE_BODY_EXTRA_SMALL, t) / 2, y, th->onSurfaceVariant, a);
}
#define PART 58
static void parts(const fig_xf_t *f, float a, float w, float h, float r)   // each stage: its amount, and its part of the night
{
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    for (int i = 0; i < STAGES; i++) {
        const int k = DEEP - i;
        const float y = FIG_SPACE_L + i * PART, part = (float)S->n.by[k] / (float)S->n.all, bw = w - 2 * FIG_SPACE_XL;
        char b[32], d[16];
        snprintf(b, sizeof b, "%s \u00B7 %d%%", dur(d, sizeof d, S->n.by[k]), (int)(part * 100 + 0.5f));
        fig_text_mid(&FIG_TYPE_LABEL_SMALL, STAGE[k], f, FIG_SPACE_XL + fig_text_width(&FIG_TYPE_LABEL_SMALL, STAGE[k]) / 2, y + 14, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_BODY_SMALL, b, f, w - FIG_SPACE_XL - fig_text_width(&FIG_TYPE_BODY_SMALL, b) / 2, y + 14, th->onSurfaceVariant, a);
        fig_rrect(f, FIG_SPACE_XL, y + 34, bw, FIG_STROKE_TRACK, FIG_RADIUS_FULL(FIG_STROKE_TRACK), th->surfaceContainerHigh, a);
        if (part > 0) fig_rrect(f, FIG_SPACE_XL, y + 34, bw * part < FIG_STROKE_TRACK ? FIG_STROKE_TRACK : bw * part, FIG_STROKE_TRACK, FIG_RADIUS_FULL(FIG_STROKE_TRACK), stage_color(k), a);
    }
}
/// The night's heartbeat, by the clock's hours it was asleep in. The watch keeps the day's hours alone: from midnight on.
static void heart(void)
{
    fig_health_day_t d;
    struct tm t0, t1;
    time_t now = time(NULL);
    localtime_r(&S->s.start, &t0); localtime_r(&S->s.end, &t1);
    struct tm tm;
    localtime_r(&now, &tm);
    if (fig_health_today(&SLEEP_APP, &d) != FIG_OK || t1.tm_yday != tm.tm_yday) return;
    int lo = 0, hi = 0, sum = 0, n = 0;
    int16_t l[FIG_HEALTH_HOURS] = { 0 }, g[FIG_HEALTH_HOURS] = { 0 };
    for (int h = t0.tm_yday == t1.tm_yday ? t0.tm_hour : 0; h <= t1.tm_hour && h < FIG_HEALTH_HOURS; h++) {
        if (d.hr_lo[h] < 25) continue;
        l[h] = d.hr_lo[h]; g[h] = d.hr_hi[h];
        if (!lo || d.hr_lo[h] < lo) lo = d.hr_lo[h];
        if (d.hr_hi[h] > hi) hi = d.hr_hi[h];
        sum += (d.hr_lo[h] + d.hr_hi[h]) / 2; n++;
    }
    if (!n) return;
    char b[3][8];
    snprintf(b[0], sizeof b[0], "%d", lo); snprintf(b[1], sizeof b[1], "%d", sum / n); snprintf(b[2], sizeof b[2], "%d", hi);
    fig__hp_hours(&S->p, "Heart rate", "asleep, bpm", l, g, 40, hi < 110 ? 110 : hi, FIG_HP_MOVE);
    fig__hp_figures(&S->p, 3, (const char *const[]){ b[0], b[1], b[2] }, (const char *const[]){ "Lowest", "Average", "Highest" });
}
static void build(bool top)
{
    S->readAt = fig_now();
    S->counting = fig_sleep_counting(&SLEEP_APP);
    if (fig_health_sleep(&SLEEP_APP, &S->s) != FIG_OK) memset(&S->s, 0, sizeof S->s);
    S->n = night_of(&S->s);
    const night_t *n = &S->n;
    const int goal = fig_health_setting(FIG_HEALTH_GOAL_SLEEP);
    char b[3][18], cap[28], d[24];
    fig__hp_begin(&S->p, hero, n->valid ? 196 : 262);
    if (n->valid) {
        if (n->all) {
            fig__hp_custom(&S->p, GRAPH_H, graph);
            fig__hp_custom(&S->p, 2 * (int)FIG_SPACE_L + STAGES * PART - 8, parts);
        }
        snprintf(b[0], sizeof b[0], "%d%%", (int)(100ull * n->asleep / (n->all ? n->all : n->bed)));
        snprintf(b[1], sizeof b[1], "%d", n->woke);
        dur(b[2], sizeof b[2], n->longest);
        if (n->all) fig__hp_figures(&S->p, 3, (const char *const[]){ b[0], b[1], b[2] }, (const char *const[]){ "Asleep", "Woke up", "Deepest" });
        const int less = goal - (int)(n->asleep / 60);
        dur(b[0], sizeof b[0], n->bed); dur(b[1], sizeof b[1], (uint32_t)goal * 60);
        if (less > 4) snprintf(b[2], sizeof b[2], "%s short", dur(d, sizeof d, (uint32_t)less * 60)); else snprintf(b[2], sizeof b[2], "Met");
        fig__hp_table(&S->p, "The night", 3, (const char *const[]){ "In bed", "Goal", "Result" }, (const char *const[]){ b[0], b[1], b[2] });
        heart();
    }
    fig_health_past_t past[FIG_HEALTH_PAST];
    int16_t v[FIG_HEALTH_PAST];
    int nights = 0, sum = 0, most = goal;
    fig_health_past(&SLEEP_APP, past);
    for (int i = 0; i < FIG_HEALTH_PAST; i++) {
        v[i] = (int16_t)past[i].sleep_min;
        if (v[i]) { nights++; sum += v[i]; }
        if (v[i] > most) most = v[i];
    }
    if (nights) {                                            // (a night the watch wasn't worn is a dot)
        snprintf(cap, sizeof cap, "%s average", dur(d, sizeof d, (uint32_t)(sum / nights) * 60));
        fig__hp_week(&S->p, "7 nights", cap, NULL, v, 0, most, goal, FIG_HP_VIVID);
    }
    if (n->valid || nights) fig__hp_note(&S->p, "The stages are the watch's own guess, from your movement and heartbeat");
    fig__hp_end(&S->p, FIG_LIST_PAD_TOP, top);
}
static void sleep_enter(void)
{
    if (!S) S = heap_caps_calloc(1, sizeof *S, MALLOC_CAP_SPIRAM);
    if (S) build(true);
}
static void sleep_step(float dt)
{
    if (!S) return;
    if (fig_now() - S->readAt >= 10) build(false);
    fig_list_step(&S->p.L, dt);
}
static void sleep_draw(const fig_xf_t *f, float a) { if (S) fig__hp_draw(&S->p, f, a); }
static bool sleep_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return S && fig_list_drag(&S->p.L, p, axis, dy); }
static void sleep_press(float x, float y, bool d) { if (S) fig_list_press(&S->p.L, x, y, d); }

// ----- its settings: the blind of its top bar -----
FIG_HEALTH_VALUES(GOAL, SLEEP_APP, "Sleep goal", FIG_HEALTH_GOAL_SLEEP, 360, 390, 420, 450, 480, 510, 540, 600);
FIG_HEALTH_VALUES(BED, SLEEP_APP, "Bedtime", FIG_HEALTH_BEDTIME, 0, 1260, 1290, 1320, 1350, 1380, 1410, 30, 60, 90, 120);
static int set_n(void) { return 2 + fig_sleep_counting(&SLEEP_APP); }
static void set_i(int i, fig_menu_item_t *o)
{
    if (i == 0) fig__health_pick(o, "Goal", FIG_HEALTH_GOAL_SLEEP, &GOAL);
    else if (i == 1) fig__health_pick(o, "Bedtime reminder", FIG_HEALTH_BEDTIME, &BED);
    else { o->label = "I'm up"; o->sub = "End the night now"; o->kind = FIG_MENU_ACTION; o->apart = true; }
}
static void set_p(int i) { if (i == 2) { fig_sleep_end(&SLEEP_APP); if (S) S->readAt = fig_now() - 7; } }   // (the record takes a moment)
static const fig_menu_t SETTINGS = { .app = &SLEEP_APP, .title = "Sleep", .count = set_n, .item = set_i, .pick = set_p };
static const fig_top_bar_t *bar(void)
{
    static fig_top_bar_t b;
    static char goal[24];
    fig__health_words(FIG_HEALTH_GOAL_SLEEP, fig_health_setting(FIG_HEALTH_GOAL_SLEEP), goal, sizeof goal);
    b = (fig_top_bar_t){ .n = 1, .slot = { { .kind = FIG_SLOT_BLIND, .icon = FIG_ICON_TARGET, .label = goal, .menu = &SETTINGS } } };
    return &b;
}

static const fig_screen_t MAIN = {
    .name = "sleep",
    .app = &SLEEP_APP,
    .top_bar = bar,
    .press = sleep_press,
    .enter = sleep_enter,
    .step = sleep_step,
    .draw = sleep_draw,
    .drag = sleep_drag,
};

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static void on_frame(float dt)           // its memory given back once its screen went
{
    (void)dt;
    if (S && !fig_nav_moving() && !fig_nav_on_stack(&MAIN)) { heap_caps_free(S); S = NULL; }
}

// ----- its tile: how long, from when to when, and the night as one band -----
static void sleep_tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_sleep_t s;
    if (fig_health_sleep(&SLEEP_APP, &s) != FIG_OK) memset(&s, 0, sizeof s);
    const night_t n = night_of(&s);
    if (!n.valid) {
        fig_circle(f, FIG_REF_C, 180, 44, th->surfaceContainer, a);
        fig_icon(f, FIG_ICON_CLEAR_NIGHT, FIG_REF_C, 180, FIG_ICON_SIZE_L, th->primary, a);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "No sleep recorded yet", f, FIG_REF_C, 262, th->onSurfaceVariant, a);
        return;
    }
    char b[40], t0[12], t1[12];
    fig_text_mid(&FIG_TYPE_NUMERAL_MEDIUM, dur(b, sizeof b, n.asleep), f, FIG_REF_C, 164, th->onSurface, a);
    snprintf(b, sizeof b, "%s \u2013 %s", hm(t0, sizeof t0, s.start), hm(t1, sizeof t1, s.end));
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, b, f, FIG_REF_C, 222, th->onSurfaceVariant, a);
    if (!n.all) return;
    const float x0 = 76, bw = 314, y = 262, h = 32;           // deep, light, REM, awake, a gap between
    float x = x0;
    int left = 0;
    for (int k = 0; k < STAGES; k++) left += n.by[k] > 0;
    const float room = bw - (left - 1) * FIG_SPACE_XXS;
    for (int k = DEEP; k >= AWAKE; k--) {
        if (!n.by[k]) continue;
        const float w = room * (float)n.by[k] / (float)n.all;
        fig_rrect(f, x, y, w < 6 ? 6 : w, h, FIG_RADIUS_FULL(w < h ? (w < 6 ? 6 : w) : h) , stage_color(k), a);
        x += w + FIG_SPACE_XXS;
    }
    dur(t0, sizeof t0, n.by[DEEP]);
    snprintf(b, sizeof b, "%s deep", t0);
    const float wt = fig_text_width(&FIG_TYPE_BODY_SMALL, b);
    fig_circle(f, FIG_REF_C - wt / 2 - 10, 322, 6, stage_color(DEEP), a);
    fig_text_mid(&FIG_TYPE_BODY_SMALL, b, f, FIG_REF_C + 8, 322, th->onSurface, a);
}

static const char *sleep_tile_button(int *icon)
{
    if (icon) *icon = FIG_ICON_CLEAR_NIGHT;
    return "Details";
}

static const fig_tile_t SLEEP_TILE = {
    .title = "Sleep",
    .draw = sleep_tile_draw,
    .button = sleep_tile_button,
};

const fig_app_t SLEEP_APP = {
    .id = "sleep",
    .name = "Sleep",
    .icon = FIG_ICON_CLEAR_NIGHT,
    .seed = 0x8858F8,
    .needs = FIG_HW_HEALTH,
    .on_open = on_open,
    .on_frame = on_frame,
    .tile = &SLEEP_TILE,
};
